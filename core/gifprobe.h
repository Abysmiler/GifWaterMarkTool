#pragma once

#include <QList>
#include <QSize>
#include <QString>

// GIF 元信息探测（用于进度百分比计算）。
namespace gifprobe {

// 探测 GIF 总时长（毫秒）。失败/无法解析时返回 -1（调用方应降级为帧数进度）。
qint64 durationMs(const QString &gifPath);

// 直接读 GIF 文件头（逻辑屏幕描述符）拿画布宽高，无子进程开销。
// 用于批量导出时把水印位置按比例换算到各张 GIF 的尺寸。解析失败返回 0×0。
QSize imageSize(const QString &gifPath);

// 逐帧延时（毫秒），按 GIF 图像块顺序，与 QMovie/AnimatedImage 的帧号一一对应。
// 取值规则与 ffmpeg 8.1 gif 解封装实测一致（单位 1/100s）：延时 0 记 10，其余照用（含 1）；
// 没有 GCE 的帧沿用上一个延时（初始 10）；一帧前多个 GCE 以最后一个为准。供成片预览按真实节奏换帧。
// 解析失败返回空列表。
QList<int> frameDelaysMs(const QString &gifPath);

} // namespace gifprobe
