#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "resource.h"
#include "util.h"
#include "sevenzip.h"
#include "cli7za.h"
#include "package.h"
#include "software.h"
#include "softwareui.h"
#include "softwarecli.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

// ===========================================================================
// shared engines (one background job at a time)
// ===========================================================================
static SevenZipEngine g_z7;
static Cli7zaEngine g_zcli;

static bool Ensure7zEngine(std::wstring& error, const LogFn& log) {
    if (g_z7.IsLoaded()) return true;
    std::wstring path = EnsureEngineFile(IDR_7ZDLL, L"7z.dll", error);
    if (path.empty()) return false;
    if (log) log(L"7z.dll extracted to: " + path);
    return g_z7.Load(path, error);
}

static bool EnsureCliEngine(std::wstring& error, const LogFn& log) {
    if (g_zcli.IsLoaded()) return true;
    if (!g_zcli.Load(error)) return false;
    if (log) log(L"7za.exe extracted to: " + g_zcli.ExePath());
    return true;
}

// Single-file portable build: nothing is written outside the exe.  All engines are
// extracted into a per-session %TEMP% folder; shut them down (so the files unlock)
// and delete that folder before returning.
static void ShutdownEnginesAndCleanup() {
    ShutdownSoftwareEngines();
    g_z7.Unload();
    CleanupSessionEngineDir();
}

// ===========================================================================
// CLI mode
// ===========================================================================
static int CliUsage() {
    CliOut(L"electron-builder-checked <command> [options]");
    CliOut(L"");
    CliOut(L"Commands:");
    CliOut(L"  inspect <exe>                                 detect Electron package");
    CliOut(L"  extract <exe> -o <dir> [--engine dll|cli] [--force]");
    CliOut(L"  apply   <exe> --target <portable dir> [--engine dll|cli] [--no-backup] [--force]");
    CliOut(L"");
    CliOut(L"--engine dll: in-process 7z.dll (default); cli: external 7za.exe.");
    CliOut(L"apply keeps data\\, version.dll and portable.ini in the target directory.");
    return 2;
}

static int RunCli(int argc, wchar_t** argv) {
    CliInit();
    if (argc < 3) return CliUsage();

    std::wstring cmd = argv[2];
    if (cmd == L"software") return RunSoftwareCliCommand(argc, argv);
    std::wstring input = (argc >= 4) ? argv[3] : L"";
    std::wstring outDir, target;
    int engine = 0;
    bool force = false, noBackup = false;

    for (int i = 4; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"-o" && i + 1 < argc) outDir = argv[++i];
        else if (a == L"--target" && i + 1 < argc) target = argv[++i];
        else if (a == L"--engine" && i + 1 < argc) {
            std::wstring e = argv[++i];
            engine = (_wcsicmp(e.c_str(), L"cli") == 0) ? 1 : 0;
        } else if (a == L"--force") force = true;
        else if (a == L"--no-backup") noBackup = true;
        else if (a == L"--help" || a == L"-h") return CliUsage();
    }

    LogFn log = [](const std::wstring& s) { CliOut(L"[log] %ls", s.c_str()); };
    std::wstring error;

    auto loadEngines = [&]() -> bool {
        if (!Ensure7zEngine(error, log)) { CliOut(L"ERROR=7z.dll load failed: %ls", error.c_str()); return false; }
        if (engine == 1) EnsureCliEngine(error, log);
        return true;
    };

    if (cmd == L"inspect") {
        if (input.empty()) return CliUsage();
        if (!loadEngines()) return 3;
        PackageInfo info;
        if (!InspectInput(input, &g_z7, info, log)) {
            CliOut(L"OK=0");
            CliOut(L"ERROR=%ls", info.error.c_str());
            return 3;
        }
        CliOut(L"OK=1");
        CliOut(L"TYPE=%ls", info.isInstalledApp ? L"installed" : (info.isArchive ? L"archive" : L"unknown"));
        CliOut(L"KIND=%ls", info.kind.c_str());
        CliOut(L"HANDLER=%ls", info.handler.c_str());
        CliOut(L"ITEMS=%u", info.items);
        CliOut(L"ELECTRON=%d", info.isElectron ? 1 : 0);
        CliOut(L"APP_NAME=%ls", info.appName.c_str());
        CliOut(L"APP_VERSION=%ls", info.appVersion.c_str());
        CliOut(L"ELECTRON_VERSION=%ls", info.electronVersion.c_str());
        return 0;
    }

    if (cmd == L"extract") {
        if (input.empty() || outDir.empty()) return CliUsage();
        if (!force) {
            if (DirExists(outDir)) {
                std::wstring pattern = JoinPath(outDir, L"*");
                WIN32_FIND_DATAW fd;
                HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    FindClose(h);
                    CliOut(L"OK=0");
                    CliOut(L"ERROR=output directory is not empty (use --force)");
                    return 4;
                }
            }
        } else {
            DeleteTreeBestEffort(outDir);
        }
        if (!loadEngines()) return 3;
        if (!ExtractPackage(input, outDir, engine, &g_z7, &g_zcli, log, nullptr, error)) {
            CliOut(L"OK=0");
            CliOut(L"ERROR=%ls", error.c_str());
            return 4;
        }
        PackageInfo info;
        InspectExtracted(outDir, info);
        CliOut(L"OK=1");
        CliOut(L"OUT=%ls", outDir.c_str());
        CliOut(L"ELECTRON=%d", info.isElectron ? 1 : 0);
        CliOut(L"APP_NAME=%ls", info.appName.c_str());
        CliOut(L"APP_VERSION=%ls", info.appVersion.c_str());
        CliOut(L"ELECTRON_VERSION=%ls", info.electronVersion.c_str());
        return 0;
    }

    if (cmd == L"apply") {
        if (input.empty() || target.empty()) return CliUsage();
        if (!DirExists(target)) {
            CliOut(L"OK=0");
            CliOut(L"ERROR=target directory does not exist: %ls", target.c_str());
            return 5;
        }
        std::wstring temp = JoinPath(TempDir(), L"electron-builder-checked-apply");
        DeleteTreeBestEffort(temp);
        if (!MakeDirs(temp)) { CliOut(L"OK=0"); CliOut(L"ERROR=cannot create temp directory"); return 5; }
        if (!loadEngines()) { DeleteTreeBestEffort(temp); return 3; }
        if (!ExtractPackage(input, temp, engine, &g_z7, &g_zcli, log, nullptr, error)) {
            CliOut(L"OK=0");
            CliOut(L"ERROR=extract failed: %ls", error.c_str());
            DeleteTreeBestEffort(temp);
            return 4;
        }
        bool ok = ApplyExtracted(temp, target, force, !noBackup, log, nullptr, error);
        DeleteTreeBestEffort(temp);
        if (!ok) {
            CliOut(L"OK=0");
            CliOut(L"ERROR=%ls", error.c_str());
            return 5;
        }
        CliOut(L"OK=1");
        CliOut(L"TARGET=%ls", target.c_str());
        return 0;
    }

    return CliUsage();
}

