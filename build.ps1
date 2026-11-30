# Build electron-builder-checked (single-file GUI tool).
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

$candidates = @(
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat'
)
$vcvars = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $vcvars) { throw 'vcvars64.bat not found (Visual Studio C++ build tools required).' }

New-Item -ItemType Directory -Force -Path (Join-Path $root 'build'), (Join-Path $root 'bin') | Out-Null

$cmd = @(
    "call `"$vcvars`" >nul",
    "cd /d `"$root`"",
    "rc /nologo /fo build\app.res res\app.rc",
    ("cl /nologo /W4 /utf-8 /Brepro /O2 /MT /EHsc /DUNICODE /D_UNICODE /I vendor\CPP /I src /Fo:build\ /Fd:build\vcc.pdb " +
     "src\main.cpp src\sevenzip.cpp src\cli7za.cpp src\inno.cpp src\package.cpp src\util.cpp " +
     "src\http.cpp src\software.cpp src\detect.cpp src\upgrade.cpp src\softwarecli.cpp src\softwareui.cpp " +
     "build\app.res " +
     "/Fe:bin\electron-builder-checked.exe /link /SUBSYSTEM:WINDOWS /MACHINE:X64 " +
     "user32.lib gdi32.lib comctl32.lib comdlg32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib crypt32.lib winhttp.lib version.lib")
) -join ' && '

cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed with exit code $LASTEXITCODE" }

Write-Host ''
Write-Host 'Build OK:'
Get-ChildItem (Join-Path $root 'bin') | Select-Object Name, Length | Format-Table -AutoSize
