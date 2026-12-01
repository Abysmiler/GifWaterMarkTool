#include "gifprobe.h"

#include "paths.h"

#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QString>

namespace gifprobe {

// 跑一次 `ffmpeg -i input`（无输出参数），从 stderr 抓 Duration: HH:MM:SS.xx。
// 同步调用：探测本身不耗帧、很快（<1s），UI 线程短暂阻塞可接受。
qint64 durationMs(const QString &gifPath)
{
    QProcess proc;
    proc.setProgram(paths::ffmpegExecutable());
    proc.setArguments({ QStringLiteral("-hide_banner"), QStringLiteral("-i"), gifPath });
    proc.start();
    if (!proc.waitForFinished(5000))
        return -1;

    const QString out = QString::fromLocal8Bit(proc.readAllStandardError())
                      + QString::fromLocal8Bit(proc.readAllStandardOutput());

    static const QRegularExpression re(
        QStringLiteral("Duration:\\s*(\\d+):(\\d+):(\\d+(?:\\.\\d+)?)"));
    const QRegularExpressionMatch m = re.match(out);
    if (!m.hasMatch())
        return -1;

    const qint64 h   = m.captured(1).toLongLong();
    const qint64 min = m.captured(2).toLongLong();
    const double s   = m.captured(3).toDouble();
    return qint64((h * 3600 + min * 60 + s) * 1000.0);
}

// GIF 头 6~9 字节是逻辑屏幕描述符：宽/高各占 2 字节，小端序。
QSize imageSize(const QString &gifPath)
{
    QFile f(gifPath);
    if (!f.open(QIODevice::ReadOnly))
        return QSize(0, 0);
    const QByteArray head = f.read(10);
    if (head.size() < 10 || !head.startsWith("GIF"))
        return QSize(0, 0);
    const int w = quint8(head[6]) | quint8(head[7]) << 8;
    const int h = quint8(head[8]) | quint8(head[9]) << 8;
    return QSize(w, h);
}

// 顺序扫描 GIF 块结构：0x21 扩展（0xF9 为 GCE，含延时）、0x2C 图像（一帧）、0x3B 结束。
// 只跳过数据子块，不解码像素。
QList<int> frameDelaysMs(const QString &gifPath)
{
    QFile f(gifPath);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QByteArray d = f.readAll();
    const qsizetype n = d.size();
    auto u8 = [&d](qsizetype i) { return int(quint8(d[i])); };

    if (n < 13 || !d.startsWith("GIF"))
        return {};
    qsizetype p = 13;                                   // 头 6 + 逻辑屏幕描述符 7
    if (u8(10) & 0x80)
        p += 3 * (qsizetype(1) << ((u8(10) & 7) + 1));  // 全局色表

    // 跳过数据子块序列（长度字节 + 数据，直到 0 长度块）；越界返回 -1
    auto skipSubBlocks = [&](qsizetype i) -> qsizetype {
        while (i < n) {
            const int len = u8(i);
            i += 1 + len;
            if (len == 0)
                return i;
        }
        return -1;
    };

    QList<int> delays;
    int delayCs = 10;                                   // ffmpeg default_delay
    while (p >= 0 && p < n) {
        const int tag = u8(p);
        if (tag == 0x3B)                                // 结束
            break;
        if (tag == 0x21) {                              // 扩展
            if (p + 1 >= n)
                return {};
            // GCE：块长 ≥4 即可读延时（ffmpeg 不要求恰为 4）；同一帧前多个 GCE 以最后一个为准
            if (u8(p + 1) == 0xF9 && p + 5 < n && u8(p + 2) >= 4) {
                const int cs = u8(p + 4) | (u8(p + 5) << 8);
                delayCs = cs == 0 ? 10 : cs;            // ffmpeg：0 记 10cs，其余（含 1cs）照用
            }
            p = skipSubBlocks(p + 2);
        } else if (tag == 0x2C) {                       // 图像描述符 = 一帧
            if (p + 10 >= n)
                return {};
            const int packed = u8(p + 9);
            p += 10;
            if (packed & 0x80)
                p += 3 * (qsizetype(1) << ((packed & 7) + 1));  // 局部色表
            p = skipSubBlocks(p + 1);                   // LZW 最小码长 1 字节后是数据子块
            delays.append(delayCs * 10);
        } else {
            break;                                      // 未知块：按已读到的帧为准
        }
    }
    return delays;
}

} // namespace gifprobe
