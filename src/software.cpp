#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "software.h"
#include "package.h"
#include "http.h"

#include <shlobj.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <map>
#include <set>

// ===========================================================================
// state enums -> tokens / display text
// ===========================================================================
const wchar_t* UpgradeStateToken(UpgradeState s) {
    switch (s) {
    case UpgradeState::Idle: return L"idle";
    case UpgradeState::Verifying: return L"verifying";
    case UpgradeState::Downloading: return L"downloading";
    case UpgradeState::Extracting: return L"extracting";
    case UpgradeState::WaitingForClose: return L"waiting-for-close";
    case UpgradeState::RunningUpdater: return L"running-updater";
    case UpgradeState::BackingUp: return L"backing-up";
    case UpgradeState::Applying: return L"applying";
    case UpgradeState::Succeeded: return L"succeeded";
    case UpgradeState::Failed: return L"failed";
    }
    return L"idle";
}

const wchar_t* UpgradeStateText(UpgradeState s) {
    switch (s) {
    case UpgradeState::Idle: return L"空闲";
    case UpgradeState::Verifying: return L"校验中";
    case UpgradeState::Downloading: return L"下载中";
    case UpgradeState::Extracting: return L"解包中";
    case UpgradeState::WaitingForClose: return L"等待关闭软件";
    case UpgradeState::RunningUpdater: return L"运行官方更新器";
    case UpgradeState::BackingUp: return L"备份中";
    case UpgradeState::Applying: return L"应用中";
    case UpgradeState::Succeeded: return L"升级完成";
    case UpgradeState::Failed: return L"失败";
    }
    return L"空闲";
}

bool IsActiveUpgradeState(UpgradeState s) {
    return s == UpgradeState::Verifying || s == UpgradeState::Downloading ||
           s == UpgradeState::Extracting || s == UpgradeState::WaitingForClose ||
           s == UpgradeState::BackingUp || s == UpgradeState::Applying ||
           s == UpgradeState::RunningUpdater;
}

const wchar_t* UpgradeMechanismToken(UpgradeMechanism mechanism) {
    switch (mechanism) {
    case UpgradeMechanism::FileCopy: return L"file-copy";
    case UpgradeMechanism::OfficialUpdater: return L"official-updater";
    }
    return L"file-copy";
}

const wchar_t* UpgradeButtonToken(UpgradeButton b) {
    switch (b) {
    case UpgradeButton::Upgrade: return L"upgrade";
    case UpgradeButton::Progress: return L"progress";
    case UpgradeButton::Installing: return L"installing";
    case UpgradeButton::Waiting: return L"waiting";
    case UpgradeButton::Retry: return L"retry";
    case UpgradeButton::Completed: return L"completed";
    case UpgradeButton::UpToDate: return L"up-to-date";
    case UpgradeButton::Ignored: return L"ignored";
    case UpgradeButton::Restore: return L"restore";
    case UpgradeButton::Detecting: return L"detecting";
    case UpgradeButton::DetectFailed: return L"detect-failed";
    case UpgradeButton::Unavailable: return L"unavailable";
    }
    return L"upgrade";
}

const wchar_t* UpgradeButtonText(UpgradeButton b) {
    switch (b) {
    case UpgradeButton::Upgrade: return L"升级";
    case UpgradeButton::Progress: return L"下载中";
    case UpgradeButton::Installing: return L"安装中";
    case UpgradeButton::Waiting: return L"等待关闭";
    case UpgradeButton::Retry: return L"重试";
    case UpgradeButton::Completed: return L"升级完成";
    case UpgradeButton::UpToDate: return L"已是最新";
    case UpgradeButton::Ignored: return L"已忽略";
    case UpgradeButton::Restore: return L"恢复";
    case UpgradeButton::Detecting: return L"检测中";
    case UpgradeButton::DetectFailed: return L"检测失败";
    case UpgradeButton::Unavailable: return L"未配置升级源";
    }
    return L"升级";
}

const wchar_t* DetectionStatusToken(DetectionStatus s) {
    switch (s) {
    case DetectionStatus::Loading: return L"loading";
    case DetectionStatus::Ready: return L"ready";
    case DetectionStatus::Empty: return L"empty";
    case DetectionStatus::PartialFailure: return L"partial-failure";
    case DetectionStatus::TotalFailure: return L"total-failure";
    }
    return L"loading";
}

const wchar_t* DetectionStatusText(DetectionStatus s) {
    switch (s) {
    case DetectionStatus::Loading: return L"正在检测已安装软件...";
    case DetectionStatus::Ready: return L"检测完成";
    case DetectionStatus::Empty: return L"未检测到已安装的软件";
    case DetectionStatus::PartialFailure: return L"部分软件检测失败";
    case DetectionStatus::TotalFailure: return L"检测整体失败";
    }
    return L"正在检测已安装软件...";
}

const wchar_t* ConfigLoadStatusToken(ConfigLoadStatus s) {
    switch (s) {
    case ConfigLoadStatus::Defaults: return L"defaults";
    case ConfigLoadStatus::Loaded: return L"loaded";
    case ConfigLoadStatus::Fallback: return L"fallback";
    }
    return L"defaults";
}

const wchar_t* ConfigLoadStatusText(ConfigLoadStatus s) {
    switch (s) {
    case ConfigLoadStatus::Defaults: return L"使用内置默认配置";
    case ConfigLoadStatus::Loaded: return L"已加载用户配置";
    case ConfigLoadStatus::Fallback: return L"配置无效，已回退到默认配置";
    }
    return L"使用内置默认配置";
}

const wchar_t* VersionSourceToken(VersionSourceKind s) {
    switch (s) {
    case VersionSourceKind::Static: return L"static";
    case VersionSourceKind::JsonApi: return L"json-api";
    case VersionSourceKind::UrlRedirect: return L"url-redirect";
    case VersionSourceKind::GitHubLatest: return L"github-latest";
    case VersionSourceKind::WebDownloadLinks: return L"web-download";
    case VersionSourceKind::WindowsStoreMsix: return L"windows-store-msix";
    }
    return L"static";
}

bool ParseVersionSourceKind(const std::wstring& token, VersionSourceKind& out) {
    std::wstring t = token;
    for (auto& c : t) c = (wchar_t)towlower(c);
    if (t == L"static") { out = VersionSourceKind::Static; return true; }
    if (t == L"json" || t == L"json-api" || t == L"jsonapi") { out = VersionSourceKind::JsonApi; return true; }
    if (t == L"redirect" || t == L"url-redirect") { out = VersionSourceKind::UrlRedirect; return true; }
    if (t == L"github" || t == L"github-latest") { out = VersionSourceKind::GitHubLatest; return true; }
    if (t == L"web" || t == L"web-download" || t == L"html" || t == L"html-download")
    { out = VersionSourceKind::WebDownloadLinks; return true; }
    if (t == L"windows-store-msix" || t == L"store-msix" || t == L"msix")
    { out = VersionSourceKind::WindowsStoreMsix; return true; }
    return false;
}

// ===========================================================================
// built-in catalogue
// ===========================================================================
static const wchar_t* kLocalPrograms = L"%LOCALAPPDATA%\\Programs";
static const wchar_t* kUserProfilePrograms = L"%USERPROFILE%\\AppData\\Local\\Programs";
static const wchar_t* kPortableRoot = L"D:\\Common\\CodeTools";

static std::wstring ExpandEnvStrings(const std::wstring& text) {
    if (text.empty() || text.find(L'%') == std::wstring::npos) return text;
    wchar_t buf[32768];
    DWORD n = ExpandEnvironmentStringsW(text.c_str(), buf, _countof(buf));
    if (n == 0 || n > _countof(buf)) return text;
    return std::wstring(buf, n - 1);
}

// The profile's real local AppData folder (some launchers redirect %LOCALAPPDATA%,
// while the installers write to the profile).  Returns "<local appdata>\Programs".
static std::wstring KnownLocalProgramsDir() {
    wchar_t buf[MAX_PATH * 2] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, buf)) &&
        buf[0]) {
        return JoinPath(std::wstring(buf), L"Programs");
    }
    return std::wstring();
}

// The classic per-user install root from the requirement: C:\Users\<name>\AppData\Local\Programs.
// It is used in addition to the environment-based paths because some launchers
// redirect %LOCALAPPDATA%/%USERPROFILE% away from the real profile.
static std::wstring UserNameProgramsDir() {
    wchar_t user[256] = {};
    DWORD size = _countof(user);
    if (!GetUserNameW(user, &size) || !user[0]) return std::wstring();
    std::wstring path = std::wstring(L"C:\\Users\\") + user + L"\\AppData\\Local\\Programs";
    return DirExists(path) ? path : std::wstring();
}

static void AddUniquePath(std::vector<std::wstring>& list, const std::wstring& path) {
    if (path.empty()) return;
    std::wstring key = path;
    for (auto& c : key) c = (wchar_t)towlower(c);
    while (!key.empty() && (key.back() == L'\\' || key.back() == L'/')) key.pop_back();
    for (const auto& existing : list) {
        std::wstring have = existing;
        for (auto& c : have) c = (wchar_t)towlower(c);
        while (!have.empty() && (have.back() == L'\\' || have.back() == L'/')) have.pop_back();
        if (have == key) return;
    }
    list.push_back(path);
}

