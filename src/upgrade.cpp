#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "software.h"
#include "package.h"
#include "http.h"
#include "util.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cctype>
#include <mutex>
#include <set>
#include <shlobj.h>
#include <shlguid.h>
#include <objbase.h>

// ===========================================================================
// temporary names
// ===========================================================================
static std::atomic<unsigned> g_tempCounter{ 0 };

std::wstring SanitizeNameForFile(const std::wstring& text) {
    std::wstring out;
    for (wchar_t c : text) {
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
            c == L'-' || c == L'_') {
            out.push_back(c);
        } else if (c == L' ' || c == L'.' || c == L'\\' || c == L'/' || c == L':') {
            out.push_back(L'-');
        }
        if (out.size() >= 48) break;
    }
    while (!out.empty() && out.back() == L'-') out.pop_back();
    if (out.empty()) out = L"item";
    return out;
}

static std::wstring FileExtensionForUrl(const std::wstring& urlOrPath) {
    std::wstring path = urlOrPath;
    size_t q = path.find_first_of(L"?#");
    if (q != std::wstring::npos) path = path.substr(0, q);
    size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot + 1 >= name.size()) return L".pkg";
    std::wstring ext = name.substr(dot);
    std::wstring lower = ext;
    for (auto& c : lower) c = (wchar_t)towlower(c);
    const wchar_t* allowed[] = { L".exe", L".zip", L".7z", L".msi", L".rar", L".pkg" };
    for (const wchar_t* a : allowed) {
        if (lower == a) return lower;
    }
    return L".pkg";
}

static std::wstring UniqueSuffix() {
    unsigned counter = g_tempCounter.fetch_add(1);
    wchar_t buf[128];
    _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%lu-%llu-%u",
                 GetCurrentProcessId(), (unsigned long long)GetTickCount64(), counter);
    return buf;
}

std::wstring MakeUniqueTempFilePath(const std::wstring& id, const std::wstring& sourceUrlOrPath) {
    std::wstring name = L"electron-builder-checked-update-" + SanitizeNameForFile(id) + L"-" +
                        UniqueSuffix() + FileExtensionForUrl(sourceUrlOrPath);
    return JoinPath(TempDir(), name);
}

std::wstring MakeUniqueTempExtractDir(const std::wstring& id) {
    return JoinPath(TempDir(), L"electron-builder-checked-extract-" + SanitizeNameForFile(id) + L"-" + UniqueSuffix());
}

bool IsSoftwareTempPath(const std::wstring& path) {
    std::wstring lower = path;
    for (auto& c : lower) c = (wchar_t)towlower(c);
    return lower.find(L"\\electron-builder-checked-update-") != std::wstring::npos ||
           lower.find(L"\\electron-builder-checked-extract-") != std::wstring::npos;
}

// True when `dir` lives on the Windows system drive (normally C:).  The official
// updater mode refuses such targets so nothing is ever installed there.
static bool IsSystemDrivePath(const std::wstring& dir) {
    if (dir.size() < 2 || dir[1] != L':') return false;
    wchar_t systemDrive[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"SystemDrive", systemDrive, _countof(systemDrive));
    if (n == 0 || n >= _countof(systemDrive)) return towupper(dir[0]) == L'C';
    return towupper(dir[0]) == towupper(systemDrive[0]);
}

// Resolves the configured updater path: absolute paths are used as-is, relative
// ones are resolved against the existing install directory.
static std::wstring ResolveUpdaterPath(const std::wstring& dir, const std::wstring& configured) {
    // FullPath collapses the "..\.." segments a catalogue entry may carry (Hermes points
    // from apps\desktop\release\win-unpacked back up to bin\hermes.exe), so logs, errors
    // and the "run this manually" hint show the real absolute path.
    if (configured.size() >= 2 && configured[1] == L':') return FullPath(configured);
    if (configured.rfind(L"\\\\", 0) == 0) return FullPath(configured);
    return FullPath(JoinPath(dir, configured));
}

// ===========================================================================
// desktop shortcut for portable-launch.exe
// ===========================================================================
// Applications launched through portable-launch.exe (e.g. WorkBuddy, whose
// executable ignores version.dll) must start from the launcher, otherwise the
// data redirect in portable.ini does not apply.  After a successful upgrade,
// add a desktop shortcut that starts portable-launch.exe when the desktop does
// not already have a shortcut for this application.

static bool PathIsInsideDir(const std::wstring& path, const std::wstring& dir) {
    if (path.empty() || dir.empty()) return false;
    std::wstring p = FullPath(path);
    std::wstring d = FullPath(dir);
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    if (p.size() <= d.size()) return false;
    if (_wcsnicmp(p.c_str(), d.c_str(), d.size()) != 0) return false;
    return p[d.size()] == L'\\' || p[d.size()] == L'/';
}

static std::wstring ResolveShortcutTarget(const std::wstring& lnkPath) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&link)) || !link)
        return std::wstring();
    std::wstring target;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&file)) && file) {
        if (SUCCEEDED(file->Load(lnkPath.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH] = {};
            if (SUCCEEDED(link->GetPath(buf, _countof(buf), nullptr, 0)) && buf[0]) target = buf;
        }
        file->Release();
    }
    link->Release();
    return target;
}