// ===========================================================================
// GUI
// ===========================================================================
static HINSTANCE g_inst;
static HWND g_hwnd;
static std::wstring g_guiConfigPath;  // optional read-only --config <file> for the GUI
static HWND g_editInput, g_editOut, g_editTarget, g_btnInput, g_btnOut, g_btnTarget;
static HWND g_btnDetect, g_btnExtract, g_btnApply;
static HWND g_tab, g_pageExisting, g_pageSoftware, g_softwarePanel;
static HWND g_radioDll, g_radioCli, g_checkBackup, g_checkDeleteExtracted;
static HWND g_progress, g_status, g_logView;
static HFONT g_font;
static bool g_busy = false;
static std::wstring g_extractedDir, g_extractedInput;

enum class JobKind { None, Detect, Extract, Apply };
static JobKind g_job = JobKind::None;
static std::wstring g_jobInput, g_jobOut, g_jobTarget, g_jobEngineNote;
static bool g_jobBackup = true, g_jobDeleteExtracted = true, g_jobAutoExtract = false;
static int g_jobEngine = 0;
static bool g_jobOk = false;
static std::wstring g_jobError;
static PackageInfo g_lastInfo;

static void UiLog(const std::wstring& line) {
    if (!g_hwnd) return;
    PostMessageW(g_hwnd, WM_APP_LOG, 0, (LPARAM)new std::wstring(line));
}
static void UiProgress(int pct) {
    if (!g_hwnd) return;
    PostMessageW(g_hwnd, WM_APP_PROGRESS, (WPARAM)pct, 0);
}

static std::wstring GetWindowTextStr(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s((size_t)n + 1, L'\0');
    GetWindowTextW(h, &s[0], n + 1);
    s.resize((size_t)n);
    return s;
}

static void SetEditText(HWND h, const std::wstring& s) {
    SetWindowTextW(h, s.c_str());
}

static void SetControlsEnabled(bool enabled) {
    EnableWindow(g_btnDetect, enabled);
    EnableWindow(g_btnExtract, enabled);
    EnableWindow(g_btnApply, enabled);
    EnableWindow(g_radioDll, enabled);
    EnableWindow(g_radioCli, enabled);
    EnableWindow(g_btnInput, enabled);
    EnableWindow(g_btnOut, enabled);
    EnableWindow(g_btnTarget, enabled);
    EnableWindow(g_checkBackup, enabled);
    EnableWindow(g_checkDeleteExtracted, enabled);
}

static std::wstring NormalPath(const std::wstring& path) {
    if (path.empty()) return std::wstring();
    std::wstring p = FullPath(path);
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p;
}

static bool SamePath(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    return _wcsicmp(NormalPath(a).c_str(), NormalPath(b).c_str()) == 0;
}

// True when child is parent itself or lives below parent.
static bool PathContains(const std::wstring& parent, const std::wstring& child) {
    std::wstring p = NormalPath(parent), c = NormalPath(child);
    if (p.empty() || c.empty()) return false;
    if (_wcsicmp(p.c_str(), c.c_str()) == 0) return true;
    if (p.back() != L'\\') p += L'\\';
    return c.size() > p.size() && _wcsnicmp(c.c_str(), p.c_str(), p.size()) == 0;
}

