// gwm-updater —— 原地升级助手（纯 Win32 + std::filesystem，静态链接，不依赖安装目录里的 Qt dll）。
//
// 由主程序复制到临时目录后启动，主程序随即退出。本程序：
//   1. 等主程序进程退出；
//   2. 读新包的 install-manifest.txt（新包文件清单）与安装目录里旧包的清单；
//   3. 逐文件：旧文件移入 .gwm-backup → 拷入新文件；旧清单有、新清单无的文件移入 .gwm-backup；
//   4. 任一步失败，按相反顺序整体回滚，安装目录恢复原样；
//   5. 成功或回滚后，启动安装目录里的主程序。
// 只动清单里列出的文件：设置 ini、日志、用户放进来的其他文件一律不碰。
// 清单路径一律相对安装目录，禁止绝对路径与 ..，杜绝写到安装目录之外。
//
// 用法：gwm-updater.exe --pid <主程序 PID> --source <新包解压目录> --target <安装目录>
//                       [--launch GifWaterMarkTool.exe] [--log <日志文件>] [--quiet]

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

const wchar_t *kManifest = L"install-manifest.txt";
const wchar_t *kBackupDir = L".gwm-backup";
// 事务标记：开始替换前写入备份目录，完整成功或完整回滚后才删除。
// 标记仍在 = 上次更新中断或回滚未完成，备份是唯一的恢复副本：主程序启动时不清理，本程序拒绝再次更新。
const wchar_t *kIncomplete = L"INCOMPLETE";

bool g_quiet = false;

