# Build electron-builder-checked (single-file portable GUI tool).
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
#
# The version displayed in the UI and stored in the exe version resource comes
# from package.json (the single version source). The output is always the green
# portable single-file exe (bin\electron-builder-checked.exe), never an installer.

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

# --- locate Visual Studio C++ toolchain (works locally and on GitHub runners) ---
# D:\Devtools\VS2022 is where install-vs2022-buildtools.ps1 puts the Build Tools, so
# keep tools off the system drive; EBC_VCVARS overrides everything.
$candidates = @()
if ($env:EBC_VCVARS) { $candidates += $env:EBC_VCVARS }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path $vswhere) {
    $installs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    foreach ($install in @($installs)) {
        if ($install) { $candidates += (Join-Path $install 'VC\Auxiliary\Build\vcvars64.bat') }
    }
}
foreach ($base in @("${env:ProgramFiles}\Microsoft Visual Studio", "${env:ProgramFiles(x86)}\Microsoft Visual Studio", 'D:\Devtools\VS2022')) {
    if (-not (Test-Path $base)) { continue }
    $candidates += Get-ChildItem -Path $base -Recurse -Depth 5 -Filter 'vcvars64.bat' -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '\\VC\\Auxiliary\\Build\\vcvars64\.bat$' } |
        Select-Object -ExpandProperty FullName
}
$vcvars = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $vcvars) {
    throw 'vcvars64.bat not found. Install Visual Studio Build Tools (or run D:\Devtools\install-vs2022-buildtools.ps1), then retry.'
}

# --- version: package.json is the only source ---------------------------------
$pkg = Get-Content (Join-Path $root 'package.json') -Raw | ConvertFrom-Json
$version = [string]$pkg.version
if ($version -notmatch '^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$') {
    throw "package.json version '$version' 非法：只接受严格的 x.y.z（不带 v 前缀/多余段/字母）"
}
$parts = $version.Split('.')
$versionComma = "$($parts[0]),$($parts[1]),$($parts[2]),0"

New-Item -ItemType Directory -Force -Path (Join-Path $root 'build'), (Join-Path $root 'bin') | Out-Null

$versionHeader = @"
#pragma once
#define EBC_VERSION_STRING L"$version"
#define EBC_VERSION_ASCII "$version"
#define EBC_VERSION_NUM $versionComma
"@
Set-Content -LiteralPath (Join-Path $root 'build\ebc_version.h') -Value $versionHeader -Encoding ascii

$versionRc = @"
#include <windows.h>

VS_VERSION_INFO VERSIONINFO
FILEVERSION $versionComma
PRODUCTVERSION $versionComma
FILEFLAGSMASK 0x3fL
FILEFLAGS 0x0L
FILEOS VOS_NT_WINDOWS32
FILETYPE VFT_APP
FILESUBTYPE 0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904b0"
        BEGIN
            VALUE "CompanyName", "indextank"
            VALUE "FileDescription", "Electron portable upgrade helper"
            VALUE "FileVersion", "$version"
            VALUE "InternalName", "electron-builder-checked"
            VALUE "LegalCopyright", "indextank"
            VALUE "OriginalFilename", "electron-builder-checked.exe"
            VALUE "ProductName", "electron-builder-checked"
            VALUE "ProductVersion", "$version"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x409, 1200
    END
END
"@
Set-Content -LiteralPath (Join-Path $root 'build\version.rc') -Value $versionRc -Encoding ascii

$cmd = @(
    "call `"$vcvars`" >nul",
    "cd /d `"$root`"",
    "rc /nologo /fo build\app.res res\app.rc",
    "rc /nologo /fo build\version.res build\version.rc",
    ("cl /nologo /W4 /utf-8 /Brepro /O2 /MT /EHsc /DUNICODE /D_UNICODE /I build /I vendor\CPP /I src /Fo:build\ /Fd:build\vcc.pdb " +
     "src\main.cpp src\sevenzip.cpp src\cli7za.cpp src\inno.cpp src\package.cpp src\util.cpp " +
     "src\http.cpp src\software.cpp src\detect.cpp src\upgrade.cpp src\softwarecli.cpp src\softwareui.cpp " +
     "build\app.res build\version.res " +
     "/Fe:bin\electron-builder-checked.exe /link /SUBSYSTEM:WINDOWS /MACHINE:X64 " +
    "user32.lib gdi32.lib comctl32.lib comdlg32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib crypt32.lib winhttp.lib ws2_32.lib version.lib uuid.lib")
) -join ' && '

cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed with exit code $LASTEXITCODE" }

$exePath = Join-Path $root 'bin\electron-builder-checked.exe'
$exeInfo = Get-Item $exePath
$productVersion = $exeInfo.VersionInfo.ProductVersion
if ($productVersion -ne $version) {
    throw "exe ProductVersion '$productVersion' 与 package.json '$version' 不一致"
}

Write-Host ''
Write-Host "Build OK (portable single-file, version $version):"
Get-Item $exePath | Select-Object Name, Length, @{n = 'ProductVersion'; e = { $_.VersionInfo.ProductVersion } } | Format-Table -AutoSize
