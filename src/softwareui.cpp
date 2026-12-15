#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "softwareui.h"
#include "software.h"
#include "package.h"
#include "resource.h"
#include "util.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwctype>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")

// ===========================================================================
// state
// ===========================================================================
namespace {

const wchar_t* kSoftwarePanelClass = L"EbcSoftwarePanel";
const int kColumnCount = 5;

HWND g_win = nullptr;
HWND g_list = nullptr;
HWND g_status = nullptr;
HWND g_detail = nullptr;
HWND g_logView = nullptr;
HWND g_progress = nullptr;
HWND g_hint = nullptr;
HWND g_btnRefresh = nullptr;
HWND g_btnPaths = nullptr;
HWND g_btnProxy = nullptr;          // 代理设置对话框（界面设置仅本次运行有效）
HWND g_chkShowIgnored = nullptr;
HWND g_chkAutoBackup = nullptr;   // 自动备份老版本（默认不勾选=直接覆盖不备份）
HFONT g_font = nullptr;
HINSTANCE g_inst = nullptr;
bool g_classRegistered = false;
bool g_panelStarted = false;

DetectionConfig g_config;
std::vector<std::wstring> g_ignored;
std::vector<SoftwareRow> g_rows;
DetectionStatus g_detectStatus = DetectionStatus::Loading;
std::wstring g_message;
std::wstring g_configMessage;
ConfigLoadStatus g_configStatus = ConfigLoadStatus::Defaults;
std::wstring g_configPath;                       // empty = built-in catalogue (no file)
// Explicit proxy chosen in the UI for this run only.  It overrides both the
// read-only --config [proxy] section and the Windows system proxy.
bool g_proxyOverrideActive = false;
HttpProxyConfig g_proxyOverrideConfig;
std::vector<std::wstring> g_sessionRoots;        // session-only custom detection roots
int g_sessionRecursive = -1;                     // -1 = follow the configuration, else 0/1

std::atomic<bool> g_detecting{ false };
std::atomic<int> g_activeUpgrades{ 0 };
std::atomic<bool> g_cancelUpgrade{ false };
std::wstring g_upgradeRowKey;
int g_selected = -1;

struct UpgradeStateMsg {
    std::wstring key;
    UpgradeState state = UpgradeState::Idle;
    int progress = 0;
};

struct UpgradeDoneMsg {
    std::wstring key;
    UpgradeResult result;
};

struct UpgradeThreadArg {
    UpgradeRequest req;
    HWND win = nullptr;
};

struct DetectThreadArg {
    std::wstring configPath;
    bool showIgnored = false;
    std::vector<std::wstring> ignored;      // session-only ignore list
    std::vector<std::wstring> customRoots;  // session-only detection roots
    int recursiveRoots = -1;                // -1 = keep the configuration's setting
    bool proxyOverrideActive = false;       // explicit UI proxy (session only)
    HttpProxyConfig proxyOverrideConfig;
    HWND win = nullptr;
};

// ===========================================================================
// small helpers
// ===========================================================================
void SetStatusOk(const std::wstring& text);
void SetStatusError(const std::wstring& text);

std::wstring GetTextOf(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s((size_t)n + 1, L'\0');
    GetWindowTextW(h, &s[0], n + 1);
    s.resize((size_t)n);
    return s;
}

void SetTextOf(HWND h, const std::wstring& text) {
    SetWindowTextW(h, text.c_str());
}

void SetHintVisible(bool visible, const std::wstring& text = std::wstring()) {
    if (!g_hint) return;
    if (!text.empty()) SetTextOf(g_hint, text);
    ShowWindow(g_hint, visible ? SW_SHOW : SW_HIDE);
    if (visible) InvalidateRect(g_hint, nullptr, TRUE);
}

bool ShowIgnoredChecked() {
    return g_chkShowIgnored && SendMessageW(g_chkShowIgnored, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void AppendLog(const std::wstring& line) {
    if (!g_logView) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t stamp[32];
    _snwprintf_s(stamp, _countof(stamp), _TRUNCATE, L"[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
    std::wstring text = std::wstring(stamp) + line + L"\r\n";
    int len = GetWindowTextLengthW(g_logView);
    SendMessageW(g_logView, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    SendMessageW(g_logView, EM_REPLACESEL, FALSE, (LPARAM)text.c_str());
    SendMessageW(g_logView, EM_SCROLLCARET, 0, 0);
}

void SetStatus(const std::wstring& text) {
    if (g_status) SetTextOf(g_status, text);
}

void SetDetail(const std::wstring& text) {
    if (g_detail) SetTextOf(g_detail, text);
}

std::wstring ShortError(const std::wstring& error, size_t limit = 60);

std::wstring RowStateText(const SoftwareRow& row) {
    // The failure reason is shown in the detail line / log so the column stays clean.
    if (row.detectionFailed) return L"检测失败";
    if (row.ignored) return L"已忽略";
    switch (row.upgradeState) {
    case UpgradeState::Verifying: return L"校验中";
    case UpgradeState::Downloading:
        return L"下载中 " + std::to_wstring(row.progress) + L"%";
    case UpgradeState::Extracting: return L"解包中";
    case UpgradeState::WaitingForClose: return L"等待关闭软件";
    case UpgradeState::BackingUp: return L"备份中";
    case UpgradeState::Applying: return L"应用中";
    case UpgradeState::RunningUpdater: return L"运行官方更新器";
    case UpgradeState::Succeeded: return L"升级完成";
    case UpgradeState::Failed: return L"失败";
    case UpgradeState::Idle: break;
    }
    // Same derivation as the CLI, so both surfaces always agree.
    return SoftwareRowStateText(DeriveSoftwareRowState(row));
}

std::wstring ShortError(const std::wstring& error, size_t limit) {
    std::wstring text = error;
    for (auto& c : text) if (c == L'\r' || c == L'\n') c = L' ';
    if (text.size() > limit) text = text.substr(0, limit) + L"…";
    return text;
}

std::wstring CurrentVersionText(const SoftwareRow& row) {
    if (row.detectionFailed) return L"—";
    // 展示用：普通数字版本只显示前三位；带预发布/构建后缀的版本保持完整。
    return row.version.currentStatus == VersionStatus::Known ? FormatVersionDisplay(row.version.current)
                                                             : L"未知";
}

std::wstring LatestVersionText(const SoftwareRow& row) {
    if (row.detectionFailed || row.ignored) return L"—";
    return row.version.latestStatus == VersionStatus::Known ? FormatVersionDisplay(row.version.latest)
                                                           : L"未知";
}

// ===========================================================================
// list view
// ===========================================================================
void UpdateRowItem(int index) {
    if (!g_list || index < 0 || index >= (int)g_rows.size()) return;
    const SoftwareRow& row = g_rows[(size_t)index];
    std::wstring current = CurrentVersionText(row);
    std::wstring latest = LatestVersionText(row);
    std::wstring state = RowStateText(row);
    ListView_SetItemText(g_list, index, 1, const_cast<wchar_t*>(current.c_str()));
    ListView_SetItemText(g_list, index, 2, const_cast<wchar_t*>(latest.c_str()));
    ListView_SetItemText(g_list, index, 3, const_cast<wchar_t*>(state.c_str()));
    RECT rc;
    if (ListView_GetItemRect(g_list, index, &rc, LVIR_BOUNDS)) InvalidateRect(g_list, &rc, FALSE);
}

// Recomputes the name column so the table always fits the visible client area:
// no horizontal scrollbar at the default window size, and the name column keeps
// filling the remaining width when the window is resized.
void UpdateListColumns() {
    if (!g_list) return;
    const int fixedWidth = 120 + 120 + 210 + 250;  // 当前/最新版本 + 升级状态 + 操作
    int nameWidth = 200;
    for (int attempt = 0; attempt < 3; ++attempt) {
        RECT lr{};
        GetClientRect(g_list, &lr);
        int candidate = lr.right - 4 - fixedWidth;
        if (candidate < 200) candidate = 200;
        if (ListView_GetColumnWidth(g_list, 0) == candidate && attempt > 0) break;
        ListView_SetColumnWidth(g_list, 0, candidate);
        nameWidth = candidate;

        SCROLLINFO hsi{};
        hsi.cbSize = sizeof(hsi);
        hsi.fMask = SIF_RANGE | SIF_PAGE;
        if (GetScrollInfo(g_list, SB_HORZ, &hsi) && hsi.nPage > 0 && hsi.nMax >= (int)hsi.nPage) {
            int overflow = (hsi.nMax - (int)hsi.nPage) + 1;
            if (overflow > 0 && overflow < 100) {
                int shrunk = candidate - overflow - 2;
                if (shrunk >= 200) {
                    ListView_SetColumnWidth(g_list, 0, shrunk);
                    nameWidth = shrunk;
                }
            }
        }
    }
    // A stale horizontal scroll offset (left over from a wider layout) makes the
    // rows look empty until the tab is switched; reset it when it is no longer needed.
    SCROLLINFO now{};
    now.cbSize = sizeof(now);
    now.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    if (GetScrollInfo(g_list, SB_HORZ, &now) && now.nPage > 0 && now.nMax < (int)now.nPage && now.nPos != 0)
        SendMessageW(g_list, WM_HSCROLL, MAKEWPARAM(SB_LEFT, 0), 0);
    InvalidateRect(g_list, nullptr, TRUE);
}

void RebuildList() {
    if (!g_list) return;
    SendMessageW(g_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_list);
    for (int i = 0; i < (int)g_rows.size(); ++i) {
        const SoftwareRow& row = g_rows[(size_t)i];
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = const_cast<wchar_t*>(row.name.c_str());
        int index = (int)SendMessageW(g_list, LVM_INSERTITEMW, 0, (LPARAM)&item);
        if (index >= 0) UpdateRowItem(index);
    }
    SendMessageW(g_list, WM_SETREDRAW, TRUE, 0);
    UpdateListColumns();          // vertical scrollbar may have appeared with the rows
    InvalidateRect(g_list, nullptr, TRUE);
    g_selected = -1;
    SetDetail(std::wstring());
}

void SetProgressMode(bool marquee, int percent) {
    if (!g_progress) return;
    if (marquee) {
        SendMessageW(g_progress, PBM_SETMARQUEE, TRUE, 30);
    } else {
        SendMessageW(g_progress, PBM_SETMARQUEE, FALSE, 0);
        SendMessageW(g_progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
        SendMessageW(g_progress, PBM_SETPOS, (WPARAM)std::max(0, std::min(100, percent)), 0);
    }
}

HttpProxyConfig EffectiveProxyConfig() {
    if (g_proxyOverrideActive) return g_proxyOverrideConfig;
    if (g_config.proxyConfigured) return g_config.proxy;
    return HttpProxyConfig();
}

void UpdateToolbar() {
    bool busy = g_detecting.load() || g_activeUpgrades.load() > 0;
    if (g_btnRefresh) EnableWindow(g_btnRefresh, !busy);
    if (g_btnPaths) EnableWindow(g_btnPaths, !busy);
    if (g_btnProxy) EnableWindow(g_btnProxy, !busy);
    if (g_chkShowIgnored) EnableWindow(g_chkShowIgnored, !busy);
    if (g_chkAutoBackup) EnableWindow(g_chkAutoBackup, !busy);
}

void ApplyDetectionStatusToUi() {
    if (!g_status) return;
    int upgradable = 0;
    for (const auto& row : g_rows) {
        if (DeriveUpgradeButton(row, ShowIgnoredChecked()) == UpgradeButton::Upgrade) ++upgradable;
    }
    std::wstring status;
    switch (g_detectStatus) {
    case DetectionStatus::Loading:
        status = L"正在检测已安装软件...";
        break;
    case DetectionStatus::Ready:
        status = L"检测完成：共 " + std::to_wstring(g_rows.size()) + L" 项，" +
                 std::to_wstring(upgradable) + L" 项可升级。";
        break;
    case DetectionStatus::Empty:
        status = L"空结果：未检测到已安装的软件。可点击“自定义检测路径”添加扫描目录。";
        break;
    case DetectionStatus::PartialFailure: {
        int failed = 0;
        for (const auto& row : g_rows) if (row.detectionFailed) ++failed;
        status = L"部分失败：" + std::to_wstring(failed) + L" 项检测失败，失败行可点击“重试检测”；其余 " +
                 std::to_wstring(g_rows.size() - failed) + L" 项可用。";
        break;
    }
    case DetectionStatus::TotalFailure:
        status = L"整体失败：所有软件检测失败，请检查配置或点击“重新检测”。";
        break;
    }
    if (!g_configMessage.empty() && g_configStatus == ConfigLoadStatus::Fallback)
        status += L"（配置已回退到默认值）";
    SetStatus(status);

    switch (g_detectStatus) {
    case DetectionStatus::Loading:
        SetHintVisible(true, L"正在检测已安装软件，请稍候…");
        break;
    case DetectionStatus::Empty:
        SetHintVisible(true, L"未检测到已安装的软件\r\n可点击“自定义检测路径”添加扫描目录");
        break;
    case DetectionStatus::TotalFailure:
        SetHintVisible(true, L"检测整体失败\r\n请检查配置或点击“重新检测”");
        break;
    default:
        SetHintVisible(false);
        break;
    }
}

// ===========================================================================
// row actions
// ===========================================================================
bool GetActionCellRect(int index, RECT& rc) {
    if (!g_list) return false;
    rc = RECT{};
    if (ListView_GetSubItemRect(g_list, index, 4, LVIR_BOUNDS, &rc)) return true;
    RECT item{};
    if (!ListView_GetItemRect(g_list, index, &item, LVIR_BOUNDS)) return false;
    rc = item;
    rc.left = item.right - 230;
    return true;
}

void DrawButton(HDC hdc, const RECT& rc, const std::wstring& text, bool enabled,
                COLORREF fillNormal = RGB(243, 243, 243),
                COLORREF borderNormal = RGB(140, 140, 140)) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    HBRUSH fill = CreateSolidBrush(enabled ? fillNormal : RGB(248, 248, 248));
    FillRect(hdc, &rc, fill);
    DeleteObject(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, enabled ? borderNormal : RGB(205, 205, 205));
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, rc.left, rc.top, rc.right, rc.bottom);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(pen);
    int oldMode = SetBkMode(hdc, TRANSPARENT);
    COLORREF oldColor = SetTextColor(hdc, enabled ? RGB(25, 25, 25) : RGB(165, 165, 165));
    RECT textRect = rc;
    DrawTextW(hdc, text.c_str(), (int)text.size(), &textRect,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SetTextColor(hdc, oldColor);
    SetBkMode(hdc, oldMode);
}

void DrawActionCell(HDC hdc, int index) {
    RECT cell;
    if (!GetActionCellRect(index, cell)) return;
    const SoftwareRow& row = g_rows[(size_t)index];
    UpgradeButton button = DeriveUpgradeButton(row, ShowIgnoredChecked());
    // Only this row's own upgrade state (or an active detection pass) disables its
    // action buttons; another row's running upgrade must not block this one.
    bool busy = g_detecting.load() || IsActiveUpgradeState(row.upgradeState);

    RECT primary = cell;
    primary.left += 6;
    primary.right = cell.right - 84;
    primary.top += 4;
    primary.bottom -= 4;
    RECT secondary = cell;
    secondary.left = cell.right - 78;
    secondary.right -= 6;
    secondary.top += 4;
    secondary.bottom -= 4;

    switch (button) {
    case UpgradeButton::Progress:
    case UpgradeButton::Installing: {
        int pct = std::max(0, std::min(100, row.progress));
        HBRUSH back = CreateSolidBrush(RGB(230, 230, 230));
        FillRect(hdc, &primary, back);
        DeleteObject(back);
        if (pct > 0) {
            RECT fill = primary;
            fill.right = primary.left + (primary.right - primary.left) * pct / 100;
            HBRUSH fg = CreateSolidBrush(RGB(0, 120, 215));
            FillRect(hdc, &fill, fg);
            DeleteObject(fg);
        }
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(160, 160, 160));
        HGDIOBJ oldPen = SelectObject(hdc, pen);
        HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Rectangle(hdc, primary.left, primary.top, primary.right, primary.bottom);
        SelectObject(hdc, oldBrush);
        SelectObject(hdc, oldPen);
        DeleteObject(pen);
        std::wstring text = button == UpgradeButton::Installing
                                ? (pct > 0 ? L"安装中 " + std::to_wstring(pct) + L"%" : L"安装中")
                                : std::to_wstring(pct) + L"%";
        int oldMode = SetBkMode(hdc, TRANSPARENT);
        COLORREF oldColor = SetTextColor(hdc, RGB(20, 20, 20));
        RECT textRect = primary;
        DrawTextW(hdc, text.c_str(), (int)text.size(), &textRect,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SetTextColor(hdc, oldColor);
        SetBkMode(hdc, oldMode);
        DrawButton(hdc, secondary, L"忽略", false);
        break;
    }
    case UpgradeButton::Waiting: {
        // Waiting for the user to close the running app: no progress bar, a plain
        // label, and the status line / message box carry the explanation.
        std::wstring text = L"等待关闭";
        if (row.progress > 0) text += L" " + std::to_wstring(row.progress) + L"%";
        DrawButton(hdc, primary, text.c_str(), false, RGB(255, 242, 204), RGB(191, 144, 0));
        DrawButton(hdc, secondary, L"忽略", !busy);
        break;
    }
    case UpgradeButton::Upgrade:
        // Primary action: light green so "升级" stands out from the plate.
        DrawButton(hdc, primary, L"升级", !busy, RGB(198, 239, 206), RGB(112, 173, 71));
        DrawButton(hdc, secondary, L"忽略", !busy);
        break;
    case UpgradeButton::Retry:
        DrawButton(hdc, primary, L"重试", !busy);
        DrawButton(hdc, secondary, L"忽略", !busy);
        break;
    case UpgradeButton::Completed: {
        int oldMode = SetBkMode(hdc, TRANSPARENT);
        COLORREF oldColor = SetTextColor(hdc, RGB(0, 130, 60));
        RECT textRect = primary;
        DrawTextW(hdc, L"✓ 升级完成", -1, &textRect,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SetTextColor(hdc, oldColor);
        SetBkMode(hdc, oldMode);
        DrawButton(hdc, secondary, L"忽略", !busy);
        break;
    }
    case UpgradeButton::UpToDate:
        DrawButton(hdc, primary, L"已是最新", false);
        DrawButton(hdc, secondary, L"忽略", !busy);
        break;
    case UpgradeButton::Unavailable:
        DrawButton(hdc, primary, L"未配置升级源", false);
        DrawButton(hdc, secondary, L"忽略", !busy);
        break;
    case UpgradeButton::DetectFailed:
        DrawButton(hdc, primary, L"重试检测", !busy);
        DrawButton(hdc, secondary, L"忽略", !busy);
        break;
    case UpgradeButton::Detecting:
        DrawButton(hdc, primary, L"检测中", false);
        break;
    case UpgradeButton::Ignored:
        DrawButton(hdc, primary, L"已忽略", false);
        break;
    case UpgradeButton::Restore:
        DrawButton(hdc, primary, L"已忽略", false);
        DrawButton(hdc, secondary, L"恢复", !busy);
        break;
    }
}

// ===========================================================================
// worker threads
// ===========================================================================
DWORD WINAPI DetectThreadProc(LPVOID param) {
    DetectThreadArg* arg = (DetectThreadArg*)param;
    HWND win = arg->win;
    LogFn log = [win](const std::wstring& s) {
        PostMessageW(win, WM_SW_LOG, 0, (LPARAM)new std::wstring(s));
    };
    DetectionSnapshot* snap = new DetectionSnapshot();
    DetectionConfig cfg;
    LoadDetectionConfig(arg->configPath, cfg, log);
    // Session-only detection roots (never written to disk).
    for (const auto& root : arg->customRoots) {
        if (!root.empty()) cfg.customRoots.push_back(root);
    }
    if (arg->recursiveRoots >= 0) cfg.recursiveCustomRoots = arg->recursiveRoots != 0;
    HttpProxyConfig effectiveProxy;
    std::wstring proxySource;
    if (arg->proxyOverrideActive) {
        effectiveProxy = arg->proxyOverrideConfig;
        proxySource = L"（界面设置，仅本次运行有效）";
    } else if (cfg.proxyConfigured) {
        effectiveProxy = cfg.proxy;
        proxySource = L"（配置文件 [proxy]）";
    } else {
        effectiveProxy = HttpProxyConfig();
        proxySource = L"（默认）";
    }
    HttpSetProxyConfig(effectiveProxy);
    if (log) log(L"网络代理: " + HttpProxyDescribe(effectiveProxy) + proxySource);
    snap->config = cfg;
    snap->configPath = cfg.configPath;
    snap->configStatus = cfg.status;
    snap->configMessage = cfg.message;
    DetectionStats stats;
    snap->status = DetectSoftware(cfg, arg->ignored, arg->showIgnored, true, snap->rows, stats, log);
    snap->successCount = stats.successCount;
    snap->failedCount = stats.failedCount;
    snap->ignoredCount = stats.ignoredCount;
    PostMessageW(win, WM_SW_SNAPSHOT, 0, (LPARAM)snap);
    delete arg;
    return 0;
}

DWORD WINAPI UpgradeThreadProc(LPVOID param) {
    UpgradeThreadArg* arg = (UpgradeThreadArg*)param;
    HWND win = arg->win;
    std::wstring key = arg->req.row.key;
    std::wstring name = arg->req.row.name;
    bool askedClose = false;
    UpgradeStateFn onState = [win, &key, &name, &askedClose](UpgradeState state, int progress) {
        if (state == UpgradeState::WaitingForClose && !askedClose) {
            // The worker keeps polling; the UI thread shows the prompt once.
            askedClose = true;
            PostMessageW(win, WM_SW_ASK_CLOSE, 0, (LPARAM)new std::wstring(name));
        }
        UpgradeStateMsg* msg = new UpgradeStateMsg();
        msg->key = key;
        msg->state = state;
        msg->progress = progress;
        PostMessageW(win, WM_SW_UPGRADE_STATE, 0, (LPARAM)msg);
    };
    LogFn log = [win](const std::wstring& s) {
        PostMessageW(win, WM_SW_LOG, 0, (LPARAM)new std::wstring(s));
    };
    UpgradeCancelFn cancel = []() { return g_cancelUpgrade.load(); };
    UpgradeDoneMsg* done = new UpgradeDoneMsg();
    done->key = key;
    SevenZipEngine engine;  // one engine per worker: different rows may upgrade concurrently
    std::wstring engineError;
    std::wstring dllPath = EnsureEngineFile(IDR_7ZDLL, L"7z.dll", engineError);
    bool engineReady = !dllPath.empty() && engine.Load(dllPath, engineError);
    done->result = RunSoftwareUpgrade(arg->req, engineReady ? &engine : nullptr, nullptr, onState,
                                      log, cancel);
    PostMessageW(win, WM_SW_UPGRADE_DONE, 0, (LPARAM)done);
    delete arg;
    return 0;
}

// ===========================================================================
// operations
// ===========================================================================
void StartDetection() {
    if (!g_win) return;
    if (g_detecting.load() || g_activeUpgrades.load() > 0) return;
    g_detecting.store(true);
    g_detectStatus = DetectionStatus::Loading;
    g_rows.clear();
    RebuildList();
    ApplyDetectionStatusToUi();
    UpdateToolbar();
    SetProgressMode(true, 0);
    DetectThreadArg* arg = new DetectThreadArg();
    arg->configPath = g_configPath;
    arg->showIgnored = ShowIgnoredChecked();
    arg->ignored = g_ignored;
    arg->customRoots = g_sessionRoots;
    arg->recursiveRoots = g_sessionRecursive;
    arg->proxyOverrideActive = g_proxyOverrideActive;
    arg->proxyOverrideConfig = g_proxyOverrideConfig;
    arg->win = g_win;
    HANDLE th = CreateThread(nullptr, 0, DetectThreadProc, arg, 0, nullptr);
    if (th) {
        CloseHandle(th);
    } else {
        delete arg;
        g_detecting.store(false);
        g_detectStatus = DetectionStatus::TotalFailure;
        ApplyDetectionStatusToUi();
        UpdateToolbar();
    }
}

void OpenSoftwareFolder(int index) {
    if (index < 0 || index >= (int)g_rows.size()) return;
    const SoftwareRow& row = g_rows[(size_t)index];
    std::wstring dir = row.installDir;
    if (dir.empty() || !DirExists(dir)) {
        MessageBoxW(g_win, (L"文件夹不存在或无法访问：\r\n" + dir).c_str(), L"无法打开文件夹",
                    MB_ICONWARNING);
        return;
    }
    HINSTANCE result = ShellExecuteW(g_win, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)result <= 32) {
        MessageBoxW(g_win, (L"无法打开文件夹：\r\n" + dir).c_str(), L"打开失败", MB_ICONWARNING);
        return;
    }
    AppendLog(L"已打开文件夹: " + dir);
}

void ToggleIgnore(int index) {
    if (index < 0 || index >= (int)g_rows.size()) return;
    const SoftwareRow& target = g_rows[(size_t)index];
    if (g_detecting.load() || IsActiveUpgradeState(target.upgradeState)) {
        SetStatus(L"该软件正在任务中，无法修改忽略状态");
        return;
    }
    SoftwareRow row = target;
    bool newIgnored = !row.ignored;
    // Session-only: absolutely no file is written; ignoring is forgotten on exit.
    bool present = IsSoftwareIdIgnored(g_ignored, row.id);
    if (newIgnored && !present) g_ignored.push_back(row.id);
    if (!newIgnored && present) {
        std::vector<std::wstring> kept;
        for (const auto& id : g_ignored)
            if (_wcsicmp(id.c_str(), row.id.c_str()) != 0) kept.push_back(id);
        g_ignored = kept;
    }
    if (newIgnored && !ShowIgnoredChecked()) {
        g_rows.erase(g_rows.begin() + index);
        RebuildList();
        ApplyDetectionStatusToUi();
        SetStatus(L"已忽略：" + row.name + L"（仅本次运行有效，重启后恢复显示）");
    } else {
        g_rows[(size_t)index].ignored = newIgnored;
        UpdateRowItem(index);
        ApplyDetectionStatusToUi();
        SetStatus(newIgnored ? L"已忽略：" + row.name : L"已恢复：" + row.name);
    }
    AppendLog((newIgnored ? L"已忽略软件: " : L"已恢复软件: ") + row.name + L"（" + row.id +
              L"，仅本次运行）");
}

void StartUpgrade(int index) {
    if (index < 0 || index >= (int)g_rows.size()) return;
    if (g_detecting.load()) {
        SetStatus(L"正在检测，请稍候再升级");
        return;
    }
    SoftwareRow& row = g_rows[(size_t)index];
    if (IsActiveUpgradeState(row.upgradeState)) {
        SetStatus(L"该软件正在升级，请等待完成");
        return;
    }
    UpgradeButton button = DeriveUpgradeButton(row, ShowIgnoredChecked());
    if (button == UpgradeButton::DetectFailed) {
        StartDetection();
        return;
    }
    if (button == UpgradeButton::UpToDate) {
        SetStatus(L"当前已是最新版本");
        return;
    }
    if (button == UpgradeButton::Unavailable) {
        SetStatus(L"该软件未配置升级源，请在配置文件中设置 downloadUrl");
        return;
    }
    if (button != UpgradeButton::Upgrade && button != UpgradeButton::Retry) {
        return;
    }

    UpgradeRequest req;
    req.row = row;
    // A previous failed attempt may have kept the installer: reuse it so "重试"
    // continues the installation instead of downloading again.
    req.cachedInstaller = row.pendingInstaller;
    req.cachedInstallerUrl = row.pendingInstallerUrl;
    // During installation, a running app is waited for (with a prompt) instead of
    // failing immediately; 10 minutes is generous for a manual close.
    req.waitForCloseSeconds = 600;
    // 备份由“自动备份老版本”复选框控制：默认直接覆盖，勾选后先备份原程序再覆盖。
    req.backup = g_chkAutoBackup &&
                 SendMessageW(g_chkAutoBackup, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const SoftwareConfigEntry* entry = nullptr;
    for (const auto& e : g_config.software) {
        if (_wcsicmp(e.id.c_str(), row.id.c_str()) == 0) { entry = &e; break; }
    }
    if (entry) {
        req.config = *entry;
    } else {
        req.config.id = row.id;
        req.config.name = row.name;
        req.config.exePaths = { row.exePath };
        req.config.portableDir = row.portableDir;
        req.config.versionSource = VersionSourceKind::Static;
        req.config.downloadUrl = row.downloadUrl;
    }

    g_activeUpgrades.fetch_add(1);
    g_cancelUpgrade.store(false);
    g_upgradeRowKey = row.key;
    row.upgradeState = UpgradeState::Verifying;
    row.progress = 0;
    row.error.clear();
    UpdateRowItem(index);
    UpdateToolbar();
    SetProgressMode(false, 0);
    SetStatus(L"正在升级：" + row.name + L"（校验中）");
    AppendLog(L"开始升级: " + row.name + L"（" + row.exePath + L"）" +
              (req.backup ? L"，已启用老版本备份" : L"，未备份（可直接覆盖）"));

    UpgradeThreadArg* arg = new UpgradeThreadArg();
    arg->req = req;
    arg->win = g_win;
    HttpSetProxyConfig(EffectiveProxyConfig());
    HANDLE th = CreateThread(nullptr, 0, UpgradeThreadProc, arg, 0, nullptr);
    if (th) {
        CloseHandle(th);
    } else {
        delete arg;
        g_activeUpgrades.fetch_sub(1);
        row.upgradeState = UpgradeState::Failed;
        row.error = L"无法启动升级线程";
        UpdateRowItem(index);
        UpdateToolbar();
        SetStatus(L"升级失败：无法启动升级线程");
    }
}

// ===========================================================================
// custom paths dialog (programmatic, one path per line)
// ===========================================================================
struct PathsDialogState {
    HWND win = nullptr;
    HWND edit = nullptr;
    HWND recursive = nullptr;
    bool done = false;
    bool accepted = false;
    bool recursiveChecked = false;
    std::wstring text;
};

LRESULT CALLBACK PathsDialogProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    PathsDialogState* state = (PathsDialogState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        state = (PathsDialogState*)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)state);
        HWND label = CreateWindowExW(0, L"STATIC",
                                     L"每行一个自定义检测路径（仅本次运行有效，不写入任何文件）：",
                                     WS_CHILD | WS_VISIBLE | SS_LEFT, 12, 10, 496, 20, hwnd,
                                     (HMENU)(INT_PTR)IDC_SW_PATHS_LABEL, g_inst, nullptr);
        state->edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE |
                                          ES_AUTOVSCROLL | ES_WANTRETURN,
                                      12, 34, 496, 200, hwnd, (HMENU)(INT_PTR)IDC_SW_PATHS_EDIT, g_inst, nullptr);
        state->recursive = CreateWindowExW(0, L"BUTTON", L"包含子目录（递归扫描）",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 12, 244, 260, 22,
                                           hwnd, (HMENU)(INT_PTR)IDC_SW_PATHS_RECURSE, g_inst, nullptr);
        if (state->recursive)
            SendMessageW(state->recursive, BM_SETCHECK,
                         state->recursiveChecked ? BST_CHECKED : BST_UNCHECKED, 0);
        HWND ok = CreateWindowExW(0, L"BUTTON", L"确定",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 350, 244, 74, 26,
                                  hwnd, (HMENU)(INT_PTR)IDOK, g_inst, nullptr);
        HWND cancel = CreateWindowExW(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                      430, 244, 74, 26, hwnd, (HMENU)(INT_PTR)IDCANCEL, g_inst, nullptr);
        if (g_font) {
            SendMessageW(label, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->edit, WM_SETFONT, (WPARAM)g_font, TRUE);
            if (state->recursive) SendMessageW(state->recursive, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(ok, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(cancel, WM_SETFONT, (WPARAM)g_font, TRUE);
        }
        return 0;
    }
    default:
        break;
    }
    if (!state) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDOK) {
            int len = GetWindowTextLengthW(state->edit);
            std::wstring text((size_t)len + 1, L'\0');
            GetWindowTextW(state->edit, &text[0], len + 1);
            text.resize((size_t)len);
            state->text = text;
            if (state->recursive)
                state->recursiveChecked =
                    SendMessageW(state->recursive, BM_GETCHECK, 0, 0) == BST_CHECKED;
            state->accepted = true;
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == IDCANCEL) {
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        state->done = true;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        state->win = nullptr;
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

std::vector<std::wstring> SplitRootsText(const std::wstring& text) {
    std::vector<std::wstring> roots;
    std::wstring cur;
    auto push = [&]() {
        size_t a = 0, b = cur.size();
        while (a < b && iswspace(cur[a])) ++a;
        while (b > a && iswspace(cur[b - 1])) --b;
        std::wstring t = cur.substr(a, b - a);
        if (!t.empty()) roots.push_back(t);
        cur.clear();
    };
    for (wchar_t c : text) {
        if (c == L'\r') continue;
        if (c == L'\n' || c == L';') { push(); continue; }
        cur.push_back(c);
    }
    push();
    return roots;
}

void EditCustomPaths() {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PathsDialogProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"EbcPathsDialog";
        RegisterClassExW(&wc);
        registered = true;
    }
    std::wstring text;
    // Pre-fill with session roots plus whatever an explicit read-only config file
    // provides (if the user passed --config).
    std::vector<std::wstring> current = g_sessionRoots;
    for (const auto& root : g_config.customRoots) {
        bool duplicate = false;
        for (const auto& have : current)
            if (_wcsicmp(have.c_str(), root.c_str()) == 0) duplicate = true;
        if (!duplicate) current.push_back(root);
    }
    for (size_t i = 0; i < current.size(); ++i) {
        if (i) text += L"\r\n";
        text += current[i];
    }
    PathsDialogState state;
    state.text = text;
    state.recursiveChecked = (g_sessionRecursive >= 0) ? (g_sessionRecursive != 0)
                                                       : g_config.recursiveCustomRoots;
    RECT rc = { 0, 0, 520, 282 };
    AdjustWindowRect(&rc, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE);
    int dlgW = rc.right - rc.left;
    int dlgH = rc.bottom - rc.top;

    // Always open centered on the application's main window (and keep it on the
    // monitor's work area for small screens).
    HWND root = GetAncestor(g_win, GA_ROOT);
    if (!root) root = g_win;
    RECT anchor{};
    GetWindowRect(root, &anchor);
    int x = anchor.left + ((anchor.right - anchor.left) - dlgW) / 2;
    int y = anchor.top + ((anchor.bottom - anchor.top) - dlgH) / 2;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST), &mi)) {
        if (x + dlgW > mi.rcWork.right) x = mi.rcWork.right - dlgW;
        if (y + dlgH > mi.rcWork.bottom) y = mi.rcWork.bottom - dlgH;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
    }
    HWND win = CreateWindowExW(WS_EX_DLGMODALFRAME, L"EbcPathsDialog", L"自定义检测路径",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, x, y, dlgW, dlgH,
                               root, nullptr, g_inst, &state);
    if (!win) return;
    state.win = win;
    if (state.edit) SetWindowTextW(state.edit, text.c_str());
    EnableWindow(g_win, FALSE);
    ShowWindow(win, SW_SHOW);
    UpdateWindow(win);
    if (state.edit) SetFocus(state.edit);
    MSG msg;
    while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(win, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (g_win) EnableWindow(g_win, TRUE);
    if (g_win) SetActiveWindow(g_win);
    if (!state.accepted) return;

    std::vector<std::wstring> roots = SplitRootsText(state.text);
    // Session-only: the portable exe never writes settings to disk.
    g_sessionRoots = roots;
    g_sessionRecursive = state.recursiveChecked ? 1 : 0;
    AppendLog(L"已更新本次运行的检测路径（" + std::to_wstring(roots.size()) +
              (state.recursiveChecked ? L" 个，包含子目录" : L" 个，仅扫描一级目录") +
              L"，不写入文件），重新检测...");
    StartDetection();
}

// ===========================================================================
// proxy settings dialog (programmatic, session-only override)
// ===========================================================================
struct ProxyDialogState {
    HWND win = nullptr;
    HWND radioSystem = nullptr;
    HWND radioHttp = nullptr;
    HWND radioSocks = nullptr;
    HWND editHost = nullptr;
    HWND editPort = nullptr;
    HWND editUser = nullptr;
    HWND editPass = nullptr;
    HWND labelHost = nullptr;
    HWND labelPort = nullptr;
    HWND labelUser = nullptr;
    HWND labelPass = nullptr;
    bool done = false;
    bool accepted = false;
    HttpProxyConfig initial;
    HttpProxyConfig result;
};

std::wstring TrimUiText(const std::wstring& text) {
    size_t a = 0;
    size_t b = text.size();
    while (a < b && iswspace(text[a])) ++a;
    while (b > a && iswspace(text[b - 1])) --b;
    return text.substr(a, b - a);
}

void UpdateProxyDialogInputs(ProxyDialogState* state) {
    if (!state) return;
    bool manual = SendMessageW(state->radioSystem, BM_GETCHECK, 0, 0) != BST_CHECKED;
    if (state->editHost) EnableWindow(state->editHost, manual);
    if (state->editPort) EnableWindow(state->editPort, manual);
    if (state->editUser) EnableWindow(state->editUser, manual);
    if (state->editPass) EnableWindow(state->editPass, manual);
    if (state->labelHost) EnableWindow(state->labelHost, manual);
    if (state->labelPort) EnableWindow(state->labelPort, manual);
    if (state->labelUser) EnableWindow(state->labelUser, manual);
    if (state->labelPass) EnableWindow(state->labelPass, manual);
}

LRESULT CALLBACK ProxyDialogProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ProxyDialogState* state = (ProxyDialogState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        state = (ProxyDialogState*)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)state);
        state->radioSystem = CreateWindowExW(
            0, L"BUTTON", L"使用系统代理（默认）",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON | WS_GROUP, 12, 12, 496, 22,
            hwnd, (HMENU)(INT_PTR)IDC_SW_PROXY_SYSTEM, g_inst, nullptr);
        state->radioHttp = CreateWindowExW(
            0, L"BUTTON", L"手动指定 HTTP 代理（支持 HTTPS 隧道）",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON, 12, 38, 496, 22, hwnd,
            (HMENU)(INT_PTR)IDC_SW_PROXY_HTTP, g_inst, nullptr);
        state->radioSocks = CreateWindowExW(
            0, L"BUTTON", L"手动指定 SOCKS5 代理",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON, 12, 64, 496, 22, hwnd,
            (HMENU)(INT_PTR)IDC_SW_PROXY_SOCKS, g_inst, nullptr);
        state->labelHost = CreateWindowExW(0, L"STATIC", L"代理服务器地址：",
                                           WS_CHILD | WS_VISIBLE | SS_LEFT, 28, 98, 120, 20, hwnd,
                                           nullptr, g_inst, nullptr);
        state->editHost = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 150, 95,
                                          220, 24, hwnd, (HMENU)(INT_PTR)IDC_SW_PROXY_HOST, g_inst,
                                          nullptr);
        state->labelPort = CreateWindowExW(0, L"STATIC", L"端口：", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                           382, 98, 48, 20, hwnd, nullptr, g_inst, nullptr);
        state->editPort = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
                                              ES_NUMBER,
                                          432, 95, 76, 24, hwnd, (HMENU)(INT_PTR)IDC_SW_PROXY_PORT,
                                          g_inst, nullptr);
        state->labelUser = CreateWindowExW(0, L"STATIC", L"代理用户名（可选）：",
                                           WS_CHILD | WS_VISIBLE | SS_LEFT, 28, 134, 120, 20, hwnd,
                                           nullptr, g_inst, nullptr);
        state->editUser = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 150, 131,
                                          220, 24, hwnd, (HMENU)(INT_PTR)IDC_SW_PROXY_USER, g_inst,
                                          nullptr);
        state->labelPass = CreateWindowExW(0, L"STATIC", L"代理密码（可选）：",
                                           WS_CHILD | WS_VISIBLE | SS_LEFT, 28, 170, 120, 20, hwnd,
                                           nullptr, g_inst, nullptr);
        state->editPass = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
                                              ES_PASSWORD,
                                          150, 167, 220, 24, hwnd,
                                          (HMENU)(INT_PTR)IDC_SW_PROXY_PASS, g_inst, nullptr);
        HWND hint = CreateWindowExW(
            0, L"STATIC",
            L"示例：地址 127.0.0.1 / 端口 7890；IPv6 请直接填写地址（如 ::1）。\r\n"
            L"用户名和密码可留空；填写后使用 HTTP Basic / SOCKS5 用户名密码认证。",
            WS_CHILD | WS_VISIBLE | SS_LEFT, 12, 196, 496, 36, hwnd,
            (HMENU)(INT_PTR)IDC_SW_PROXY_SOCKS + 100, g_inst, nullptr);
        HWND ok = CreateWindowExW(0, L"BUTTON", L"确定",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON | WS_GROUP,
                                  350, 238, 74, 26, hwnd, (HMENU)(INT_PTR)IDOK, g_inst, nullptr);
        HWND cancel = CreateWindowExW(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                      430, 238, 74, 26, hwnd, (HMENU)(INT_PTR)IDCANCEL, g_inst,
                                      nullptr);
        if (g_font) {
            SendMessageW(state->radioSystem, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->radioHttp, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->radioSocks, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->labelHost, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->editHost, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->labelPort, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->editPort, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->labelUser, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->editUser, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->labelPass, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(state->editPass, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(hint, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(ok, WM_SETFONT, (WPARAM)g_font, TRUE);
            SendMessageW(cancel, WM_SETFONT, (WPARAM)g_font, TRUE);
        }
        HWND checked = state->radioSystem;
        if (state->initial.mode == HttpProxyMode::Http) checked = state->radioHttp;
        if (state->initial.mode == HttpProxyMode::Socks5) checked = state->radioSocks;
        if (checked) SendMessageW(checked, BM_SETCHECK, BST_CHECKED, 0);
        if (state->initial.mode != HttpProxyMode::System) {
            if (state->editHost) SetWindowTextW(state->editHost, state->initial.host.c_str());
            if (state->editPort && state->initial.port != 0)
                SetWindowTextW(state->editPort, std::to_wstring(state->initial.port).c_str());
            if (state->editUser && !state->initial.username.empty())
                SetWindowTextW(state->editUser, state->initial.username.c_str());
            if (state->editPass && !state->initial.password.empty())
                SetWindowTextW(state->editPass, state->initial.password.c_str());
        }
        UpdateProxyDialogInputs(state);
        return 0;
    }
    default:
        break;
    }
    if (!state) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wp);
        int notify = HIWORD(wp);
        if (id == IDC_SW_PROXY_SYSTEM || id == IDC_SW_PROXY_HTTP || id == IDC_SW_PROXY_SOCKS) {
            if (notify == BN_CLICKED) UpdateProxyDialogInputs(state);
            return 0;
        }
        if (id == IDOK) {
            HttpProxyConfig chosen;
            if (SendMessageW(state->radioSystem, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                chosen = HttpProxyConfig();
            } else {
                bool socks = SendMessageW(state->radioSocks, BM_GETCHECK, 0, 0) == BST_CHECKED;
                std::wstring host = TrimUiText(GetTextOf(state->editHost));
                std::wstring port = TrimUiText(GetTextOf(state->editPort));
                if (host.empty()) {
                    MessageBoxW(hwnd, L"请输入代理服务器地址。", L"代理设置", MB_ICONWARNING);
                    return 0;
                }
                std::wstring endpoint = host;
                if (!(host.size() >= 2 && host.front() == L'[' && host.back() == L']') &&
                    host.find(L':') != std::wstring::npos) {
                    endpoint = L"[" + host + L"]";
                }
                std::wstring spec = std::wstring(socks ? L"socks5://" : L"http://") + endpoint;
                if (!port.empty()) spec += L":" + port;
                std::wstring err;
                if (!HttpParseProxySpec(spec, chosen, err)) {
                    MessageBoxW(hwnd, err.c_str(), L"代理设置", MB_ICONWARNING);
                    return 0;
                }
                chosen.username = TrimUiText(GetTextOf(state->editUser));
                chosen.password = GetTextOf(state->editPass);
                if (!HttpValidateProxyConfig(chosen, err)) {
                    MessageBoxW(hwnd, err.c_str(), L"代理设置", MB_ICONWARNING);
                    return 0;
                }
            }
            state->result = chosen;
            state->accepted = true;
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == IDCANCEL) {
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        state->done = true;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        state->win = nullptr;
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void EditProxySettings() {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ProxyDialogProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"EbcProxyDialog";
        RegisterClassExW(&wc);
        registered = true;
    }
    ProxyDialogState state;
    state.initial = EffectiveProxyConfig();
    RECT rc = { 0, 0, 520, 278 };
    AdjustWindowRect(&rc, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE);
    int dlgW = rc.right - rc.left;
    int dlgH = rc.bottom - rc.top;
    HWND root = GetAncestor(g_win, GA_ROOT);
    if (!root) root = g_win;
    RECT anchor{};
    GetWindowRect(root, &anchor);
    int x = anchor.left + ((anchor.right - anchor.left) - dlgW) / 2;
    int y = anchor.top + ((anchor.bottom - anchor.top) - dlgH) / 2;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST), &mi)) {
        if (x + dlgW > mi.rcWork.right) x = mi.rcWork.right - dlgW;
        if (y + dlgH > mi.rcWork.bottom) y = mi.rcWork.bottom - dlgH;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
    }
    HWND win = CreateWindowExW(WS_EX_DLGMODALFRAME, L"EbcProxyDialog", L"代理设置",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, x, y, dlgW, dlgH,
                               root, nullptr, g_inst, &state);
    if (!win) return;
    state.win = win;
    EnableWindow(g_win, FALSE);
    ShowWindow(win, SW_SHOW);
    UpdateWindow(win);
    if (state.editHost) SetFocus(SendMessageW(state.radioSystem, BM_GETCHECK, 0, 0) == BST_CHECKED
                                     ? state.radioSystem
                                     : state.editHost);
    MSG msg;
    while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(win, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (g_win) EnableWindow(g_win, TRUE);
    if (g_win) SetActiveWindow(g_win);
    if (!state.accepted) return;
    g_proxyOverrideActive = true;
    g_proxyOverrideConfig = state.result;
    HttpSetProxyConfig(state.result);
    AppendLog(L"已更新本次运行的代理设置：" + HttpProxyDescribe(state.result) +
              L"（界面设置优先于配置文件与系统代理，不写入文件），重新检测...");
    StartDetection();
}

