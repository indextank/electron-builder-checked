#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "softwarecli.h"
#include "software.h"
#include "package.h"
#include "resource.h"
#include "util.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

// ===========================================================================
// output helpers (KEY=VALUE lines, same convention as the existing CLI)
// ===========================================================================
namespace {

std::wstring SanitizeValue(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t c : text) {
        if (c == L'\r' || c == L'\n' || c == L'\t') out.push_back(L' ');
        else out.push_back(c);
    }
    // collapse repeated spaces
    std::wstring packed;
    bool prevSpace = false;
    for (wchar_t c : out) {
        bool isSpace = c == L' ';
        if (isSpace && prevSpace) continue;
        prevSpace = isSpace;
        packed.push_back(c);
    }
    return packed;
}

void Out(const std::wstring& key, const std::wstring& value) {
    CliOut(L"%ls=%ls", key.c_str(), SanitizeValue(value).c_str());
}

void Out(const std::wstring& key, int value) {
    CliOut(L"%ls=%d", key.c_str(), value);
}

void Out(const std::wstring& key, unsigned long long value) {
    CliOut(L"%ls=%llu", key.c_str(), value);
}

std::wstring JoinTokens(const std::vector<std::wstring>& items, const wchar_t* sep) {
    std::wstring out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) out += sep;
        out += items[i];
    }
    return out;
}

struct LogBuffer {
    std::vector<std::wstring> lines;
    LogFn Fn() {
        return [this](const std::wstring& s) { lines.push_back(s); };
    }
    void Flush() const {
        Out(L"LOG_COUNT", (int)lines.size());
        for (size_t i = 0; i < lines.size(); ++i)
            Out(L"LOG" + std::to_wstring(i), lines[i]);
    }
};

struct Options {
    std::wstring sub;
    std::wstring id;
    std::wstring secondId;     // optional second software id for concurrency checks
    std::wstring configPath;   // optional read-only INI (never created)
    std::wstring installer;    // resume from an already downloaded installer
    std::wstring proxySpec;    // explicit proxy: system | http://[user:pass@]host:port | socks5://...
    bool proxySpecified = false;
    int waitForCloseSeconds = 0;
    bool offline = false;
    bool noBackup = false;
    bool concurrencyCheck = false;
};

bool ParseOptions(int argc, wchar_t** argv, Options& opt) {
    for (int i = 4; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--config" && i + 1 < argc) opt.configPath = argv[++i];
        else if (a == L"--offline" || a == L"--no-latest") opt.offline = true;
        else if (a == L"--no-backup") opt.noBackup = true;
        else if (a == L"--concurrency-check") opt.concurrencyCheck = true;
        else if (a == L"--second" && i + 1 < argc) opt.secondId = argv[++i];
        else if (a == L"--installer" && i + 1 < argc) opt.installer = argv[++i];
        else if (a == L"--proxy") {
            if (i + 1 >= argc) {
                CliOut(L"ERROR=missing value for --proxy");
                return false;
            }
            opt.proxySpec = argv[++i];
            opt.proxySpecified = true;
        }
        else if (a == L"--wait-for-close" && i + 1 < argc) {
            int seconds = _wtoi(argv[++i]);
            opt.waitForCloseSeconds = seconds > 0 ? seconds : 0;
        } else if (a.rfind(L"--", 0) == 0) {
            CliOut(L"ERROR=unknown option: %ls", a.c_str());
            return false;
        } else if (opt.id.empty()) {
            opt.id = a;
        }
    }
    return true;
}

std::wstring FindEntryDownloadUrl(const SoftwareConfigEntry& entry) {
    return entry.downloadUrl;
}

const SoftwareConfigEntry* FindConfigEntry(const DetectionConfig& cfg, const std::wstring& id) {
    for (const auto& e : cfg.software) {
        if (_wcsicmp(e.id.c_str(), id.c_str()) == 0) return &e;
    }
    return nullptr;
}