static bool DesktopHasAppShortcut(const std::wstring& desktopDir, const std::wstring& shortcutBase,
                                  const std::wstring& installDir) {
    if (desktopDir.empty() || !DirExists(desktopDir)) return false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(FixLongPath(JoinPath(desktopDir, L"*.lnk")).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (_wcsicmp(BaseNameNoExt(fd.cFileName).c_str(), shortcutBase.c_str()) == 0) {
            found = true;
            break;
        }
        const std::wstring target = ResolveShortcutTarget(JoinPath(desktopDir, fd.cFileName));
        if (!target.empty() && PathIsInsideDir(target, installDir)) {
            found = true;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

static bool CreateShellLink(const std::wstring& lnkPath, const std::wstring& target,
                            const std::wstring& workingDir, const std::wstring& description,
                            const std::wstring& iconPath, std::wstring& error) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&link)) || !link) {
        error = L"COM 创建 ShellLink 失败";
        return false;
    }
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(workingDir.c_str());
    if (!description.empty()) link->SetDescription(description.c_str());
    link->SetIconLocation(iconPath.c_str(), 0);
    bool ok = false;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&file)) && file) {
        HRESULT hr = file->Save(lnkPath.c_str(), TRUE);
        ok = SUCCEEDED(hr);
        if (!ok) error = L"保存快捷方式失败";
        file->Release();
    } else {
        error = L"IPersistFile 不可用";
    }
    link->Release();
    return ok;
}

static void EnsureDesktopShortcut(const UpgradeRequest& req, const LogFn& log) {
    if (req.row.portableDir.empty()) return;
    const std::wstring launcher = JoinPath(req.row.portableDir, L"portable-launch.exe");
    if (!FileExists(launcher)) return;

    std::wstring shortcutBase = BaseNameNoExt(FileNameOf(req.row.exePath));
    if (shortcutBase.empty()) shortcutBase = BaseNameNoExt(FileNameOf(launcher));
    if (shortcutBase.empty()) return;

    std::wstring desktopDir;
    bool overridden = false;
    wchar_t envBuf[MAX_PATH] = {};
    DWORD envLen = GetEnvironmentVariableW(L"ELECTRON_BUILDER_CHECKED_DESKTOP_DIR", envBuf, _countof(envBuf));
    if (envLen > 0 && envLen < _countof(envBuf)) {
        desktopDir = FullPath(envBuf);
        overridden = true;
    } else {
        PWSTR path = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &path)) && path) {
            desktopDir = path;
            CoTaskMemFree(path);
        } else {
            wchar_t buf[MAX_PATH] = {};
            if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, buf)) && buf[0])
                desktopDir = buf;
        }
    }
    if (desktopDir.empty()) {
        if (log) log(L"[升级] 提示：无法定位桌面目录，未创建快捷方式");
        return;
    }

    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct ComGuard {
        bool active;
        explicit ComGuard(bool a) : active(a) {}
        ~ComGuard() { if (active) CoUninitialize(); }
    } comGuard(SUCCEEDED(hrInit));

    bool exists = DesktopHasAppShortcut(desktopDir, shortcutBase, req.row.portableDir);
    if (!exists && !overridden) {
        PWSTR pub = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_PublicDesktop, 0, nullptr, &pub)) && pub) {
            exists = DesktopHasAppShortcut(pub, shortcutBase, req.row.portableDir);
            CoTaskMemFree(pub);
        }
    }
    if (exists) {
        if (log) log(L"[升级] 桌面已存在快捷方式，跳过创建: " + shortcutBase + L".lnk");
        return;
    }
    if (!DirExists(desktopDir)) {
        if (log) log(L"[升级] 提示：桌面目录不存在，未创建快捷方式: " + desktopDir);
        return;
    }

    const std::wstring lnkPath = JoinPath(desktopDir, shortcutBase + L".lnk");
    const std::wstring description = req.row.name.empty() ? shortcutBase : req.row.name;
    std::wstring createError;
    if (CreateShellLink(lnkPath, launcher, req.row.portableDir, description, launcher, createError)) {
        if (log) log(L"[升级] 已创建桌面快捷方式: " + lnkPath + L" -> " + launcher);
    } else {
        if (log) log(L"[升级] 警告：创建桌面快捷方式失败: " + createError);
    }
}

