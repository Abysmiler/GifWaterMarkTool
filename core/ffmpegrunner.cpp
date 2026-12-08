#include "ffmpegrunner.h"

#include "gifprobe.h"
#include "paths.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QUrl>
#include <QtMath>

FFmpegRunner::FFmpegRunner(QObject *parent) : QObject(parent) {}

FFmpegRunner::~FFmpegRunner()
{
    // 走到 ~QObject 时信号连接已断开，onFinished 等收尾不会再执行，所以在这里自己收尾
    if (!m_running)
        return;
    for (QProcess *p : {m_proc, m_gifsicleProc}) {
        if (p && p->state() != QProcess::NotRunning) {
            p->disconnect(this);
            p->kill();
            p->waitForFinished(3000);   // 等进程退出、释放文件句柄，才删得掉
        }
    }
    if (!m_optPath.isEmpty())
        QFile::remove(m_optPath);
    removePartialOutput();
}

void FFmpegRunner::removePartialOutput()
{
    // m_runOutPath 是 paths::reserveNewFile 本次新建的文件，不会是用户原有的文件
    if (!m_runOutPath.isEmpty())
        QFile::remove(m_runOutPath);
}

// ---- paths ----
void FFmpegRunner::setGifPath(const QString &v)   { if (m_gifPath != v)   { m_gifPath = v;   emit gifPathChanged(); } }
void FFmpegRunner::setWaterPath(const QString &v) { if (m_waterPath != v) { m_waterPath = v; emit waterPathChanged(); } }
void FFmpegRunner::setOutPath(const QString &v)   { if (m_outPath != v)   { m_outPath = v;   emit outPathChanged(); } }

// ---- watermark params ----
void FFmpegRunner::setWmX(double v)       { if (!qFuzzyCompare(m_wmX + 1.0, v + 1.0))       { m_wmX = v;       emit wmXChanged(); } }
void FFmpegRunner::setWmY(double v)       { if (!qFuzzyCompare(m_wmY + 1.0, v + 1.0))       { m_wmY = v;       emit wmYChanged(); } }
void FFmpegRunner::setWmScale(double v)   { if (!qFuzzyCompare(m_wmScale + 1.0, v + 1.0))   { m_wmScale = v;   emit wmScaleChanged(); } }
void FFmpegRunner::setWmOpacity(double v) { if (!qFuzzyCompare(m_wmOpacity + 1.0, v + 1.0)) { m_wmOpacity = v; emit wmOpacityChanged(); } }
void FFmpegRunner::setWmRotate(double v)  { if (!qFuzzyCompare(m_wmRotate + 1.0, v + 1.0))  { m_wmRotate = v;  emit wmRotateChanged(); } }

void FFmpegRunner::setQualityLevel(int v)
{
    v = qBound(0, v, 3);
    if (m_qualityLevel != v) { m_qualityLevel = v; emit qualityLevelChanged(); }
}

void FFmpegRunner::setMaxWidth(int v)
{
    v = qBound(0, v, 7680); // 上限 8K 宽，防非法
    if (m_maxWidth != v) { m_maxWidth = v; emit maxWidthChanged(); }
}
void FFmpegRunner::setTargetFps(int v)
{
    v = qBound(0, v, 120);
    if (m_targetFps != v) { m_targetFps = v; emit targetFpsChanged(); }
}
void FFmpegRunner::setDitherMode(int v)
{
    v = qBound(0, v, 2);
    if (m_ditherMode != v) { m_ditherMode = v; emit ditherModeChanged(); }
}

void FFmpegRunner::setDeepOptimize(bool v)
{
    if (m_deepOptimize != v) { m_deepOptimize = v; emit deepOptimizeChanged(); }
}

void FFmpegRunner::setUseTextWater(bool v)
{
    if (m_useTextWater != v) { m_useTextWater = v; emit useTextWaterChanged(); }
}
void FFmpegRunner::setTextContent(const QString &v)
{
    if (m_textContent != v) { m_textContent = v; emit textContentChanged(); }
}
void FFmpegRunner::setTextFontSize(int v)
{
    v = qBound(8, v, 200);
    if (m_textFontSize != v) { m_textFontSize = v; emit textFontSizeChanged(); }
}
void FFmpegRunner::setTextColor(const QString &v)
{
    if (m_textColor != v) { m_textColor = v; emit textColorChanged(); }
}
void FFmpegRunner::setNoWater(bool v)
{
    if (m_noWater != v) { m_noWater = v; emit noWaterChanged(); }
}
void FFmpegRunner::setGreenScreen(bool v)
{
    if (m_greenScreen != v) { m_greenScreen = v; emit greenScreenChanged(); }
}

