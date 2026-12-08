#pragma once

#include <QString>

// ffmpeg.exe 定位与路径工具（无需暴露给 QML，故用 namespace 而非 QObject）。
namespace paths {

// 返回 ffmpeg.exe 绝对路径。
// 解析顺序：1) 发布形态 exe 同级 tools/  2) 开发形态源码 tools/（CMake 注入 SOURCE_TOOLS_DIR）
// 都找不到时返回默认候选路径，交由调用方报错。
QString ffmpegExecutable();

// 返回 gifsicle.exe 绝对路径（GIF 后处理优化工具：帧间差异 + 有损压缩）。
// 解析顺序同 ffmpegExecutable；找不到时返回默认候选，交由调用方判断存在性。
QString gifsicleExecutable();

// 原子占位一个新文件名（导出输出的唯一出处）：依次尝试 path、base_2.ext、base_3.ext…，
// 以 NewOnly（CREATE_NEW）建空文件占住名字，已存在的文件一律跳过、绝不覆盖。
// 之后写入、失败或取消时删除的都只会是这个本次新建的文件。建不出来（目录不存在/无写权限）返回空串。
QString reserveNewFile(const QString &path);

} // namespace paths
