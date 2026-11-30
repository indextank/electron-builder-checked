#pragma once
#include <windows.h>
#include <string>
#include <functional>
#include "util.h"

// External CLI engine: releases the embedded 7za.exe to a temp directory and
// runs it as a child process (used for very large archives).
class Cli7zaEngine {
public:
    bool Load(std::wstring& error);
    bool IsLoaded() const { return !_exe.empty() && FileExists(_exe); }
    bool Extract(const std::wstring& archivePath, const std::wstring& outDir,
                 const std::function<void(const std::wstring&)>& log,
                 std::wstring& error);
    const std::wstring& ExePath() const { return _exe; }
private:
    std::wstring _exe;
};