static SoftwareConfigEntry MakeEntry(const std::wstring& id, const std::wstring& name,
                                     std::vector<std::wstring> paths,
                                     VersionSourceKind source,
                                     const std::wstring& versionUrl,
                                     const std::wstring& downloadUrl) {
    SoftwareConfigEntry e;
    e.id = id;
    e.name = name;
    e.exePaths = std::move(paths);
    e.versionSource = source;
    e.versionUrl = versionUrl;
    e.downloadUrl = downloadUrl;
    return e;
}

DetectionConfig BuildDefaultConfig() {
    std::wstring knownPrograms = KnownLocalProgramsDir();
    std::wstring userNamePrograms = UserNameProgramsDir();
    DetectionConfig cfg;
    AddUniquePath(cfg.defaultRoots, kLocalPrograms);
    AddUniquePath(cfg.defaultRoots, kUserProfilePrograms);
    AddUniquePath(cfg.defaultRoots, knownPrograms);
    AddUniquePath(cfg.defaultRoots, userNamePrograms);
    AddUniquePath(cfg.defaultRoots, L"C:\\Program Files (x86)");
    AddUniquePath(cfg.defaultRoots, L"C:\\Program Files");
    AddUniquePath(cfg.defaultRoots, kPortableRoot);
    AddUniquePath(cfg.defaultRoots, L"D:\\Common\\DevTools");
    AddUniquePath(cfg.defaultRoots, L"D:\\Common");
    cfg.customRoots.clear();
    cfg.status = ConfigLoadStatus::Defaults;

    // Default per-user install root.  %LOCALAPPDATA%/%USERPROFILE% honour launcher
    // redirection; the profile and C:\Users\<name> paths cover the classic layout.
    auto def = [&](const wchar_t* rel) {
        std::vector<std::wstring> paths;
        AddUniquePath(paths, std::wstring(kLocalPrograms) + L"\\" + rel);
        AddUniquePath(paths, std::wstring(kUserProfilePrograms) + L"\\" + rel);
        if (!knownPrograms.empty()) AddUniquePath(paths, JoinPath(knownPrograms, rel));
        if (!userNamePrograms.empty()) AddUniquePath(paths, JoinPath(userNamePrograms, rel));
        return paths;
    };
    auto portable = [](const wchar_t* rel) { return std::wstring(kPortableRoot) + L"\\" + rel; };
    auto both = [&](const wchar_t* rel, const wchar_t* portableRel) {
        std::vector<std::wstring> paths = def(rel);
        if (portableRel && *portableRel) AddUniquePath(paths, portable(portableRel));
        return paths;
    };
    // Installers whose assisted setup also offers "install for all users" land in
    // Program Files; the per-user default (first entry) still wins when both exist.
    auto allUsers = [&](const wchar_t* rel, const wchar_t* portableRel) {
        std::vector<std::wstring> paths = both(rel, portableRel);
        AddUniquePath(paths, std::wstring(L"C:\\Program Files\\") + rel);
        AddUniquePath(paths, std::wstring(L"C:\\Program Files (x86)\\") + rel);
        return paths;
    };

    {
        // Qoder CN IDE official update channel: asking with an old version always
        // returns the currently served latest build (productVersion + installer URL).
        SoftwareConfigEntry e = MakeEntry(
            L"qoder", L"Qoder CN IDE",
            both(L"Qoder CN IDE\\Qoder CN IDE.exe", L"Qoder CN IDE\\Qoder CN IDE.exe"),
            VersionSourceKind::JsonApi,
            L"https://lingma-api.tongyi.aliyun.com/algo/api/qodercn/update/win32-x64-user/stable/0.0.1",
            L"");
        e.jsonVersionField = L"productVersion";
        e.jsonUrlField = L"url";
        e.note = L"Qoder CN IDE 版本/下载地址来自官方更新接口（productVersion + url）。";
        cfg.software.push_back(e);
    }

    cfg.software.push_back(MakeEntry(
        L"cursor", L"Cursor",
        both(L"cursor\\Cursor.exe", L"Cursor\\Cursor.exe"),
        VersionSourceKind::UrlRedirect,
        L"https://api2.cursor.sh/updates/download/golden/win32-x64-user/cursor/latest",
        L"https://api2.cursor.sh/updates/download/golden/win32-x64-user/cursor/latest"));

    {
        SoftwareConfigEntry e = MakeEntry(
            L"codebuddy", L"CodeBuddy CN",
            both(L"CodeBuddy CN\\CodeBuddy CN.exe", L"CodeBuddy CN\\CodeBuddy CN.exe"),
            VersionSourceKind::JsonApi,
            L"https://www.codebuddy.cn/v2/update?platform=ide-win32-x64-user", L"");
        e.jsonVersionField = L"version";
        e.jsonUrlField = L"url";
        cfg.software.push_back(e);
    }

    {
        // OpenCode Desktop 2.6+ switched to a Rune self-extracting installer whose
        // layout has opencode-desktop.exe + opencode-cli.version instead of the
        // Electron OpenCode.exe + resources\app.asar. Keep the old paths so existing
        // installs are still detected, and do not require Electron markers for the
        // new layout (detection dedupes both paths in the same directory and prefers
        // the new executable, which is listed first).
        SoftwareConfigEntry e = MakeEntry(
            L"opencode", L"OpenCode Desktop",
            both(L"ai.opencode.desktop\\opencode-desktop.exe",
                 L"Opencode Desktop\\opencode-desktop.exe"),
            VersionSourceKind::UrlRedirect,
            L"https://opencode.ai/update/api/latest/desktop/opencode/opencode-desktop-win-x64.exe",
            L"https://opencode.ai/update/api/latest/desktop/opencode/opencode-desktop-win-x64.exe");
        for (const auto& oldPath :
             both(L"ai.opencode.desktop\\OpenCode.exe", L"Opencode Desktop\\OpenCode.exe"))
            AddUniquePath(e.exePaths, oldPath);
        e.requireElectron = false;
        e.note = L"兼容 OpenCode 2.6+ Rune 安装包与旧版 Electron 目录";
        cfg.software.push_back(e);
    }

    {
        // Hermes Desktop is a source checkout plus a locally built desktop app: the
        // official Windows artifact is a small bootstrap installer (a Rust binary
        // that downloads the checkout), not an installable payload.  Upgrading
        // therefore delegates to the app's own updater (`hermes update`), which
        // updates the checkout in place, rebuilds the desktop app and relaunches it.
        // The updater must run inside the existing directory and is refused on the
        // system drive so nothing is ever installed to C:.
        SoftwareConfigEntry e = MakeEntry(
            L"hermes", L"Hermes Desktop",
            { L"D:\\Hermes Desktop\\hermes-agent\\apps\\desktop\\release\\win-unpacked\\Hermes.exe" },
            VersionSourceKind::GitHubLatest,
            L"https://github.com/NousResearch/hermes-agent/releases/latest", L"");
        e.tagPrefix = L"v";
        e.mechanism = UpgradeMechanism::OfficialUpdater;
        // win-unpacked is five levels below the install root (…\hermes-agent\apps\desktop\release\win-unpacked).
        e.updaterPath = L"..\\..\\..\\..\\..\\bin\\hermes.exe";
        e.updaterArgs = L"update";
        // Deliberately no updaterHomeEnv: HERMES_HOME is Hermes' *per-user data root*
        // (%LOCALAPPDATA%\hermes, where it keeps pm runtimes and sessions), not the install
        // directory.  Pointing it at win-unpacked made the launcher build a second isolated
        // Python runtime inside the app directory and answer "the checkout's updates belong
        // to D:\Hermes Desktop" instead of updating it; left alone, bin\hermes.exe locates
        // the checkout from its own path and updates it in place.
        e.updaterTimeoutSeconds = 3600;
        e.requireNonSystemDrive = true;
        e.note = L"Hermes Desktop 用自带更新器升级（bin\\hermes.exe update，工作目录固定为现有安装目录，"
                 L"拒绝系统盘安装）：就地更新源码 checkout 并重建桌面端，耗时数分钟，需要 git/python 环境；"
                 L"最新版本取 GitHub hermes-agent releases/latest。";
        cfg.software.push_back(e);
    }

    {
        // Trae update feed (icube/tron): the JSON carries the product appVersion
        // and per-region installer URLs.  Asking with a minimal appVersion always
        // returns the latest stable manifest for the branch.
        SoftwareConfigEntry e = MakeEntry(
            L"trae", L"Trae",
            both(L"Trae\\Trae.exe", L"Trae\\Trae.exe"),
            VersionSourceKind::JsonApi,
            L"https://icube-normal.trae.ai/icube/api/v1/package/check_update"
            L"?mid=ca491457d6af31f0705af289e967d363598c4fd88c8f9fba29eb3c7c505e72ea"
            L"&did=7511639435537450497"
            L"&uid=stable_ca491457d6af31f0705af289e967d363598c4fd88c8f9fba29eb3c7c505e72ea"
            L"&userRegion=SG&packageType=stable_i18n&productCode=TRAE&platform=Win"
            L"&branch=release_desktop_win32_i18n&arch=x64&tenant=marscode"
            L"&pid=7409949320595642651&iid=7474160543513068549&buildId=1249127787778"
            L"&appVersion=0.0.1",
            L"");
        e.jsonVersionField = L"appVersion";
        e.jsonUrlField = L"x64";
        e.note = L"Trae 版本/下载地址来自官方更新接口（appVersion + 分区下载 URL，动态获取）。";
        cfg.software.push_back(e);
    }

    {
        SoftwareConfigEntry e = MakeEntry(
            L"edgeever", L"EdgeEver",
            both(L"@edgeeverdesktop\\EdgeEver.exe", L"EdgeEver Desktop\\EdgeEver.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/tianma-if/edgeever/releases/latest", L"");
        e.tagPrefix = L"v";
        e.assetTemplate = L"EdgeEver-{version}-windows-x64.exe";
        e.note = L"EdgeEver 下载地址来自 GitHub releases/latest。";
        cfg.software.push_back(e);
    }

    {
        SoftwareConfigEntry e = MakeEntry(
            L"workbuddy", L"WorkBuddy",
            both(L"WorkBuddy\\WorkBuddy.exe", L"WorkBuddy\\WorkBuddy.exe"),
            VersionSourceKind::JsonApi,
            L"https://www.workbuddy.cn/v2/update?platform=workbuddy-win32-x64-user", L"");
        e.jsonVersionField = L"version";
        e.jsonUrlField = L"url";
        e.note = L"WorkBuddy 版本/下载地址来自官方更新接口（version + url）。";
        cfg.software.push_back(e);
    }

    {
        SoftwareConfigEntry e = MakeEntry(
            L"zed", L"Zed",
            both(L"Zed\\Zed.exe", L"Zed\\Zed.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/zed-industries/zed/releases/latest", L"");
        e.tagPrefix = L"v";
        e.assetTemplate = L"Zed-x86_64.exe";
        e.requireElectron = false;
        e.note = L"Zed 的 Windows 官方安装包 Zed-x86_64.exe（Inno Setup）。";
        cfg.software.push_back(e);
    }

    {
        SoftwareConfigEntry e = MakeEntry(
            L"openbitfun", L"OpenBitFun",
            both(L"OpenBitFun\\openbitfun-desktop.exe", L"OpenBitFun\\openbitfun-desktop.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/openBitFun/OpenBitFun/releases/latest", L"");
        e.tagPrefix = L"v";
        e.assetTemplate = L"OpenBitFun-Desktop-{version}-windows-x64.exe";
        e.requireElectron = false;
        e.note = L"OpenBitFun 的 Windows x64 官方安装包（Inno Setup），版本/下载地址来自 GitHub releases/latest。";
        cfg.software.push_back(e);
    }

    {
        // GitHub releases for ZCode lag behind the official CDN (GitHub 4.0.0 vs
        // official 4.1.2).  The official homepage embeds the current download link
        // of every platform; the Windows x64 link yields the newest version and the
        // download URL in one step.
        SoftwareConfigEntry e = MakeEntry(
            L"zcode", L"ZCode",
            both(L"ZCode\\ZCode.exe", L"ZCode\\ZCode.exe"),
            VersionSourceKind::WebDownloadLinks,
            L"https://zcode.z.ai/",
            L"");
        e.assetTemplate = L"https://cdn-zcode.z.ai/zcode/electron/releases/{version}/windows-x64/ZCode-{version}-win-x64.exe";
        e.note = L"ZCode 最新版本来自官网 zcode.z.ai 首页的 Windows x64 下载链接（GitHub releases 更新滞后于官方渠道）。";
        cfg.software.push_back(e);
    }

    {
        SoftwareConfigEntry e = MakeEntry(
            L"kimicode", L"Kimi Code",
            both(L"Kimi Code\\Kimi Code.exe", L"Kimi Code\\Kimi Code.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/MoonshotAI/kimi-code/releases/latest", L"");
        e.tagPrefix = L"kimi-code-desktop@";
        e.assetTemplate = L"KimiCode-{version}-win-x64.exe";
        cfg.software.push_back(e);
    }

    {
        SoftwareConfigEntry e = MakeEntry(
            L"dsh", L"DeepSeek Harness",
            both(L"DeepSeek Harness\\DeepSeek Harness.exe", L"DeepSeek Harness\\DeepSeek Harness.exe"),
            VersionSourceKind::JsonApi,
            L"https://download.deepseek.com/dsh-desk/feeds/win-x64/nightly.yml",
            L"https://download.deepseek.com/desktop/dsh-latest-windows-x64.exe");
        e.jsonVersionField = L"version";
        e.note = L"DeepSeek Harness 最新版本来自官方更新源 nightly.yml（version 字段），下载地址为 dsh-latest。";
        cfg.software.push_back(e);
    }

    {
        // MoonBeam (yelle233/MoonBeam): Electron study reader distributed through
        // GitHub releases.  Tags are vX.Y.Z and the Windows x64 asset is
        // MoonBeam-<version>-windows-x64.exe; the app exe inside is MoonBeam.exe.
        // The installer is per-user (%LOCALAPPDATA%\Programs\MoonBeam) and the app is
        // also kept in D:\Common\MoonBeam on this host.
        SoftwareConfigEntry e = MakeEntry(
            L"moonbeam", L"MoonBeam",
            both(L"MoonBeam\\MoonBeam.exe", L"MoonBeam\\MoonBeam.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/yelle233/MoonBeam/releases/latest", L"");
        AddUniquePath(e.exePaths, L"D:\\Common\\MoonBeam\\MoonBeam.exe");
        e.tagPrefix = L"v";
        e.assetTemplate = L"MoonBeam-{version}-windows-x64.exe";
        e.note = L"MoonBeam 最新版本取自 GitHub yelle233/MoonBeam releases/latest，"
                 L"下载为官方 NSIS 安装包 MoonBeam-<版本>-windows-x64.exe。";
        cfg.software.push_back(e);
    }

    {
        // Netcatty (binaricat/Netcatty): SSH/SFTP terminal, electron-builder NSIS.
        // Tags are vX.Y.Z and the Windows x64 installer asset is
        // Netcatty-<version>-win-x64.exe; the app exe inside is Netcatty.exe.
        SoftwareConfigEntry e = MakeEntry(
            L"netcatty", L"Netcatty",
            allUsers(L"Netcatty\\Netcatty.exe", L"Netcatty\\Netcatty.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/binaricat/Netcatty/releases/latest", L"");
        e.tagPrefix = L"v";
        e.assetTemplate = L"Netcatty-{version}-win-x64.exe";
        e.note = L"Netcatty 最新版本取自 GitHub binaricat/Netcatty releases/latest，"
                 L"下载为官方 NSIS 安装包 Netcatty-<版本>-win-x64.exe。";
        cfg.software.push_back(e);
    }

    {
        // Another Redis Desktop Manager (qishibo): Electron + electron-builder NSIS.
        // Tags are vX.Y.Z; the installer artifact uses '-' separators
        // (Another-Redis-Desktop-Manager-win-<version>-x64.exe) while the installed
        // directory and exe keep the product name with spaces.
        SoftwareConfigEntry e = MakeEntry(
            L"ardm", L"Another Redis Desktop Manager",
            allUsers(L"Another Redis Desktop Manager\\Another Redis Desktop Manager.exe",
                     L"Another Redis Desktop Manager\\Another Redis Desktop Manager.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/qishibo/AnotherRedisDesktopManager/releases/latest", L"");
        e.tagPrefix = L"v";
        e.assetTemplate = L"Another-Redis-Desktop-Manager-win-{version}-x64.exe";
        e.note = L"Another Redis Desktop Manager 最新版本取自 GitHub qishibo/AnotherRedisDesktopManager "
                 L"releases/latest，下载为官方 NSIS x64 安装包"
                 L"（安装包文件名用 '-' 连接，安装目录与 EXE 用空格分隔的产品名）。";
        cfg.software.push_back(e);
    }

    {
        // Clash Party (mihomo-party): Electron + electron-builder NSIS.  Tags are
        // vX.Y.Z and the Windows x64 installer asset is
        // clash-party-windows-<version>-x64-setup.exe.
        SoftwareConfigEntry e = MakeEntry(
            L"clashparty", L"Clash Party",
            both(L"Clash Party\\Clash Party.exe", L"Clash Party\\Clash Party.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/mihomo-party-org/clash-party/releases/latest", L"");
        e.tagPrefix = L"v";
        e.assetTemplate = L"clash-party-windows-{version}-x64-setup.exe";
        e.note = L"Clash Party 最新版本取自 GitHub mihomo-party-org/clash-party releases/latest，"
                 L"下载为官方 NSIS 安装包 clash-party-windows-<版本>-x64-setup.exe。";
        cfg.software.push_back(e);
    }

    {
        // Xiaomi MiMo: the official manifest.json lists the current build of every
        // platform (version plus the versioned setup URL for win-x64).
        SoftwareConfigEntry e = MakeEntry(
            L"mimo", L"Xiaomi MiMo",
            both(L"Xiaomi MiMo\\Xiaomi MiMo.exe", L"Xiaomi MiMo\\Xiaomi MiMo.exe"),
            VersionSourceKind::JsonApi,
            L"https://mimocode-cdn.xiaomimimo.com/mimocode/mimodesktop/manifest.json",
            L"https://mimocode-cdn.xiaomimimo.com/mimocode/mimodesktop/XiaomiMiMo-latest-x64-setup.exe");
        e.jsonVersionField = L"platforms.win-x64.version";
        e.jsonUrlField = L"platforms.win-x64.url";
        e.note = L"Xiaomi MiMo 最新版本/安装包地址来自官方 manifest.json"
                 L"（platforms.win-x64.version / platforms.win-x64.url），"
                 L"清单缺失时回退到 XiaomiMiMo-latest-x64-setup.exe。";
        cfg.software.push_back(e);
    }

    {
        // imFile (imfile-desktop): Motrix-based downloader, electron-builder NSIS.
        // Tags are vX.Y.Z; the Windows x64 installer asset is imFile-Setup-<version>-x64.exe.
        SoftwareConfigEntry e = MakeEntry(
            L"imfile", L"ImFile",
            both(L"imFile\\imFile.exe", L"imFile\\imFile.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/imfile-io/imfile-desktop/releases/latest", L"");
        e.tagPrefix = L"v";
        e.assetTemplate = L"imFile-Setup-{version}-x64.exe";
        e.note = L"ImFile（imfile-desktop）最新版本取自 GitHub imfile-io/imfile-desktop "
                 L"releases/latest，下载为官方 NSIS 安装包 imFile-Setup-<版本>-x64.exe。";
        cfg.software.push_back(e);
    }

    {
        // Koodo Reader: Electron e-book reader with an electron-builder NSIS setup.
        // Tags are vX.Y.Z; the Windows x64 installer asset is Koodo-Reader-<version>-x64.exe.
        SoftwareConfigEntry e = MakeEntry(
            L"koodo", L"Koodo Reader",
            both(L"Koodo Reader\\Koodo Reader.exe", L"Koodo Reader\\Koodo Reader.exe"),
            VersionSourceKind::GitHubLatest,
            L"https://github.com/koodo-reader/koodo-reader/releases/latest", L"");
        e.tagPrefix = L"v";
        e.assetTemplate = L"Koodo-Reader-{version}-x64.exe";
        e.note = L"Koodo Reader 最新版本取自 GitHub koodo-reader/koodo-reader releases/latest，"
                 L"下载为官方 NSIS 安装包 Koodo-Reader-<版本>-x64.exe。";
        cfg.software.push_back(e);
    }

    {
        // ChatGPT desktop (OpenAI.Codex): the Store update manifest carries the
        // release version shown by the app, while the official MSIX release feed
        // carries the package build version and per-architecture download URL.
        // The portable layout keeps the official payload in <root>\app\ChatGPT.exe.
        SoftwareConfigEntry e = MakeEntry(
            L"chatgpt", L"ChatGPT",
            both(L"ChatGPT\\ChatGPT.exe", L"ChatGPT-Portable\\app\\ChatGPT.exe"),
            VersionSourceKind::WindowsStoreMsix,
            L"https://persistent.oaistatic.com/codex-app-prod/windows-store-update.json", L"");
        e.releaseFeedUrl = L"https://persistent.oaistatic.com/codex-app-prod/windows-release.json";
        e.architecture = L"x64";
        e.note = L"ChatGPT 最新版本取自官方 windows-store-update.json 的 releaseVersion"
                 L"（与 windows-release.json 的 packageVersion/buildVersion 核对一致），"
                 L"下载该清单 packages[] 中对应架构的官方 MSIX；便携目录升级时仅替换 app\\ 程序本体。";
        cfg.software.push_back(e);
    }

    return cfg;
}

static const SoftwareConfigEntry* FindBuiltin(const std::vector<SoftwareConfigEntry>& list,
                                              const std::wstring& id) {
    for (const auto& e : list) {
        if (_wcsicmp(e.id.c_str(), id.c_str()) == 0) return &e;
    }
    return nullptr;
}

// ===========================================================================
// small INI reader (sections + key=value, ';'/'#' comments)
// ===========================================================================
namespace {

struct IniSection {
    std::wstring name;
    std::vector<std::pair<std::wstring, std::wstring>> entries;
    const std::wstring* Get(const std::wstring& key) const {
        for (const auto& kv : entries) {
            if (_wcsicmp(kv.first.c_str(), key.c_str()) == 0) return &kv.second;
        }
        return nullptr;
    }
};

struct IniDocument {
    std::vector<IniSection> sections;
    std::vector<std::wstring> errors;
    const IniSection* Find(const std::wstring& name) const {
        for (const auto& s : sections) {
            if (_wcsicmp(s.name.c_str(), name.c_str()) == 0) return &s;
        }
        return nullptr;
    }
};

std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

bool ReadTextFileUtf8(const std::wstring& path, std::wstring& text) {
    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart > 4 * 1024 * 1024) { CloseHandle(h); return false; }
    std::string bytes((size_t)size.QuadPart, '\0');
    DWORD read = 0;
    BOOL ok = bytes.empty() ? TRUE : ReadFile(h, &bytes[0], (DWORD)bytes.size(), &read, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    bytes.resize(read);
    if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF &&
        (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF)
        bytes.erase(0, 3);
    text = U82W(bytes);
    return true;
}

bool WriteTextFileUtf8(const std::wstring& path, const std::wstring& text, bool withBom) {
    MakeDirs(ParentDir(path));
    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::string bytes = W2U8(text);
    if (withBom) bytes.insert(0, "\xEF\xBB\xBF");
    DWORD written = 0;
    BOOL ok = bytes.empty() ? TRUE : WriteFile(h, bytes.data(), (DWORD)bytes.size(), &written, nullptr);
    CloseHandle(h);
    return ok && (bytes.empty() || written == bytes.size());
}

void ParseIni(const std::wstring& text, IniDocument& doc) {
    std::wstring line;
    int lineNo = 0;
    size_t i = 0;
    auto flushLine = [&]() {
        ++lineNo;
        std::wstring t = Trim(line);
        line.clear();
        if (t.empty() || t[0] == L';' || t[0] == L'#') return;
        if (t[0] == L'[') {
            if (t.back() != L']' || t.size() < 3) {
                doc.errors.push_back(L"第 " + std::to_wstring(lineNo) + L" 行：节名缺少右方括号");
                return;
            }
            IniSection s;
            s.name = Trim(t.substr(1, t.size() - 2));
            if (s.name.empty()) {
                doc.errors.push_back(L"第 " + std::to_wstring(lineNo) + L" 行：节名为空");
                return;
            }
            doc.sections.push_back(s);
            return;
        }
        size_t eq = t.find(L'=');
        if (eq == std::wstring::npos) {
            doc.errors.push_back(L"第 " + std::to_wstring(lineNo) + L" 行：缺少 = 分隔符");
            return;
        }
        if (doc.sections.empty()) {
            doc.errors.push_back(L"第 " + std::to_wstring(lineNo) + L" 行：键值出现在任何节之前");
            return;
        }
        std::wstring key = Trim(t.substr(0, eq));
        std::wstring value = Trim(t.substr(eq + 1));
        if (key.empty()) {
            doc.errors.push_back(L"第 " + std::to_wstring(lineNo) + L" 行：键名为空");
            return;
        }
        // inline comment (only when preceded by whitespace, keeps URLs intact)
        for (size_t p = 1; p < value.size(); ++p) {
            if ((value[p] == L';' || value[p] == L'#') && iswspace(value[p - 1])) {
                value = Trim(value.substr(0, p));
                break;
            }
        }
        doc.sections.back().entries.emplace_back(key, value);
    };
    for (; i < text.size(); ++i) {
        wchar_t c = text[i];
        if (c == L'\r') continue;
        if (c == L'\n') { flushLine(); continue; }
        line.push_back(c);
    }
    if (!line.empty()) flushLine();
}

std::wstring ExpandEnv(const std::wstring& text) {
    return ExpandEnvStrings(text);
}

std::vector<std::wstring> SplitList(const std::wstring& value) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : value) {
        if (c == L';' || c == L'|' || c == L'\n') {
            std::wstring t = Trim(cur);
            if (!t.empty()) out.push_back(t);
            cur.clear();
        } else if (c != L'\r') {
            cur.push_back(c);
        }
    }
    std::wstring t = Trim(cur);
    if (!t.empty()) out.push_back(t);
    return out;
}

bool ParseBool(const std::wstring& value, bool fallback) {
    if (value.empty()) return fallback;
    std::wstring v = value;
    for (auto& c : v) c = (wchar_t)towlower(c);
    if (v == L"1" || v == L"true" || v == L"yes" || v == L"on") return true;
    if (v == L"0" || v == L"false" || v == L"no" || v == L"off") return false;
    return fallback;
}

std::vector<std::wstring> CollectPaths(const IniSection& s) {
    std::vector<std::wstring> paths;
    if (const std::wstring* p = s.Get(L"paths")) {
        for (auto& item : SplitList(ExpandEnv(*p))) paths.push_back(item);
    }
    for (int i = 1; i <= 32; ++i) {
        if (const std::wstring* p = s.Get(L"path" + std::to_wstring(i))) {
            std::wstring v = ExpandEnv(Trim(*p));
            if (!v.empty()) paths.push_back(v);
        } else if (i > 1) {
            // stop looking after the first gap, but keep going for sparse index lists up to 8
            if (i > 8) break;
        }
    }
    // de-duplicate (case insensitive, normalized)
    std::vector<std::wstring> unique;
    std::set<std::wstring> seen;
    for (auto& p : paths) {
        std::wstring key = p;
        for (auto& c : key) c = (wchar_t)towlower(c);
        while (!key.empty() && (key.back() == L'\\' || key.back() == L'/')) key.pop_back();
        if (key.empty() || !seen.insert(key).second) continue;
        unique.push_back(p);
    }
    return unique;
}

}  // namespace

// ===========================================================================
// configuration loading
// ===========================================================================
bool LoadDetectionConfig(const std::wstring& path, DetectionConfig& config, const LogFn& log) {
    DetectionConfig defaults = BuildDefaultConfig();
    config = defaults;
    config.configPath = path;
    config.status = ConfigLoadStatus::Defaults;
    config.message.clear();

    // Single-file portable: the built-in catalogue (compiled into the exe) is the
    // configuration.  An explicit --config file is only read, never created.
    if (path.empty()) {
        if (log) log(L"使用内置软件目录（exe 内，不生成配置文件）");
        return true;
    }

    std::wstring text;
    if (!FileExists(path)) {
        if (log) log(L"未找到配置文件，使用内置默认配置（不会创建文件）: " + path);
        return true;
    }
    if (!ReadTextFileUtf8(path, text)) {
        config = defaults;
        config.configPath = path;
        config.status = ConfigLoadStatus::Fallback;
        config.message = L"无法读取配置文件（编码或权限问题），已回退到默认配置: " + path;
        if (log) log(config.message);
        return false;
    }

    IniDocument doc;
    ParseIni(text, doc);
    if (!doc.errors.empty()) {
        config = defaults;
        config.configPath = path;
        config.status = ConfigLoadStatus::Fallback;
        std::wstring msg = L"配置文件格式非法，已回退到默认配置：";
        for (size_t i = 0; i < doc.errors.size() && i < 5; ++i) {
            if (i) msg += L"；";
            msg += doc.errors[i];
        }
        config.message = msg;
        if (log) log(msg);
        return false;
    }

    config.status = ConfigLoadStatus::Loaded;
    std::wstring warnings;

    if (const IniSection* detect = doc.Find(L"detect")) {
        if (const std::wstring* v = detect->Get(L"schemaVersion"))
            config.schemaVersion = _wtoi(v->c_str());
        if (const std::wstring* roots = detect->Get(L"roots")) {
            std::vector<std::wstring> parsed;
            for (auto& r : SplitList(*roots)) parsed.push_back(ExpandEnv(r));
            if (!parsed.empty()) {
                config.defaultRoots = parsed;
                config.customRoots.clear();
            }
        }
        if (const std::wstring* v = detect->Get(L"discover")) config.discover = ParseBool(*v, true);
        if (const std::wstring* v = detect->Get(L"recursive"))
            config.recursiveCustomRoots = ParseBool(*v, false);
        else if (const std::wstring* r = detect->Get(L"recursiveRoots"))
            config.recursiveCustomRoots = ParseBool(*r, false);
        if (const std::wstring* v = detect->Get(L"catalog"))
            config.includeBuiltinCatalog = ParseBool(*v, true);
        if (const std::wstring* extra = detect->Get(L"customRoots")) {
            for (auto& r : SplitList(*extra)) {
                std::wstring value = ExpandEnv(r);
                if (value.empty()) continue;
                config.customRoots.push_back(value);
                if (!DirExists(value)) {
                    if (!warnings.empty()) warnings += L"；";
                    warnings += L"自定义检测路径不存在: " + value;
                }
            }
        }
    }

    if (const IniSection* proxy = doc.Find(L"proxy")) {
        std::wstring modeText = L"system";
        if (const std::wstring* v = proxy->Get(L"mode")) modeText = *v;
        std::wstring mode = Trim(modeText);
        for (auto& c : mode) c = (wchar_t)towlower(c);
        if (mode == L"system" || mode == L"auto" || mode == L"default") {
            config.proxy = HttpProxyConfig();
            config.proxyConfigured = false;
        } else if (mode == L"http" || mode == L"socks5" || mode == L"socks5h" || mode == L"socks") {
            std::wstring host;
            if (const std::wstring* v = proxy->Get(L"host")) host = Trim(ExpandEnv(*v));
            std::wstring portText;
            if (const std::wstring* v = proxy->Get(L"port")) portText = Trim(*v);
            std::wstring endpoint = host;
            if (!host.empty() && host.front() == L'[' && host.back() == L']') {
                // already bracketed IPv6
            } else if (host.find(L':') != std::wstring::npos) {
                endpoint = L"[" + host + L"]";
            }
            const std::wstring scheme = (mode == L"http") ? L"http" : L"socks5";
            std::wstring spec = scheme + L"://" + endpoint;
            if (!portText.empty()) spec += L":" + portText;
            HttpProxyConfig parsed;
            std::wstring err;
            if (HttpParseProxySpec(spec, parsed, err)) {
                const std::wstring* userValue = proxy->Get(L"username");
                const std::wstring* passValue = proxy->Get(L"password");
                if (userValue || passValue) {
                    parsed.username = userValue ? Trim(ExpandEnv(*userValue)) : L"";
                    parsed.password = passValue ? ExpandEnv(*passValue) : L"";
                }
                if (!HttpValidateProxyConfig(parsed, err)) {
                    if (!warnings.empty()) warnings += L"；";
                    warnings += L"[proxy] 配置无效（" + err + L"），已回退到系统代理";
                } else {
                    config.proxy = parsed;
                    config.proxyConfigured = true;
                }
            } else {
                if (!warnings.empty()) warnings += L"；";
                warnings += L"[proxy] 配置无效（" + err + L"），已回退到系统代理";
            }
        } else {
            if (!warnings.empty()) warnings += L"；";
            warnings += L"[proxy] mode 取值非法: " + modeText + L"，已回退到系统代理";
        }
    }

    std::vector<SoftwareConfigEntry> merged;
    std::set<std::wstring> overridden;
    for (const auto& section : doc.sections) {
        if (section.name.size() <= 9) continue;
        if (_wcsnicmp(section.name.c_str(), L"software.", 9) != 0) continue;
        std::wstring id = Trim(section.name.substr(9));
        if (id.empty()) {
            if (!warnings.empty()) warnings += L"；";
            warnings += L"存在 id 为空的 [software.*] 节，已忽略";
            continue;
        }
        const SoftwareConfigEntry* base = FindBuiltin(defaults.software, id);
        SoftwareConfigEntry entry = base ? *base : SoftwareConfigEntry();
        entry.id = id;

        const std::wstring* disabled = section.Get(L"enabled");
        if (disabled && !ParseBool(*disabled, true)) {
            overridden.insert(id);
            continue;  // explicitly removed from the catalogue
        }

        if (const std::wstring* v = section.Get(L"name")) entry.name = *v;
        std::vector<std::wstring> paths = CollectPaths(section);
        if (!paths.empty()) entry.exePaths = paths;
        if (const std::wstring* v = section.Get(L"portableDir")) entry.portableDir = ExpandEnv(*v);
        if (const std::wstring* v = section.Get(L"requireElectron"))
            entry.requireElectron = ParseBool(*v, entry.requireElectron);
        if (const std::wstring* v = section.Get(L"versionSource")) {
            VersionSourceKind kind;
            if (ParseVersionSourceKind(*v, kind)) entry.versionSource = kind;
            else {
                if (!warnings.empty()) warnings += L"；";
                warnings += L"软件 " + id + L" 的 versionSource 取值非法: " + *v;
            }
        }
        if (const std::wstring* v = section.Get(L"versionUrl")) entry.versionUrl = ExpandEnv(*v);
        if (const std::wstring* v = section.Get(L"jsonVersionField")) entry.jsonVersionField = *v;
        if (const std::wstring* v = section.Get(L"jsonUrlField")) entry.jsonUrlField = *v;
        if (const std::wstring* v = section.Get(L"downloadUrl")) entry.downloadUrl = ExpandEnv(*v);
        if (const std::wstring* v = section.Get(L"tagPrefix")) entry.tagPrefix = *v;
        if (const std::wstring* v = section.Get(L"assetTemplate")) entry.assetTemplate = *v;
        if (const std::wstring* v = section.Get(L"releaseFeedUrl")) entry.releaseFeedUrl = ExpandEnv(*v);
        if (const std::wstring* v = section.Get(L"architecture")) entry.architecture = Trim(*v);
        if (Trim(entry.architecture).empty()) entry.architecture = L"x64";
        if (const std::wstring* v = section.Get(L"note")) entry.note = *v;
        if (const std::wstring* v = section.Get(L"mechanism")) {
            std::wstring value = *v;
            for (auto& c : value) c = (wchar_t)towlower(c);
            value = Trim(value);
            if (value == L"official-updater" || value == L"official" || value == L"updater") {
                entry.mechanism = UpgradeMechanism::OfficialUpdater;
            } else if (value == L"file-copy" || value == L"download" || value.empty()) {
                entry.mechanism = UpgradeMechanism::FileCopy;
            } else {
                if (!warnings.empty()) warnings += L"；";
                warnings += L"软件 " + id + L" 的 mechanism 取值非法: " + *v;
            }
        }
        if (const std::wstring* v = section.Get(L"updaterPath")) entry.updaterPath = ExpandEnv(*v);
        if (const std::wstring* v = section.Get(L"updaterArgs")) entry.updaterArgs = *v;
        if (const std::wstring* v = section.Get(L"updaterHomeEnv")) entry.updaterHomeEnv = *v;
        if (const std::wstring* v = section.Get(L"updaterTimeoutSeconds")) {
            int seconds = _wtoi(v->c_str());
            if (seconds > 0) entry.updaterTimeoutSeconds = seconds;
        }
        if (const std::wstring* v = section.Get(L"requireNonSystemDrive"))
            entry.requireNonSystemDrive = ParseBool(*v, entry.requireNonSystemDrive);

        if (entry.exePaths.empty()) {
            if (base) {
                if (!warnings.empty()) warnings += L"；";
                warnings += L"软件 " + id + L" 未配置检测路径，已回退到内置配置";
                entry = *base;
                entry.id = id;
            } else {
                // Keep the entry: detection reports it as a failed row with a retry hint.
                if (!warnings.empty()) warnings += L"；";
                warnings += L"自定义软件 " + id + L" 未配置检测路径";
            }
        }
        // keep catalogue order: replace the built-in slot in place, append new ids
        bool replaced = false;
        for (auto& exist : merged) {
            if (_wcsicmp(exist.id.c_str(), id.c_str()) == 0) { exist = entry; replaced = true; break; }
        }
        if (!replaced) merged.push_back(entry);
        overridden.insert(id);
    }

    // Built-in entries that the user did not override stay as-is.
    if (config.includeBuiltinCatalog) {
        for (const auto& def : defaults.software) {
            if (overridden.count(def.id)) continue;
            merged.push_back(def);
        }
    }
    std::vector<SoftwareConfigEntry> ordered;
    if (config.includeBuiltinCatalog) {
        // restore the built-in catalogue order for entries that came from defaults
        for (const auto& def : defaults.software) {
            for (const auto& e : merged) {
                if (_wcsicmp(e.id.c_str(), def.id.c_str()) == 0) { ordered.push_back(e); break; }
            }
        }
        for (const auto& e : merged) {
            if (!FindBuiltin(defaults.software, e.id)) ordered.push_back(e);
        }
    } else {
        ordered = merged;  // only the entries declared in the configuration file
    }
    config.software = ordered;

    // Old auto-generated configuration files (written before schemaVersion existed)
    // only know the detection paths and update feeds of that older build.  Merge the
    // current bundled catalogue in again so new install locations and official
    // version sources take effect without asking the user to delete the file.
    if (config.schemaVersion < 2) {
        const std::wstring marker = L"electron-builder-checked 软件检测配置";
        size_t markerPos = text.find(marker);
        bool autoGenerated = markerPos != std::wstring::npos && markerPos < 400;
        if (autoGenerated) {
            for (auto& entry : config.software) {
                const SoftwareConfigEntry* base = FindBuiltin(defaults.software, entry.id);
                if (!base) continue;  // custom user entries are left untouched
                std::vector<std::wstring> paths = entry.exePaths;
                for (const auto& p : base->exePaths) AddUniquePath(paths, p);
                entry.exePaths = paths;
                entry.versionSource = base->versionSource;
                entry.versionUrl = base->versionUrl;
                entry.jsonVersionField = base->jsonVersionField;
                entry.jsonUrlField = base->jsonUrlField;
                entry.downloadUrl = base->downloadUrl;
                entry.tagPrefix = base->tagPrefix;
                entry.assetTemplate = base->assetTemplate;
                entry.releaseFeedUrl = base->releaseFeedUrl;
                entry.architecture = base->architecture;
                entry.note = base->note;
            }
            if (!warnings.empty()) warnings += L"；";
            warnings += L"检测到旧版自动生成配置：已自动合并新版检测路径与升级源"
                        L"（如需完全自行维护，请在 [detect] 添加 schemaVersion=2）";
        }
    }

    config.message = warnings;
    if (log) {
        log(L"已加载配置: " + path);
        if (!warnings.empty()) log(L"配置提示: " + warnings);
    }
    return true;
}


bool IsSoftwareIdIgnored(const std::vector<std::wstring>& ids, const std::wstring& id) {
    for (const auto& v : ids)
        if (_wcsicmp(v.c_str(), id.c_str()) == 0) return true;
    return false;
}

// ===========================================================================
// version helpers
// ===========================================================================
static std::vector<std::wstring> SplitBy(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : s) {
        if (c == sep) { out.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    out.push_back(cur);
    return out;
}

static bool ParseNumericComponent(const std::wstring& text, unsigned long long& value) {
    if (text.empty()) { value = 0; return true; }
    unsigned long long v = 0;
    for (wchar_t c : text) {
        if (c < L'0' || c > L'9') return false;
        v = v * 10 + (unsigned long long)(c - L'0');
        if (v > 0xFFFFFFFFull) return false;
    }
    value = v;
    return true;
}

static int ComparePrerelease(const std::wstring& a, const std::wstring& b) {
    if (a.empty() && b.empty()) return 0;
    if (a.empty()) return 1;   // release > pre-release
    if (b.empty()) return -1;
    auto pa = SplitBy(a, L'.');
    auto pb = SplitBy(b, L'.');
    size_t n = std::max(pa.size(), pb.size());
    for (size_t i = 0; i < n; ++i) {
        std::wstring x = i < pa.size() ? pa[i] : L"0";
        std::wstring y = i < pb.size() ? pb[i] : L"0";
        unsigned long long xv = 0, yv = 0;
        bool xn = ParseNumericComponent(x, xv);
        bool yn = ParseNumericComponent(y, yv);
        if (xn && yn) {
            if (xv != yv) return xv < yv ? -1 : 1;
        } else if (xn != yn) {
            return xn ? -1 : 1;  // numeric identifiers sort before alphanumeric
        } else {
            int c = _wcsicmp(x.c_str(), y.c_str());
            if (c < 0) return -1;
            if (c > 0) return 1;
        }
    }
    return 0;
}

int CompareVersions(const std::wstring& a, const std::wstring& b) {
    std::wstring av = Trim(a), bv = Trim(b);
    if (!av.empty() && (av[0] == L'v' || av[0] == L'V')) av.erase(0, 1);
    if (!bv.empty() && (bv[0] == L'v' || bv[0] == L'V')) bv.erase(0, 1);
    if (av == bv) return 0;
    if (av.empty()) return bv.empty() ? 0 : -1;
    if (bv.empty()) return 1;

    size_t sa = av.find(L'-');
    size_t sb = bv.find(L'-');
    std::wstring amain = sa == std::wstring::npos ? av : av.substr(0, sa);
    std::wstring apre = sa == std::wstring::npos ? L"" : av.substr(sa + 1);
    std::wstring bmain = sb == std::wstring::npos ? bv : bv.substr(0, sb);
    std::wstring bpre = sb == std::wstring::npos ? L"" : bv.substr(sb + 1);

    auto ac = SplitBy(amain, L'.');
    auto bc = SplitBy(bmain, L'.');
    size_t n = std::max(ac.size(), bc.size());
    bool numeric = true;
    for (size_t i = 0; i < n && numeric; ++i) {
        unsigned long long xv = 0, yv = 0;
        if (!ParseNumericComponent(i < ac.size() ? ac[i] : L"0", xv)) numeric = false;
        if (!ParseNumericComponent(i < bc.size() ? bc[i] : L"0", yv)) numeric = false;
    }
    if (!numeric) {
        int c = _wcsicmp(av.c_str(), bv.c_str());
        return c < 0 ? -1 : (c > 0 ? 1 : 0);
    }
    for (size_t i = 0; i < n; ++i) {
        unsigned long long xv = 0, yv = 0;
        ParseNumericComponent(i < ac.size() ? ac[i] : L"0", xv);
        ParseNumericComponent(i < bc.size() ? bc[i] : L"0", yv);
        if (xv != yv) return xv < yv ? -1 : 1;
    }
    return ComparePrerelease(apre, bpre);
}

bool LooksLikeVersionToken(const std::wstring& text) {
    if (text.empty() || text.front() < L'0' || text.front() > L'9') return false;
    // Pre-release tags such as OpenBitFun's "v2.0.0-preview" carry a SemVer
    // suffix.  Keep the numeric core strict and accept only an ASCII
    // alphanumeric/dot/hyphen pre-release suffix after the first '-'.
    std::wstring core = text;
    size_t dash = text.find(L'-');
    if (dash != std::wstring::npos) {
        core = text.substr(0, dash);
        std::wstring suffix = text.substr(dash + 1);
        if (suffix.empty() || suffix.front() == L'.' || suffix.front() == L'-' ||
            suffix.back() == L'.' || suffix.back() == L'-')
            return false;
        for (wchar_t c : suffix) {
            const bool asciiAlnum = (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') ||
                                    (c >= L'A' && c <= L'Z');
            if (!asciiAlnum && c != L'.' && c != L'-') return false;
        }
    }
    int dots = 0, digits = 0;
    for (wchar_t c : core) {
        if (c == L'.') ++dots;
        else if (c >= L'0' && c <= L'9') ++digits;
        else return false;
    }
    return dots >= 1 && digits >= 3 && !core.empty() && core.front() >= L'0' && core.front() <= L'9' &&
           core.back() >= L'0' && core.back() <= L'9';
}

std::wstring FormatVersionDisplay(const std::wstring& version) {
    std::wstring value = Trim(version);
    if (value.empty()) return value;
    // Pre-release / build metadata carries meaning: show it completely.
    if (value.find(L'-') != std::wstring::npos || value.find(L'+') != std::wstring::npos) return value;
    std::vector<std::wstring> parts = SplitBy(value, L'.');
    if (parts.size() <= 3) return value;
    return parts[0] + L"." + parts[1] + L"." + parts[2];
}

int CompareDisplayVersions(const std::wstring& a, const std::wstring& b) {
    return CompareVersions(FormatVersionDisplay(a), FormatVersionDisplay(b));
}

std::wstring ExtractVersionFromUrl(const std::wstring& url) {
    std::wstring best;
    size_t i = 0;
    while (i < url.size()) {
        if (url[i] >= L'0' && url[i] <= L'9') {
            size_t start = i;
            size_t j = i;
            int dots = 0;
            while (j < url.size() && ((url[j] >= L'0' && url[j] <= L'9') || url[j] == L'.')) {
                if (url[j] == L'.') ++dots;
                ++j;
            }
            std::wstring token = url.substr(start, j - start);
            // trim a trailing '.' (end of sentence / path separator artefact)
            while (!token.empty() && token.back() == L'.') token.pop_back();
            if (LooksLikeVersionToken(token) && dots >= 1) {
                // Prefer the token closest to the file name: keep scanning and take the last one.
                best = token;
            }
            i = j;
        } else {
            ++i;
        }
    }
    return best;
}

// ===========================================================================
// installed application inspection
// ===========================================================================
bool LooksLikeElectronPayload(const std::wstring& dir) {
    if (dir.empty()) return false;
    return FileExists(JoinPath(dir, L"resources\\app.asar")) ||
           DirExists(JoinPath(dir, L"resources\\app")) ||
           FileExists(JoinPath(dir, L"resources\\electron.asar")) ||
           FileExists(JoinPath(dir, L"LICENSE.electron.txt"));
}

// A real Electron installation always ships the Chromium runtime next to the exe
// (resources.pak / chrome_*.pak / locales).  A folder that only kept the exe and
// app.asar is the leftover of moving/updating the app while it was running: it
// cannot start, so it must not be reported as an installed application (it would
// show up as a second, "unknown source" row for the same app).
bool LooksLikeIncompleteElectronInstall(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (!FileExists(JoinPath(dir, L"resources\\app.asar"))) return false;  // not Electron
    if (FileExists(JoinPath(dir, L"resources.pak"))) return false;
    if (FileExists(JoinPath(dir, L"chrome_100_percent.pak"))) return false;
    if (FileExists(JoinPath(dir, L"chrome_200_percent.pak"))) return false;
    if (DirExists(JoinPath(dir, L"locales"))) return false;
    return true;
}

static bool VersionHasNonZeroDigit(const std::wstring& version) {
    for (wchar_t c : version) {
        if (c >= L'1' && c <= L'9') return true;
        if (!((c >= L'0' && c <= L'9') || c == L'.')) return true;  // not a plain numeric version
    }
    return false;
}

static std::wstring CleanVersionText(std::wstring version) {
    // Drop build metadata / suffix after '+' or whitespace: "1.29.3+stable" -> "1.29.3".
    size_t cut = version.find_first_of(L"+ ");
    if (cut != std::wstring::npos) version = version.substr(0, cut);
    return Trim(version);
}

static std::wstring ExeVersionStringField(const std::wstring& exePath, const wchar_t* fieldName) {
    if (!FileExists(exePath)) return std::wstring();
    DWORD dummy = 0;
    DWORD size = GetFileVersionInfoSizeW(FixLongPath(exePath).c_str(), &dummy);
    if (size == 0 || size > 4 * 1024 * 1024) return std::wstring();
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(FixLongPath(exePath).c_str(), 0, size, data.data())) return std::wstring();

    // Localized strings ("3.6.13", "1.29.3+stable...") are the product-visible versions.
    struct LangCodePage { WORD language; WORD codePage; }* translations = nullptr;
    UINT transLen = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&translations, &transLen) ||
        !translations || transLen < sizeof(*translations))
        return std::wstring();
    wchar_t sub[160];
    _snwprintf_s(sub, _countof(sub), _TRUNCATE, L"\\StringFileInfo\\%04x%04x\\%ls",
                 translations[0].language, translations[0].codePage, fieldName);
    wchar_t* value = nullptr;
    UINT valueLen = 0;
    if (VerQueryValueW(data.data(), sub, (void**)&value, &valueLen) && value && valueLen > 1)
        return CleanVersionText(value);
    return std::wstring();
}

static std::wstring ExeFixedVersion(const std::wstring& exePath) {
    if (!FileExists(exePath)) return std::wstring();
    DWORD dummy = 0;
    DWORD size = GetFileVersionInfoSizeW(FixLongPath(exePath).c_str(), &dummy);
    if (size == 0 || size > 4 * 1024 * 1024) return std::wstring();
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(FixLongPath(exePath).c_str(), 0, size, data.data())) return std::wstring();
    VS_FIXEDFILEINFO* fixed = nullptr;
    UINT fixedLen = 0;
    if (!VerQueryValueW(data.data(), L"\\", (void**)&fixed, &fixedLen) || !fixed ||
        fixedLen < sizeof(*fixed))
        return std::wstring();
    if (!fixed->dwFileVersionMS && !fixed->dwFileVersionLS) return std::wstring();
    wchar_t buf[64];
    _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%u.%u.%u.%u", HIWORD(fixed->dwFileVersionMS),
                 LOWORD(fixed->dwFileVersionMS), HIWORD(fixed->dwFileVersionLS),
                 LOWORD(fixed->dwFileVersionLS));
    return buf;
}

// First string value of `field` in a (small) UTF-8 JSON file.
static std::wstring ReadJsonFirstString(const std::wstring& path, const wchar_t* field) {
    std::wstring text;
    if (!FileExists(path) || !ReadTextFileUtf8(path, text) || text.empty()) return std::wstring();
    std::wstring needle = std::wstring(L"\"") + field + L"\"";
    size_t pos = text.find(needle);
    if (pos == std::wstring::npos) return std::wstring();
    pos = text.find(L':', pos + needle.size());
    if (pos == std::wstring::npos) return std::wstring();
    ++pos;
    while (pos < text.size() && iswspace(text[pos])) ++pos;
    if (pos >= text.size() || text[pos] != L'"') return std::wstring();
    std::wstring out;
    for (size_t i = pos + 1; i < text.size(); ++i) {
        wchar_t c = text[i];
        if (c == L'\\' && i + 1 < text.size()) { out.push_back(text[++i]); continue; }
        if (c == L'"') break;
        out.push_back(c);
    }
    return CleanVersionText(out);
}

static bool IsVersionText(const std::wstring& value) {
    if (value.empty() || value.size() > 64) return false;
    bool hasDigit = false;
    for (wchar_t c : value) {
        if (c >= L'0' && c <= L'9') { hasDigit = true; break; }
    }
    if (!hasDigit) return false;
    return VersionHasNonZeroDigit(value);  // rejects "0.0.0.0" style placeholders
}

static bool IsPlaceholderVersion(const std::wstring& value) {
    // Some builds leave the VERSIONINFO build component at the 65535 sentinel
    // (e.g. "26.1023.65535.0"); such values are not the real product version.
    return value.find(L"65535") != std::wstring::npos;
}

// ---------------------------------------------------------------------------
// install-stamp.json (used by Hermes Desktop)
//
// Hermes local builds have no exe version resource and unpackage their
// package.json, but resources\install-stamp.json records the build.  Release
// builds put displayVersion/baseVersion/tag into it; a locally built
// win-unpacked folder only carries the commit, so the source repository root
// (a few levels above) is consulted for the matching stamp.
// ---------------------------------------------------------------------------
static std::wstring StripVersionPrefix(std::wstring value) {
    value = Trim(value);
    if (!value.empty() && (value[0] == L'v' || value[0] == L'V')) value.erase(0, 1);
    return value;
}

static std::wstring StampVersionFrom(const std::wstring& stampPath) {
    if (!FileExists(stampPath)) return std::wstring();
    for (const wchar_t* field : { L"displayVersion", L"baseVersion", L"tag" }) {
        std::wstring value = StripVersionPrefix(ReadJsonFirstString(stampPath, field));
        if (IsVersionText(value) && !IsPlaceholderVersion(value)) return value;
    }
    return std::wstring();
}

static std::wstring StampCommitFrom(const std::wstring& stampPath) {
    std::wstring commit = Trim(ReadJsonFirstString(stampPath, L"commit"));
    for (auto& c : commit) c = (wchar_t)towlower(c);
    return commit;
}

static bool CommitPrefixMatches(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return true;  // nothing to verify against
    size_t n = std::min(a.size(), b.size());
    if (n < 7) return true;
    return _wcsnicmp(a.c_str(), b.c_str(), n) == 0;
}

static std::wstring StampRecordedVersion(const std::wstring& installDir) {
    std::wstring primary = JoinPath(installDir, L"resources\\install-stamp.json");
    if (!FileExists(primary)) return std::wstring();  // only stamp-based products
    std::wstring version = StampVersionFrom(primary);
    if (!version.empty()) return version;

    // Locally built desktop apps: look for the source repository's stamp with the
    // same commit a few levels up (win-unpacked -> release -> desktop -> apps -> repo).
    std::wstring commit = StampCommitFrom(primary);
    std::wstring dir = installDir;
    for (int level = 0; level < 6; ++level) {
        dir = ParentDir(dir);
        if (dir.empty() || dir.size() <= 3) break;
        std::wstring stamp = JoinPath(dir, L"install-stamp.json");
        if (!FileExists(stamp) || _wcsicmp(stamp.c_str(), primary.c_str()) == 0) continue;
        if (!CommitPrefixMatches(commit, StampCommitFrom(stamp))) continue;
        version = StampVersionFrom(stamp);
        if (!version.empty()) return version;
    }
    return std::wstring();
}

// OpenCode Desktop 2.6+ (Rune layout): opencode-cli.version holds the product
// version; older Rune builds without it ship version metadata on opencode-desktop.dll.
// The launcher exe itself carries only the stub's own version (e.g. 1.1.1), so this
// must be checked before the generic executable-resource fallback.
static std::wstring RuneOpenCodeVersion(const std::wstring& dir) {
    std::wstring versionText;
    std::wstring versionFile = JoinPath(dir, L"opencode-cli.version");
    if (FileExists(versionFile) && ReadTextFileUtf8(versionFile, versionText)) {
        std::wstring version = CleanVersionText(Trim(versionText));
        if (IsVersionText(version) && !IsPlaceholderVersion(version)) return version;
    }
    std::wstring dll = JoinPath(dir, L"opencode-desktop.dll");
    if (FileExists(dll)) {
        std::wstring version = ExeVersionStringField(dll, L"FileVersion");
        if (!IsVersionText(version) || IsPlaceholderVersion(version))
            version = ExeVersionStringField(dll, L"ProductVersion");
        if (IsVersionText(version) && !IsPlaceholderVersion(version)) return version;
    }
    return std::wstring();
}

// OpenBitFun has no executable version resource and is not Electron: the real
// product version (including preview suffixes such as "2.0.0-preview") lives in
// openbitfun-package.json next to openbitfun-desktop.exe.
static std::wstring OpenBitFunVersion(const std::wstring& dir) {
    std::wstring version = ReadJsonFirstString(JoinPath(dir, L"openbitfun-package.json"), L"version");
    if (IsVersionText(version) && !IsPlaceholderVersion(version)) return version;
    return std::wstring();
}

// ChatGPT desktop ships the release version in resources\owl-app.ini ([Owl] AppVersion).
// The Electron resources\app\package.json version matches it, but the executable's
// version resource is the bundled Chromium build (159.0.8154.113), so the INI must
// be preferred over the generic resource fallback.
static std::wstring OwlAppVersion(const std::wstring& dir) {
    std::wstring text;
    std::wstring path = JoinPath(dir, L"resources\\owl-app.ini");
    if (!FileExists(path) || !ReadTextFileUtf8(path, text)) return std::wstring();
    IniDocument doc;
    ParseIni(text, doc);
    const IniSection* section = doc.Find(L"Owl");
    if (!section) return std::wstring();
    const std::wstring* raw = section->Get(L"AppVersion");
    if (!raw) return std::wstring();
    std::wstring version = CleanVersionText(Trim(*raw));
    if (IsVersionText(version) && !IsPlaceholderVersion(version)) return version;
    return std::wstring();
}

std::wstring DetectCurrentVersion(const std::wstring& installDir, const std::wstring& exePath) {
    std::wstring dir = installDir.empty() ? ParentDir(exePath) : installDir;

    // 0) OpenCode Desktop 2.6+ Rune layout: opencode-cli.version (or DLL metadata).
    //    Checked before Electron package.json because an in-place upgrade keeps the
    //    old Electron files around.
    std::wstring runeVersion = RuneOpenCodeVersion(dir);
    if (!runeVersion.empty()) return runeVersion;

    // 0b) OpenBitFun: openbitfun-package.json carries the product version while
    //     the executable has no version resource.
    std::wstring openBitFunVersion = OpenBitFunVersion(dir);
    if (!openBitFunVersion.empty()) return openBitFunVersion;

    // 0c) ChatGPT desktop: resources\owl-app.ini [Owl] AppVersion is the release
    //     version (e.g. 26.1218.51550), not the Chromium exe version resource.
    std::wstring owlVersion = OwlAppVersion(dir);
    if (!owlVersion.empty()) return owlVersion;

    // 1) product.json of VS Code based forks: "appVersion" / "productVersion" is the
    //    product version, while package.json/product.json "version" is the bundled
    //    VS Code base version (e.g. Trae 3.6.13 vs base 1.107.1).
    std::wstring productJson = JoinPath(dir, L"resources\\app\\product.json");
    std::wstring productVersion = ReadJsonFirstString(productJson, L"appVersion");
    if (!IsVersionText(productVersion)) productVersion = ReadJsonFirstString(productJson, L"productVersion");
    if (IsVersionText(productVersion)) return productVersion;

    // 2) The executable's version resource: ProductVersion carries the product
    //    version for these installers (CodeBuddy 4.12.4 vs base 1.106.1), while a
    //    FileVersion with a pre-release suffix ("0.2.2-rc.5") is more precise.
    //    An Electron binary that kept its original resource (FileDescription
    //    "Electron" / OriginalFilename "electron.exe") was never stamped with the
    //    product version and reports the bundled Electron version instead
    //    (MoonBeam: 35.7.5), so its metadata is read from the app package.json.
    const std::wstring exeDescription = ExeVersionStringField(exePath, L"FileDescription");
    const std::wstring exeOriginalName = ExeVersionStringField(exePath, L"OriginalFilename");
    const bool untouchedElectronBinary =
        _wcsicmp(exeDescription.c_str(), L"Electron") == 0 ||
        _wcsicmp(exeOriginalName.c_str(), L"electron.exe") == 0;
    if (!untouchedElectronBinary) {
        std::wstring fileVersion = ExeVersionStringField(exePath, L"FileVersion");
        std::wstring exeProductVersion = ExeVersionStringField(exePath, L"ProductVersion");
        if (fileVersion.find(L'-') != std::wstring::npos && VersionHasNonZeroDigit(fileVersion) &&
            !IsPlaceholderVersion(fileVersion))
            return fileVersion;
        if (IsVersionText(exeProductVersion) && !IsPlaceholderVersion(exeProductVersion))
            return exeProductVersion;
        if (IsVersionText(fileVersion) && !IsPlaceholderVersion(fileVersion)) return fileVersion;
    }

    // 2b) Hermes Desktop (and similar stamp-based apps): the exe has no version
    //     resource and package.json is not packaged, but install-stamp.json records
    //     the product version (release) or the source repo stamp does (local build).
    std::wstring stampVersion = StampRecordedVersion(dir);
    if (!stampVersion.empty()) return stampVersion;

    // 3) Electron app metadata (package.json / app.asar) — last resort because forks
    //    store their bundled VS Code version there.
    PackageInfo info;
    if (InspectExtracted(dir, info) && !info.appVersion.empty() &&
        IsVersionText(info.appVersion))
        return info.appVersion;

    // 4) Formatted fixed file version.
    std::wstring fixedVersion = ExeFixedVersion(exePath);
    return VersionHasNonZeroDigit(fixedVersion) ? fixedVersion : std::wstring();
}

// ===========================================================================
// button derivation
// ===========================================================================
UpgradeButton DeriveUpgradeButton(const SoftwareRow& row, bool includeIgnored) {
    if (row.detectionFailed) return UpgradeButton::DetectFailed;
    if (row.ignored) return includeIgnored ? UpgradeButton::Restore : UpgradeButton::Ignored;
    switch (row.upgradeState) {
    case UpgradeState::Succeeded: return UpgradeButton::Completed;
    case UpgradeState::Failed: return UpgradeButton::Retry;
    case UpgradeState::Verifying:
    case UpgradeState::Downloading: return UpgradeButton::Progress;
    case UpgradeState::Extracting: return UpgradeButton::Installing;
    case UpgradeState::WaitingForClose: return UpgradeButton::Waiting;
    case UpgradeState::BackingUp:
    case UpgradeState::Applying:
    case UpgradeState::RunningUpdater: return UpgradeButton::Installing;
    case UpgradeState::Idle: break;
    }
    if (!row.canUpgrade) return UpgradeButton::Unavailable;
    if (row.version.latestStatus == VersionStatus::Known &&
        row.version.currentStatus == VersionStatus::Known &&
        CompareDisplayVersions(row.version.latest, row.version.current) <= 0)
        return UpgradeButton::UpToDate;
    return UpgradeButton::Upgrade;
}

SoftwareRowState DeriveSoftwareRowState(const SoftwareRow& row) {
    if (row.detectionFailed) return SoftwareRowState::DetectionFailed;
    if (row.ignored) return SoftwareRowState::Ignored;
    if (!row.canUpgrade) return SoftwareRowState::Unavailable;
    if (row.version.latestStatus == VersionStatus::Known &&
        row.version.currentStatus == VersionStatus::Known &&
        CompareDisplayVersions(row.version.latest, row.version.current) <= 0)
        return SoftwareRowState::UpToDate;
    return SoftwareRowState::Upgradable;
}

const wchar_t* SoftwareRowStateText(SoftwareRowState state) {
    switch (state) {
    case SoftwareRowState::DetectionFailed: return L"检测失败";
    case SoftwareRowState::Ignored: return L"已忽略";
    case SoftwareRowState::Unavailable: return L"未配置升级源";
    case SoftwareRowState::UpToDate: return L"已是最新";
    case SoftwareRowState::Upgradable: return L"可升级";
    }
    return L"可升级";
}

const wchar_t* SoftwareRowStateToken(SoftwareRowState state) {
    switch (state) {
    case SoftwareRowState::DetectionFailed: return L"detect-failed";
    case SoftwareRowState::Ignored: return L"ignored";
    case SoftwareRowState::Unavailable: return L"unavailable";
    case SoftwareRowState::UpToDate: return L"up-to-date";
    case SoftwareRowState::Upgradable: return L"upgrade";
    }
    return L"upgrade";
}

// Public wrapper: expands %ENV% references in configured paths / URLs.
std::wstring ExpandEnvVars(const std::wstring& text) {
    return ExpandEnvStrings(text);
}