qint64 FFmpegRunner::totalDurationMs() const
{
    return m_gifPath.isEmpty() ? -1 : gifprobe::durationMs(m_gifPath);
}

QSize FFmpegRunner::gifSize(const QString &gifPath) const
{
    return gifprobe::imageSize(gifPath);
}

QString FFmpegRunner::buildFilterComplex() const
{
    // clamp 防非法滤镜表达式（透明度严格 [0,1]，缩放严格 >0，见 imageWaterChain / textWaterFilter），
    // 定点格式化禁科学计数法/本地化逗号
    const QString x  = QString::number(m_wmX, 'f', 2);
    const QString y  = QString::number(m_wmY, 'f', 2);
    const int colors[] = { 256, 128, 64, 32 };
    const int maxColors = colors[qBound(0, m_qualityLevel, 3)];

    // ---- 压缩段（0 值=不应用，保持原画质）----
    // fps 放输入最前：与像素坐标无关，不影响 wmX/wmY，且减少后续 overlay/palette 计算量
    const bool useFps = m_targetFps > 0;
    const QString head    = useFps ? QStringLiteral("[0:v]fps=%1[v0];").arg(m_targetFps) : QString();
    const QString inLabel = useFps ? QStringLiteral("[v0]") : QStringLiteral("[0:v]");
    // scale 放 overlay/drawtext 之后：保证 wmX/wmY 按"原图像素坐标"语义不变；
    // min(iw,W) 确保原图比 W 窄时不放大；-2 保证高度偶数；lanczos 降采样质量最好
    const QString scaleSeg = m_maxWidth > 0
        ? QStringLiteral(",scale='min(iw,%1)':-2:flags=lanczos").arg(m_maxWidth)
        : QString();
    // dither：bayer(规则网点,LZW 友好,体积小,无 banding) > none(最小但发糊) > sierra2_4a(最平滑但最大)
    QString ditherArg;
    switch (m_ditherMode) {
    case 1:  ditherArg = QStringLiteral("none"); break;
    case 2:  ditherArg = QStringLiteral("sierra2_4a"); break;
    default: ditherArg = QStringLiteral("bayer:bayer_scale=3"); break;
    }

    // 调色板收尾（不含用户文本，单独拼装，避免文字里的 %N 被后续 arg 误替换）
    const QString paletteTail = QStringLiteral(
        "split=2[a][b];"
        "[a]palettegen=stats_mode=diff:max_colors=%1[pal];"
        "[b][pal]paletteuse=new=1:dither=%2[out]").arg(maxColors).arg(ditherArg);
    // 文字模式只走 drawtext（文字为空由 exportGif 拦下）；图片模式才引用第 2 路输入 [1:v]
    const bool textWm = !m_noWater && m_useTextWater;
    const bool imageWm = !m_noWater && !m_useTextWater;
    const QString imageOverlay = QStringLiteral("[wm]overlay=x=%1-w/2:y=%2-h/2").arg(x, y);

    if (m_greenScreen) {
        // 绿幕：全程 RGB（不经 yuv420，免得纯绿被色度换算改动）。
        // ① 先铺纯绿底：透明处成绿；水印再叠在绿底上，半透明水印与绿色正确混合
        QString g = head + inLabel
            + QStringLiteral("format=rgba,split[gfg][gbs];"
                             "[gbs]drawbox=x=0:y=0:w=iw:h=ih:color=0x00FF00:t=fill:replace=1[gbg];"
                             "[gbg][gfg]overlay=format=rgb,format=rgb24");
        if (textWm)
            g += QLatin1Char(',') + textWaterFilter();
        g += QStringLiteral("[gs];");
        QString cur = QStringLiteral("[gs]");
        if (imageWm) {
            g += imageWaterChain() + cur + imageOverlay + QStringLiteral(":format=rgb[gw];");
            cur = QStringLiteral("[gw]");
        }
        // ② 量化时保住精确纯绿：恰为纯绿的像素临时设透明，映射到调色板预留的透明位（其色值即纯绿），
        //    不会被抖动。premultiply 把这些透明像素的 RGB 清零——palettegen 会按原 RGB 统计透明像素，
        //    不清零的话大片背景绿会占出一个不透明的纯绿条目，主体里的近绿色被并进去（实测 32 色并入上千像素）；
        // ③ 再去掉透明，此时总色数不超过上限，按已知色无抖动精确量化一遍，得到不透明的纯绿底
        const QString scaleF = m_maxWidth > 0
            ? QStringLiteral("scale='min(iw,%1)':-2:flags=lanczos,").arg(m_maxWidth)
            : QString();
        return g + cur + scaleF + QStringLiteral(
            "format=rgba,colorkey=0x00FF00:0.01:0,premultiply=inplace=1,format=rgba,split=2[a][b];"
            "[a]palettegen=stats_mode=diff:max_colors=%1:reserve_transparent=1:transparency_color=0x00FF00[pal];"
            "[b][pal]paletteuse=new=1:dither=%2,format=rgba,format=rgb24,split=2[c][d];"
            "[c]palettegen=stats_mode=diff:max_colors=%1:reserve_transparent=0[pal2];"
            "[d][pal2]paletteuse=new=1:dither=none[out]").arg(maxColors).arg(ditherArg);
    }

    if (m_noWater) {
        // 无水印：只做压缩段 + 调色板
        return head + inLabel + (m_maxWidth > 0 ? scaleSeg.mid(1) + QLatin1Char(',') : QString())
             + paletteTail;
    }

    if (textWm)
        return head + inLabel + textWaterFilter() + scaleSeg + QLatin1Char(',') + paletteTail;

    // 图像水印
    return head + imageWaterChain() + inLabel + imageOverlay + scaleSeg
         + QStringLiteral("[comp];[comp]") + paletteTail;
}

