#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include <cstdint>
#include "util.h"
#include "sevenzip.h"
#include "cli7za.h"

// ===========================================================================
// Software detection / upgrade model.
//
// Every runtime state below is an enum so that a state can never be encoded as
// a loose string in the UI, the CLI or the tests.  String conversions exist only
// at the boundary (CLI output / INI files) and are explicit functions.
// ===========================================================================

enum class UpgradeState {
    Idle,          // 空闲
    Verifying,     // 校验中
    Downloading,   // 下载中
    Extracting,    // 解包中
    BackingUp,     // 备份中
    Applying,      // 应用中
    Succeeded,     // 成功
    Failed,        // 失败
};

// What the action cell of a list row shows.  Derived from UpgradeState plus the
// version comparison and the ignored flag, never stored directly in the model.
enum class UpgradeButton {
    Upgrade,       // “升级”
    Progress,      // 下载中：百分比 + 进度条
    Installing,    // 安装中（解包/备份/应用中）
    Retry,         // “重试”
    Completed,     // “升级完成”
    UpToDate,      // “已是最新”（禁用）
    Ignored,       // 已忽略
    Restore,       // “恢复”（显示已忽略项时）
    Detecting,     // 检测中（禁用）
    DetectFailed,  // 检测失败（“重试”）
    Unavailable,   // 未配置升级源（禁用）
};

enum class VersionStatus { Known, Unknown };

enum class DetectionStatus {
    Loading,        // 加载中
    Ready,          // 正常
    Empty,          // 空结果
    PartialFailure, // 部分失败
    TotalFailure,   // 整体失败
};

enum class ConfigLoadStatus {
    Defaults,       // 配置文件不存在，使用内置默认配置
    Loaded,         // 用户配置加载成功
    Fallback,       // 配置非法/部分非法，已回退到默认配置
};

enum class VersionSourceKind {
    Static,         // 固定下载地址，版本未知
    JsonApi,        // 版本接口返回 JSON（字段可配置）
    UrlRedirect,    // 下载地址重定向后从文件名/路径解析版本
    GitHubLatest,   // GitHub releases/latest 重定向到 tag，再拼下载地址
    WebDownloadLinks, // 版本页面（官网）内嵌下载链接，按链接模板取最高版本
};

// Machine tokens used by the CLI and tests (ASCII, stable).
const wchar_t* UpgradeStateToken(UpgradeState s);
const wchar_t* UpgradeStateText(UpgradeState s);
const wchar_t* UpgradeButtonToken(UpgradeButton b);
const wchar_t* UpgradeButtonText(UpgradeButton b);
const wchar_t* DetectionStatusToken(DetectionStatus s);
const wchar_t* DetectionStatusText(DetectionStatus s);
const wchar_t* ConfigLoadStatusToken(ConfigLoadStatus s);
const wchar_t* ConfigLoadStatusText(ConfigLoadStatus s);
const wchar_t* VersionSourceToken(VersionSourceKind s);
bool ParseVersionSourceKind(const std::wstring& token, VersionSourceKind& out);
bool IsActiveUpgradeState(UpgradeState s);   // 校验/下载/解包/备份/应用 进行中

// ---------------------------------------------------------------------------
// data model
// ---------------------------------------------------------------------------
struct VersionInfo {
    std::wstring current;
    VersionStatus currentStatus = VersionStatus::Unknown;
    std::wstring latest;
    VersionStatus latestStatus = VersionStatus::Unknown;
    std::wstring latestSource;   // 来源说明（接口/重定向/GitHub/未知原因）
};

// One software definition from the built-in catalogue or the user config file.
struct SoftwareConfigEntry {
    std::wstring id;
    std::wstring name;                         // 展示名；空时由检测路径识别
    std::vector<std::wstring> exePaths;        // 候选检测路径（默认安装优先，其次便携）
    std::wstring portableDir;                  // 便携目录覆盖；空 = 检测到的安装目录
    bool requireElectron = true;               // 是否要求 Electron 特征
    VersionSourceKind versionSource = VersionSourceKind::Static;
    std::wstring versionUrl;                   // JSON 接口 / 重定向探测 / GitHub releases 页面
    std::wstring jsonVersionField = L"version";
    std::wstring jsonUrlField;                 // 非空时从 JSON 中取下载地址
    std::wstring downloadUrl;                  // 固定地址（Static 时直接用）
    std::wstring tagPrefix;                    // GitHub tag 前缀，如 "v" / "kimi-code-desktop@"
    std::wstring assetTemplate;                // GitHub 资产名，可含 {version}
    std::wstring note;                         // 说明（配置注释）
};