// ===========================================================================
// validation
// ===========================================================================
const wchar_t* UpgradeErrorCodeToken(UpgradeErrorCode code) {
    switch (code) {
    case UpgradeErrorCode::None: return L"none";
    case UpgradeErrorCode::Busy: return L"busy";
    case UpgradeErrorCode::InvalidState: return L"invalid-state";
    case UpgradeErrorCode::ExeMissing: return L"exe-missing";
    case UpgradeErrorCode::DownloadUrlMissing: return L"download-url-missing";
    case UpgradeErrorCode::DownloadUrlInvalid: return L"download-url-invalid";
    case UpgradeErrorCode::PortableDirMissing: return L"portable-dir-missing";
    case UpgradeErrorCode::PortableDirInvalid: return L"portable-dir-invalid";
    case UpgradeErrorCode::AppRunning: return L"app-running";
    case UpgradeErrorCode::EngineMissing: return L"engine-missing";
    case UpgradeErrorCode::UpdaterMissing: return L"updater-missing";
    case UpgradeErrorCode::UpdaterFailed: return L"updater-failed";
    case UpgradeErrorCode::UpdaterTimeout: return L"updater-timeout";
    case UpgradeErrorCode::SystemDriveRefused: return L"system-drive-refused";
    case UpgradeErrorCode::TempDirFailed: return L"temp-dir-failed";
    case UpgradeErrorCode::DownloadCancelled: return L"download-cancelled";
    case UpgradeErrorCode::DownloadFailed: return L"download-failed";
    case UpgradeErrorCode::EmptyPackage: return L"empty-package";
    case UpgradeErrorCode::ExtractFailed: return L"extract-failed";
    case UpgradeErrorCode::ApplyFailed: return L"apply-failed";
    case UpgradeErrorCode::Cancelled: return L"cancelled";
    }
    return L"none";
}

static std::wstring ResolveDownloadUrl(const UpgradeRequest& req) {
    if (!req.row.downloadUrl.empty()) return ExpandEnvVars(req.row.downloadUrl);
    return ExpandEnvVars(req.config.downloadUrl);
}

bool ValidateUpgradeRequest(const UpgradeRequest& req, std::wstring& error,
                            UpgradeErrorCode& errorCode) {
    errorCode = UpgradeErrorCode::None;
    if (req.row.detectionFailed) {
        errorCode = UpgradeErrorCode::InvalidState;
        error = L"软件检测失败，无法升级: " + (req.row.error.empty() ? L"原因未知" : req.row.error);
        return false;
    }
    if (req.row.ignored) {
        errorCode = UpgradeErrorCode::InvalidState;
        error = L"该软件已被忽略，请先恢复后再升级";
        return false;
    }
    if (IsActiveUpgradeState(req.row.upgradeState)) {
        errorCode = UpgradeErrorCode::Busy;
        error = L"该软件正在升级（" + std::wstring(UpgradeStateText(req.row.upgradeState)) + L"），请勿重复点击";
        return false;
    }
    if (req.row.upgradeState == UpgradeState::Succeeded) {
        errorCode = UpgradeErrorCode::InvalidState;
        error = L"本次运行中该软件已升级完成，无需重复升级";
        return false;
    }
    if (!FileExists(req.row.exePath)) {
        errorCode = UpgradeErrorCode::ExeMissing;
        error = L"检测到的软件路径已不存在: " + req.row.exePath + L"（请重新检测）";
        return false;
    }
    if (req.config.mechanism == UpgradeMechanism::OfficialUpdater) {
        const std::wstring target = req.row.portableDir;
        if (target.empty()) {
            errorCode = UpgradeErrorCode::PortableDirMissing;
            error = L"未识别到安装目录，无法运行官方更新器";
            return false;
        }
        if (!DirExists(target)) {
            errorCode = UpgradeErrorCode::PortableDirMissing;
            error = L"安装目录不存在: " + target;
            return false;
        }
        if (req.config.requireNonSystemDrive && IsSystemDrivePath(target)) {
            errorCode = UpgradeErrorCode::SystemDriveRefused;
            error = L"该软件用自带更新器升级，必须安装在非系统盘（当前目录: " + target + L"）";
            return false;
        }
        if (req.config.updaterPath.empty()) {
            errorCode = UpgradeErrorCode::UpdaterMissing;
            error = L"未配置官方更新器路径（updaterPath）";
            return false;
        }
        const std::wstring updater = ResolveUpdaterPath(target, req.config.updaterPath);
        if (!FileExists(updater)) {
            errorCode = UpgradeErrorCode::UpdaterMissing;
            error = L"未找到官方更新器: " + updater;
            return false;
        }
        if (req.waitForCloseSeconds <= 0) {
            std::vector<std::wstring> running;
            if (IsProcessRunningFromDirectory(target, &running)) {
                errorCode = UpgradeErrorCode::AppRunning;
                error = L"软件正在运行，请先关闭后再升级:";
                for (const auto& name : running) error += L" " + name;
                return false;
            }
        }
        return true;
    }
    std::wstring url = ResolveDownloadUrl(req);
    if (url.empty()) {
        errorCode = UpgradeErrorCode::DownloadUrlMissing;
        error = L"未配置下载地址，请在配置文件的 [software." + req.row.id + L"] 中设置 downloadUrl";
        return false;
    }
    if (!HttpUrlLooksUsable(url)) {
        errorCode = UpgradeErrorCode::DownloadUrlInvalid;
        error = L"下载地址无效或不可访问: " + url;
        return false;
    }
    std::wstring target = req.row.portableDir;
    if (target.empty()) {
        errorCode = UpgradeErrorCode::PortableDirMissing;
        error = L"未识别到便携目录，无法应用升级";
        return false;
    }
    if (!DirExists(target)) {
        errorCode = UpgradeErrorCode::PortableDirMissing;
        error = L"便携目录不存在: " + target;
        return false;
    }
    wchar_t volume[MAX_PATH] = {};
    std::wstring trimmed = target;
    while (trimmed.size() > 3 && (trimmed.back() == L'\\' || trimmed.back() == L'/')) trimmed.pop_back();
    if (trimmed.size() <= 3) {
        errorCode = UpgradeErrorCode::PortableDirInvalid;
        error = L"便携目录不能是磁盘根目录: " + target;
        return false;
    }
    if (GetVolumePathNameW(FixLongPath(trimmed).c_str(), volume, _countof(volume)) &&
        _wcsicmp(volume, trimmed.c_str()) == 0) {
        errorCode = UpgradeErrorCode::PortableDirInvalid;
        error = L"便携目录不能是磁盘根目录: " + target;
        return false;
    }
    // A running application is only a hard failure when the caller does not want
    // to wait: with waitForCloseSeconds > 0 the pipeline downloads/extracts first
    // and then waits for it to exit (prompting the user), so it must not reject
    // the request up front.
    if (req.waitForCloseSeconds <= 0) {
        std::vector<std::wstring> running;
        if (IsProcessRunningFromDirectory(target, &running)) {
            errorCode = UpgradeErrorCode::AppRunning;
            error = L"软件正在运行，请先关闭后再升级:";
            for (const auto& name : running) error += L" " + name;
            return false;
        }
    }
    return true;
}