// drawtext 选项值的转义（唯一出处，文字和字体路径都用它）。
// ffmpeg 对滤镜描述解析两层，每层都按 av_get_token 规则：反斜杠转义下一个字符、首尾空白被裁掉。
//   ① 滤镜选项层（key=value:…）：值里的 \ ' : 和空白要转义（空白转义后首尾空格才保得住）；
//   ② 滤镜图层（[…]、逗号分隔滤镜、分号分隔链）：整段选项串里的 \ ' [ ] , ; 再转义一次。
static QString escapeDrawtextValue(const QString &value)
{
    QString opt;
    for (const QChar c : value) {
        if (c == QLatin1Char('\\') || c == QLatin1Char('\'') || c == QLatin1Char(':') || c.isSpace())
            opt += QLatin1Char('\\');
        opt += c;
    }
    QString escaped;
    for (const QChar c : opt) {
        if (c == QLatin1Char('\\') || c == QLatin1Char('\'') || c == QLatin1Char('[')
                || c == QLatin1Char(']') || c == QLatin1Char(',') || c == QLatin1Char(';'))
            escaped += QLatin1Char('\\');
        escaped += c;
    }
    return escaped;
}

// 文字水印字体：与预览（Theme.fontUI = 微软雅黑 UI）同一套字形。随包 ffmpeg 没有 fontconfig 配置，
// 不指定字体时退回一款不含中文的字体，中文全成方框。找不到雅黑（极老系统）就不指定，保持原行为
static QString drawtextFontFile()
{
    const QString fonts = QDir::fromNativeSeparators(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows")))
                        + QStringLiteral("/Fonts/");
    for (const char *name : {"msyh.ttc", "msyh.ttf"}) {
        const QString p = fonts + QLatin1String(name);
        if (QFileInfo::exists(p))
            return p;
    }
    return QString();
}

// 文字水印：drawtext 滤镜。expansion=none：% 不再触发 %{…} 展开，输入什么就画什么
QString FFmpegRunner::textWaterFilter() const
{
    const QString font = drawtextFontFile();
    const QString fontOpt = font.isEmpty() ? QString()
                          : QStringLiteral(":fontfile=") + escapeDrawtextValue(font);
    const QString fs = QString::number(m_textFontSize);
    const QString alpha = QString::number(qBound(0.0, m_wmOpacity, 1.0), 'f', 2);
    return QStringLiteral("drawtext=text=%1:expansion=none%2:fontsize=%3:fontcolor=%4@%5:x=%6-tw/2:y=%7-th/2")
        .arg(escapeDrawtextValue(m_textContent), fontOpt, fs, m_textColor, alpha,
             QString::number(m_wmX, 'f', 2), QString::number(m_wmY, 'f', 2));
}

// 图片水印预处理：缩放 → 旋转（透明填充）→ 透明度，输出 [wm]
QString FFmpegRunner::imageWaterChain() const
{
    const QString ss = QString::number(qBound(0.05, m_wmScale, 10.0), 'f', 4);
    const QString aa = QString::number(m_wmRotate, 'f', 4);
    const QString oo = QString::number(qBound(0.0, m_wmOpacity, 1.0), 'f', 4);
    return QStringLiteral(
        "[1:v]scale=iw*%1:ih*%1,"
        "rotate=%2*PI/180:ow=rotw(%2*PI/180):oh=roth(%2*PI/180):fillcolor=0x00000000,"
        "format=rgba,colorchannelmixer=aa=%3[wm];").arg(ss, aa, oo);
}

void FFmpegRunner::exportGif()
{
    if (m_running)
        return; // 防重入

    if (m_gifPath.isEmpty() || !QFileInfo::exists(m_gifPath)) {
        emit finished(false, ExportFailed, QString(), QStringLiteral("GIF 文件不存在"));
        return;
    }
    // 只有图片水印模式才需要（并作为第 2 路输入传入）水印文件
    const bool needWaterFile = !m_noWater && !m_useTextWater;
    if (needWaterFile && (m_waterPath.isEmpty() || !QFileInfo::exists(m_waterPath))) {
        emit finished(false, ExportFailed, QString(), QStringLiteral("水印文件不存在"));
        return;
    }
    if (!m_noWater && m_useTextWater && m_textContent.isEmpty()) {
        emit finished(false, ExportFailed, QString(), QStringLiteral("请先输入水印文字"));
        return;
    }
    if (m_outPath.isEmpty()) {
        emit finished(false, ExportFailed, QString(), QStringLiteral("未设置导出路径"));
        return;
    }
    const QString ff = paths::ffmpegExecutable();
    if (!QFileInfo::exists(ff)) {
        emit finished(false, ExportFailed, QString(), QStringLiteral("找不到 ffmpeg.exe"));
        return;
    }

    // 原子占位输出文件：同名已存在（如调完参数再导一次、批量里同名同秒）时自动改名 _2/_3…，绝不覆盖。
    // 实际路径经 finished 的 outputPath 回传
    const QString reserved = paths::reserveNewFile(m_outPath);
    if (reserved.isEmpty()) {
        emit finished(false, ExportFailed, QString(),
                      QStringLiteral("无法在输出文件夹创建文件，请检查文件夹是否存在、可写"));
        return;
    }
    m_totalMs = gifprobe::durationMs(m_gifPath);
    m_exportGreen = m_greenScreen;
    m_runOutPath = reserved;
    m_optPath.clear();
    m_cancelled = false;
    m_stderrBuffer.clear();
    setProgress(0);
    setRunning(true);

    if (!m_proc) {
        m_proc = new QProcess(this);
        connect(m_proc, &QProcess::readyReadStandardOutput,
                this, &FFmpegRunner::onReadyReadStandardOutput);
        connect(m_proc, &QProcess::readyReadStandardError,
                this, &FFmpegRunner::onReadyReadStandardError);
        connect(m_proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &FFmpegRunner::onFinished);
    }

    QStringList args;
    args << QStringLiteral("-y")   // 只会覆盖刚占下的空文件
         << QStringLiteral("-i") << m_gifPath;
    if (needWaterFile)
        args << QStringLiteral("-i") << m_waterPath;
    args << QStringLiteral("-filter_complex") << buildFilterComplex()
         << QStringLiteral("-map") << QStringLiteral("[out]")
         << QStringLiteral("-progress") << QStringLiteral("pipe:1")
         << QStringLiteral("-nostats")
         << m_runOutPath;
    m_proc->setProgram(ff);
    m_proc->setArguments(args);
    m_proc->start();
}

void FFmpegRunner::cancelExport()
{
    if (m_proc && m_running) {
        m_cancelled = true;
        m_proc->kill();
    }
    if (m_gifsicleProc && m_running) {
        m_cancelled = true;
        m_gifsicleProc->kill();
    }
}

bool FFmpegRunner::openContainingFolder(const QString &path)
{
    // 传文件（含尚未导出的计划路径，文件还不存在）→ 打开父目录；
    // 传已存在的目录 → 打开目录本身。absolutePath 对不存在的文件也返回父目录。
    const QFileInfo fi(path);
    const QString dir = fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath();
    return QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

QString FFmpegRunner::extractPreview(const QString &gifPath)
{
    if (gifPath.isEmpty() || !QFileInfo::exists(gifPath))
        return QString();
    const QString ff = paths::ffmpegExecutable();
    if (!QFileInfo::exists(ff))
        return QString();

    const QString tmp = QDir::tempPath() + QStringLiteral("/gwm_preview.png");
    QProcess proc;
    proc.setProgram(ff);
    proc.setArguments({
        QStringLiteral("-y"),
        QStringLiteral("-i"), gifPath,
        QStringLiteral("-vframes"), QStringLiteral("1"),
        tmp,
    });
    proc.start();
    if (!proc.waitForFinished(5000))
        return QString();
    return QFileInfo::exists(tmp) ? QUrl::fromLocalFile(tmp).toString() : QString();
}

void FFmpegRunner::requestPreviewAsync(const QString &gifPath)
{
    // 先清理上一次未完成的预览进程
    if (m_previewProc) {
        m_previewProc->kill();
        m_previewProc->deleteLater();
        m_previewProc = nullptr;
    }

    if (gifPath.isEmpty() || !QFileInfo::exists(gifPath)) {
        emit previewFrameReady(QString(), 0, 0);
        return;
    }
    const QString ff = paths::ffmpegExecutable();
    if (!QFileInfo::exists(ff)) {
        emit previewFrameReady(QString(), 0, 0);
        return;
    }

    const QString tmp = QDir::tempPath() + QStringLiteral("/gwm_preview.png");
    const QString tmpUrl = QUrl::fromLocalFile(tmp).toString(); // file:/// 格式

    m_previewProc = new QProcess(this);
    m_previewProc->setProgram(ff);
    m_previewProc->setArguments({
        QStringLiteral("-y"),
        QStringLiteral("-i"), gifPath,
        QStringLiteral("-vframes"), QStringLiteral("1"),
        tmp,
    });

    // 正常结束
    connect(m_previewProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, tmp, tmpUrl](int exitCode, QProcess::ExitStatus) {
        const bool ok = (exitCode == 0 && QFileInfo::exists(tmp));
        if (ok) {
            QImage img(tmp);
            emit previewFrameReady(tmpUrl, img.width(), img.height());
        } else {
            emit previewFrameReady(QString(), 0, 0);
        }
        if (m_previewProc) {
            m_previewProc->deleteLater();
            m_previewProc = nullptr;
        }
    });

    // 进程启动/运行错误（如 ffmpeg 依赖缺失）→ 不回传结果，防止一直转圈
    connect(m_previewProc, &QProcess::errorOccurred,
            this, [this](QProcess::ProcessError) {
        emit previewFrameReady(QString(), 0, 0);
        if (m_previewProc) {
            m_previewProc->deleteLater();
            m_previewProc = nullptr;
        }
    });

    m_previewProc->start();
}

void FFmpegRunner::onReadyReadStandardOutput()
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

void FFmpegRunner::onReadyReadStandardError()
{
    m_stderrBuffer.append(m_proc->readAllStandardError());
    if (m_stderrBuffer.size() > 8192)
        m_stderrBuffer = m_stderrBuffer.right(8192);
}

void FFmpegRunner::onFinished(int exitCode, QProcess::ExitStatus)
{
    // 占位文件开工前就存在，「产出」须看是否写入了内容
    const bool produced = QFileInfo(m_runOutPath).size() > 0;

    if (m_cancelled) {
        removePartialOutput();
        setRunning(false);
        emit finished(false, ExportCancelled, m_runOutPath, QStringLiteral("已取消"));
    } else if (exitCode != 0 || !produced) {
        removePartialOutput();
        setRunning(false);
        // ffmpeg 的日志是 UTF-8；截尾可能切在多字节字符中间，跳过开头的续字节
        QByteArray raw = m_stderrBuffer.right(600);
        while (!raw.isEmpty() && (uchar(raw.at(0)) & 0xC0) == 0x80)
            raw.remove(0, 1);
        const QString tail = QString::fromUtf8(raw);
        emit finished(false, ExportFailed, m_runOutPath,
                      QStringLiteral("导出失败 (exit %1)\n%2").arg(exitCode).arg(tail));
    } else {
        // ffmpeg 成功；按需跑 gifsicle 后处理（保持 running）
        setProgress(100);
        if (m_deepOptimize) {
            const QString gifsicle = paths::gifsicleExecutable();
            if (QFileInfo::exists(gifsicle)) {
                m_stderrBuffer.clear();
                runGifsicle(gifsicle);
                return;  // 等 onGifsicleFinished 再 emit finished
            }
        }
        setRunning(false);
        emit finished(true, ExportSuccess, m_runOutPath, QString());
    }
    m_stderrBuffer.clear();
}

void FFmpegRunner::runGifsicle(const QString &gifsicleExe)
{
    // 优化结果的临时文件也原子占位（同名已存在就换名），不删任何已有文件
    m_optPath = paths::reserveNewFile(m_runOutPath + QStringLiteral(".opt.gif"));
    if (m_optPath.isEmpty()) {
        setRunning(false);
        emit finished(true, ExportSuccess, m_runOutPath, QStringLiteral("（gifsicle 优化未生效，已用未优化版本）"));
        return;
    }

    if (!m_gifsicleProc) {
        m_gifsicleProc = new QProcess(this);
        connect(m_gifsicleProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &FFmpegRunner::onGifsicleFinished);
    }
    QStringList args;
    args << QStringLiteral("--no-warnings")
         << QStringLiteral("-O3");        // 最高级别帧间差异优化（无损）
    // 有损压缩（肉眼几乎无感）会改动像素：绿幕下实测会把纯绿背景改成近绿、把主体近绿改成纯绿，
    // 破坏抠像，故绿幕导出只做无损优化
    if (!m_exportGreen)
        args << QStringLiteral("--lossy=80");
    args << m_runOutPath
         << QStringLiteral("-o") << m_optPath;
    m_gifsicleProc->setProgram(gifsicleExe);
    m_gifsicleProc->setArguments(args);
    m_gifsicleProc->start();
}

void FFmpegRunner::onGifsicleFinished(int exitCode, QProcess::ExitStatus)
{
    if (m_cancelled) {
        // 深度压缩阶段被取消：整次导出作废（原先会落到下面的「降级成功」分支，被报成导出完成）
        QFile::remove(m_optPath);
        removePartialOutput();
        setRunning(false);
        emit finished(false, ExportCancelled, m_runOutPath, QStringLiteral("已取消"));
        return;
    }
    setRunning(false);
    const bool optOk = (exitCode == 0 && QFileInfo(m_optPath).size() > 0);
    if (optOk) {
        if (QFile::remove(m_runOutPath) && QFile::rename(m_optPath, m_runOutPath)) {
            emit finished(true, ExportSuccess, m_runOutPath, QString());
            return;
        }
        // 原文件已删、改名却失败：优化后的文件就是唯一成品，保留并报它的实际路径
        if (!QFileInfo::exists(m_runOutPath)) {
            emit finished(true, ExportSuccess, m_optPath,
                          QStringLiteral("（优化后的文件没能改回原名，已保存为 %1）").arg(QFileInfo(m_optPath).fileName()));
            return;
        }
    }
    // gifsicle 失败，或原文件删不掉：清理临时，降级用 ffmpeg 输出（仍算成功）
    QFile::remove(m_optPath);
    emit finished(true, ExportSuccess, m_runOutPath,
                  QFileInfo::exists(m_runOutPath)
                      ? QStringLiteral("（gifsicle 优化未生效，已用未优化版本）")
                      : QString());
}

void FFmpegRunner::setProgress(int pct)
{
    if (m_progress != pct) {
        m_progress = pct;
        emit progressChanged();
    }
}

void FFmpegRunner::setRunning(bool r)
{
    if (m_running != r) {
        m_running = r;
        emit runningChanged();
    }
}
