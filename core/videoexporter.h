#pragma once

#include <QHash>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTemporaryFile>
#include <QVariantList>
#include <QVariantMap>
#include <qqml.h>

// GIF → MP4 视频导出引擎。刻意做成与水印管线（FFmpegRunner）零依赖的独立模块：
// 不含水印/调色板逻辑，未来可整体抽出做成独立软件（自带 probe/export/cancel/progress）。
// 合成模型：QML 侧维护片段清单，一次调 exportConcat() 把全部片段按序合成一个 MP4；完成后 finished 信号回调。
class VideoExporter : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(int progress READ progress NOTIFY progressChanged)

public:
    // finished 信号的 status 参数
    enum ExportState { ExportSuccess = 0, ExportFailed = 1, ExportCancelled = 2 };
    Q_ENUM(ExportState)

    explicit VideoExporter(QObject *parent = nullptr);
    // 导出中被销毁（如导出时关闭程序）：结束 ffmpeg 并删掉占位的半成品与临时滤镜文件
    ~VideoExporter() override;

    bool running() const { return m_running; }
    int progress() const { return m_progress; }

    // 探测 GIF：durationMs(失败 -1)、width/height(失败 0)、delays(逐帧延时毫秒，失败空)，
    // 供界面换算成片时长、成片预览按真实节奏换帧
    Q_INVOKABLE QVariantMap probeGif(const QString &gifPath) const;

    // 抽取第一帧到临时 PNG，返回 file:/// url（同路径有缓存）；失败返回空串。
    // 供界面预览 GIF 内容。
    Q_INVOKABLE QString extractPreview(const QString &gifPath);

    // 把多段 GIF 按顺序合成一个 MP4。segments 为 [{path, loops, durationMs?}, ...]：
    // loops=该段总播放次数(≥1，实现用 -stream_loop loops-1)；durationMs 可选，给出则免探测（仅用于进度）。
    // outWidth/outHeight 为画布尺寸（各段等比缩进画布，余量补黑边）；<=0 为「原始」档：
    // 画布取各段最大宽高（取偶），各段不缩放、居中补黑边。fps/crf 编码参数。
    // outPath 已存在时自动改名为 _2/_3…（原子占位），绝不覆盖；实际路径经 finished 的 outputPath 回传。
    Q_INVOKABLE void exportConcat(const QVariantList &segments,
                                  int outWidth, int outHeight, int fps, int crf,
                                  const QString &outPath);

    // 中途取消：kill ffmpeg，finished 以 status=Cancelled 回调
    Q_INVOKABLE void cancelExport();

    // 在资源管理器中打开 path 所在文件夹
    Q_INVOKABLE bool openContainingFolder(const QString &path) const;

signals:
    void runningChanged();
    void progressChanged();
    // ok=true 成功；false 时 status 区分 Failed/Cancelled，errorMsg 含排错信息
    void finished(bool ok, int status, const QString &outputPath, const QString &errorMsg);

private:
    void setProgress(int pct);
    void setRunning(bool r);

    void onReadyReadStandardOutput();
    void onReadyReadStandardError();
    void onFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessError(QProcess::ProcessError error);
    void clearGraphFile();

    QProcess *m_proc = nullptr;
    QTemporaryFile *m_graphFile = nullptr;    // 滤镜图脚本（-/filter_complex 读取），导出结束即删
    QString m_outPath;
    qint64 m_totalMs = -1;
    int m_progress = 0;
    bool m_running = false;
    bool m_cancelled = false;
    QByteArray m_stderrBuffer;
    QHash<QString, QString> m_previewCache;   // gifPath → 预览图 url
};
