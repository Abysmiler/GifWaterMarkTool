# GifWaterMarkTool

基于 Qt6 + ffmpeg 的所见即所得 GIF 水印工具，支持图片水印和文字水印。

## 界面

浅色毛玻璃风格：冷调发光浅底像描图台，控制面板是浮在台面上的**毛玻璃**板（真实背景虚化），强调色取朱砂红，数值用等宽字读数。

- **浮动毛玻璃**：命令条、检视器、状态胶囊都是磨砂玻璃，透出下方模糊的 GIF/台面。
- **常驻检视器**：参数面板固定在右栏，调不透明度/缩放/旋转时台面实时预览。
- **透明棋盘台面**：水印透明区如实呈现，预览框带柔和投影悬浮于发光地面。
- **直接操作**：拖动水印本体移动，拖角把手缩放，顶部把手旋转（文字水印拖角改字号）。
- **盖章导出**：导出成功后台面落下一枚朱砂印。

## 功能

- 图片水印（PNG）和文字水印
- 拖拽调整水印位置，滚轮 / 把手缩放，把手旋转
- 导出参数可调：分辨率、帧率、调色板、抖动算法
- gifsicle 深度优化，文件体积更小
- 水印参数记忆，换 GIF 自动复用

## 技术栈

- Qt 6.5 QML（QtQuick.Controls.Basic + QtQuick.Effects 毛玻璃 + 自绘组件库）
- ffmpeg + gifsicle
- C++17 / CMake

## 工作区位置与命名

- 工作区路径：`projects/apps/gif-watermark-tool/`，分类为完整桌面应用，使用 `qt-desktop` 模板纳管。
- `gif-watermark-tool` 仅是外层目录名；程序名、CMake 目标、QML 模块和设置标识继续使用 `GifWaterMarkTool`，无需同步改名。
- `core/`、`qml/`、`resources/`、`tools/` 等内部布局保留；`build/` 是本地构建区，`deploy_p3/` 保留为历史本地打包目录，不自动视为正式发布归档。
- 正式发布物通过工作区 `dev.ps1 release` 归档到 `releases/gif-watermark-tool/windows/v<版本>/`；使用方法见工作区 `workspace/README.md`。

## 构建

需要 Qt 6.5.3 MinGW 64-bit、匹配的 MinGW 编译器和 CMake。先配置好工具链终端（`cmake`、`mingw32-make`、`g++` 可用，Qt 与 MinGW 的 `bin/` 已在 PATH），并将 `QT_ROOT` 环境变量设为本机 Qt 套件目录（其中包含 `bin/qmake.exe`）。以下 PowerShell 命令均在项目根目录执行：

```powershell
if (-not $env:QT_ROOT -or -not (Test-Path -LiteralPath "$env:QT_ROOT/bin/qmake.exe")) { throw '请先设置 QT_ROOT 为本机 Qt MinGW 套件目录。' }
cmake -S . -B build/local-mingw-debug -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Debug "-DCMAKE_PREFIX_PATH=$env:QT_ROOT"
if ($LASTEXITCODE -ne 0) { throw 'CMake 配置失败。' }
cmake --build build/local-mingw-debug
if ($LASTEXITCODE -ne 0) { throw '编译失败。' }
.\build\local-mingw-debug\GifWaterMarkTool.exe
```

也可用 Qt Creator 打开本目录的 `CMakeLists.txt`，选择对应 Qt 套件，将构建目录设为 `build/local-mingw-debug` 并重新配置。

迁移前的构建缓存仍记录旧绝对路径，不能直接复用，也不要全文替换缓存中的路径。旧构建目录与手写测试文件均保留；新的构建目录由本机工具链重新生成。重新构建也会更新开发期 `tools/` 回退路径。

`_shot2.ps1` 按脚本自身位置定位 `deploy_p3/GifWaterMarkTool.exe`，截图保存到 `build/screenshots/`；该脚本会启动并关闭应用，仅在需要截图时手动运行。

## 发版与自动更新

版本号只在 `CMakeLists.txt` 的 `project(... VERSION x.y.z)` 一处；发版前在 `resources/changelog.json` 顶部补一条同版本号（前缀 `v`）的更新日志。然后在项目根目录执行：

```powershell
# 只构建打包到 build/release/（安装包 zip、latest.json、发布说明），不打 tag、不上传
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\release.ps1 -QtRoot $env:QT_ROOT
# 确认无误后发布：在 master 上、工作树干净时打 tag、推送并创建 GitHub Release
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\release.ps1 -QtRoot $env:QT_ROOT -Publish
```

程序启动时按「设置 → 更新 → 自动检查更新」的频率（每天 / 每 7 天 / 关闭，默认每天）检查 GitHub 最新 Release，有新版才提示，也可在同一处点「检查更新」手动检查。确认后下载、校验 SHA-256，由随包的 `gwm-updater.exe` 在程序退出后原地替换并重新启动；设置、日志和安装目录里的其他文件不受影响，失败会自动恢复原版本。从开发构建目录运行或安装目录不可写时，只提示并打开发布页。