// ===========================================================================
// list view drawing / interaction
// ===========================================================================
LRESULT OnListCustomDraw(LPNMLVCUSTOMDRAW cd) {
    switch (cd->nmcd.dwDrawStage) {
    case CDDS_PREPAINT:
        return CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT:
        return CDRF_NOTIFYSUBITEMDRAW | CDRF_NOTIFYPOSTPAINT;
    case CDDS_SUBITEM | CDDS_ITEMPREPAINT: {
        int index = (int)cd->nmcd.dwItemSpec;
        if (index < 0 || index >= (int)g_rows.size()) return CDRF_DODEFAULT;
        const SoftwareRow& row = g_rows[(size_t)index];
        COLORREF color = RGB(20, 20, 20);
        if (row.detectionFailed) {
            color = RGB(190, 40, 40);
        } else if (row.ignored) {
            color = RGB(140, 140, 140);
        } else if (cd->iSubItem == 0) {
            color = RGB(0, 90, 180);
        } else if (cd->iSubItem == 2 && row.version.latestStatus == VersionStatus::Unknown) {
            color = RGB(130, 130, 130);
        } else if (cd->iSubItem == 3) {
            if (row.upgradeState == UpgradeState::Failed) color = RGB(190, 40, 40);
            else if (row.upgradeState == UpgradeState::Succeeded) color = RGB(0, 130, 60);
        }
        cd->clrText = color;
        return CDRF_NEWFONT;
    }
    case CDDS_ITEMPOSTPAINT: {
        int index = (int)cd->nmcd.dwItemSpec;
        if (index >= 0 && index < (int)g_rows.size()) DrawActionCell(cd->nmcd.hdc, index);
        return CDRF_DODEFAULT;
    }
    default:
        return CDRF_DODEFAULT;
    }
}