struct DetectionConfig {
    std::vector<std::wstring> defaultRoots;    // 内置默认检测根目录
    std::vector<std::wstring> customRoots;     // 本次运行追加的检测根目录（不写入文件）
    bool discover = true;                      // 扫描根目录发现未列入目录的 Electron 软件
    bool includeBuiltinCatalog = true;         // 合并内置软件目录（catalog=0 时仅用 --config 条目）
    int schemaVersion = 0;                     // 可选配置结构版本（旧版文件自动迁移）
    std::vector<SoftwareConfigEntry> software;
    std::wstring configPath;                   // 显式 --config 路径；空 = 内置配置（exe 内）
    ConfigLoadStatus status = ConfigLoadStatus::Defaults;
    std::wstring message;                      // 加载提示/回退原因
};

struct SoftwareRow {
    std::wstring key;             // 唯一行键：<id>#<规范化 exe 路径>
    std::wstring id;              // 软件配置 id
    int configIndex = -1;
    std::wstring name;            // 展示名（含“（默认安装）/（便携目录）”后缀）
    std::wstring exePath;
    std::wstring installDir;      // 检测到的安装目录
    std::wstring portableDir;     // 升级目标目录
    VersionInfo version;
    bool ignored = false;
    UpgradeState upgradeState = UpgradeState::Idle;
    int progress = 0;
    UpgradeButton button = UpgradeButton::Upgrade;
    bool canUpgrade = true;
    bool detectionFailed = false;
    std::wstring error;           // 最近一次错误/检测失败原因
    std::wstring backupDir;       // 成功后记录的备份目录
    std::wstring downloadUrl;     // 本次解析出的下载地址
    bool tempCleaned = true;
    std::wstring lastTempFile;
};

struct DetectionSnapshot {
    DetectionStatus status = DetectionStatus::Loading;
    std::vector<SoftwareRow> rows;
    int successCount = 0;
    int failedCount = 0;
    int ignoredCount = 0;
    std::wstring message;                 // 顶部状态文案
    std::wstring configMessage;
    ConfigLoadStatus configStatus = ConfigLoadStatus::Defaults;
    std::wstring configPath;              // 空 = 内置配置
    DetectionConfig config;               // 产生本次结果的配置（升级时复用）
};

struct VersionFeedResult {
    bool ok = false;
    std::wstring latest;
    std::wstring downloadUrl;
    std::wstring tag;              // GitHub 完整 tag（含前缀）
    std::wstring source;           // 来源说明
    std::wstring error;
    bool transient = false;        // 临时故障（超时/连接中断/限流等），重试一次通常即可恢复
};

// Which button the action cell must render for a row (single source of truth for
// the UI and the CLI).  `includeIgnored` selects “恢复” instead of “已忽略”.
UpgradeButton DeriveUpgradeButton(const SoftwareRow& row, bool includeIgnored);

// 列表“升级状态”列的统一状态。GUI 文本与 CLI 字段都由它派生，保证同一行在任何
// 界面入口显示一致；当“当前版本”和“最新版本”的展示值相同时一定是 UpToDate。
enum class SoftwareRowState {
    DetectionFailed,
    Ignored,
    Unavailable,
    UpToDate,
    Upgradable,
};
SoftwareRowState DeriveSoftwareRowState(const SoftwareRow& row);
const wchar_t* SoftwareRowStateText(SoftwareRowState state);   // 中文展示
const wchar_t* SoftwareRowStateToken(SoftwareRowState state);  // CLI ASCII token

// ---------------------------------------------------------------------------
// configuration / catalog (single-file portable: no files are ever written)
// ---------------------------------------------------------------------------
// Expands %ENV% references in configurable paths / URLs.
std::wstring ExpandEnvVars(const std::wstring& text);

// Built-in catalogue (default detection roots + the known IDE/tools).  Compiled
// into the exe; it is always the default configuration.
DetectionConfig BuildDefaultConfig();

// Loads an optional INI config.  Empty or missing `path` yields the built-in
// configuration (Defaults) and never creates a file.  An invalid file yields
// Fallback with `message` describing the problem.
bool LoadDetectionConfig(const std::wstring& path, DetectionConfig& config, const LogFn& log);

// Ignore state is session-only (in memory) so that no file is left behind.
bool IsSoftwareIdIgnored(const std::vector<std::wstring>& ids, const std::wstring& id);

// ---------------------------------------------------------------------------
// detection + version resolution
// ---------------------------------------------------------------------------
struct DetectionStats {
    int successCount = 0;
    int failedCount = 0;
    int ignoredCount = 0;
};

// Scans configured paths and fills `rows`.  Ignored ids are skipped entirely
// (not scanned, no version lookup) unless `includeIgnored` is set.
// `resolveLatest=false` leaves latest versions Unknown (offline mode).
DetectionStatus DetectSoftware(const DetectionConfig& config,
                               const std::vector<std::wstring>& ignoredIds,
                               bool includeIgnored, bool resolveLatest,
                               std::vector<SoftwareRow>& rows, DetectionStats& stats,
                               const LogFn& log);

