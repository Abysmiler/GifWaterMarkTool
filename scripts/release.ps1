<#
.SYNOPSIS
  GifWaterMarkTool 发版脚本：Release 构建 → 打包 → 生成自动更新清单 →（-Publish 时）打 tag 并上传 GitHub Release。

.DESCRIPTION
  版本号取自 CMakeLists.txt 的 project(VERSION)，发布说明取自 resources/changelog.json 首条（两者须一致）。
  产物在 build/release/：
    GifWaterMarkTool-<版本>-win64.zip   安装包（解压即用；含 install-manifest.txt，供原地升级识别与替换）
    latest.json                         自动更新清单（版本、说明、文件名、大小、SHA-256）
    release-notes.md                    Release 页说明
  不带 -Publish 只构建打包，不改动 Git、不联网；带 -Publish 才打 tag、推送、创建 Release（对外操作，执行前请确认）。

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\release.ps1 -QtRoot E:\Env\qt\6.12.0\mingw_64
  powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\release.ps1 -QtRoot E:\Env\qt\6.12.0\mingw_64 -Publish
#>
[CmdletBinding()]
param(
    [string]$QtRoot = $env:QT_ROOT,   # Qt 套件目录（含 bin\qmake.exe、bin\windeployqt.exe）
    [string]$MinGwBin = "",           # 默认取 <Qt 安装根>\Tools\mingw*_64\bin
    [switch]$Publish
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
Set-Location $Repo
$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)

function Fail([string]$msg) { Write-Host "✗ $msg" -ForegroundColor Red; exit 1 }
function Step([string]$msg) { Write-Host "▶ $msg" -ForegroundColor Cyan }
function Run([string]$exe, [string[]]$argv) {
    & $exe @argv
    if ($LASTEXITCODE -ne 0) { Fail "$exe 失败（退出码 $LASTEXITCODE）" }
}

# ---------- 工具链 ----------
if (-not $QtRoot -or -not (Test-Path -LiteralPath (Join-Path $QtRoot 'bin\windeployqt.exe'))) {
    Fail '请用 -QtRoot 指定 Qt MinGW 套件目录（含 bin\windeployqt.exe），或设置环境变量 QT_ROOT'
}
if (-not $MinGwBin) {
    $toolsDir = Join-Path (Split-Path (Split-Path $QtRoot)) 'Tools'
    $cand = Get-ChildItem -LiteralPath $toolsDir -Directory -Filter 'mingw*_64' -ErrorAction SilentlyContinue |
            Sort-Object Name -Descending | Select-Object -First 1
    if ($cand) { $MinGwBin = Join-Path $cand.FullName 'bin' }
}
if (-not $MinGwBin -or -not (Test-Path -LiteralPath (Join-Path $MinGwBin 'g++.exe'))) {
    Fail '找不到 MinGW 编译器，请用 -MinGwBin 指定（含 g++.exe 的 bin 目录）'
}
$env:PATH = "$MinGwBin;$(Join-Path $QtRoot 'bin');$env:PATH"
if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { Fail '找不到 cmake' }
$Tar = Join-Path $env:SystemRoot 'System32\tar.exe'
if (-not (Test-Path -LiteralPath $Tar)) { Fail '找不到系统 tar.exe（需 Windows 10 1803 及以上）' }

# ---------- 版本与说明 ----------
$cmake = [IO.File]::ReadAllText((Join-Path $Repo 'CMakeLists.txt'), $Utf8NoBom)
$m = [regex]::Match($cmake, 'project\(GifWaterMarkTool VERSION (\d+\.\d+\.\d+)')
if (-not $m.Success) { Fail 'CMakeLists.txt 里找不到 project(GifWaterMarkTool VERSION x.y.z)' }
$Version = $m.Groups[1].Value
$Tag = "v$Version"
$log = [IO.File]::ReadAllText((Join-Path $Repo 'resources\changelog.json'), $Utf8NoBom) | ConvertFrom-Json
$top = @($log)[0]
if ($top.version -ne $Tag) {
    Fail "resources/changelog.json 首条是 $($top.version)，与 CMakeLists.txt 的 $Tag 不一致；先补更新日志"
}
$Notes = @($top.items | ForEach-Object { [string]$_ })
if ($Notes.Count -eq 0) { Fail "更新日志 $Tag 没有条目" }
Step "版本 $Tag（$($top.date)），$($Notes.Count) 条说明"