std::string toUtf8(const std::wstring &w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring fromUtf8(const std::string &s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

// 日志按 UTF-8 写（wofstream 不负责编码，这里手动转换后写字节）
std::ofstream g_logBytes;
void logLine(const std::wstring &msg)
{
    if (!g_logBytes.is_open())
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[32];
    swprintf(stamp, 32, L"[%04u-%02u-%02u %02u:%02u:%02u] ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    g_logBytes << toUtf8(stamp + msg) << "\n";
    g_logBytes.flush();
}

void showError(const std::wstring &msg)
{
    logLine(L"错误：" + msg);
    if (!g_quiet)
        MessageBoxW(nullptr, msg.c_str(), L"GifWaterMarkTool 更新", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
}

std::wstring lower(std::wstring s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
    return s;
}

// 清单行 → 规范相对路径；非法返回空串（绝对路径、盘符、..、空段、控制字符）
std::wstring sanitize(std::wstring line)
{
    while (!line.empty() && (line.back() == L'\r' || line.back() == L' ' || line.back() == L'\t'))
        line.pop_back();
    if (line.empty())
        return {};
    std::replace(line.begin(), line.end(), L'\\', L'/');
    if (line.front() == L'/' || line.find(L':') != std::wstring::npos)
        return {};
    for (wchar_t c : line)
        if (c < 0x20)
            return {};
    size_t start = 0;
    while (start <= line.size()) {
        const size_t end = line.find(L'/', start);
        const std::wstring seg = line.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (seg.empty() || seg == L"." || seg == L"..")
            return {};
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }
    return line;
}

// 读清单；文件不存在返回 false；有非法行或重复行（不分大小写）时 bad 置 true
bool readManifest(const fs::path &file, std::vector<std::wstring> &out, bool &bad)
{
    bad = false;
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return false;
    std::set<std::wstring> seen;
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (first && line.size() >= 3 && line.compare(0, 3, "\xEF\xBB\xBF") == 0)
            line.erase(0, 3);   // 容忍 BOM
        first = false;
        std::wstring w = fromUtf8(line);
        while (!w.empty() && (w.back() == L'\r' || w.back() == L' '))
            w.pop_back();
        if (w.empty() || w[0] == L'#')
            continue;
        const std::wstring s = sanitize(w);
        if (s.empty() || lower(s) == lower(kManifest)) {
            if (s.empty()) {
                logLine(L"清单含非法路径：" + w);
                bad = true;
            }
            continue;
        }
        // 重复项会让第二次替换把刚装好的文件移进备份、覆盖掉原文件的备份，回滚时原件就丢了
        if (!seen.insert(lower(s)).second) {
            logLine(L"清单含重复路径：" + s);
            bad = true;
            continue;
        }
        out.push_back(s);
    }
    return true;
}

struct Action {
    enum Kind { BackedUp, Installed } kind;
    fs::path from;   // BackedUp：原位置；Installed：新写入位置
    fs::path to;     // BackedUp：备份位置
};

bool moveFile(const fs::path &from, const fs::path &to, std::wstring &err)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    err = L"无法移动 " + from.wstring() + L"（错误码 " + std::to_wstring(GetLastError()) + L"）";
    return false;
}

bool copyFile(const fs::path &from, const fs::path &to, std::wstring &err)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (CopyFileW(from.c_str(), to.c_str(), TRUE))
        return true;
    err = L"无法写入 " + to.wstring() + L"（错误码 " + std::to_wstring(GetLastError()) + L"）";
    return false;
}

// 按相反顺序撤销；返回是否全部撤销成功
bool rollback(std::vector<Action> &done)
{
    bool ok = true;
    for (auto it = done.rbegin(); it != done.rend(); ++it) {
        std::wstring err;
        if (it->kind == Action::Installed) {
            if (!DeleteFileW(it->from.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
                logLine(L"回滚：无法删除新文件 " + it->from.wstring());
                ok = false;
            }
        } else if (!moveFile(it->to, it->from, err)) {
            logLine(L"回滚：" + err);
            ok = false;
        }
    }
    done.clear();
    return ok;
}

void launch(const fs::path &exe, const fs::path &dir)
{
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        logLine(L"已启动 " + exe.wstring());
    } else {
        logLine(L"启动失败 " + exe.wstring() + L"（错误码 " + std::to_wstring(GetLastError()) + L"）");
    }
}

// 删掉移走文件后留下的空目录（只向上清到安装目录为止）
void pruneEmptyParents(fs::path dir, const fs::path &root)
{
    std::error_code ec;
    while (!dir.empty() && dir != root && fs::is_directory(dir, ec) && fs::is_empty(dir, ec)) {
        fs::remove(dir, ec);
        dir = dir.parent_path();
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    DWORD pid = 0;
    fs::path source, target, logFile;
    std::wstring launchName = L"GifWaterMarkTool.exe";
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        const bool hasVal = i + 1 < argc;
        if (a == L"--pid" && hasVal) pid = DWORD(wcstoul(argv[++i], nullptr, 10));
        else if (a == L"--source" && hasVal) source = argv[++i];
        else if (a == L"--target" && hasVal) target = argv[++i];
        else if (a == L"--launch" && hasVal) launchName = argv[++i];
        else if (a == L"--log" && hasVal) logFile = argv[++i];
        else if (a == L"--quiet") g_quiet = true;
    }
    LocalFree(argv);

    if (!logFile.empty())
        g_logBytes.open(logFile, std::ios::binary | std::ios::app);
    logLine(L"==== gwm-updater 开始 pid=" + std::to_wstring(pid) + L" source=" + source.wstring()
            + L" target=" + target.wstring());

    const std::wstring launchRel = sanitize(launchName);
    if (source.empty() || target.empty() || launchRel.empty()) {
        showError(L"更新程序参数不完整，未做任何改动。");
        return 1;
    }
    std::error_code ec;
    source = fs::absolute(source, ec);
    target = fs::absolute(target, ec);
    const fs::path launchExe = target / launchRel;

    // 1. 等主程序退出
    if (pid != 0) {
        if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
            const DWORD w = WaitForSingleObject(h, 60000);
            CloseHandle(h);
            if (w != WAIT_OBJECT_0) {
                showError(L"等待程序退出超时，更新已取消，未做任何改动。");
                return 2;
            }
        }
        Sleep(300);   // 给杀毒软件/系统释放文件句柄留一点时间
    }

    // 2. 清单
    std::vector<std::wstring> newFiles, oldFiles;
    bool bad = false;
    if (!readManifest(source / kManifest, newFiles, bad) || bad || newFiles.empty()) {
        showError(L"新版本安装包缺少有效的文件清单，更新已取消，未做任何改动。");
        launch(launchExe, target);
        return 3;
    }
    std::set<std::wstring> newSet;
    for (const auto &f : newFiles) {
        newSet.insert(lower(f));
        if (!fs::is_regular_file(source / f, ec)) {
            showError(L"新版本安装包不完整（缺少 " + f + L"），更新已取消，未做任何改动。");
            launch(launchExe, target);
            return 3;
        }
    }
    if (!newSet.count(lower(launchRel))) {
        showError(L"新版本安装包里没有主程序，更新已取消，未做任何改动。");
        launch(launchExe, target);
        return 3;
    }
    bool oldBad = false;
    readManifest(target / kManifest, oldFiles, oldBad);   // 旧清单缺失/有非法行：只少删文件，不影响安装
    if (oldBad)
        oldFiles.clear();

    // 3. 事务：备份目录只放本程序从安装目录移走的文件
    const fs::path backup = target / kBackupDir;
    const fs::path marker = backup / kIncomplete;
    if (fs::exists(marker, ec)) {
        showError(L"上次更新没有完成，旧文件备份仍保留在：\n" + backup.wstring()
                  + L"\n\n为免覆盖这份备份，本次更新已取消，未做任何改动。请从发布页重新下载安装。");
        launch(launchExe, target);
        return 6;
    }
    fs::remove_all(backup, ec);
    {
        fs::create_directories(backup, ec);
        std::ofstream m(marker, std::ios::binary | std::ios::trunc);
        m << "gwm-updater transaction in progress\n";
        if (!m.good()) {
            showError(L"无法写入更新标记，更新已取消，未做任何改动。");
            launch(launchExe, target);
            return 3;
        }
    }
    std::vector<Action> done;
    std::wstring err;
    bool ok = true;

    auto replaceOne = [&](const std::wstring &rel) -> bool {
        const fs::path dst = target / rel;
        if (fs::exists(dst, ec)) {
            if (!moveFile(dst, backup / rel, err))
                return false;
            done.push_back({Action::BackedUp, dst, backup / rel});
        }
        if (!copyFile(source / rel, dst, err))
            return false;
        done.push_back({Action::Installed, dst, {}});
        return true;
    };

    for (const auto &rel : newFiles) {
        if (!replaceOne(rel)) { ok = false; break; }
    }
    if (ok) {
        for (const auto &rel : oldFiles) {
            if (newSet.count(lower(rel)))
                continue;
            const fs::path dst = target / rel;
            if (!fs::exists(dst, ec))
                continue;
            if (!moveFile(dst, backup / rel, err)) { ok = false; break; }
            done.push_back({Action::BackedUp, dst, backup / rel});
        }
    }
    if (ok)
        ok = replaceOne(kManifest);

    if (!ok) {
        logLine(L"安装失败：" + err);
        const bool restored = rollback(done);
        if (restored)
            fs::remove(marker, ec);   // 已完整复原：备份不再需要，下次启动正常清理
        showError(restored
            ? L"更新失败，已恢复为原来的版本。\n\n原因：" + err
            : L"更新失败，且未能完全恢复原来的版本，请从发布页重新下载安装。\n\n原因：" + err
              + L"\n\n旧文件备份在：" + backup.wstring());
        launch(launchExe, target);
        return restored ? 4 : 5;
    }

    for (const auto &rel : oldFiles)
        if (!newSet.count(lower(rel)))
            pruneEmptyParents((target / rel).parent_path(), target);
    fs::remove(marker, ec);   // 事务完成
    logLine(L"更新完成，共 " + std::to_wstring(newFiles.size()) + L" 个文件");
    launch(launchExe, target);
    return 0;
}
