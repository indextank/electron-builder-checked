#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "util.h"

#include <tlhelp32.h>
#include <cstdio>
#include <cstdarg>
#include <cwchar>
#include <algorithm>
#include <mutex>
#include <thread>

std::string W2U8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring U82W(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n);
    return out;
}

std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    wchar_t c = a.back();
    if (c == L'\\' || c == L'/') return a + b;
    return a + L"\\" + b;
}

std::wstring ParentDir(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? std::wstring() : p.substr(0, i);
}

std::wstring FileNameOf(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? p : p.substr(i + 1);
}

std::wstring BaseNameNoExt(const std::wstring& p) {
    std::wstring name = FileNameOf(p);
    size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name = name.substr(0, dot);
    return name;
}

std::wstring FixLongPath(const std::wstring& p) {
    if (p.size() < 250) return p;
    if (p.compare(0, 4, L"\\\\?\\") == 0) return p;
    if (p.compare(0, 2, L"\\\\") == 0) return std::wstring(L"\\\\?\\UNC\\") + p.substr(2);
    return std::wstring(L"\\\\?\\") + p;
}

std::wstring FullPath(const std::wstring& p) {
    wchar_t buf[32768];
    DWORD n = GetFullPathNameW(FixLongPath(p).c_str(), _countof(buf), buf, nullptr);
    if (n == 0 || n >= _countof(buf)) return p;
    std::wstring out(buf, n);
    if (out.compare(0, 4, L"\\\\?\\") == 0) out = out.substr(4);
    return out;
}

std::wstring TempDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetTempPathW(_countof(buf), buf);
    if (n == 0) return L".";
    std::wstring p(buf, n);
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p;
}

std::wstring FormatSize(uint64_t bytes) {
    wchar_t buf[64];
    if (bytes >= 1024ull * 1024 * 1024) _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%.2f GB", (double)bytes / (1024.0 * 1024 * 1024));
    else if (bytes >= 1024ull * 1024) _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%.1f MB", (double)bytes / (1024.0 * 1024));
    else if (bytes >= 1024) _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%.1f KB", (double)bytes / 1024.0);
    else _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%llu B", (unsigned long long)bytes);
    return buf;
}

bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(FixLongPath(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(FixLongPath(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool MakeDirs(const std::wstring& path) {
    if (path.empty()) return false;
    if (DirExists(path)) return true;
    std::wstring p = path;
    for (auto& c : p) if (c == L'/') c = L'\\';
    for (size_t i = 1; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == L'\\') {
            if (i > 1 && p[i - 1] != L':') {
                CreateDirectoryW(FixLongPath(p.substr(0, i)).c_str(), nullptr);
            }
        }
    }
    return DirExists(path);
}

uint64_t DirSize(const std::wstring& dir) {
    uint64_t total = 0;
    std::wstring pattern = FixLongPath(JoinPath(dir, L"*"));
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring child = JoinPath(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) total += DirSize(child);
        else total += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return total;
}

void DeleteTreeBestEffort(const std::wstring& dir) {
    if (dir.empty()) return;
    std::wstring pattern = FixLongPath(JoinPath(dir, L"*"));
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring child = JoinPath(dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) DeleteTreeBestEffort(child);
                RemoveDirectoryW(FixLongPath(child).c_str());
            } else {
                SetFileAttributesW(FixLongPath(child).c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(FixLongPath(child).c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(FixLongPath(dir).c_str());
}

// ---------------------------------------------------------------------------
// console output
// ---------------------------------------------------------------------------
static bool g_cliConsole = false;

void CliInit() {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) g_cliConsole = true;
}

void CliOut(const wchar_t* fmt, ...) {
    wchar_t buf[4096];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    std::wstring line = std::wstring(buf) + L"\r\n";
    std::string utf8 = W2U8(line);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    } else {
        OutputDebugStringW(line.c_str());
    }

    // Optional file trace for automated tests / GUI-less environments.
    wchar_t logPath[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"ELECTRON_BUILDER_CHECKED_CLI_LOG", logPath, _countof(logPath));
    if (n > 0 && n < _countof(logPath)) {
        HANDLE lf = CreateFileW(logPath, FILE_APPEND_DATA,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (lf != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(lf, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
            CloseHandle(lf);
        }
    }
}

// ---------------------------------------------------------------------------
// resources / engine files
//
// The tool is a single, fully portable exe: nothing is cached next to the exe or
// in %LOCALAPPDATA%.  Embedded engines are extracted into a per-session folder
// under %TEMP% and removed when the process exits; leftovers from a crashed run
// are removed on the next start.
// ---------------------------------------------------------------------------
namespace {
std::wstring g_sessionEngineDir;

bool ProcessStillRunning(DWORD pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD wait = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return wait == WAIT_TIMEOUT;
}

// "electron-builder-checked-engine-<pid>-<tick>" -> pid (0 when not parseable)
DWORD PidFromSessionDirName(const std::wstring& name) {
    const std::wstring prefix = L"electron-builder-checked-engine-";
    if (name.size() <= prefix.size() || _wcsnicmp(name.c_str(), prefix.c_str(), prefix.size()) != 0)
        return 0;
    size_t pos = prefix.size();
    unsigned long value = 0;
    bool digits = false;
    while (pos < name.size() && name[pos] >= L'0' && name[pos] <= L'9') {
        value = value * 10 + (unsigned long)(name[pos] - L'0');
        digits = true;
        if (value > 0xFFFFFFFFul / 10) return 0;
        ++pos;
    }
    return digits ? (DWORD)value : 0;
}
}  // namespace

std::wstring SessionEngineDir() {
    if (!g_sessionEngineDir.empty()) return g_sessionEngineDir;
    wchar_t name[256];
    _snwprintf_s(name, _countof(name), _TRUNCATE, L"electron-builder-checked-engine-%lu-%llu",
                 GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    g_sessionEngineDir = JoinPath(TempDir(), name);
    MakeDirs(g_sessionEngineDir);
    return g_sessionEngineDir;
}

void CleanupSessionEngineDir() {
    if (g_sessionEngineDir.empty()) return;
    DeleteTreeBestEffort(g_sessionEngineDir);
    g_sessionEngineDir.clear();
}

void CleanupStalePortableTemp() {
    const std::wstring temp = TempDir();
    const std::wstring pattern = JoinPath(temp, L"electron-builder-checked-*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(FixLongPath(pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    const std::wstring current = g_sessionEngineDir;
    FILETIME nowFileTime{};
    GetSystemTimeAsFileTime(&nowFileTime);
    const uint64_t now = ((uint64_t)nowFileTime.dwHighDateTime << 32) | nowFileTime.dwLowDateTime;
    do {
        std::wstring name = fd.cFileName;
        std::wstring full = JoinPath(temp, name);
        if (!current.empty() && _wcsicmp(full.c_str(), current.c_str()) == 0) continue;
        bool remove = false;
        DWORD pid = PidFromSessionDirName(name);
        if (pid != 0) {
            remove = !ProcessStillRunning(pid);
        } else {
            // Temporary downloads/extractions: only clean up clearly abandoned ones.
            uint64_t written = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            const uint64_t day = 24ull * 60 * 60 * 10 * 1000 * 1000;
            remove = (now > written) && (now - written > day);
        }
        if (!remove) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteTreeBestEffort(full);
        else DeleteFileW(FixLongPath(full).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}


bool ExtractResourceToFile(int resourceId, const std::wstring& dest, std::wstring& error) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!res) { error = L"内嵌资源未找到: " + std::to_wstring(resourceId); return false; }
    DWORD size = SizeofResource(nullptr, res);
    HGLOBAL mem = LoadResource(nullptr, res);
    if (!mem) { error = L"加载内嵌资源失败"; return false; }
    const void* data = LockResource(mem);
    if (!data || size == 0) { error = L"内嵌资源为空"; return false; }
    MakeDirs(ParentDir(dest));
    HANDLE h = CreateFileW(FixLongPath(dest).c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { error = L"写入文件失败: " + dest; return false; }
    DWORD written = 0;
    BOOL ok = WriteFile(h, data, size, &written, nullptr);
    CloseHandle(h);
    if (!ok || written != size) { error = L"写入文件不完整: " + dest; return false; }
    return true;
}

std::wstring EnsureEngineFile(int resourceId, const wchar_t* fileName, std::wstring& error) {
    std::wstring dir = SessionEngineDir();
    if (dir.empty()) { error = L"无法创建临时目录"; return std::wstring(); }
    std::wstring dest = JoinPath(dir, fileName);
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!res) { error = L"内嵌资源未找到"; return std::wstring(); }
    DWORD wantSize = SizeofResource(nullptr, res);
    if (FileExists(dest)) {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(FixLongPath(dest).c_str(), GetFileExInfoStandard, &fa)) {
            uint64_t have = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
            if (have == wantSize) return dest;
        }
    }
    if (!ExtractResourceToFile(resourceId, dest, error)) return std::wstring();
    return dest;
}

// ---------------------------------------------------------------------------
// process helpers
// ---------------------------------------------------------------------------
std::wstring DescribeWin32Error(DWORD code) {
    if (code == 0) return L"未知错误";
    wchar_t* buffer = nullptr;
    const DWORD chars = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                           FORMAT_MESSAGE_IGNORE_INSERTS,
                                       nullptr, code, 0, (LPWSTR)&buffer, 0, nullptr);
    std::wstring text;
    if (chars != 0 && buffer) text.assign(buffer, chars);
    if (buffer) LocalFree(buffer);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ' ||
                             text.back() == L'\t' || text.back() == L'.' || text.back() == L'。')) {
        text.pop_back();
    }
    if (text.empty()) text = L"未知错误";
    return text;
}

bool CanReadFile(const std::wstring& path, DWORD& error) {
    error = 0;
    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        return false;
    }
    CloseHandle(h);
    return true;
}

bool RunProcess(const std::wstring& exePath, const std::wstring& args, DWORD& exitCode,
                std::wstring& error, bool hidden) {
    std::wstring cmd = L"\"" + exePath + L"\"";
    if (!args.empty()) cmd += L" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    DWORD flags = hidden ? CREATE_NO_WINDOW : 0;
    std::wstring cmdline = cmd;
    if (!CreateProcessW(exePath.c_str(), &cmdline[0], nullptr, nullptr, FALSE, flags,
                        nullptr, nullptr, &si, &pi)) {
        const DWORD code = GetLastError();
        error = L"启动进程失败（错误码 " + std::to_wstring(code) + L"：" +
                DescribeWin32Error(code) + L"）: " + exePath;
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

CapturedProcess RunProcessCapture(const std::wstring& exePath, const std::wstring& args,
                                  const std::wstring& workingDir,
                                  const std::wstring& envName, const std::wstring& envValue,
                                  int timeoutSeconds, const std::function<bool()>& cancelled,
                                  const std::vector<std::pair<std::wstring, std::wstring>>& extraEnv) {
    CapturedProcess out;
    std::wstring cmd = L"\"" + exePath + L"\"";
    if (!args.empty()) cmd += L" " + args;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE pipeRead = INVALID_HANDLE_VALUE;
    HANDLE pipeWrite = INVALID_HANDLE_VALUE;
    if (!CreatePipe(&pipeRead, &pipeWrite, &sa, 0)) {
        out.error = L"无法创建输出管道（错误码 " + std::to_wstring(GetLastError()) + L"）";
        return out;
    }
    SetHandleInformation(pipeRead, HANDLE_FLAG_INHERIT, 0);

    // The updater may read stdin prompts; give it NUL so it can never block on us.
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = pipeWrite;
    si.hStdError = pipeWrite;
    si.hStdInput = (nul != INVALID_HANDLE_VALUE) ? nul : GetStdHandle(STD_INPUT_HANDLE);
    if (!si.hStdInput) si.hStdInput = pipeWrite;  // never hand CreateProcess a NULL handle

    // Build an explicit child environment block instead of mutating the parent
    // process environment: concurrent upgrades (or other threads reading the
    // environment) never observe the temporary override.  The block starts as a
    // copy of the current environment, drops the names we override, appends the
    // overrides and is sorted case-insensitively as Windows requires.  Hidden
    // "=C:" drive entries are preserved untouched.
    const bool overrideEnv = !envName.empty() || !extraEnv.empty();
    std::vector<wchar_t> envBlock;
    const wchar_t* envBlockPtr = nullptr;
    DWORD flags = CREATE_NO_WINDOW;
    if (overrideEnv) {
        auto isOverridden = [&](const std::wstring& name) {
            if (!envName.empty() && _wcsicmp(name.c_str(), envName.c_str()) == 0) return true;
            for (const auto& item : extraEnv) {
                if (_wcsicmp(name.c_str(), item.first.c_str()) == 0) return true;
            }
            return false;
        };
        std::vector<std::wstring> entries;
        LPWCH current = GetEnvironmentStringsW();
        if (current) {
            for (const wchar_t* p = current; *p != L'\0'; p += wcslen(p) + 1) {
                const std::wstring entry(p);
                const size_t eq = entry[0] == L'=' ? entry.find(L'=', 1) : entry.find(L'=');
                const std::wstring name = eq == std::wstring::npos ? entry : entry.substr(0, eq);
                if (!isOverridden(name)) entries.push_back(entry);
            }
            FreeEnvironmentStringsW(current);
        }
        if (!envName.empty()) entries.push_back(envName + L"=" + envValue);
        for (const auto& item : extraEnv) entries.push_back(item.first + L"=" + item.second);
        std::sort(entries.begin(), entries.end(), [](const std::wstring& a, const std::wstring& b) {
            return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                                        static_cast<int>(b.size()), TRUE) == CSTR_LESS_THAN;
        });
        for (const auto& entry : entries) {
            envBlock.insert(envBlock.end(), entry.begin(), entry.end());
            envBlock.push_back(L'\0');
        }
        if (envBlock.empty()) envBlock.push_back(L'\0');
        envBlock.push_back(L'\0');
        envBlockPtr = envBlock.data();
        flags |= CREATE_UNICODE_ENVIRONMENT;
    }

    std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back(L'\0');
    PROCESS_INFORMATION pi{};
    LPVOID childEnv = envBlockPtr ? static_cast<LPVOID>(envBlock.data()) : nullptr;
    BOOL started = CreateProcessW(exePath.c_str(), cmdline.data(), nullptr, nullptr, TRUE, flags,
                                  childEnv,
                                  workingDir.empty() ? nullptr : workingDir.c_str(), &si, &pi);
    if (!started) {
        out.win32Error = GetLastError();
        out.error = L"启动进程失败（错误码 " + std::to_wstring(out.win32Error) + L"：" +
                    DescribeWin32Error(out.win32Error) + L"）: " + exePath;
        CloseHandle(pipeRead);
        CloseHandle(pipeWrite);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        return out;
    }
    out.started = true;
    // The parent must drop its copy of the write end; otherwise the reader never
    // sees end-of-file when the child exits.
    CloseHandle(pipeWrite);

    constexpr size_t kMaxOutput = 256 * 1024;
    std::mutex outMutex;
    std::string collected;
    std::thread reader([&]() {
        char buf[4096];
        DWORD read = 0;
        while (ReadFile(pipeRead, buf, sizeof(buf), &read, nullptr) && read > 0) {
            std::lock_guard<std::mutex> lock(outMutex);
            if (collected.size() < kMaxOutput) {
                size_t room = kMaxOutput - collected.size();
                collected.append(buf, read < room ? read : room);
            }
        }
    });

    const int waitSeconds = timeoutSeconds > 0 ? timeoutSeconds : 1800;
    const uint64_t deadline = GetTickCount64() + (uint64_t)waitSeconds * 1000;
    for (;;) {
        DWORD waitResult = WaitForSingleObject(pi.hProcess, 200);
        if (waitResult == WAIT_OBJECT_0) break;
        if (cancelled && cancelled()) {
            out.cancelled = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            break;
        }
        if (GetTickCount64() >= deadline) {
            out.timedOut = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            break;
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    out.exitCode = code;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);

    // A detached grandchild can keep the write end open; closing our read end makes
    // the reader return immediately instead of blocking the upgrade thread forever.
    CloseHandle(pipeRead);
    reader.join();
    {
        std::lock_guard<std::mutex> lock(outMutex);
        out.output = U82W(collected);
    }

    return out;
}

bool IsProcessRunningFromDirectory(const std::wstring& dir, std::vector<std::wstring>* names) {
    if (dir.empty()) return false;
    std::wstring prefix = FullPath(dir);
    if (!prefix.empty() && prefix.back() != L'\\') prefix += L'\\';
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    DWORD self = GetCurrentProcessId();
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == self) continue;
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!hp) continue;
            wchar_t path[MAX_PATH * 2];
            DWORD size = _countof(path);
            if (QueryFullProcessImageNameW(hp, 0, path, &size)) {
                std::wstring full(path, size);
                if (_wcsnicmp(full.c_str(), prefix.c_str(), prefix.size()) == 0) {
                    found = true;
                    if (names) names->push_back(pe.szExeFile);
                }
            }
            CloseHandle(hp);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

// ---------------------------------------------------------------------------
// recursive copy
// ---------------------------------------------------------------------------
static void CollectFiles(const std::wstring& dir, std::vector<std::wstring>& files) {
    std::wstring pattern = FixLongPath(JoinPath(dir, L"*"));
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring child = JoinPath(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) CollectFiles(child, files);
        } else {
            files.push_back(child);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool CopyDirectoryMerge(const std::wstring& srcDir, const std::wstring& dstDir,
                        const std::vector<std::wstring>& skipTopNames,
                        uint64_t totalBytes, uint64_t& copiedBytes,
                        const LogFn& log, const ProgressFn& progress,
                        std::wstring& error) {
    copiedBytes = 0;
    if (!DirExists(srcDir)) { error = L"源目录不存在: " + srcDir; return false; }
    MakeDirs(dstDir);

    std::vector<std::wstring> files;
    CollectFiles(srcDir, files);
    int lastPercent = -1;
    for (const auto& src : files) {
        std::wstring rel = src.substr(srcDir.size());
        if (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(rel.begin());
        std::wstring top = rel;
        size_t sep = top.find_first_of(L"\\/");
        if (sep != std::wstring::npos) top = top.substr(0, sep);
        bool skip = false;
        for (const auto& s : skipTopNames) {
            if (_wcsicmp(top.c_str(), s.c_str()) == 0) { skip = true; break; }
        }
        if (skip) continue;

        std::wstring dst = JoinPath(dstDir, rel);
        MakeDirs(ParentDir(dst));
        if (!CopyFileW(FixLongPath(src).c_str(), FixLongPath(dst).c_str(), FALSE)) {
            DWORD err = GetLastError();
            if (err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION) {
                error = L"无法覆盖文件（可能正在运行）: " + dst;
                return false;
            }
        }
        WIN32_FILE_ATTRIBUTE_DATA fa;
        uint64_t sz = 0;
        if (GetFileAttributesExW(FixLongPath(src).c_str(), GetFileExInfoStandard, &fa))
            sz = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        copiedBytes += sz;
        if (progress && totalBytes) {
            int pct = (int)((copiedBytes * 100) / totalBytes);
            if (pct != lastPercent) { lastPercent = pct; progress(pct); }
        }
        if (log) log(L"复制: " + rel);
    }
    if (progress) progress(100);
    return true;
}