void OnListClick(LPNMITEMACTIVATE info) {
    int index = info->iItem;
    if (index < 0 || index >= (int)g_rows.size()) return;
    LVHITTESTINFO hit{};
    hit.pt = info->ptAction;
    ListView_SubItemHitTest(g_list, &hit);
    if (hit.iSubItem == 0) {
        // Only the software-name text itself opens the folder; clicking the empty
        // remainder of the name cell (or any other column) must not.
        const SoftwareRow& row = g_rows[(size_t)index];
        int textWidth = ListView_GetStringWidth(g_list, row.name.c_str());
        RECT itemRect{};
        int cellLeft = 0;
        if (ListView_GetItemRect(g_list, index, &itemRect, LVIR_BOUNDS)) cellLeft = itemRect.left;
        if (textWidth > 0 && info->ptAction.x <= cellLeft + textWidth + 10)
            OpenSoftwareFolder(index);
        return;
    }
    if (hit.iSubItem != 4) return;
    RECT cell{};
    if (!GetActionCellRect(index, cell)) return;
    if (info->ptAction.x >= cell.right - 78) {
        ToggleIgnore(index);
        return;
    }
    const SoftwareRow& row = g_rows[(size_t)index];
    if (IsActiveUpgradeState(row.upgradeState)) {
        if (row.key == g_upgradeRowKey) {
            g_cancelUpgrade.store(true);
            SetStatusOk(L"正在取消升级...（点击进度条区域可取消）");
            AppendLog(L"已请求取消升级: " + row.name);
        }
        return;
    }
    StartUpgrade(index);
}

