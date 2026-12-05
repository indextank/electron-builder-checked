#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "software.h"
#include "package.h"
#include "http.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cctype>
#include <mutex>
#include <set>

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
    std::vector<std::wstring> running;
    if (IsProcessRunningFromDirectory(target, &running)) {
        errorCode = UpgradeErrorCode::AppRunning;
        error = L"软件正在运行，请先关闭后再升级:";
        for (const auto& name : running) error += L" " + name;
        return false;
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

    auto cleanup = [&](bool keepExtracted) {
        bool clean = true;
        if (!result.tempFile.empty()) {
            if (FileExists(result.tempFile)) DeleteFileW(FixLongPath(result.tempFile).c_str());
            if (FileExists(result.tempFile)) clean = false;
        }
        if (!result.extractDir.empty() && !keepExtracted) {
            DeleteTreeBestEffort(result.extractDir);
            if (DirExists(result.extractDir)) clean = false;
        }
        result.tempCleaned = clean;
        if (log) {
            log(clean ? L"[清理] 临时文件已清理"
                      : L"[清理] 警告：部分临时文件未能删除，请手工清理: " + result.tempFile + L" " + result.extractDir);
        }
    };

    auto fail = [&](UpgradeErrorCode code, const std::wstring& message) -> UpgradeResult {
        result.ok = false;
        result.errorCode = code;
        result.error = message;
        result.trace.push_back(UpgradeState::Failed);
        result.state = UpgradeState::Failed;
        if (onState) onState(UpgradeState::Failed, 0);
        if (log) log(L"[升级失败] " + message);
        cleanup(req.keepExtracted);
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
    if (ResolveDownloadUrl(effective).empty() && !effective.config.versionUrl.empty() &&
        effective.config.versionSource != VersionSourceKind::Static) {
        VersionFeedResult feed;
        if (ResolveLatestVersion(effective.config, feed, log) && !feed.downloadUrl.empty())
            effective.row.downloadUrl = feed.downloadUrl;
    }
    std::wstring error;
    UpgradeErrorCode validateCode = UpgradeErrorCode::None;
    if (!ValidateUpgradeRequest(effective, error, validateCode)) return fail(validateCode, error);
    if (!z7 || !z7->IsLoaded()) return fail(UpgradeErrorCode::EngineMissing, L"7z.dll 解包引擎未就绪，无法升级");
    if (log) log(L"[升级] 开始升级: " + req.row.name + L"（当前版本 " +
                 (req.row.version.currentStatus == VersionStatus::Known ? req.row.version.current : L"未知") + L"）");

    // ---- download ------------------------------------------------------
    std::wstring url = ResolveDownloadUrl(effective);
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
    if (log) log(L"[下载] 完成，大小 " + FormatSize(download.bytes));

    // ---- extract -------------------------------------------------------
    emit(UpgradeState::Extracting, 0);
    result.extractDir = MakeUniqueTempExtractDir(req.row.id);
    if (!MakeDirs(result.extractDir)) return fail(UpgradeErrorCode::TempDirFailed, L"无法创建临时解包目录: " + result.extractDir);
    std::wstring extractError;
    ProgressFn extractProgress = [&](int pct) {
        if (onState) onState(UpgradeState::Extracting, pct);
    };
    if (!ExtractPackage(result.tempFile, result.extractDir, 0, z7, zcli, log, extractProgress, extractError)) {
        std::wstring detail = extractError.empty() ? L"解包失败" : extractError;
        return fail(UpgradeErrorCode::ExtractFailed, L"解包失败，便携目录未改动: " + detail);
    }
    if (cancelled && cancelled()) return fail(UpgradeErrorCode::Cancelled, L"已取消升级，便携目录未改动");
    if (onState) onState(UpgradeState::Extracting, 100);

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
    if (!ApplyExtracted(result.extractDir, req.row.portableDir, true, req.backup, log, applyProgress,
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
    emit(UpgradeState::Succeeded, 100);
    result.ok = true;
    result.state = UpgradeState::Succeeded;
    cleanup(req.keepExtracted);
    return result;
}
