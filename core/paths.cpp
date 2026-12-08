#include "paths.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>

// CMake 注入源码 tools 目录（开发期 fallback）；未定义时为空串。
#ifndef SOURCE_TOOLS_DIR
#define SOURCE_TOOLS_DIR ""
#endif

namespace paths {

QString ffmpegExecutable()
{
    // 1) 发布形态：exe 同级 tools/ffmpeg.exe（windeployqt 后随程序分发）
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString releaseCand = appDir + QStringLiteral("/tools/ffmpeg.exe");
    if (QFileInfo::exists(releaseCand))
        return releaseCand;

    // 2) 开发形态：源码 tools/ffmpeg.exe（运行时 exe 在 build 目录，找不到同级 tools）
    const QString devCand = QString::fromUtf8(SOURCE_TOOLS_DIR) + QStringLiteral("/ffmpeg.exe");
    if (QFileInfo::exists(devCand))
        return devCand;

    // 兜底：返回发布路径，由调用方检查存在性并报错
    return releaseCand;
}

QString gifsicleExecutable()
{
    // 解析顺序同 ffmpegExecutable
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString releaseCand = appDir + QStringLiteral("/tools/gifsicle.exe");
    if (QFileInfo::exists(releaseCand))
        return releaseCand;

    const QString devCand = QString::fromUtf8(SOURCE_TOOLS_DIR) + QStringLiteral("/gifsicle.exe");
    if (QFileInfo::exists(devCand))
        return devCand;

    return releaseCand;
}

QString reserveNewFile(const QString &path)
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

} // namespace paths
