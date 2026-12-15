#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include <cstdint>
#include <utility>

using LogFn = std::function<void(const std::wstring&)>;
using ProgressFn = std::function<void(int percent)>;

// text / path helpers
std::string W2U8(const std::wstring& s);
std::wstring U82W(const std::string& s);
std::wstring JoinPath(const std::wstring& a, const std::wstring& b);
std::wstring ParentDir(const std::wstring& p);
std::wstring FileNameOf(const std::wstring& p);
std::wstring BaseNameNoExt(const std::wstring& p);
std::wstring FixLongPath(const std::wstring& p);
std::wstring FullPath(const std::wstring& p);
std::wstring TempDir();
std::wstring FormatSize(uint64_t bytes);

bool FileExists(const std::wstring& p);
bool DirExists(const std::wstring& p);
bool MakeDirs(const std::wstring& p);
uint64_t DirSize(const std::wstring& dir);
void DeleteTreeBestEffort(const std::wstring& dir);

// console output for CLI mode
void CliInit();
void CliOut(const wchar_t* fmt, ...);

// embedded resources
bool ExtractResourceToFile(int resourceId, const std::wstring& dest, std::wstring& error);
// Extract one embedded engine file into the per-session %TEMP% folder and return its path.
// The session folder is deleted when the process exits (portable: nothing is cached).
std::wstring EnsureEngineFile(int resourceId, const wchar_t* fileName, std::wstring& error);
std::wstring SessionEngineDir();
void CleanupSessionEngineDir();
// Remove engine/temp leftovers of earlier crashed runs (best effort, safe for running instances).
void CleanupStalePortableTemp();

// process helpers
bool RunProcess(const std::wstring& exePath, const std::wstring& args, DWORD& exitCode,
                std::wstring& error, bool hidden = true);

// Result of a child process whose combined stdout/stderr was captured.
struct CapturedProcess {
    bool started = false;
    bool timedOut = false;
    bool cancelled = false;
    DWORD exitCode = 1;
    DWORD win32Error = 0;    // GetLastError() from CreateProcessW when start failed
    std::wstring error;      // start failure detail
    std::wstring output;     // combined output, capped at 256 KB
};

// Formats a Win32 error code as "拒绝访问。" (system message, trailing punctuation
// trimmed).  Returns "未知错误" when the code has no message.
std::wstring DescribeWin32Error(DWORD code);

// True when the current user can open the file for reading (and therefore can
// normally execute it).  `error` receives the Win32 error code on failure.
bool CanReadFile(const std::wstring& path, DWORD& error);

// Runs `exePath args` in `workingDir` and captures its output.  When `envName` is
// non-empty it is set to `envValue` for the child only (the parent environment is
// never modified), which is how the official updater is pinned to the existing
// install directory.  `extraEnv` adds/overrides further child-only variables
// (proxy variables for official updaters).  `timeoutSeconds` <= 0 means 1800;
// `cancelled` is polled every 200 ms and terminates the child when it returns true.
CapturedProcess RunProcessCapture(const std::wstring& exePath, const std::wstring& args,
                                  const std::wstring& workingDir,
                                  const std::wstring& envName, const std::wstring& envValue,
                                  int timeoutSeconds, const std::function<bool()>& cancelled,
                                  const std::vector<std::pair<std::wstring, std::wstring>>& extraEnv = {});
bool IsProcessRunningFromDirectory(const std::wstring& dir, std::vector<std::wstring>* names);

// file copy merge with progress (bytes done / total)
bool CopyDirectoryMerge(const std::wstring& srcDir, const std::wstring& dstDir,
                        const std::vector<std::wstring>& skipTopNames,
                        uint64_t totalBytes, uint64_t& copiedBytes,
                        const LogFn& log, const ProgressFn& progress,
                        std::wstring& error);