void PrintSnapshot(const DetectionSnapshot& snap, bool showIgnored) {
    // Empty CONFIG_PATH means the built-in catalogue (single-file portable build).
    Out(L"CONFIG_PATH", snap.configPath);
    Out(L"CONFIG_STATUS", ConfigLoadStatusToken(snap.configStatus));
    Out(L"CONFIG_STATUS_TEXT", ConfigLoadStatusText(snap.configStatus));
    Out(L"CONFIG_MESSAGE", snap.configMessage);
    Out(L"DETECT_STATUS", DetectionStatusToken(snap.status));
    Out(L"COUNT", (int)snap.rows.size());
    Out(L"SUCCESS_COUNT", snap.successCount);
    Out(L"FAILED_COUNT", snap.failedCount);
    Out(L"IGNORED_COUNT", snap.ignoredCount);
    Out(L"ROW_COUNT", (int)snap.rows.size());
    int index = 0;
    for (const auto& row : snap.rows) {
        std::wstring p = L"ROW" + std::to_wstring(index++);
        Out(p + L"_ID", row.id);
        Out(p + L"_NAME", row.name);
        Out(p + L"_EXE", row.exePath);
        Out(p + L"_INSTALL_DIR", row.installDir);
        Out(p + L"_PORTABLE_DIR", row.portableDir);
        UpgradeMechanism mechanism = UpgradeMechanism::FileCopy;
        if (row.configIndex >= 0 && (size_t)row.configIndex < snap.config.software.size())
            mechanism = snap.config.software[(size_t)row.configIndex].mechanism;
        Out(p + L"_MECHANISM", UpgradeMechanismToken(mechanism));
        Out(p + L"_CURRENT", row.version.currentStatus == VersionStatus::Known
                                  ? FormatVersionDisplay(row.version.current)
                                  : row.version.current);
        Out(p + L"_CURRENT_STATE",
            row.version.currentStatus == VersionStatus::Known ? L"known" : L"unknown");
        Out(p + L"_LATEST", row.version.latestStatus == VersionStatus::Known
                                ? FormatVersionDisplay(row.version.latest)
                                : row.version.latest);
        Out(p + L"_LATEST_STATE",
            row.version.latestStatus == VersionStatus::Known ? L"known" : L"unknown");
        Out(p + L"_LATEST_SOURCE", row.version.latestSource);
        const SoftwareConfigEntry* sourceEntry = FindConfigEntry(snap.config, row.id);
        Out(p + L"_SOURCE", sourceEntry ? VersionSourceToken(sourceEntry->versionSource) : L"");
        Out(p + L"_STATE", UpgradeStateToken(row.upgradeState));
        Out(p + L"_STATUS", SoftwareRowStateToken(DeriveSoftwareRowState(row)));
        Out(p + L"_BUTTON", UpgradeButtonToken(DeriveUpgradeButton(row, showIgnored)));
        Out(p + L"_IGNORED", row.ignored ? 1 : 0);
        Out(p + L"_DETECT_FAILED", row.detectionFailed ? 1 : 0);
        Out(p + L"_CAN_UPGRADE", row.canUpgrade ? 1 : 0);
        Out(p + L"_DOWNLOAD_URL", row.downloadUrl);
        Out(p + L"_ERROR", row.error);
    }
}

bool DetectForCli(const DetectionConfig& cfg, bool includeIgnored, bool resolveLatest,
                  DetectionSnapshot& snap, const LogFn& log) {
    // Ignore state is session-only, so a CLI invocation always starts empty.
    std::vector<std::wstring> ignored;
    snap = DetectionSnapshot();
    snap.config = cfg;
    snap.configPath = cfg.configPath;
    snap.configStatus = cfg.status;
    snap.configMessage = cfg.message;
    DetectionStats stats;
    snap.status = DetectSoftware(cfg, ignored, includeIgnored, resolveLatest, snap.rows, stats, log);
    snap.successCount = stats.successCount;
    snap.failedCount = stats.failedCount;
    snap.ignoredCount = stats.ignoredCount;
    return true;
}

struct EffectiveProxy {
    HttpProxyConfig config;
    const wchar_t* source = L"system";
};