# ---------- 发布前检查（只在 -Publish 时）----------
if ($Publish) {
    if (-not (Get-Command gh -ErrorAction SilentlyContinue)) { Fail '找不到 GitHub CLI（gh）' }
    $branch = (git rev-parse --abbrev-ref HEAD).Trim()
    if ($branch -ne 'master') { Fail "请在 master 上发布（当前 $branch）" }
    # Qt Creator 会改写 .qtcreator/ 下的本机配置，不算未提交的代码改动
    $dirty = @(git status --porcelain --untracked-files=no | Where-Object { $_ -notmatch '\.qtcreator/' })
    if ($dirty.Count -gt 0) { Fail "有未提交的改动，先提交：`n$($dirty -join "`n")" }
    git rev-parse -q --verify "refs/tags/$Tag" *> $null
    if ($LASTEXITCODE -eq 0) { Fail "本地已有 tag $Tag；版本号要往上加" }
    $remoteTag = git ls-remote --tags origin "refs/tags/$Tag"
    if ($LASTEXITCODE -ne 0) { Fail '无法访问远端仓库（检查网络/代理）' }
    if ($remoteTag) { Fail "远端已有 tag $Tag；版本号要往上加" }
    gh auth status *> $null
    if ($LASTEXITCODE -ne 0) { Fail 'gh 未登录，先运行 gh auth login' }
}

# ---------- 构建 ----------
$Build = Join-Path $Repo 'build\release-mingw'
Step 'Release 构建'
Run cmake @('-S', $Repo, '-B', $Build, '-G', 'MinGW Makefiles', '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_PREFIX_PATH=$QtRoot")
Run cmake @('--build', $Build, '-j', '8')
$built = (Get-Item -LiteralPath (Join-Path $Build 'GifWaterMarkTool.exe')).VersionInfo.ProductVersion
if ($built -ne $Version) { Fail "构建出的 exe 版本是 $built，与 $Version 不一致" }

# ---------- 打包 ----------
$Out = Join-Path $Repo 'build\release'
$Name = "GifWaterMarkTool-$Version-win64"
$Stage = Join-Path $Out $Name
if (Test-Path -LiteralPath $Stage) { Remove-Item -LiteralPath $Stage -Recurse -Force }
New-Item -ItemType Directory -Path (Join-Path $Stage 'tools') -Force | Out-Null
Step "整理安装包目录 $Stage"
Copy-Item -LiteralPath (Join-Path $Build 'GifWaterMarkTool.exe'), (Join-Path $Build 'gwm-updater.exe') -Destination $Stage
Copy-Item -LiteralPath (Join-Path $Repo 'tools\ffmpeg.exe'), (Join-Path $Repo 'tools\gifsicle.exe') -Destination (Join-Path $Stage 'tools')
Copy-Item -LiteralPath (Join-Path $Repo 'LICENSE') -Destination $Stage
Run windeployqt @('--release', '--qmldir', (Join-Path $Repo 'qml'), '--no-translations',
                  '--no-system-d3d-compiler', '--no-system-dxc-compiler', '--no-opengl-sw',
                  (Join-Path $Stage 'GifWaterMarkTool.exe'))

# 安装清单：包内全部文件（不含清单自身），gwm-updater 只替换/移除清单里的文件
$files = @(Get-ChildItem -LiteralPath $Stage -Recurse -File | ForEach-Object {
    $_.FullName.Substring($Stage.Length + 1).Replace('\', '/')
} | Where-Object { $_ -ne 'install-manifest.txt' } | Sort-Object)
# 用户数据绝不能进包：设置在 GifWaterMarkTool/GifWaterMarkTool.ini，日志 *.log，更新工作目录 .gwm-*
$bad = @($files | Where-Object { $_ -match '\.ini$' -or $_ -match '\.log$' -or $_ -like 'GifWaterMarkTool/*' -or $_ -like '.gwm-*' })
if ($bad.Count -gt 0) { Fail "安装包里混入了用户数据路径：$($bad -join ', ')" }
foreach ($need in 'GifWaterMarkTool.exe', 'gwm-updater.exe', 'tools/ffmpeg.exe', 'tools/gifsicle.exe') {
    if ($files -notcontains $need) { Fail "安装包缺少 $need" }
}
[IO.File]::WriteAllText((Join-Path $Stage 'install-manifest.txt'), (($files -join "`n") + "`n"), $Utf8NoBom)

$Zip = Join-Path $Out "$Name.zip"
if (Test-Path -LiteralPath $Zip) { Remove-Item -LiteralPath $Zip -Force }
$list = Join-Path $Out 'zip-list.txt'
[IO.File]::WriteAllText($list, ((@('install-manifest.txt') + $files) -join "`n") + "`n", $Utf8NoBom)
Step "压缩 $Name.zip（$($files.Count + 1) 个文件）"
Run $Tar @('-a', '-c', '-f', $Zip, '-C', $Stage, '-T', $list)
Remove-Item -LiteralPath $list

# 自检：zip 条目与清单一致
$entries = @(& $Tar -tf $Zip | Where-Object { $_ -and -not $_.EndsWith('/') } | Sort-Object)
$expect = @((@('install-manifest.txt') + $files) | Sort-Object)
if (Compare-Object $entries $expect) { Fail 'zip 内容与清单不一致' }

$size = (Get-Item -LiteralPath $Zip).Length
$sha = (Get-FileHash -LiteralPath $Zip -Algorithm SHA256).Hash.ToLower()
$latest = [ordered]@{
    version = $Version
    date    = [string]$top.date
    notes   = $Notes
    asset   = "$Name.zip"
    size    = $size
    sha256  = $sha
}
[IO.File]::WriteAllText((Join-Path $Out 'latest.json'), ($latest | ConvertTo-Json -Depth 3), $Utf8NoBom)

$md = @("## $Tag（$($top.date)）", '') + ($Notes | ForEach-Object { "- $_" }) + @('',
    '### 安装 / 更新',
    "- 首次安装：下载 $Name.zip，解压到固定文件夹，运行 GifWaterMarkTool.exe。",
    '- 已安装 v1.1.0 及以上：程序会自动提示更新，也可在「设置 → 关于 → 检查更新」手动检查。',
    '- latest.json 是自动更新清单，无需下载。')
[IO.File]::WriteAllText((Join-Path $Out 'release-notes.md'), ($md -join "`n") + "`n", $Utf8NoBom)

Write-Host ''
Write-Host ("安装包  {0}  {1:N1} MB" -f $Zip, ($size / 1MB)) -ForegroundColor Green
Write-Host "SHA-256 $sha"
Write-Host "清单    $(Join-Path $Out 'latest.json')"

if (-not $Publish) {
    Write-Host '未带 -Publish：只构建打包，未打 tag、未上传。' -ForegroundColor Yellow
    exit 0
}

# ---------- 发布 ----------
Step "打 tag $Tag 并推送"
Run git @('tag', '-a', $Tag, '-m', "GifWaterMarkTool $Tag")
Run git @('push', 'origin', 'master')
Run git @('push', 'origin', $Tag)
Step '创建 GitHub Release 并上传'
Run gh @('release', 'create', $Tag, $Zip, (Join-Path $Out 'latest.json'),
         '--title', "GifWaterMarkTool $Tag", '--notes-file', (Join-Path $Out 'release-notes.md'),
         '--verify-tag', '--latest')
Write-Host "已发布 $Tag：https://github.com/Abysmiler/GifWaterMarkTool/releases/tag/$Tag" -ForegroundColor Green