static bool CanDeleteExtracted(const std::wstring& dir, const std::wstring& target,
                               const std::wstring& input, std::wstring& reason) {
    std::wstring p = NormalPath(dir);
    if (p.empty() || p.size() <= 3) { reason = L"解包目录为空或是磁盘根目录"; return false; }
    wchar_t volume[MAX_PATH] = {};
    if (GetVolumePathNameW(p.c_str(), volume, _countof(volume)) && SamePath(p, volume)) {
        reason = L"解包目录是磁盘根目录";
        return false;
    }
    if (PathContains(p, target)) { reason = L"解包目录包含便携目标目录"; return false; }
    if (!input.empty() && PathContains(p, input)) { reason = L"解包目录包含原始安装包"; return false; }
    return true;
}

static bool RunExtractJob(const LogFn& log, const ProgressFn& progress, std::wstring& error) {
    if (!g_jobEngineNote.empty()) log(g_jobEngineNote);
    if (!Ensure7zEngine(error, log)) return false;
    if (g_jobEngine == 1) EnsureCliEngine(error, log);
    if (!ExtractPackage(g_jobInput, g_jobOut, g_jobEngine, &g_z7, &g_zcli, log, progress, error))
        return false;
    PackageInfo info;
    InspectExtracted(g_jobOut, info);
    log(std::wstring(L"Output: ") + g_jobOut);
    if (!info.appName.empty()) log(L"App name: " + info.appName);
    if (!info.appVersion.empty()) log(L"App version: " + info.appVersion);
    if (!info.electronVersion.empty()) log(L"Electron version: " + info.electronVersion);
    if (!info.isElectron) log(L"Warning: no Electron markers found in the extracted output.");
    g_extractedDir = g_jobOut;
    g_extractedInput = g_jobInput;
    return true;
}

static DWORD WINAPI WorkerProc(LPVOID) {
    std::wstring error;
    g_jobOk = false;
    g_jobError.clear();
    LogFn log = [](const std::wstring& s) { UiLog(s); };
    ProgressFn progress = [](int pct) { UiProgress(pct); };

    switch (g_job) {
    case JobKind::Detect: {
        if (!Ensure7zEngine(error, log)) { g_jobError = error; break; }
        PackageInfo info;
        if (!InspectInput(g_jobInput, &g_z7, info, log)) { g_jobError = info.error; break; }
        g_lastInfo = info;
        g_jobOk = true;
        log(std::wstring(L"Kind: ") + info.kind);
        if (!info.appName.empty()) log(L"App name: " + info.appName);
        if (!info.appVersion.empty()) log(L"App version: " + info.appVersion);
        if (!info.electronVersion.empty()) log(L"Electron version: " + info.electronVersion);
        if (info.isInstalledApp) {
            std::wstring dir = DirExists(g_jobInput) ? g_jobInput : ParentDir(g_jobInput);
            if (FileExists(JoinPath(dir, L"version.dll")))
                PostMessageW(g_hwnd, WM_APP_TARGET, 0, (LPARAM)new std::wstring(dir));
        }
        break;
    }
    case JobKind::Extract: {
        if (!RunExtractJob(log, progress, error)) { g_jobError = error; break; }
        g_jobOk = true;
        break;
    }
    case JobKind::Apply: {
        if (g_jobAutoExtract && !RunExtractJob(log, progress, error)) { g_jobError = error; break; }
        if (g_extractedDir.empty() || !DirExists(g_extractedDir)) {
            g_jobError = L"解包目录不存在，无法应用。";
            break;
        }
        std::wstring extracted = g_extractedDir;
        // GUI apply is always allowed; existing shim/configuration files are preserved.
        if (!ApplyExtracted(extracted, g_jobTarget, true, g_jobBackup, log, progress, error)) {
            g_jobError = error;
            break;
        }
        if (g_jobDeleteExtracted) {
            std::wstring reason;
            if (!CanDeleteExtracted(extracted, g_jobTarget, g_extractedInput, reason)) {
                log(L"未删除解包目录（" + reason + L"）: " + extracted);
            } else {
                DeleteTreeBestEffort(extracted);
                if (DirExists(extracted)) log(L"警告：解包目录未能完全删除: " + extracted);
                else {
                    log(L"已删除解包目录: " + extracted);
                    g_extractedDir.clear();
                    g_extractedInput.clear();
                }
            }
        } else {
            log(L"保留解包目录: " + extracted);
        }
        g_jobOk = true;
        break;
    }
    default:
        break;
    }
    PostMessageW(g_hwnd, WM_APP_DONE, g_jobOk ? 1 : 0, 0);
    return 0;
}