// Reads the current version of an installed application.
std::wstring DetectCurrentVersion(const std::wstring& installDir, const std::wstring& exePath);
// True when the directory looks like an Electron application payload.
bool LooksLikeElectronPayload(const std::wstring& dir);

// Resolves latest version / download URL from the configured source.
bool ResolveLatestVersion(const SoftwareConfigEntry& entry, VersionFeedResult& out, const LogFn& log);

// Version helpers (numeric dotted versions, pre-release aware).
int CompareVersions(const std::wstring& a, const std::wstring& b);
bool LooksLikeVersionToken(const std::wstring& text);
std::wstring ExtractVersionFromUrl(const std::wstring& url);
// "最新版本" 展示用：普通数字版本只显示前三位（如 4.12.4.43368774 -> 4.12.4），
// 带预发布/构建后缀的版本（如 0.2.2-rc.5）保持完整。
std::wstring FormatVersionDisplay(const std::wstring& version);
// 按“展示版本”（普通数字版本取前三位）比较：当界面显示的当前/最新版本相同时
// 不再提供升级（例如 5.11.3.0 vs 5.11.3.43806934 都显示 5.11.3）。
int CompareDisplayVersions(const std::wstring& a, const std::wstring& b);

// ===========================================================================
// upgrade pipeline
// ===========================================================================
// Machine-readable failure reason of an upgrade attempt (never a loose string).
enum class UpgradeErrorCode {
    None,
    Busy,                  // 已有升级任务
    InvalidState,          // 当前状态不可升级
    ExeMissing,            // 检测到的软件路径已不存在
    DownloadUrlMissing,    // 未配置下载地址
    DownloadUrlInvalid,    // 下载地址无效
    PortableDirMissing,    // 便携目录不存在
    PortableDirInvalid,    // 便携目录非法（磁盘根目录等）
    AppRunning,            // 软件正在运行
    EngineMissing,         // 解包引擎未就绪
    TempDirFailed,         // 临时目录创建失败
    DownloadCancelled,     // 下载被取消
    DownloadFailed,        // 下载失败（未进入解包）
    EmptyPackage,          // 下载结果为空
    ExtractFailed,         // 解包失败（便携目录未改动）
    ApplyFailed,           // 覆盖失败（保留备份可回滚）
    Cancelled,             // 用户取消
};
const wchar_t* UpgradeErrorCodeToken(UpgradeErrorCode code);

struct UpgradeRequest {
    SoftwareConfigEntry config;
    SoftwareRow row;
    bool backup = true;
    bool keepExtracted = false;   // 调试用；默认按既有策略清理
};

struct UpgradeResult {
    bool ok = false;
    UpgradeState state = UpgradeState::Idle;
    UpgradeErrorCode errorCode = UpgradeErrorCode::None;
    std::wstring error;
    std::vector<UpgradeState> trace;      // 实际经历的状态顺序（用于测试/日志）
    std::wstring tempFile;
    std::wstring extractDir;
    std::wstring backupDir;
    bool tempCleaned = true;
    std::wstring currentBefore;
    std::wstring currentAfter;
    DWORD downloadStatus = 0;
    uint64_t downloadedBytes = 0;
};

using UpgradeStateFn = std::function<void(UpgradeState state, int progress)>;
using UpgradeCancelFn = std::function<bool()>;

// Validates download URL, portable directory and current row state.
bool ValidateUpgradeRequest(const UpgradeRequest& req, std::wstring& error,
                            UpgradeErrorCode& errorCode);

// Runs the whole upgrade: 校验 → 下载 → 解包 → 备份 → 应用 → 刷新版本.
// Temporary files are always cleaned up on both success and failure.
UpgradeResult RunSoftwareUpgrade(const UpgradeRequest& req,
                                 SevenZipEngine* z7, Cli7zaEngine* zcli,
                                 const UpgradeStateFn& onState,
                                 const LogFn& log,
                                 const UpgradeCancelFn& cancelled);

// Unique temporary download file inside %TEMP%:
//   electron-builder-checked-update-<sanitized id>-<pid>-<tick>-<counter><ext>
std::wstring MakeUniqueTempFilePath(const std::wstring& id, const std::wstring& sourceUrlOrPath);
// The unique extraction directory used inside %TEMP%.
std::wstring MakeUniqueTempExtractDir(const std::wstring& id);
// Sanitizes an id/url fragment for use in file names (ASCII letters/digits/-/_).
std::wstring SanitizeNameForFile(const std::wstring& text);
bool IsSoftwareTempPath(const std::wstring& path);