void OnListSelectionChanged() {
    int sel = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    g_selected = sel;
    if (sel < 0 || sel >= (int)g_rows.size()) {
        SetDetail(std::wstring());
        return;
    }
    const SoftwareRow& row = g_rows[(size_t)sel];
    std::wstring detail = L"检测路径: " + row.exePath + L"      便携目录: " + row.portableDir;
    if (!row.error.empty()) {
        detail += L"      错误: " + ShortError(row.error, 110);
    } else if (row.version.latestStatus == VersionStatus::Unknown && !row.version.latestSource.empty()) {
        detail += L"      最新版本: " + ShortError(row.version.latestSource, 70);
    } else if (!row.backupDir.empty()) {
        detail += L"      备份: " + row.backupDir;
    }
    SetDetail(detail);
}

// ===========================================================================
// panel layout / creation
// ===========================================================================
const int kToolbarY = 8;
const int kProgressY = 44;
const int kListY = 60;
const int kLogHeight = 148;
const int kMinListHeight = 140;

void LayoutPanel(int width, int height) {
    if (!g_win || width <= 0 || height <= 0) return;
    int inner = width - 24;
    if (inner < 200) inner = 200;
    if (g_btnRefresh) MoveWindow(g_btnRefresh, 12, kToolbarY, 104, 28, TRUE);
    if (g_btnPaths) MoveWindow(g_btnPaths, 124, kToolbarY, 150, 28, TRUE);
    if (g_btnProxy) MoveWindow(g_btnProxy, 596, kToolbarY, 140, 28, TRUE);
    if (g_chkShowIgnored) MoveWindow(g_chkShowIgnored, 282, kToolbarY + 4, 130, 24, TRUE);
    if (g_chkAutoBackup) MoveWindow(g_chkAutoBackup, 424, kToolbarY + 4, 160, 24, TRUE);
    if (g_progress) MoveWindow(g_progress, 12, kProgressY, inner, 10, TRUE);

    int statusH = 22;
    int statusY = height - 10 - statusH;
    int logY = statusY - 8 - kLogHeight;
    int detailY = logY - 4 - 20;
    int listH = detailY - 8 - kListY;
    if (listH < kMinListHeight) listH = kMinListHeight;

    if (g_list) MoveWindow(g_list, 12, kListY, inner, listH, TRUE);
    UpdateListColumns();
    if (g_detail) MoveWindow(g_detail, 12, detailY, inner, 20, TRUE);
    if (g_logView) MoveWindow(g_logView, 12, logY, inner, kLogHeight, TRUE);
    if (g_status) MoveWindow(g_status, 12, statusY, inner, statusH, TRUE);
    if (g_hint) {
        int hintW = inner - 40;
        if (hintW > 700) hintW = 700;
        if (hintW < 200) hintW = 200;
        int hintH = 110;
        int hintX = 12 + (inner - hintW) / 2;
        int hintY = kListY + (listH - hintH) / 2;
        MoveWindow(g_hint, hintX, hintY, hintW, hintH, TRUE);
    }
}