static bool DirectoryNotEmpty(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(FixLongPath(JoinPath(dir, L"*")).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return true;
}

static bool PrepareOutputDirectory(const std::wstring& outDir) {
    if (!DirExists(outDir)) return true;
    if (!DirectoryNotEmpty(outDir)) return true;
    if (MessageBoxW(g_hwnd, L"输出目录已存在且非空，是否清空后继续？",
                    L"确认", MB_YESNO | MB_ICONQUESTION) != IDYES) return false;
    DeleteTreeBestEffort(outDir);
    if (DirectoryNotEmpty(outDir)) {
        MessageBoxW(g_hwnd, L"无法清空输出目录，请检查文件占用或权限。", L"错误", MB_ICONWARNING);
        return false;
    }
    return true;
}

static const wchar_t* EngineName(int engine) {
    return engine == 1 ? L"7za.exe（外部进程）" : L"7z.dll（进程内）";
}

// Heuristic policy for GUI jobs: use the external engine for large installers
// or when available physical memory is low. The user can override a mismatch.
static bool PrepareEngineChoice() {
    g_jobEngineNote.clear();
    HANDLE h = CreateFileW(FixLongPath(g_jobInput).c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    CloseHandle(h);
    MEMORYSTATUSEX memory{ sizeof(memory) };
    GlobalMemoryStatusEx(&memory);
    uint64_t bytes = (uint64_t)size.QuadPart;
    uint64_t available = memory.ullAvailPhys;
    const uint64_t largeThreshold = 256ull * 1024 * 1024;
    const uint64_t baseWorkingSet = 512ull * 1024 * 1024;
    uint64_t workingSet = std::max<uint64_t>(baseWorkingSet, bytes / 4);
    bool large = bytes >= largeThreshold;
    bool lowMemory = available > 0 && available < workingSet;
    int recommended = (large || lowMemory) ? 1 : 0;
    std::wstring reason = large ? L"安装包较大" : lowMemory ? L"可用物理内存偏低" : L"安装包较小且可用内存充足";

    if (recommended != g_jobEngine) {
        std::wstring message = L"软件建议使用：" + std::wstring(EngineName(recommended)) +
            L"\n原因：" + reason +
            L"\n安装包大小：" + FormatSize(bytes) +
            L"\n可用物理内存：" + FormatSize(available) +
            L"\n\n界面当前选择：" + EngineName(g_jobEngine) +
            L"\n\n点击“是”使用软件建议；点击“否”保持界面选择；点击“取消”中止本次操作。";
        int choice = MessageBoxW(g_hwnd, message.c_str(), L"解包引擎选择",
                                 MB_YESNOCANCEL | MB_ICONQUESTION);
        if (choice == IDCANCEL) return false;
        if (choice == IDYES) g_jobEngine = recommended;
    }
    SendMessageW(g_radioDll, BM_SETCHECK, g_jobEngine == 0 ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_radioCli, BM_SETCHECK, g_jobEngine == 1 ? BST_CHECKED : BST_UNCHECKED, 0);
    g_jobEngineNote = L"安装包大小: " + FormatSize(bytes) + L", 可用物理内存: " + FormatSize(available) +
        L"; 使用 " + EngineName(g_jobEngine) + L"（软件建议: " + EngineName(recommended) + L"，" + reason + L"）";
    return true;
}

static void StartJob(JobKind kind) {
    if (g_busy) return;
    if (kind == JobKind::Detect || kind == JobKind::Extract || kind == JobKind::Apply)
        SetWindowTextW(g_logView, L"");

    g_job = kind;
    g_jobInput = GetWindowTextStr(g_editInput);
    g_jobOut = GetWindowTextStr(g_editOut);
    g_jobTarget = GetWindowTextStr(g_editTarget);
    g_jobEngine = SendMessageW(g_radioCli, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
    g_jobBackup = SendMessageW(g_checkBackup, BM_GETCHECK, 0, 0) == BST_CHECKED;
    g_jobDeleteExtracted = SendMessageW(g_checkDeleteExtracted, BM_GETCHECK, 0, 0) == BST_CHECKED;
    g_jobAutoExtract = false;
    g_jobEngineNote.clear();

    if (kind == JobKind::Detect && g_jobInput.empty()) {
        MessageBoxW(g_hwnd, L"请先选择安装包或应用 exe。", L"提示", MB_ICONINFORMATION);
        return;
    }
    if (kind == JobKind::Extract) {
        if (g_jobInput.empty()) {
            MessageBoxW(g_hwnd, L"请先选择安装包或应用 exe。", L"提示", MB_ICONINFORMATION);
            return;
        }
        if (g_jobOut.empty()) {
            std::wstring autoOut = JoinPath(ParentDir(g_jobInput), BaseNameNoExt(g_jobInput) + L"-unpacked");
            SetEditText(g_editOut, autoOut);
            g_jobOut = autoOut;
        }
        if (!PrepareEngineChoice()) return;
        if (PathContains(g_jobOut, g_jobInput)) {
            MessageBoxW(g_hwnd, L"解包输出目录不能包含原始安装包，请选择其他目录。", L"提示", MB_ICONINFORMATION);
            return;
        }
        if (!PrepareOutputDirectory(g_jobOut)) return;
        if (SamePath(g_extractedDir, g_jobOut)) { g_extractedDir.clear(); g_extractedInput.clear(); }
    }
    if (kind == JobKind::Apply) {
        if (g_jobTarget.empty()) {
            MessageBoxW(g_hwnd, L"请先选择便携目标目录。", L"提示", MB_ICONINFORMATION);
            return;
        }
        bool inputMatches = g_jobInput.empty() || SamePath(g_extractedInput, g_jobInput);
        bool outputMatches = g_jobOut.empty() || SamePath(g_extractedDir, g_jobOut);
        bool reuse = !g_extractedDir.empty() && DirExists(g_extractedDir) && inputMatches && outputMatches;
        if (reuse) {
            g_jobOut = g_extractedDir;
            SetEditText(g_editOut, g_jobOut);
        } else {
            // Apply is a complete operation: unpack first when no matching
            // extraction from this session is available.
            g_jobAutoExtract = true;
            if (g_jobInput.empty()) {
                MessageBoxW(g_hwnd, L"没有可复用的解包结果，请先选择安装包。", L"提示", MB_ICONINFORMATION);
                return;
            }
            if (g_jobOut.empty()) {
                g_jobOut = JoinPath(ParentDir(g_jobInput), BaseNameNoExt(g_jobInput) + L"-unpacked");
                SetEditText(g_editOut, g_jobOut);
            }
            if (!PrepareEngineChoice()) return;
            if (PathContains(g_jobOut, g_jobInput)) {
                MessageBoxW(g_hwnd, L"解包输出目录不能包含原始安装包，请选择其他目录。", L"提示", MB_ICONINFORMATION);
                return;
            }
            if (PathContains(g_jobOut, g_jobTarget)) {
                MessageBoxW(g_hwnd, L"解包输出目录不能是便携目标目录或其上级目录。", L"提示", MB_ICONINFORMATION);
                return;
            }
            if (!PrepareOutputDirectory(g_jobOut)) return;
            if (SamePath(g_extractedDir, g_jobOut)) { g_extractedDir.clear(); g_extractedInput.clear(); }
        }
    }

    g_busy = true;
    SetControlsEnabled(false);
    SetWindowTextW(g_status, L"处理中...");
    SendMessageW(g_progress, PBM_SETPOS, 0, 0);
    HANDLE th = CreateThread(nullptr, 0, WorkerProc, nullptr, 0, nullptr);
    if (th) CloseHandle(th);
}

static void BrowseFile() {
    wchar_t file[MAX_PATH * 2] = {};
    std::wstring cur = GetWindowTextStr(g_editInput);
    if (!cur.empty()) wcscpy_s(file, cur.c_str());
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"程序/安装包 (*.exe;*.7z;*.zip)\0*.exe;*.7z;*.zip\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = _countof(file);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        SetEditText(g_editInput, file);
        std::wstring in = file;
        std::wstring out = JoinPath(ParentDir(in), BaseNameNoExt(in) + L"-unpacked");
        if (GetWindowTextLengthW(g_editOut) == 0) SetEditText(g_editOut, out);
    }
}

static void BrowseFolder(HWND edit) {
    BROWSEINFOW bi{};
    bi.hwndOwner = g_hwnd;
    bi.lpszTitle = L"选择目录";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t path[MAX_PATH * 2];
        if (SHGetPathFromIDListW(pidl, path)) SetEditText(edit, path);
        CoTaskMemFree(pidl);
    }
}

static HWND CreateText(HWND parent, const wchar_t* text, int x, int y, int w, int h, DWORD style, int id) {
    HWND hw = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | style,
                              x, y, w, h, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(hw, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hw;
}

static HWND CreateButton(HWND parent, const wchar_t* text, int x, int y, int w, int h, int id) {
    HWND hw = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                              x, y, w, h, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(hw, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hw;
}

static HWND CreateEdit(HWND parent, int x, int y, int w, int h, int id) {
    HWND hw = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                              x, y, w, h, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(hw, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hw;
}

// ===========================================================================
// tabbed layout: page container class + layout helpers
// ===========================================================================
static const wchar_t* kPageClass = L"EbcTabPage";

static LRESULT CALLBACK PageProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND:
    case WM_NOTIFY:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        // Controls live on a page window; forward their notifications to the
        // main window so the existing handlers keep working unchanged.
        if (HWND parent = GetParent(hwnd)) return SendMessageW(parent, msg, wp, lp);
        break;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wp, &rc, (HBRUSH)(COLOR_BTNFACE + 1));
        return 1;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool EnsurePageClass() {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = PageProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = kPageClass;
    registered = RegisterClassExW(&wc) != 0;
    return registered;
}

static HWND CreatePage(HWND parent, int id) {
    HWND page = CreateWindowExW(0, kPageClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0,
                                10, 10, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    if (page) SendMessageW(page, WM_SETFONT, (WPARAM)g_font, TRUE);
    return page;
}

static RECT TabDisplayRect() {
    RECT rc{};
    if (!g_tab) return rc;
    GetClientRect(g_tab, &rc);
    SendMessageW(g_tab, TCM_ADJUSTRECT, FALSE, (LPARAM)&rc);
    MapWindowPoints(g_tab, g_hwnd, (POINT*)&rc, 2);
    return rc;
}

static void LayoutExistingPage() {
    if (!g_pageExisting) return;
    RECT rc{};
    GetClientRect(g_pageExisting, &rc);
    int w = rc.right;
    if (w < 300) w = 300;
    int editW = w - 155 - 92 - 12;
    if (editW < 180) editW = 180;
    int browseX = 155 + editW + 8;
    if (g_editInput) {
        MoveWindow(g_editInput, 155, 12, editW, 24, TRUE);
        MoveWindow(g_btnInput, browseX, 12, 80, 24, TRUE);
    }
    if (g_editOut) {
        MoveWindow(g_editOut, 155, 44, editW, 24, TRUE);
        MoveWindow(g_btnOut, browseX, 44, 80, 24, TRUE);
    }
    if (g_editTarget) {
        MoveWindow(g_editTarget, 155, 76, editW, 24, TRUE);
        MoveWindow(g_btnTarget, browseX, 76, 80, 24, TRUE);
    }
    if (g_progress) MoveWindow(g_progress, 12, 181, w - 24, 18, TRUE);
    if (g_status) MoveWindow(g_status, 12, 205, w - 24, 22, TRUE);
    int logH = rc.bottom - 231 - 12;
    if (logH < 120) logH = 120;
    if (g_logView) MoveWindow(g_logView, 12, 231, w - 24, logH, TRUE);
}

static void LayoutMainWindow() {
    if (!g_hwnd || !g_tab) return;
    RECT cr{};
    GetClientRect(g_hwnd, &cr);
    int tabW = cr.right - 16;
    int tabH = cr.bottom - 16;
    if (tabW < 200) tabW = 200;
    if (tabH < 200) tabH = 200;
    MoveWindow(g_tab, 8, 8, tabW, tabH, TRUE);
    RECT pr = TabDisplayRect();
    int pw = pr.right - pr.left;
    int ph = pr.bottom - pr.top;
    if (pw < 100) pw = 100;
    if (ph < 100) ph = 100;
    if (g_pageExisting) MoveWindow(g_pageExisting, pr.left, pr.top, pw, ph, TRUE);
    if (g_pageSoftware) MoveWindow(g_pageSoftware, pr.left, pr.top, pw, ph, TRUE);
    LayoutExistingPage();
    if (g_softwarePanel) MoveWindow(g_softwarePanel, 0, 0, pw, ph, TRUE);
    // Child pages are plain windows; after a geometry change make sure their
    // content (and the software list) is repainted instead of staying blank.
    if (g_pageSoftware) RedrawWindow(g_pageSoftware, nullptr, nullptr,
                                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    if (g_pageExisting) RedrawWindow(g_pageExisting, nullptr, nullptr,
                                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

static void SelectTab(int index) {
    if (!g_tab) return;
    TabCtrl_SetCurSel(g_tab, index);
    if (g_pageExisting) ShowWindow(g_pageExisting, index == 0 ? SW_SHOW : SW_HIDE);
    if (g_pageSoftware) ShowWindow(g_pageSoftware, index == 1 ? SW_SHOW : SW_HIDE);
    if (index == 1) ActivateSoftwarePanel();
}

static void OnCreate(HWND hwnd) {
    g_hwnd = hwnd;
    g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    EnsurePageClass();

    g_tab = CreateWindowExW(0, WC_TABCONTROLW, L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | TCS_HOTTRACK, 8, 8, 400, 300,
                            hwnd, (HMENU)(INT_PTR)IDC_MAIN_TAB, g_inst, nullptr);
    SendMessageW(g_tab, WM_SETFONT, (WPARAM)g_font, TRUE);
    TCITEMW tabItem{};
    tabItem.mask = TCIF_TEXT;
    tabItem.pszText = const_cast<wchar_t*>(L"安装包升级");
    SendMessageW(g_tab, TCM_INSERTITEMW, 0, (LPARAM)&tabItem);
    tabItem.pszText = const_cast<wchar_t*>(L"软件检测与升级");
    SendMessageW(g_tab, TCM_INSERTITEMW, 1, (LPARAM)&tabItem);

    g_pageExisting = CreatePage(hwnd, IDC_PAGE_EXISTING);
    g_pageSoftware = CreatePage(hwnd, IDC_PAGE_SOFTWARE);

    // ---- page 1: the original installer / unpack / apply UI ---------------
    CreateText(g_pageExisting, L"安装包 / 应用 EXE：", 12, 15, 140, 22, SS_LEFT, 0);
    g_editInput = CreateEdit(g_pageExisting, 155, 12, 500, 24, IDC_INPUT_EDIT);
    g_btnInput = CreateButton(g_pageExisting, L"浏览...", 665, 12, 80, 24, IDC_INPUT_BROWSE);

    CreateText(g_pageExisting, L"解包输出目录：", 12, 47, 140, 22, SS_LEFT, 0);
    g_editOut = CreateEdit(g_pageExisting, 155, 44, 500, 24, IDC_OUT_EDIT);
    g_btnOut = CreateButton(g_pageExisting, L"浏览...", 665, 44, 80, 24, IDC_OUT_BROWSE);

    CreateText(g_pageExisting, L"便携目标目录：", 12, 79, 140, 22, SS_LEFT, 0);
    g_editTarget = CreateEdit(g_pageExisting, 155, 76, 500, 24, IDC_TARGET_EDIT);
    g_btnTarget = CreateButton(g_pageExisting, L"浏览...", 665, 76, 80, 24, IDC_TARGET_BROWSE);

    CreateText(g_pageExisting, L"解包引擎：", 12, 111, 90, 22, SS_LEFT, 0);
    g_radioDll = CreateWindowExW(0, L"BUTTON", L"7z.dll（进程内，默认）",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON | WS_GROUP,
                                 100, 111, 220, 22, g_pageExisting, (HMENU)(INT_PTR)IDC_ENGINE_DLL,
                                 g_inst, nullptr);
    g_radioCli = CreateWindowExW(0, L"BUTTON", L"7za.exe（外部进程，大文件）",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
                                 330, 111, 300, 22, g_pageExisting, (HMENU)(INT_PTR)IDC_ENGINE_CLI,
                                 g_inst, nullptr);
    SendMessageW(g_radioDll, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageW(g_radioCli, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageW(g_radioDll, BM_SETCHECK, BST_CHECKED, 0);

    g_btnDetect = CreateButton(g_pageExisting, L"检测", 12, 141, 100, 28, IDC_DETECT);
    g_btnExtract = CreateButton(g_pageExisting, L"解包", 122, 141, 100, 28, IDC_EXTRACT);
    g_btnApply = CreateButton(g_pageExisting, L"应用到便携目录", 232, 141, 150, 28, IDC_APPLY);
    g_checkBackup = CreateWindowExW(0, L"BUTTON", L"覆盖前备份",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                    400, 145, 150, 22, g_pageExisting, (HMENU)(INT_PTR)IDC_BACKUP,
                                    g_inst, nullptr);
    SendMessageW(g_checkBackup, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageW(g_checkBackup, BM_SETCHECK, BST_CHECKED, 0);
    g_checkDeleteExtracted = CreateWindowExW(0, L"BUTTON", L"删除解包目录",
                                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                             560, 145, 200, 22, g_pageExisting,
                                             (HMENU)(INT_PTR)IDC_DELETE_EXTRACTED, g_inst, nullptr);
    SendMessageW(g_checkDeleteExtracted, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageW(g_checkDeleteExtracted, BM_SETCHECK, BST_CHECKED, 0);

    g_progress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr, WS_CHILD | WS_VISIBLE,
                                 12, 181, 733, 18, g_pageExisting, (HMENU)(INT_PTR)IDC_PROGRESS,
                                 g_inst, nullptr);
    SendMessageW(g_progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

    g_status = CreateText(g_pageExisting, L"就绪。选择安装包后点击“检测”。", 12, 205, 733, 22,
                          SS_LEFT, IDC_STATUS);
    g_logView = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
                                    ES_AUTOVSCROLL,
                                12, 231, 733, 340, g_pageExisting, (HMENU)(INT_PTR)IDC_LOG, g_inst,
                                nullptr);
    SendMessageW(g_logView, WM_SETFONT, (WPARAM)g_font, TRUE);

    // ---- page 2: software detection / upgrade panel ------------------------
    RECT pr = TabDisplayRect();
    int pw = pr.right - pr.left;
    int ph = pr.bottom - pr.top;
    if (pw < 100) pw = 100;
    if (ph < 100) ph = 100;
    g_softwarePanel = CreateSoftwarePanel(g_inst, g_pageSoftware, 0, 0, pw, ph, g_guiConfigPath);
    ShowWindow(g_pageSoftware, SW_HIDE);
    LayoutMainWindow();
}

static void AppendLogText(const std::wstring& text) {
    int len = GetWindowTextLengthW(g_logView);
    SendMessageW(g_logView, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    std::wstring line = text + L"\r\n";
    SendMessageW(g_logView, EM_REPLACESEL, FALSE, (LPARAM)line.c_str());
    SendMessageW(g_logView, EM_SCROLLCARET, 0, 0);
}

static void OnDropFiles(HDROP drop) {
    UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    if (n > 0) {
        wchar_t file[MAX_PATH * 2];
        DragQueryFileW(drop, 0, file, _countof(file));
        SetEditText(g_editInput, file);
        std::wstring in = file;
        std::wstring out = JoinPath(ParentDir(in), BaseNameNoExt(in) + L"-unpacked");
        SetEditText(g_editOut, out);
        DragFinish(drop);
        StartJob(JobKind::Detect);
    } else {
        DragFinish(drop);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        OnCreate(hwnd);
        DragAcceptFiles(hwnd, TRUE);
        AppendLogText(L"electron-builder-checked：Electron 便携升级助手");
        AppendLogText(L"解包和应用时会根据安装包大小与可用内存推荐引擎；Inno Setup 使用内置引擎。");
        AppendLogText(L"可直接点击“应用到便携目录”自动解包并复制；已有 version.dll 和 portable.ini 会保留。");
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lp;
        RECT rc = { 0, 0, 900, 600 };
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        mmi->ptMinTrackSize.x = rc.right - rc.left;
        mmi->ptMinTrackSize.y = rc.bottom - rc.top;
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) LayoutMainWindow();
        return 0;
    case WM_EXITSIZEMOVE: {
        // Finish a resize/drag with a synchronous full repaint of the visible page
        // so the software list never stays blank until a tab switch.
        HWND active = (g_pageSoftware && IsWindowVisible(g_pageSoftware)) ? g_pageSoftware
                                                                          : g_pageExisting;
        if (active) {
            RedrawWindow(active, nullptr, nullptr,
                         RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        }
        return 0;
    }
    case WM_NOTIFY: {
        LPNMHDR hdr = (LPNMHDR)lp;
        if (hdr && hdr->hwndFrom == g_tab && hdr->code == TCN_SELCHANGE) {
            SelectTab(TabCtrl_GetCurSel(g_tab));
            return 0;
        }
        break;
    }
    case WM_APP_LOG: {
        std::wstring* s = (std::wstring*)lp;
        if (s) { AppendLogText(*s); delete s; }
        return 0;
    }
    case WM_APP_PROGRESS:
        if (wp <= 100) SendMessageW(g_progress, PBM_SETPOS, wp, 0);
        return 0;
    case WM_APP_TARGET: {
        std::wstring* s = (std::wstring*)lp;
        if (s) { if (GetWindowTextLengthW(g_editTarget) == 0) SetEditText(g_editTarget, *s); delete s; }
        return 0;
    }
    case WM_APP_DONE:
        g_busy = false;
        SetControlsEnabled(true);
        if (wp == 0) {
            SetWindowTextW(g_status, L"失败");
            MessageBoxW(hwnd, g_jobError.empty() ? L"操作失败" : g_jobError.c_str(), L"错误", MB_ICONWARNING);
        } else {
            if (g_job == JobKind::Detect) SetWindowTextW(g_status, L"检测完成");
            else if (g_job == JobKind::Extract) SetWindowTextW(g_status, L"解包完成");
            else if (g_job == JobKind::Apply) SetWindowTextW(g_status, L"已应用，请启动应用验证。");
            else SetWindowTextW(g_status, L"完成");
        }
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        switch (id) {
        case IDC_INPUT_BROWSE: BrowseFile(); return 0;
        case IDC_OUT_BROWSE: BrowseFolder(g_editOut); return 0;
        case IDC_TARGET_BROWSE: BrowseFolder(g_editTarget); return 0;
        case IDC_DETECT: StartJob(JobKind::Detect); return 0;
        case IDC_EXTRACT: StartJob(JobKind::Extract); return 0;
        case IDC_APPLY: StartJob(JobKind::Apply); return 0;
        default: break;
        }
        if (HIWORD(wp) == EN_CHANGE && id == IDC_INPUT_EDIT) {
            std::wstring in = GetWindowTextStr(g_editInput);
            if (!in.empty() && GetWindowTextLengthW(g_editOut) == 0)
                SetEditText(g_editOut, JoinPath(ParentDir(in), BaseNameNoExt(in) + L"-unpacked"));
            return 0;
        }
        break;
    }
    case WM_DROPFILES:
        OnDropFiles((HDROP)wp);
        return 0;
    case WM_CLOSE:
        if (IsSoftwarePanelBusy()) {
            if (MessageBoxW(hwnd, L"软件检测或升级正在进行中，关闭会中断当前操作。是否继续？",
                            L"确认", MB_YESNO | MB_ICONQUESTION) != IDYES)
                return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int RunGui(bool openSoftwareWindow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{ sizeof(icc),
                              ICC_PROGRESS_CLASS | ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"ElectronBuilderChecked";
    RegisterClassExW(&wc);

    RECT rc = { 0, 0, 1000, 700 };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"electron-builder-checked - Electron 便携升级助手",
                             WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, g_inst,
                             nullptr);
    if (!g_hwnd) return 1;
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    if (openSoftwareWindow) SelectTab(1);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return 0;
}

// ===========================================================================
// single instance (GUI mode only; --cli stays parallel for automation)
// ===========================================================================
static HANDLE g_singleInstance = nullptr;

static bool TryBecomeSingleInstance() {
    HANDLE mutex =
        CreateMutexW(nullptr, FALSE, L"Local\\electron-builder-checked-single-instance");
    if (!mutex) return true;  // best effort: never block startup because of this
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        HWND existing = FindWindowW(L"ElectronBuilderChecked", nullptr);
        if (existing) {
            if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
            SetWindowPos(existing, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetForegroundWindow(existing);
        }
        return false;
    }
    g_singleInstance = mutex;
    return true;
}

static void ReleaseSingleInstance() {
    if (g_singleInstance) {
        CloseHandle(g_singleInstance);
        g_singleInstance = nullptr;
    }
}

// ===========================================================================
// entry point
// ===========================================================================
int APIENTRY wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    g_inst = inst;
    CleanupStalePortableTemp();
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int result = 0;
    if (argv && argc >= 2 && _wcsicmp(argv[1], L"--cli") == 0) result = RunCli(argc, argv);
    else {
        bool openSoftware = false;
        for (int i = 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--software") == 0) openSoftware = true;
            else if (_wcsicmp(argv[i], L"--config") == 0 && i + 1 < argc) g_guiConfigPath = argv[++i];
        }
        if (TryBecomeSingleInstance()) {
            result = RunGui(openSoftware);
            ReleaseSingleInstance();
        }
    }
    // Portable: unload engines and remove the per-session temp folder.
    ShutdownEnginesAndCleanup();
    if (argv) LocalFree(argv);
    return result;
}
