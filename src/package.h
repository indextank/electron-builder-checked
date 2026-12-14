#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include "sevenzip.h"
#include "cli7za.h"

struct PackageInfo {
    bool isArchive = false;
    bool isInstalledApp = false;
    bool isElectron = false;
    std::wstring kind;           // 展示用类型
    std::wstring handler;        // 7z / NSIS
    uint32_t items = 0;
    std::wstring electronVersion;
    std::wstring appVersion;
    std::wstring appName;
    std::wstring error;
};

// 检测输入（安装包 exe / 已安装应用 exe / 目录）。
bool InspectInput(const std::wstring& input, SevenZipEngine* z7, PackageInfo& info,
                  const std::function<void(const std::wstring&)>& log);

// 解压应用负载；engineChoice: 0 = 7z.dll 进程内, 1 = 7za.exe 外部。
// 外部引擎失败时会自动回退到 7z.dll。
// installDirHint：已知的已安装目录（升级时为便携目录）。Inno Setup 安装包里
// 文件名是 {code:...} 脚本常量的条目，会用该目录中同名种类的现有文件还原真实文件名。
bool ExtractPackage(const std::wstring& input, const std::wstring& outDir, int engineChoice,
                    SevenZipEngine* z7, Cli7zaEngine* zcli,
                    const std::function<void(const std::wstring&)>& log,
                    const std::function<void(int)>& progress, std::wstring& error,
                    const std::wstring& installDirHint = std::wstring());

// 从解压目录读取 Electron / 应用版本信息。
bool InspectExtracted(const std::wstring& dir, PackageInfo& info);

// 将解压出的应用文件覆盖到便携目录（保留 data、version.dll、portable.ini 等）。
// phase（可选）在“开始备份”与“开始覆盖”时各回调一次，便于上层展示 备份中/应用中 状态。
using ApplyPhaseFn = std::function<void(bool backingUp)>;
bool ApplyExtracted(const std::wstring& extractedDir, const std::wstring& targetDir,
                    bool allowNoShim, bool backup,
                    const std::function<void(const std::wstring&)>& log,
                    const std::function<void(int)>& progress,
                    std::wstring& error, const ApplyPhaseFn& phase = ApplyPhaseFn());