EffectiveProxy ResolveCliProxy(const DetectionConfig& cfg, bool cliProxySet,
                               const HttpProxyConfig& cliProxy) {
    EffectiveProxy effective;
    if (cliProxySet) {
        effective.config = cliProxy;
        effective.source = L"cli";
    } else if (cfg.proxyConfigured) {
        effective.config = cfg.proxy;
        effective.source = L"config";
    }
    return effective;
}

void ApplyCliProxy(const EffectiveProxy& effective, const LogFn& log) {
    HttpSetProxyConfig(effective.config);
    if (!log) return;
    std::wstring sourceText = L"（默认）";
    if (_wcsicmp(effective.source, L"cli") == 0) sourceText = L"（命令行 --proxy）";
    else if (_wcsicmp(effective.source, L"config") == 0) sourceText = L"（配置文件 [proxy]）";
    log(L"网络代理: " + HttpProxyDescribe(effective.config) + sourceText);
}

void PrintProxyFields(const EffectiveProxy& effective) {
    Out(L"PROXY_MODE", HttpProxyModeToken(effective.config.mode));
    Out(L"PROXY_SERVER", HttpProxyEndpoint(effective.config));
    Out(L"PROXY_SOURCE", effective.source);
}

}  // namespace

// ===========================================================================
// entry point
// ===========================================================================
int RunSoftwareCliCommand(int argc, wchar_t** argv) {
    if (argc < 4) {
        CliOut(L"software <list|upgrade> [options]");
        CliOut(L"  list [--config <ini>] [--offline] [--proxy system|http://[user:pass@]host:port|socks5://[user:pass@]host:port]");
        CliOut(L"  upgrade <id> [--config <ini>] [--no-backup] [--concurrency-check] [--second <id>] [--offline]");
        CliOut(L"           [--proxy system|http://[user:pass@]host:port|socks5://[user:pass@]host:port]");
        CliOut(L"           [--installer <exe>]      reuse an already downloaded installer (retry without download)");
        CliOut(L"           [--wait-for-close <sec>] wait for the running app to exit, then continue installing");
        CliOut(L"");
        CliOut(L"The build is single-file portable: the built-in catalogue is compiled into the exe.");
        CliOut(L"--config reads an external INI file but never creates or modifies files.");
        CliOut(L"A failed upgrade keeps the downloaded installer in %TEMP%; pass it back via --installer to resume.");
        return 2;
    }

    Options opt;
    opt.sub = argv[3];
    if (!ParseOptions(argc, argv, opt)) return 2;
    HttpProxyConfig cliProxy;
    bool cliProxySet = false;
    if (opt.proxySpecified) {
        std::wstring proxyError;
        if (!HttpParseProxySpec(opt.proxySpec, cliProxy, proxyError)) {
            CliOut(L"OK=0");
            Out(L"ERROR", L"--proxy 无效: " + proxyError);
            return 2;
        }
        cliProxySet = true;
    }

    LogBuffer logBuffer;
    LogFn log = logBuffer.Fn();

    if (opt.sub == L"list" || opt.sub == L"detect") {
        DetectionConfig cfg;
        LoadDetectionConfig(opt.configPath, cfg, log);
        EffectiveProxy effectiveProxy = ResolveCliProxy(cfg, cliProxySet, cliProxy);
        ApplyCliProxy(effectiveProxy, log);
        DetectionSnapshot snap;
        DetectForCli(cfg, false, !opt.offline, snap, log);
        CliOut(L"OK=1");
        Out(L"COMMAND", L"list");
        PrintProxyFields(effectiveProxy);
        PrintSnapshot(snap, false);
        logBuffer.Flush();
        return 0;
    }

    if (opt.sub == L"upgrade") {
        if (opt.id.empty()) {
            CliOut(L"OK=0");
            Out(L"ERROR", L"缺少软件 id");
            return 2;
        }
        DetectionConfig cfg;
        LoadDetectionConfig(opt.configPath, cfg, log);
        EffectiveProxy effectiveProxy = ResolveCliProxy(cfg, cliProxySet, cliProxy);
        ApplyCliProxy(effectiveProxy, log);
        DetectionSnapshot snap;
        DetectForCli(cfg, false, false, snap, log);   // local scan only; feed resolved during upgrade
        const SoftwareRow* found = nullptr;
        for (const auto& row : snap.rows) {
            if (_wcsicmp(row.id.c_str(), opt.id.c_str()) == 0 && !row.ignored && !row.detectionFailed) {
                found = &row;
                break;
            }
        }
        if (!found) {
            CliOut(L"OK=0");
            Out(L"COMMAND", L"upgrade");
            Out(L"ID", opt.id);
            Out(L"ERROR", L"未检测到可升级的软件（未安装或检测失败）");
            PrintSnapshot(snap, false);
            logBuffer.Flush();
            return 4;
        }
        SoftwareRow row = *found;
        const SoftwareConfigEntry* entry = FindConfigEntry(cfg, row.id);
        SoftwareConfigEntry synthetic;
        if (!entry) {
            synthetic.id = row.id;
            synthetic.name = row.name;
            synthetic.exePaths = { row.exePath };
            synthetic.portableDir = row.portableDir;
            synthetic.versionSource = VersionSourceKind::Static;
            synthetic.downloadUrl = row.downloadUrl;
            entry = &synthetic;
        }

        // Resolve the download source before upgrading unless the config is static.
        row.downloadUrl = ExpandEnvVars(FindEntryDownloadUrl(*entry));
        if (entry->mechanism == UpgradeMechanism::FileCopy && !opt.offline &&
            entry->versionSource != VersionSourceKind::Static) {
            VersionFeedResult feed;
            if (ResolveLatestVersion(*entry, feed, log) && !feed.downloadUrl.empty())
                row.downloadUrl = feed.downloadUrl;
        }

        UpgradeRequest req;
        req.config = *entry;
        req.row = row;
        req.backup = !opt.noBackup;
        req.cachedInstaller = opt.installer;
        req.waitForCloseSeconds = opt.waitForCloseSeconds;

        SevenZipEngine z7;
        // The official-updater path downloads and unpacks nothing, so it must not
        // depend on the 7z engine at all.
        if (entry->mechanism == UpgradeMechanism::FileCopy) {
            std::wstring engineError;
            std::wstring dllPath = EnsureEngineFile(IDR_7ZDLL, L"7z.dll", engineError);
            if (dllPath.empty() || !z7.Load(dllPath, engineError)) {
                CliOut(L"OK=0");
                Out(L"ERROR", L"7z.dll 解包引擎加载失败: " + engineError);
                return 3;
            }
        }

        UpgradeResult result;
        std::wstring secondStart = L"not-tested";
        if (opt.concurrencyCheck) {
            std::atomic<bool> paused{ false };
            std::atomic<bool> release{ false };
            std::thread first([&]() {
                auto onState = [&](UpgradeState state, int) {
                    if (state == UpgradeState::Downloading && !paused.exchange(true)) {
                        while (!release.load()) Sleep(5);
                    }
                };
                result = RunSoftwareUpgrade(req, &z7, nullptr, onState, [](const std::wstring&) {},
                                            nullptr);
            });
            for (int i = 0; i < 400 && !paused.load(); ++i) Sleep(5);
            if (!opt.secondId.empty() && _wcsicmp(opt.secondId.c_str(), opt.id.c_str()) != 0) {
                // Different software may upgrade concurrently: only the same row is
                // guarded, so this second request must be accepted and complete.
                const SoftwareRow* other = nullptr;
                for (const auto& candidate : snap.rows) {
                    if (_wcsicmp(candidate.id.c_str(), opt.secondId.c_str()) == 0 &&
                        !candidate.ignored && !candidate.detectionFailed) {
                        other = &candidate;
                        break;
                    }
                }
                if (!other) {
                    secondStart = L"missing-second";
                } else {
                    UpgradeRequest otherReq;
                    otherReq.row = *other;
                    otherReq.backup = !opt.noBackup;
                    const SoftwareConfigEntry* otherEntry = FindConfigEntry(cfg, other->id);
                    SoftwareConfigEntry otherSynthetic;
                    if (!otherEntry) {
                        otherSynthetic.id = other->id;
                        otherSynthetic.name = other->name;
                        otherSynthetic.exePaths = { other->exePath };
                        otherSynthetic.portableDir = other->portableDir;
                        otherSynthetic.versionSource = VersionSourceKind::Static;
                        otherSynthetic.downloadUrl = other->downloadUrl;
                        otherEntry = &otherSynthetic;
                    }
                    otherReq.config = *otherEntry;
                    otherReq.row.downloadUrl = ExpandEnvVars(FindEntryDownloadUrl(*otherEntry));
                    if (!opt.offline && otherEntry->versionSource != VersionSourceKind::Static) {
                        VersionFeedResult otherFeed;
                        if (ResolveLatestVersion(*otherEntry, otherFeed, log) &&
                            !otherFeed.downloadUrl.empty())
                            otherReq.row.downloadUrl = otherFeed.downloadUrl;
                    }
                    UpgradeResult second = RunSoftwareUpgrade(otherReq, &z7, nullptr, nullptr,
                                                              nullptr, nullptr);
                    secondStart = second.ok
                                      ? L"allowed"
                                      : (second.error.find(L"正在进行") != std::wstring::npos
                                             ? L"blocked"
                                             : L"rejected: " + second.error);
                }
            } else {
                UpgradeResult second = RunSoftwareUpgrade(req, &z7, nullptr, nullptr, nullptr, nullptr);
                secondStart = second.ok ? L"allowed"
                                        : (second.error.find(L"正在进行") != std::wstring::npos
                                               ? L"blocked"
                                               : L"rejected: " + second.error);
            }
            release.store(true);
            first.join();
        } else {
            result = RunSoftwareUpgrade(req, &z7, nullptr, [](UpgradeState, int) {}, log, nullptr);
        }

        // re-read the current version from the portable directory for the report
        std::wstring after = result.currentAfter;
        if (after.empty()) after = DetectCurrentVersion(row.portableDir, row.exePath);

        CliOut(result.ok ? L"OK=1" : L"OK=0");
        Out(L"COMMAND", L"upgrade");
        Out(L"ID", row.id);
        std::vector<std::wstring> tokens;
        for (auto s : result.trace) tokens.push_back(UpgradeStateToken(s));
        Out(L"STAGES", JoinTokens(tokens, L","));
        Out(L"FINAL_STATE", UpgradeStateToken(result.state));
        Out(L"ERROR_CODE", UpgradeErrorCodeToken(result.errorCode));
        Out(L"ERROR", result.error);
        Out(L"CURRENT_BEFORE", result.currentBefore.empty() ? row.version.current : result.currentBefore);
        Out(L"CURRENT_AFTER", after);
        Out(L"TEMP_FILE", result.tempFile);
        Out(L"EXTRACT_DIR", result.extractDir);
        Out(L"TEMP_EXISTS", FileExists(result.tempFile) ? 1 : 0);
        Out(L"EXTRACT_EXISTS", DirExists(result.extractDir) ? 1 : 0);
        Out(L"TEMP_CLEANED", result.tempCleaned ? 1 : 0);
        Out(L"REUSED_DOWNLOAD", result.reusedDownload ? 1 : 0);
        Out(L"WAITING_FOR_CLOSE", result.waitingForClose ? 1 : 0);
        Out(L"INSTALLER_KEPT", result.installerKept ? 1 : 0);
        Out(L"DOWNLOAD_URL", result.downloadUrl);
        PrintProxyFields(effectiveProxy);
        Out(L"MECHANISM", UpgradeMechanismToken(entry->mechanism));
        Out(L"UPDATER_EXE", result.updaterExe);
        Out(L"UPDATER_EXIT", result.updaterExitCode);
        Out(L"BACKUP_DIR", result.backupDir);
        Out(L"DOWNLOAD_STATUS", (int)result.downloadStatus);
        Out(L"DOWNLOADED_BYTES", (unsigned long long)result.downloadedBytes);
        Out(L"PORTABLE_DIR", row.portableDir);
        Out(L"SECOND_START", secondStart);
        logBuffer.Flush();
        return result.ok ? 0 : 5;
    }

    CliOut(L"OK=0");
    Out(L"ERROR", L"未知 software 子命令: " + opt.sub);
    return 2;
}
