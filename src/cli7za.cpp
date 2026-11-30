#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "cli7za.h"
#include "util.h"
#include "resource.h"

#include <cstdio>

bool Cli7zaEngine::Load(std::wstring& error) {
    if (IsLoaded()) return true;
    _exe = EnsureEngineFile(IDR_7ZAEXE, L"7za.exe", error);
    return !_exe.empty() && FileExists(_exe);
}

bool Cli7zaEngine::Extract(const std::wstring& archivePath, const std::wstring& outDir,
                           const std::function<void(const std::wstring&)>& log,
                           std::wstring& error) {
    if (!Load(error)) return false;
    MakeDirs(outDir);
    std::wstring args = L"x -y -o\"" + outDir + L"\" \"" + archivePath + L"\"";
    if (log) log(L"运行外部解包命令: 7za.exe " + args);
    DWORD code = 0;
    if (!RunProcess(_exe, args, code, error)) return false;
    // 7-Zip exit codes: 0 = ok, 1 = warnings, 2 = fatal, 7 = command line
    if (code == 0 || code == 1) {
        if (log && code == 1) log(L"7za.exe 返回警告（已按成功处理）。");
        return true;
    }
    error = L"7za.exe 解包失败，退出码 " + std::to_wstring(code);
    return false;
}
