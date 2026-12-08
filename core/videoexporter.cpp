#include "videoexporter.h"

#include "gifprobe.h"
#include "paths.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QUrl>

namespace {

// 原子占位：依次尝试 path、base_2.ext、base_3.ext…，以 NewOnly（CREATE_NEW）建空文件占住名字。
// 已存在的文件一律跳过、绝不覆盖；之后 ffmpeg 以 -y 写入、失败/取消时删除的都只会是这个本次占下的文件。
// 建不出来（目录不存在/无写权限）返回空串。
QString reserveOutPath(const QString &path)
{
    const QFileInfo fi(path);
    const QString stem = fi.path() + QLatin1Char('/') + fi.completeBaseName();
    const QString suffix = fi.suffix().isEmpty() ? QString() : QLatin1Char('.') + fi.suffix();
    for (int n = 1; n < 10000; ++n) {
        const QString p = n == 1 ? path : stem + QLatin1Char('_') + QString::number(n) + suffix;
        QFile f(p);
        if (f.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return p;            // 析构即关闭，留下空文件作占位
        if (!QFileInfo::exists(p))
            return QString();    // 不是重名，而是建不了
    }
    return QString();
}

} // namespace

VideoExporter::VideoExporter(QObject *parent) : QObject(parent) {}

VideoExporter::~VideoExporter()
{
    // 走到 ~QObject 时信号连接已断开，onFinished 的删除不会执行，所以在这里自己收尾
    if (!m_running)
        return;
    if (m_proc && m_proc->state() != QProcess::NotRunning) {
        m_proc->disconnect(this);
        m_proc->kill();
        m_proc->waitForFinished(3000);   // 等进程退出、释放文件句柄，才删得掉
    }
    QFile::remove(m_outPath);   // reserveOutPath 本次新建的占位文件，不会是已有文件
    clearGraphFile();
}

QVariantMap VideoExporter::probeGif(const QString &gifPath) const
{
    QVariantMap m;
    const QSize s = gifprobe::imageSize(gifPath);
    m.insert(QStringLiteral("durationMs"), gifprobe::durationMs(gifPath));
    m.insert(QStringLiteral("width"), s.width());
    m.insert(QStringLiteral("height"), s.height());
    QVariantList delays;
    for (int ms : gifprobe::frameDelaysMs(gifPath))
        delays.append(ms);
    m.insert(QStringLiteral("delays"), delays);
    return m;
}

QString VideoExporter::extractPreview(const QString &gifPath)
{
    if (m_previewCache.contains(gifPath))
        return m_previewCache.value(gifPath);
    if (gifPath.isEmpty() || !QFileInfo::exists(gifPath))
        return QString();
    const QString ff = paths::ffmpegExecutable();
    if (!QFileInfo::exists(ff))
        return QString();

    const QString tmp = QDir::tempPath()
        + QStringLiteral("/gwm_vprev_%1.png").arg(QString::number(qlonglong(qHash(gifPath)), 16));
    if (!QFileInfo::exists(tmp)) {
        QProcess proc;
        proc.setProgram(ff);
        proc.setArguments({ QStringLiteral("-y"),
                            QStringLiteral("-i"), gifPath,
                            QStringLiteral("-vframes"), QStringLiteral("1"),
                            tmp });
        proc.start();
        if (!proc.waitForFinished(5000) && proc.state() != QProcess::NotRunning)
            return QString();
    }
    const QString url = QFileInfo::exists(tmp) ? QUrl::fromLocalFile(tmp).toString() : QString();
    if (!url.isEmpty())
        m_previewCache.insert(gifPath, url);
    return url;
}

void VideoExporter::exportConcat(const QVariantList &segments,
                                 int outWidth, int outHeight, int fps, int crf,
                                 const QString &outPath)
{
    if (m_running)
        return; // 防重入

    if (segments.isEmpty()) {
        emit finished(false, ExportFailed, QString(), QStringLiteral("清单为空"));
        return;
    }
    if (outPath.isEmpty()) {
        emit finished(false, ExportFailed, QString(), QStringLiteral("未设置导出路径"));
        return;
    }
    const QString ff = paths::ffmpegExecutable();
    if (!QFileInfo::exists(ff)) {
        emit finished(false, ExportFailed, QString(), QStringLiteral("找不到 ffmpeg.exe"));
        return;
    }

    // 逐段校验 + 汇总：输入参数、进度基准（Σ源时长×次数，任一段未知则不报进度）、「原始」档画布
    const bool fitCanvas = outWidth > 0 && outHeight > 0;
    QStringList inputArgs;
    qint64 totalMs = 0;
    int canvasW = 0, canvasH = 0;
    QHash<QString, qint64> durCache;   // 同一 GIF 叠多格时只探测一次
    for (int i = 0; i < segments.size(); ++i) {
        const QVariantMap seg = segments.at(i).toMap();
        const QString path = seg.value(QStringLiteral("path")).toString();
        const int loops = qMax(1, seg.value(QStringLiteral("loops")).toInt());
        if (path.isEmpty() || !QFileInfo::exists(path)) {
            emit finished(false, ExportFailed, QString(),
                          QStringLiteral("第 %1 段 GIF 文件不存在").arg(i + 1));
            return;
        }
        if (!fitCanvas) {
            const QSize s = gifprobe::imageSize(path);
            if (s.width() <= 0 || s.height() <= 0) {
                emit finished(false, ExportFailed, QString(),
                              QStringLiteral("第 %1 段无法读取 GIF 尺寸").arg(i + 1));
                return;
            }
            canvasW = qMax(canvasW, s.width());
            canvasH = qMax(canvasH, s.height());
        }
        if (totalMs >= 0) {
            qint64 dur = seg.value(QStringLiteral("durationMs"), -1).toLongLong();
            if (dur <= 0) {
                if (!durCache.contains(path))
                    durCache.insert(path, gifprobe::durationMs(path));
                dur = durCache.value(path);
            }
            totalMs = dur > 0 ? totalMs + dur * loops : -1;
        }
        inputArgs << QStringLiteral("-stream_loop") << QString::number(loops - 1)
                  << QStringLiteral("-i") << path;
    }

    // 每段先统一到同一画布 + 帧率 + yuv420p（兼容微信/QQ/浏览器）+ SAR，concat 才能拼接
    // （各段源尺寸、帧率可以不同）。「原始」档画布取各段最大宽高并取偶（H.264 要求宽高偶数），不缩放。
    QString norm = fitCanvas
        ? QStringLiteral("scale=%1:%2:force_original_aspect_ratio=decrease:flags=lanczos,"
                         "pad=%1:%2:(ow-iw)/2:(oh-ih)/2:black").arg(outWidth).arg(outHeight)
        : QStringLiteral("pad=%1:%2:(ow-iw)/2:(oh-ih)/2:black")
              .arg((canvasW + 1) / 2 * 2).arg((canvasH + 1) / 2 * 2);
    norm += QStringLiteral(",fps=%1,format=yuv420p,setsar=1").arg(fps);
    QString graph, labels;
    for (int i = 0; i < segments.size(); ++i) {
        const QString idx = QString::number(i);
        graph += QStringLiteral("[%1:v]%2[v%1];").arg(idx, norm);
        labels += QStringLiteral("[v%1]").arg(idx);
    }
    graph += labels + QStringLiteral("concat=n=%1:v=1:a=0[out]").arg(segments.size());

    // 滤镜图（每段约 150 字符）写入临时文件交给 -/filter_complex（ffmpeg ≥ 7.1 语法），命令行只剩各段输入参数，
    // 大幅推迟触及 Windows 32K 命令行上限；万一仍超限，启动失败由 onProcessError 收尾报错
    clearGraphFile();
    m_graphFile = new QTemporaryFile(QDir::tempPath() + QStringLiteral("/gwm_vconcat_XXXXXX.txt"), this);
    if (!m_graphFile->open() || m_graphFile->write(graph.toUtf8()) < 0) {
        clearGraphFile();
        emit finished(false, ExportFailed, QString(), QStringLiteral("无法写入临时滤镜文件"));
        return;
    }
    m_graphFile->close();   // 关闭但保留文件，供 ffmpeg 读取；clearGraphFile 时删除

    const QString reserved = reserveOutPath(outPath);
    if (reserved.isEmpty()) {
        clearGraphFile();
        emit finished(false, ExportFailed, QString(),
                      QStringLiteral("无法在输出文件夹创建文件，请检查文件夹是否存在、可写"));
        return;
    }
    m_outPath = reserved;
    m_totalMs = totalMs;
    m_cancelled = false;
    m_stderrBuffer.clear();
    setProgress(0);
    setRunning(true);

    if (!m_proc) {
        m_proc = new QProcess(this);
        connect(m_proc, &QProcess::readyReadStandardOutput,
                this, &VideoExporter::onReadyReadStandardOutput);
        connect(m_proc, &QProcess::readyReadStandardError,
                this, &VideoExporter::onReadyReadStandardError);
        connect(m_proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &VideoExporter::onFinished);
        connect(m_proc, &QProcess::errorOccurred,
                this, &VideoExporter::onProcessError);
    }

    QStringList args;
    args << QStringLiteral("-y")   // 只会覆盖 reserveOutPath 刚占下的空文件，不会碰到已有文件
         << inputArgs
         << QStringLiteral("-/filter_complex") << m_graphFile->fileName()
         << QStringLiteral("-map") << QStringLiteral("[out]")
         << QStringLiteral("-c:v") << QStringLiteral("libx264")
         << QStringLiteral("-crf") << QString::number(crf)
         << QStringLiteral("-preset") << QStringLiteral("medium")
         << QStringLiteral("-movflags") << QStringLiteral("+faststart")
         << QStringLiteral("-progress") << QStringLiteral("pipe:1")
         << QStringLiteral("-nostats")
         << m_outPath;
    m_proc->setProgram(ff);
    m_proc->setArguments(args);
    m_proc->start();
}

void VideoExporter::cancelExport()
{
    if (m_proc && m_running) {
        m_cancelled = true;
        m_proc->kill();
    }
}

bool VideoExporter::openContainingFolder(const QString &path) const
{
    const QFileInfo fi(path);
    const QString dir = fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath();
    return QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

void VideoExporter::onReadyReadStandardOutput()
{
    while (m_proc->canReadLine()) {
        const QString line = QString::fromUtf8(m_proc->readLine()).trimmed();
        if (line.startsWith(QStringLiteral("out_time_us="))) {
            const qint64 us = line.mid(line.indexOf(QLatin1Char('=')) + 1).toLongLong();
            if (m_totalMs > 0) {
                const qint64 ms = us / 1000;
                setProgress(qBound(0, int(ms * 100 / m_totalMs), 99));
            }
        } else if (line == QStringLiteral("progress=end")) {
            setProgress(100);
        }
    }
}

void VideoExporter::onReadyReadStandardError()
{
    m_stderrBuffer.append(m_proc->readAllStandardError());
    if (m_stderrBuffer.size() > 8192)
        m_stderrBuffer = m_stderrBuffer.right(8192);
}

void VideoExporter::onFinished(int exitCode, QProcess::ExitStatus)
{
    // 占位文件开工前就存在，「产出」须看是否写入了内容
    const bool produced = QFileInfo(m_outPath).size() > 0;
    clearGraphFile();

    if (m_cancelled) {
        // m_outPath 是 reserveOutPath 本次新建的占位文件，删掉残片免得堆积
        QFile::remove(m_outPath);
        setRunning(false);
        emit finished(false, ExportCancelled, m_outPath, QStringLiteral("已取消"));
    } else if (exitCode != 0 || !produced) {
        QFile::remove(m_outPath);
        setRunning(false);
        // ffmpeg 的日志是 UTF-8；截尾可能切在多字节字符中间，跳过开头的续字节
        QByteArray raw = m_stderrBuffer.right(600);
        while (!raw.isEmpty() && (uchar(raw.at(0)) & 0xC0) == 0x80)
            raw.remove(0, 1);
        const QString tail = QString::fromUtf8(raw);
        emit finished(false, ExportFailed, m_outPath,
                      QStringLiteral("导出失败 (exit %1)\n%2").arg(exitCode).arg(tail));
    } else {
        setProgress(100);
        setRunning(false);
        emit finished(true, ExportSuccess, m_outPath, QString());
    }
    m_stderrBuffer.clear();
}

// 启动失败（如 exe 被拦截、命令行超长）时 QProcess 不会发 finished，在此收尾，避免界面卡在「导出中」
void VideoExporter::onProcessError(QProcess::ProcessError error)
{
    if (error != QProcess::FailedToStart || !m_running)
        return;
    clearGraphFile();
    QFile::remove(m_outPath);   // 删本次占位的空文件
    setRunning(false);
    emit finished(false, ExportFailed, m_outPath,
                  QStringLiteral("无法启动 ffmpeg：%1").arg(m_proc->errorString()));
}

void VideoExporter::clearGraphFile()
{
    delete m_graphFile;   // QTemporaryFile 析构即删除文件
    m_graphFile = nullptr;
}

void VideoExporter::setProgress(int pct)
{
    if (m_progress != pct) {
        m_progress = pct;
        emit progressChanged();
    }
}

void VideoExporter::setRunning(bool r)
{
    if (m_running != r) {
        m_running = r;
        emit runningChanged();
    }
}