HWND CreateStatic(HWND parent, const wchar_t* text, int x, int y, int w, int h, DWORD style, int id) {
    HWND hw = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent,
                              (HMENU)(INT_PTR)id, g_inst, nullptr);
    if (g_font) SendMessageW(hw, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hw;
}

HWND CreateButton(HWND parent, const wchar_t* text, int x, int y, int w, int h, int id) {
    HWND hw = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                              x, y, w, h, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    if (g_font) SendMessageW(hw, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hw;
}

void OnCreate(HWND hwnd) {
    g_win = hwnd;
    if (!g_font) g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    g_btnRefresh = CreateButton(hwnd, L"重新检测", 12, kToolbarY, 104, 28, IDC_SW_REFRESH);
    g_btnPaths = CreateButton(hwnd, L"自定义检测路径...", 124, kToolbarY, 150, 28, IDC_SW_PATHS_BTN);
    g_chkShowIgnored = CreateWindowExW(0, L"BUTTON", L"显示已忽略项",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 282,
                                       kToolbarY + 4, 130, 24, hwnd,
                                       (HMENU)(INT_PTR)IDC_SW_SHOWIGNORED, g_inst, nullptr);
    if (g_font) SendMessageW(g_chkShowIgnored, WM_SETFONT, (WPARAM)g_font, TRUE);
    // 默认不勾选：升级直接覆盖便携目录，不做备份；勾选后先备份原程序再覆盖。
    g_chkAutoBackup = CreateWindowExW(0, L"BUTTON", L"自动备份老版本",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 424,
                                      kToolbarY + 4, 160, 24, hwnd,
                                      (HMENU)(INT_PTR)IDC_SW_AUTOBACKUP, g_inst, nullptr);
    if (g_font) SendMessageW(g_chkAutoBackup, WM_SETFONT, (WPARAM)g_font, TRUE);
    g_btnProxy = CreateButton(hwnd, L"代理设置...", 596, kToolbarY, 140, 28, IDC_SW_PROXY);

    g_progress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr, WS_CHILD | WS_VISIBLE,
                                 12, kProgressY, 600, 10, hwnd, (HMENU)(INT_PTR)IDC_SW_PROGRESS, g_inst,
                                 nullptr);
    SendMessageW(g_progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

    g_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                                 LVS_SHOWSELALWAYS,
                             12, kListY, 900, 300, hwnd, (HMENU)(INT_PTR)IDC_SW_LIST, g_inst, nullptr);
    if (g_font) SendMessageW(g_list, WM_SETFONT, (WPARAM)g_font, TRUE);
    ListView_SetExtendedListViewStyle(
        g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
    // Custom-drawn action buttons need more vertical space than the default
    // single-line row height, otherwise the CJK labels get clipped.
    HIMAGELIST rowHeight = ImageList_Create(1, 28, ILC_COLOR32, 1, 1);
    if (rowHeight) ListView_SetImageList(g_list, rowHeight, LVSIL_SMALL);
    struct ColumnDef { const wchar_t* text; int width; } columns[] = {
        { L"软件名称", 250 }, { L"当前版本", 120 }, { L"最新版本", 120 },
        { L"升级状态", 210 }, { L"操作", 250 },
    };
    for (int i = 0; i < kColumnCount; ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        col.pszText = const_cast<wchar_t*>(columns[i].text);
        col.cx = columns[i].width;
        col.fmt = (i == 0) ? LVCFMT_LEFT : LVCFMT_CENTER;
        SendMessageW(g_list, LVM_INSERTCOLUMNW, (WPARAM)i, (LPARAM)&col);
    }

    g_hint = CreateStatic(hwnd, L"正在检测已安装软件，请稍候…", 150, 160, 700, 110,
                          SS_CENTER | SS_NOPREFIX, IDC_SW_HINT);
    g_detail = CreateStatic(hwnd, L"", 12, 430, 900, 20, SS_LEFT | SS_ENDELLIPSIS, IDC_SW_DETAIL);
    g_logView = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
                                    ES_AUTOVSCROLL,
                                12, 454, 900, kLogHeight, hwnd, (HMENU)(INT_PTR)IDC_SW_LOG, g_inst,
                                nullptr);
    if (g_font) SendMessageW(g_logView, WM_SETFONT, (WPARAM)g_font, TRUE);
    g_status = CreateStatic(hwnd, L"就绪。", 12, 612, 900, 22, SS_LEFT | SS_ENDELLIPSIS,
                            IDC_SW_STATUS);
    SetDetail(L"提示：点击软件名称可打开所在文件夹；点击“升级”自动下载并静默覆盖便携目录。");
}