// ===========================================================================
// upgrade pipeline
// ===========================================================================
namespace {

// One upgrade per software item may run at a time; different software items can
// be upgraded concurrently (each worker uses its own 7z engine instance).
std::mutex g_upgradeGuardMutex;
std::set<std::wstring> g_upgradingKeys;

std::wstring UpgradeGuardKey(const UpgradeRequest& req) {
    if (!req.row.key.empty()) return req.row.key;
    if (!req.row.id.empty()) return req.row.id;
    return req.row.name;
}

struct GuardScope {
    bool acquired = false;
    std::wstring key;
    explicit GuardScope(const std::wstring& upgradeKey) : key(upgradeKey) {
        std::lock_guard<std::mutex> lock(g_upgradeGuardMutex);
        acquired = g_upgradingKeys.insert(key).second;
    }
    ~GuardScope() {
        if (!acquired) return;
        std::lock_guard<std::mutex> lock(g_upgradeGuardMutex);
        g_upgradingKeys.erase(key);
    }
};

std::wstring FindLatestBackupDir(const std::wstring& targetDir) {
    std::wstring root = JoinPath(targetDir, L"portable-shim-backup");
    if (!DirExists(root)) return std::wstring();
    std::wstring best;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(FixLongPath(JoinPath(root, L"*")).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return best;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring name = fd.cFileName;
        if (best.empty() || _wcsicmp(name.c_str(), best.c_str()) > 0) best = name;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best.empty() ? best : JoinPath(root, best);
}

}  // namespace

// Last few output lines, used both in the log and in a failure message.
static std::wstring TailLines(const std::wstring& text, size_t maxLines) {
    std::vector<std::wstring> lines;
    std::wstring current;
    for (wchar_t c : text) {
        if (c == L'\n') { lines.push_back(current); current.clear(); }
        else if (c != L'\r') current.push_back(c);
    }
    if (!current.empty()) lines.push_back(current);
    size_t start = lines.size() > maxLines ? lines.size() - maxLines : 0;
    std::wstring out;
    for (size_t i = start; i < lines.size(); i++) {
        std::wstring line = lines[i];
        while (!line.empty() && (line.back() == L' ' || line.back() == L'\t')) line.pop_back();
        if (line.empty()) continue;
        if (!out.empty()) out += L"\n";
        out += line;
    }
    return out;
}

// A file the current account cannot even read is almost always owned/created by
// another Windows account or by an elevated process (e.g. an update that ran with
// administrator rights).  Say how to repair it instead of leaving a bare "错误码 5".
static std::wstring UpdaterPermissionHint(const std::wstring& installDir) {
    return L"。该文件可能由其他 Windows 账户或管理员创建，当前账户无权读取/执行；"
           L"请以管理员身份修复安装目录权限（takeown /f \"" + installDir + L"\" /r /d y 与 "
           L"icacls \"" + installDir + L"\" /reset /t /c /q），或改用能够运行该更新器的账户。";
}

// Runs the application's own updater in place.  Nothing is downloaded or copied by
// us: the updater keeps the existing install directory (working directory + a home
// environment variable pinned to it) and the system drive is refused up front.
static UpgradeResult RunOfficialUpdater(const UpgradeRequest& req, UpgradeResult& result,
                                        const UpgradeStateFn& emit, const LogFn& log,
                                        const UpgradeCancelFn& cancelled) {
    auto fail = [&](UpgradeErrorCode code, const std::wstring& message) -> UpgradeResult {
        result.ok = false;
        result.errorCode = code;
        result.error = message;
        result.trace.push_back(UpgradeState::Failed);
        result.state = UpgradeState::Failed;
        if (emit) emit(UpgradeState::Failed, 0);
        if (log) log(L"[升级失败] " + message);
        return result;
    };

    const std::wstring updater = ResolveUpdaterPath(req.row.portableDir, req.config.updaterPath);
    result.updaterExe = updater;
    if (!FileExists(updater)) {
        return fail(UpgradeErrorCode::UpdaterMissing, L"未找到官方更新器: " + updater);
    }
    // Reading is a cheap, deterministic pre-flight: a denied read would otherwise
    // surface as an opaque CreateProcess failure ("错误码 5") after the wait phase.
    DWORD accessError = 0;
    if (!CanReadFile(updater, accessError)) {
        return fail(UpgradeErrorCode::UpdaterFailed,
                    L"官方更新器无法读取（错误码 " + std::to_wstring(accessError) + L"：" +
                        DescribeWin32Error(accessError) + L"）: " + updater +
                        UpdaterPermissionHint(req.row.portableDir));
    }
    if (req.config.requireNonSystemDrive && IsSystemDrivePath(req.row.portableDir)) {
        return fail(UpgradeErrorCode::SystemDriveRefused,
                    L"该软件用自带更新器升级，必须安装在非系统盘（当前目录: " + req.row.portableDir + L"）");
    }

    // The application has to be closed before its files are rebuilt.
    if (req.waitForCloseSeconds > 0) {
        bool prompted = false;
        const uint64_t deadline = GetTickCount64() + (uint64_t)req.waitForCloseSeconds * 1000;
        while (IsProcessRunningFromDirectory(req.row.portableDir, nullptr)) {
            if (cancelled && cancelled()) return fail(UpgradeErrorCode::Cancelled, L"已取消升级");
            if (!prompted) {
                result.waitingForClose = true;
                if (emit) emit(UpgradeState::WaitingForClose, 0);
                if (log) {
                    log(L"[升级] 检测到 " + req.row.name + L" 正在运行，请关闭它；关闭后将自动运行官方更新器");
                }
                prompted = true;
            }
            if (GetTickCount64() >= deadline) {
                return fail(UpgradeErrorCode::AppRunning,
                            L"等待 " + req.row.name + L" 关闭超时，请关闭软件后点击“重试”继续");
            }
            Sleep(500);
        }
        if (prompted && log) log(L"[升级] 软件已关闭，继续运行官方更新器");
    }

    std::wstring command = L"\"" + updater + L"\"";
    if (!req.config.updaterArgs.empty()) command += L" " + req.config.updaterArgs;
    if (emit) emit(UpgradeState::RunningUpdater, 0);
    const HttpProxyConfig effectiveProxy = HttpGetProxyConfig();
    const std::vector<std::pair<std::wstring, std::wstring>> proxyEnv =
        HttpProxyEnvVars(effectiveProxy);
    if (log) {
        log(L"[更新] 运行官方更新器: " + command);
        log(L"[更新] 工作目录: " + req.row.portableDir + L"（保持现有安装路径，不写入系统盘）");
        if (!req.config.updaterHomeEnv.empty()) {
            log(L"[更新] " + req.config.updaterHomeEnv + L"=" + req.row.portableDir);
        }
        if (!proxyEnv.empty()) {
            log(L"[更新] 已向官方更新器注入代理环境变量: " + HttpProxyDescribe(effectiveProxy));
        }
        log(L"[更新] 最长等待 " + std::to_wstring(req.config.updaterTimeoutSeconds) + L" 秒");
    }

    CapturedProcess run = RunProcessCapture(updater, req.config.updaterArgs, req.row.portableDir,
                                            req.config.updaterHomeEnv, req.row.portableDir,
                                            req.config.updaterTimeoutSeconds, cancelled,
                                            proxyEnv);
    result.updaterExitCode = run.started ? (int)run.exitCode : -1;
    if (!run.output.empty()) {
        std::wstring tail = TailLines(run.output, 12);
        if (!tail.empty() && log) {
            log(L"[更新器输出]");
            log(tail);
        }
    }
    if (!run.started) {
        std::wstring reason = run.error.empty() ? std::wstring(L"未知原因") : run.error;
        if (run.win32Error == ERROR_ACCESS_DENIED) reason += UpdaterPermissionHint(req.row.portableDir);
        return fail(UpgradeErrorCode::UpdaterFailed, L"无法启动官方更新器: " + reason);
    }
    if (run.cancelled) return fail(UpgradeErrorCode::Cancelled, L"已取消升级（官方更新器已终止）");
    if (run.timedOut) {
        return fail(UpgradeErrorCode::UpdaterTimeout,
                    L"官方更新器超时（" + std::to_wstring(req.config.updaterTimeoutSeconds) +
                        L" 秒），已终止；可点击“重试”继续");
    }
    if (run.exitCode != 0) {
        std::wstring detail = L"官方更新器退出码 " + std::to_wstring(run.exitCode);
        std::wstring tail = TailLines(run.output, 5);
        if (!tail.empty()) {
            detail += L"：\n" + tail;
        } else {
            // Dying without a single line of output usually means the updater could not
            // reach its own runtime (a stub/launcher whose interpreter directory is not
            // readable for this account).  Name the manual command that shows the real
            // error instead of leaving a bare exit code.
            std::wstring rerun = L"\"" + updater + L"\"";
            if (!req.config.updaterArgs.empty()) rerun += L" " + req.config.updaterArgs;
            detail += L"，且没有任何输出。请手动运行该命令确认原因: " + rerun +
                      L"；若更新器依赖的解释器或运行时目录由其他 Windows 账户或管理员创建，"
                      L"当前账户可能无权读取，请以管理员身份修复安装目录权限（takeown / icacls），"
                      L"或改用能够运行它的账户。";
        }
        return fail(UpgradeErrorCode::UpdaterFailed, detail);
    }

    result.currentAfter = DetectCurrentVersion(req.row.portableDir, req.row.exePath);
    result.ok = true;
    result.state = UpgradeState::Succeeded;
    if (emit) emit(UpgradeState::Succeeded, 100);
    if (log) {
        log(L"[升级] 官方更新器已完成，安装目录保持不变: " + req.row.portableDir);
        if (!result.currentAfter.empty()) log(L"[升级] 升级后版本: " + result.currentAfter);
        else log(L"[升级] 更新器未报告版本，请启动应用确认");
    }
    EnsureDesktopShortcut(req, log);
    return result;
}

UpgradeResult RunSoftwareUpgrade(const UpgradeRequest& req,
                                 SevenZipEngine* z7, Cli7zaEngine* zcli,
                                 const UpgradeStateFn& onState,
                                 const LogFn& log,
                                 const UpgradeCancelFn& cancelled) {
    (void)zcli;  // the portable overwrite path always uses the in-process 7z.dll engine
    UpgradeResult result;
    result.currentBefore = req.row.version.current;

    auto emit = [&](UpgradeState state, int progress) {
        if (result.trace.empty() || result.trace.back() != state) result.trace.push_back(state);
        result.state = state;
        if (onState) onState(state, progress);
    };

    auto cleanup = [&](bool keepExtracted, bool keepInstaller) {
        bool clean = true;
        if (!result.tempFile.empty() && !keepInstaller) {
            if (FileExists(result.tempFile)) DeleteFileW(FixLongPath(result.tempFile).c_str());
            if (FileExists(result.tempFile)) clean = false;
        }
        if (!result.extractDir.empty() && !keepExtracted) {
            DeleteTreeBestEffort(result.extractDir);
            if (DirExists(result.extractDir)) clean = false;
        }
        // A kept installer is deliberate: the temp area is not empty, but the file
        // must survive so that "重试" resumes without downloading again.
        const bool kept = keepInstaller && !result.tempFile.empty() && FileExists(result.tempFile);
        if (kept) clean = false;
        result.installerKept = kept;
        result.tempCleaned = clean;
        if (log) {
            if (kept) {
                log(L"[清理] 解包目录已清理；安装包保留用于重试: " + result.tempFile);
            } else {
                log(clean ? L"[清理] 临时文件已清理"
                          : L"[清理] 警告：部分临时文件未能删除，请手工清理: " + result.tempFile + L" " + result.extractDir);
            }
        }
    };

    // True once a complete installer file exists (downloaded or reused); only then
    // is it useful to keep it across a failure.
    bool downloadReady = false;

    auto fail = [&](UpgradeErrorCode code, const std::wstring& message) -> UpgradeResult {
        result.ok = false;
        result.errorCode = code;
        result.error = message;
        result.trace.push_back(UpgradeState::Failed);
        result.state = UpgradeState::Failed;
        if (onState) onState(UpgradeState::Failed, 0);
        if (log) log(L"[升级失败] " + message);
        cleanup(req.keepExtracted, downloadReady);
        return result;
    };

    GuardScope guard(UpgradeGuardKey(req));
    if (!guard.acquired) {
        result.errorCode = UpgradeErrorCode::Busy;
        result.error = L"该软件已有升级任务正在进行中，请等待完成后再试";
        result.state = UpgradeState::Failed;
        result.trace.push_back(UpgradeState::Failed);
        if (onState) onState(UpgradeState::Failed, 0);
        if (log) log(L"[升级失败] " + result.error);
        return result;
    }

    emit(UpgradeState::Verifying, 0);
    if (cancelled && cancelled()) return fail(UpgradeErrorCode::Cancelled, L"已取消升级");

    // Resolve a download URL when detection could not provide one (e.g. the
    // version feed was unreachable during detection).  This runs on the worker
    // thread, so the UI stays responsive.
    UpgradeRequest effective = req;
    if (effective.config.mechanism == UpgradeMechanism::FileCopy && ResolveDownloadUrl(effective).empty() &&
        !effective.config.versionUrl.empty() &&
        effective.config.versionSource != VersionSourceKind::Static) {
        VersionFeedResult feed;
        if (ResolveLatestVersion(effective.config, feed, log) && !feed.downloadUrl.empty())
            effective.row.downloadUrl = feed.downloadUrl;
    }
    std::wstring error;
    UpgradeErrorCode validateCode = UpgradeErrorCode::None;
    if (!ValidateUpgradeRequest(effective, error, validateCode)) return fail(validateCode, error);
    if (effective.config.mechanism == UpgradeMechanism::OfficialUpdater) {
        if (log) log(L"[升级] 开始升级: " + req.row.name + L"（官方更新器，就地升级）");
        return RunOfficialUpdater(effective, result, emit, log, cancelled);
    }
    if (!z7 || !z7->IsLoaded()) return fail(UpgradeErrorCode::EngineMissing, L"7z.dll 解包引擎未就绪，无法升级");
    if (log) log(L"[升级] 开始升级: " + req.row.name + L"（当前版本 " +
                 (req.row.version.currentStatus == VersionStatus::Known ? req.row.version.current : L"未知") + L"）");

    // ---- download ------------------------------------------------------
    // A previous attempt may have left a complete installer behind; resuming from
    // it avoids a second download (and is what the "重试" button expects).
    auto fileSize = [](const std::wstring& path) -> uint64_t {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (!GetFileAttributesExW(FixLongPath(path).c_str(), GetFileExInfoStandard, &fa)) return 0;
        return ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    };

    std::wstring url = ResolveDownloadUrl(effective);
    result.downloadUrl = url;
    const bool reuseInstaller =
        !req.cachedInstaller.empty() && FileExists(req.cachedInstaller) &&
        (req.cachedInstallerUrl.empty() || _wcsicmp(req.cachedInstallerUrl.c_str(), url.c_str()) == 0);

    if (reuseInstaller) {
        result.tempFile = req.cachedInstaller;
        result.reusedDownload = true;
        result.downloadStatus = 200;
        result.downloadedBytes = fileSize(result.tempFile);
        downloadReady = true;
        emit(UpgradeState::Downloading, 100);
        if (log) log(L"[下载] 复用已保留的安装包（跳过下载）: " + result.tempFile +
                     L"（" + FormatSize(result.downloadedBytes) + L"）");
    } else {
        // A different URL (or a vanished file): the previous attempt's installer is
        // useless now, drop it so kept copies cannot pile up.
        if (!req.cachedInstaller.empty() && FileExists(req.cachedInstaller) &&
            IsSoftwareTempPath(req.cachedInstaller)) {
            DeleteFileW(FixLongPath(req.cachedInstaller).c_str());
            if (log) log(L"[下载] 已删除过期的旧安装包: " + req.cachedInstaller);
        }
        result.tempFile = MakeUniqueTempFilePath(req.row.id, url);
        emit(UpgradeState::Downloading, 0);
        if (log) log(L"[下载] " + url + L" -> " + result.tempFile);

        int lastPercent = -1;
        DownloadProgressFn progress = [&](uint64_t received, uint64_t total) {
            int pct = 0;
            if (total > 0) {
                pct = (int)((received * 100) / total);
                if (pct > 100) pct = 100;
            } else if (received > 0) {
                pct = 50;
            }
            if (pct == lastPercent) return;
            lastPercent = pct;
            if (onState) onState(UpgradeState::Downloading, pct);
        };
        DownloadCancelFn cancel = [&]() { return cancelled && cancelled(); };

        HttpDownloadResult download;
        if (!HttpDownloadFile(url, result.tempFile, progress, cancel, download)) {
            result.downloadStatus = download.status;
            result.downloadedBytes = download.bytes;
            if (download.cancelled) return fail(UpgradeErrorCode::DownloadCancelled, L"下载已取消，可点击“重试”重新升级");
            std::wstring detail = download.error.empty() ? L"下载失败" : download.error;
            if (download.status >= 400)
                detail += L"（HTTP " + std::to_wstring(download.status) + L"）";
            return fail(UpgradeErrorCode::DownloadFailed, detail);
        }
        result.downloadStatus = download.status;
        result.downloadedBytes = download.bytes;
        if (onState) onState(UpgradeState::Downloading, 100);
        if (cancelled && cancelled()) return fail(UpgradeErrorCode::DownloadCancelled, L"下载已取消，可点击“重试”重新升级");
        if (!FileExists(result.tempFile)) return fail(UpgradeErrorCode::DownloadFailed, L"下载文件不存在: " + result.tempFile);
        if (download.bytes == 0) return fail(UpgradeErrorCode::EmptyPackage, L"下载文件为空: " + url);
        downloadReady = true;
        if (log) log(L"[下载] 完成，大小 " + FormatSize(download.bytes));
    }

    // ---- extract -------------------------------------------------------
    emit(UpgradeState::Extracting, 0);
    result.extractDir = MakeUniqueTempExtractDir(req.row.id);
    if (!MakeDirs(result.extractDir)) return fail(UpgradeErrorCode::TempDirFailed, L"无法创建临时解包目录: " + result.extractDir);
    std::wstring extractError;
    ProgressFn extractProgress = [&](int pct) {
        if (onState) onState(UpgradeState::Extracting, pct);
    };
    if (!ExtractPackage(result.tempFile, result.extractDir, 0, z7, zcli, log, extractProgress, extractError,
                        req.row.portableDir)) {
        std::wstring detail = extractError.empty() ? L"解包失败" : extractError;
        return fail(UpgradeErrorCode::ExtractFailed, L"解包失败，便携目录未改动: " + detail);
    }
    if (cancelled && cancelled()) return fail(UpgradeErrorCode::Cancelled, L"已取消升级，便携目录未改动");
    if (onState) onState(UpgradeState::Extracting, 100);

    // ---- wait for the running application -------------------------------
    // Files can only be replaced once the application has exited.  Instead of
    // failing immediately, prompt (the GUI shows a message box) and keep checking
    // until it closes, so the upgrade completes on its own.
    if (req.waitForCloseSeconds > 0) {
        bool prompted = false;
        const uint64_t deadline = GetTickCount64() + (uint64_t)req.waitForCloseSeconds * 1000;
        while (IsProcessRunningFromDirectory(req.row.portableDir, nullptr)) {
            if (cancelled && cancelled()) return fail(UpgradeErrorCode::Cancelled, L"已取消升级，便携目录未改动");
            if (!prompted) {
                result.waitingForClose = true;
                emit(UpgradeState::WaitingForClose, 0);
                if (log) {
                    log(L"[升级] 检测到 " + req.row.name + L" 正在运行，请关闭它；关闭后将自动继续安装"
                        L"（最多等待 " + std::to_wstring(req.waitForCloseSeconds) + L" 秒）");
                }
                prompted = true;
            }
            if (GetTickCount64() >= deadline) {
                return fail(UpgradeErrorCode::AppRunning,
                            L"等待 " + req.row.name + L" 关闭超时，请关闭软件后点击“重试”继续安装");
            }
            Sleep(500);
        }
        if (prompted && log) log(L"[升级] 软件已关闭，继续安装");
    }

    // ---- backup + apply -------------------------------------------------
    emit(req.backup ? UpgradeState::BackingUp : UpgradeState::Applying, 0);
    if (log && !req.backup) log(L"[升级] 未启用自动备份，将直接覆盖便携目录");
    std::wstring applyError;
    ApplyPhaseFn phase = [&](bool backingUp) {
        emit(backingUp ? UpgradeState::BackingUp : UpgradeState::Applying, 0);
    };
    ProgressFn applyProgress = [&](int pct) {
        if (onState) onState(result.state, pct);
    };
    // An MSIX/AppX archive contains package metadata (AppxManifest.xml, signature,
    // block map, resources) at its root and the actual desktop program under app\.
    // The portable target is the program directory itself, so only that payload
    // folder may be merged into it.
    std::wstring applySource = result.extractDir;
    if (FileExists(JoinPath(result.extractDir, L"AppxManifest.xml"))) {
        std::wstring msixPayload = JoinPath(result.extractDir, L"app");
        if (DirExists(msixPayload)) {
            applySource = msixPayload;
            if (log) log(L"[升级] 识别为 MSIX 软件包，仅应用 app\\ 程序负载: " + applySource);
        }
    }
    if (!ApplyExtracted(applySource, req.row.portableDir, true, req.backup, log, applyProgress,
                        applyError, phase)) {
        std::wstring backupDir = req.backup ? FindLatestBackupDir(req.row.portableDir) : std::wstring();
        result.backupDir = backupDir;
        std::wstring detail = applyError.empty() ? L"应用失败" : applyError;
        if (!backupDir.empty())
            detail += L"；原文件已备份到 " + backupDir + L"，可手工恢复";
        else
            detail += L"；便携目录保持原状，可重试";
        return fail(UpgradeErrorCode::ApplyFailed, detail);
    }
    if (onState) onState(UpgradeState::Applying, 100);

    // ---- refresh current version ---------------------------------------
    if (req.backup) result.backupDir = FindLatestBackupDir(req.row.portableDir);
    result.currentAfter = DetectCurrentVersion(req.row.portableDir, req.row.exePath);
    if (log) {
        log(L"[升级] 已应用到便携目录: " + req.row.portableDir);
        if (!result.currentAfter.empty()) log(L"[升级] 升级后版本: " + result.currentAfter);
        else log(L"[升级] 警告：升级后未能读取到版本号，请启动应用确认");
    }
    EnsureDesktopShortcut(req, log);
    emit(UpgradeState::Succeeded, 100);
    result.ok = true;
    result.state = UpgradeState::Succeeded;
    // Success: the installer is no longer needed, delete it (and the extract dir).
    cleanup(req.keepExtracted, /*keepInstaller=*/false);
    return result;
}