bool g_statusIsError = false;

void SetStatusError(const std::wstring& text) {
    g_statusIsError = true;
    SetStatus(text);
    if (g_status) InvalidateRect(g_status, nullptr, TRUE);
}

void SetStatusOk(const std::wstring& text) {
    g_statusIsError = false;
    SetStatus(text);
    if (g_status) InvalidateRect(g_status, nullptr, TRUE);
}

int FindRowIndexByKey(const std::wstring& key) {
    for (int i = 0; i < (int)g_rows.size(); ++i) {
        if (g_rows[(size_t)i].key == key) return i;
    }
    return -1;
}

// ===========================================================================
// window procedure
// ===========================================================================
LRESULT CALLBACK SoftwareWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        OnCreate(hwnd);
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) LayoutPanel(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        switch (id) {
        case IDC_SW_REFRESH:
            StartDetection();
            return 0;
        case IDC_SW_PATHS_BTN:
            EditCustomPaths();
            return 0;
        case IDC_SW_PROXY:
            EditProxySettings();
            return 0;
        case IDC_SW_SHOWIGNORED:
            if (HIWORD(wp) == BN_CLICKED) StartDetection();
            return 0;
        default:
            break;
        }
        return 0;
    }
    case WM_NOTIFY: {
        LPNMHDR hdr = (LPNMHDR)lp;
        if (hdr && hdr->hwndFrom == g_list) {
            switch (hdr->code) {
            case NM_CUSTOMDRAW:
                return OnListCustomDraw((LPNMLVCUSTOMDRAW)lp);
            case NM_CLICK:
                OnListClick((LPNMITEMACTIVATE)lp);
                return 0;
            case LVN_ITEMCHANGED: {
                LPNMLISTVIEW info = (LPNMLISTVIEW)lp;
                if ((info->uNewState & LVIS_SELECTED) || (info->uOldState & LVIS_SELECTED))
                    OnListSelectionChanged();
                return 0;
            }
            default:
                break;
            }
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wp;
        HWND target = (HWND)lp;
        if (target == g_status && g_statusIsError) {
            SetTextColor(hdc, RGB(190, 40, 40));
            SetBkMode(hdc, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        if (target == g_hint) {
            // The hint is drawn on top of the (white) list view.
            SetBkMode(hdc, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
        }
        if (target == g_status || target == g_detail) {
            SetBkMode(hdc, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    }
    case WM_SW_LOG: {
        std::wstring* line = (std::wstring*)lp;
        if (line) {
            AppendLog(*line);
            delete line;
        }
        return 0;
    }
    case WM_SW_SNAPSHOT: {
        DetectionSnapshot* snap = (DetectionSnapshot*)lp;
        if (snap) {
            g_config = snap->config;
            g_configPath = snap->configPath;
            g_configStatus = snap->configStatus;
            g_configMessage = snap->configMessage;
            g_detectStatus = snap->status;
            g_rows = std::move(snap->rows);
            g_detecting.store(false);
            RebuildList();
            ApplyDetectionStatusToUi();
            if (g_detectStatus == DetectionStatus::PartialFailure ||
                g_detectStatus == DetectionStatus::TotalFailure)
                SetStatusError(GetTextOf(g_status));
            else
                SetStatusOk(GetTextOf(g_status));
            UpdateToolbar();
            SetProgressMode(false, 0);
            if (!g_configMessage.empty()) AppendLog(L"配置提示: " + g_configMessage);
            AppendLog(L"检测结果: " + std::wstring(DetectionStatusText(g_detectStatus)) + L"，共 " +
                      std::to_wstring(g_rows.size()) + L" 项（失败 " +
                      std::to_wstring(snap->failedCount) + L" 项）");
            delete snap;
        } else {
            g_detecting.store(false);
            UpdateToolbar();
        }
        return 0;
    }
    case WM_SW_UPGRADE_STATE: {
        UpgradeStateMsg* msgState = (UpgradeStateMsg*)lp;
        if (msgState) {
            int index = FindRowIndexByKey(msgState->key);
            if (index >= 0) {
                SoftwareRow& row = g_rows[(size_t)index];
                row.upgradeState = msgState->state;
                row.progress = msgState->progress;
                UpdateRowItem(index);
                if (msgState->state == UpgradeState::Downloading) {
                    SetProgressMode(false, msgState->progress);
                    SetStatusOk(L"下载中 " + std::to_wstring(msgState->progress) + L"%：" + row.name);
                } else if (msgState->state == UpgradeState::WaitingForClose) {
                    SetProgressMode(false, 0);
                    SetStatusOk(L"等待关闭软件：" + row.name + L"（关闭后将自动继续安装）");
                } else if (IsActiveUpgradeState(msgState->state)) {
                    SetProgressMode(false, msgState->progress);
                    SetStatusOk(L"安装中（" + std::wstring(UpgradeStateText(msgState->state)) + L"）：" + row.name);
                }
            }
            delete msgState;
        }
        return 0;
    }
    case WM_SW_ASK_CLOSE: {
        // Non-blocking prompt: the upgrade worker keeps polling for the app to exit,
        // so the user may close the application either before or after this dialog.
        std::wstring* name = (std::wstring*)lp;
        if (name) {
            std::wstring text = *name +
                                L" 正在运行，暂时无法覆盖程序文件。\n\n"
                                L"请关闭该软件；关闭后会自动继续安装（最多等待 10 分钟）。\n"
                                L"也可以先不管它，升级将在软件退出后自动完成。";
            MessageBoxW(hwnd, text.c_str(), L"检测到软件正在运行", MB_OK | MB_ICONINFORMATION);
            delete name;
        }
        return 0;
    }
    case WM_SW_UPGRADE_DONE: {
        UpgradeDoneMsg* done = (UpgradeDoneMsg*)lp;
        if (done) {
            int index = FindRowIndexByKey(done->key);
            std::wstring name;
            if (index >= 0) {
                SoftwareRow& row = g_rows[(size_t)index];
                name = row.name;
                row.upgradeState = done->result.state;
                row.backupDir = done->result.backupDir;
                if (done->result.ok) {
                    row.progress = 100;
                    row.error.clear();
                    // The installer was deleted after success; drop the retry cache.
                    row.pendingInstaller.clear();
                    row.pendingInstallerUrl.clear();
                    row.lastTempFile.clear();
                    // Always refresh the row's current version from the installed files
                    // after a successful upgrade (fallback read when the worker report is empty).
                    std::wstring refreshed = done->result.currentAfter;
                    if (refreshed.empty() && !row.portableDir.empty())
                        refreshed = DetectCurrentVersion(row.portableDir, row.exePath);
                    if (!refreshed.empty()) {
                        row.version.current = refreshed;
                        row.version.currentStatus = VersionStatus::Known;
                    }
                } else {
                    row.error = done->result.error;
                    row.lastTempFile = done->result.tempFile;
                    // Keep the downloaded installer for the next "重试" (no re-download).
                    if (done->result.installerKept) {
                        row.pendingInstaller = done->result.tempFile;
                        row.pendingInstallerUrl = done->result.downloadUrl;
                    } else {
                        row.pendingInstaller.clear();
                        row.pendingInstallerUrl.clear();
                    }
                }
                UpdateRowItem(index);
            }
            g_activeUpgrades.fetch_sub(1);
            g_cancelUpgrade.store(false);
            UpdateToolbar();
            SetProgressMode(false, done->result.ok ? 100 : 0);
            ApplyDetectionStatusToUi();
            if (done->result.ok) {
                std::wstring after = done->result.currentAfter.empty() ? L"未知" : done->result.currentAfter;
                SetStatusOk(L"升级完成： " + name + L"（当前版本 " + after + L"）");
                AppendLog(L"升级完成: " + name + L"，当前版本 " + after +
                          L"，临时文件已清理=" + std::wstring(done->result.tempCleaned ? L"是" : L"否"));
                if (!done->result.backupDir.empty())
                    AppendLog(L"覆盖前备份: " + done->result.backupDir);
            } else {
                std::wstring message = done->result.error.empty() ? L"升级失败" : done->result.error;
                if (done->result.installerKept) {
                    message += L"\n\n已保留下载的安装包，点击“重试”将直接继续安装（无需重新下载）。";
                }
                SetStatusError(L"升级失败：" + ShortError(message, 120) + L"（可点击“重试”）");
                AppendLog(L"升级失败: " + message);
                if (done->result.installerKept)
                    AppendLog(L"安装包已保留: " + done->result.tempFile);
                MessageBoxW(hwnd, message.c_str(), L"升级失败", MB_ICONWARNING);
            }
            delete done;
        }
        return 0;
    }
    case WM_DESTROY:
        g_cancelUpgrade.store(true);
        g_win = nullptr;
        g_list = nullptr;
        g_status = nullptr;
        g_detail = nullptr;
        g_logView = nullptr;
        g_progress = nullptr;
        g_hint = nullptr;
        g_btnRefresh = nullptr;
        g_btnPaths = nullptr;
        g_btnProxy = nullptr;
        g_chkShowIgnored = nullptr;
        g_chkAutoBackup = nullptr;
        g_panelStarted = false;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

// ===========================================================================
// public entry: panel embedded in the main window's tab page
// ===========================================================================
HWND CreateSoftwarePanel(HINSTANCE inst, HWND parent, int x, int y, int width, int height,
                         const std::wstring& configPath) {
    g_inst = inst;
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&icc);
    if (!g_font) g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    if (!g_classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SoftwareWndProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = kSoftwarePanelClass;
        if (!RegisterClassExW(&wc)) return nullptr;
        g_classRegistered = true;
    }

    g_configPath = configPath;  // empty = built-in catalogue, never written
    g_ignored.clear();
    g_sessionRoots.clear();
    g_sessionRecursive = -1;
    g_proxyOverrideActive = false;
    g_proxyOverrideConfig = HttpProxyConfig();
    HttpSetProxyConfig(HttpProxyConfig());
    g_detectStatus = DetectionStatus::Loading;

    HWND panel = CreateWindowExW(0, kSoftwarePanelClass, L"",
                                 WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, x, y, width, height,
                                 parent, (HMENU)(INT_PTR)IDC_SW_PANEL, g_inst, nullptr);
    if (!panel) return nullptr;
    RECT rc{};
    GetClientRect(panel, &rc);
    LayoutPanel(rc.right, rc.bottom);
    return panel;
}

void ActivateSoftwarePanel() {
    if (!g_win) return;
    if (!g_panelStarted) {
        g_panelStarted = true;
        AppendLog(L"软件检测与升级：默认检测 %LOCALAPPDATA%\\Programs、%USERPROFILE%\\AppData\\Local\\Programs、"
                  L"C:\\Program Files (x86)、C:\\Program Files、D:\\Common\\CodeTools。");
        if (g_configPath.empty())
            AppendLog(L"配置：内置软件目录（全部编译在 exe 内，不生成配置文件）");
        else
            AppendLog(L"配置：读取外部文件（只读，不会创建）：" + g_configPath);
        AppendLog(L"便携模式：忽略状态仅本次运行有效；引擎临时文件在退出时清理。");
        StartDetection();
    }
}

void ShutdownSoftwareEngines() {
    // Upgrades load their own 7z.dll instance on the worker thread, so nothing is
    // kept loaded here between upgrades.
}

bool IsSoftwarePanelBusy() {
    return g_activeUpgrades.load() > 0 || g_detecting.load();
}
