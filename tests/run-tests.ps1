# Automated tests for electron-builder-checked.
# ASCII-only on purpose (Windows PowerShell 5.1 reads non-BOM files as ANSI).

param(
    [string]$Installer = "D:\Common\CodeTools\DeepSeek Harness\data\@deepseek-aidsh-desktop-updater\pending\deepseek-harness-0.2.1-rc.5-win-x64.exe",
    [string]$InnoInstaller = "E:\Downloads\CursorUserSetup-x64-3.32.4.exe",
    [string]$ModernInnoInstaller = "E:\Downloads\CodeBuddy-win32-x64-user-5.0.0.exe",
    [switch]$Full
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'bin\electron-builder-checked.exe'
$work = Join-Path $PSScriptRoot 'work'
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0

function Check([bool]$cond, [string]$message) {
    $script:checks++
    if (-not $cond) { $script:failures.Add($message); Write-Host ("  [FAIL] " + $message) }
    else { Write-Host ("  [ok]   " + $message) }
}

function Join-Args([string[]]$items) {
    $parts = foreach ($item in $items) {
        if ($item -match '[\s"]') { '"' + ($item -replace '"', '\"') + '"' } else { $item }
    }
    return ($parts -join ' ')
}

function Invoke-Cli([string[]]$argList) {
    $log = Join-Path $work ('cli-' + [guid]::NewGuid().ToString('N') + '.log')
    $env:ELECTRON_BUILDER_CHECKED_CLI_LOG = $log
    try {
        $p = Start-Process -FilePath $exe -ArgumentList (Join-Args $argList) -Wait -PassThru -WindowStyle Hidden
        $text = if (Test-Path $log) { Get-Content -LiteralPath $log -Raw -Encoding UTF8 } else { '' }
        Remove-Item -LiteralPath $log -Force -ErrorAction SilentlyContinue
        $map = @{}
        foreach ($line in ($text -split "`r?`n")) {
            $i = $line.IndexOf('=')
            if ($i -gt 0) { $map[$line.Substring(0, $i)] = $line.Substring($i + 1) }
        }
        $map['__raw'] = $text
        return @{ exit = $p.ExitCode; map = $map }
    } finally {
        Remove-Item Env:ELECTRON_BUILDER_CHECKED_CLI_LOG -ErrorAction SilentlyContinue
    }
}

function Find-7z {
    foreach ($p in @('C:\Program Files\7-Zip\7z.exe', 'C:\Program Files (x86)\7-Zip\7z.exe')) {
        if (Test-Path $p) { return $p }
    }
    $found = Get-ChildItem -Path 'D:\Common\DevTools' -Recurse -Filter '7z.exe' -ErrorAction SilentlyContinue |
             Select-Object -First 1 -ExpandProperty FullName
    if ($found) { return $found }
    $cached = Join-Path $env:LOCALAPPDATA 'electron-builder-checked\7za.exe'
    if (Test-Path $cached) { return $cached }
    return $null
}

if (-not (Test-Path $exe)) { throw "missing $exe (run build.ps1 first)" }
if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force }
New-Item -ItemType Directory -Force -Path $work | Out-Null

# --- GUI smoke test ---------------------------------------------------------
Write-Host "`n== GUI smoke test =="
$p = Start-Process -FilePath $exe -PassThru
$title = ''
for ($i = 0; $i -lt 60; $i++) {
    Start-Sleep -Milliseconds 100
    $p.Refresh()
    if ($p.MainWindowHandle -ne 0) { $title = $p.MainWindowTitle; break }
}
Check ($p.MainWindowHandle -ne 0) 'main window created'
Check ($title -match 'electron-builder-checked') ('window title: ' + $title)
Add-Type -AssemblyName System.Drawing
$icon = [System.Drawing.Icon]::ExtractAssociatedIcon($exe)
Check ($null -ne $icon -and $icon.Width -gt 0) 'embedded application icon available'
if ($null -ne $icon) { $icon.Dispose() }
$p.CloseMainWindow() | Out-Null
Start-Sleep -Milliseconds 400
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }

# --- inspect installer ------------------------------------------------------
if (Test-Path $Installer) {
    Write-Host "`n== inspect installer =="
    $r = Invoke-Cli @('--cli', 'inspect', $Installer)
    Check ($r.exit -eq 0) 'inspect exit code 0'
    Check ($r.map['ELECTRON'] -eq '1') 'installer detected as Electron payload'
    $items = 0
    [void][int]::TryParse($r.map['ITEMS'], [ref]$items)
    Check ($items -gt 1000) ('archive item count: ' + $r.map['ITEMS'])
} else {
    Write-Host "`n(installer not found, skipping archive inspect: $Installer)"
}

# --- inspect an Inno Setup installer ---------------------------------------
if (Test-Path $InnoInstaller) {
    Write-Host "`n== inspect Inno Setup installer =="
    $r = Invoke-Cli @('--cli', 'inspect', $InnoInstaller)
    Check ($r.exit -eq 0) 'Inno inspect exit code 0'
    Check ($r.map['HANDLER'] -eq 'Inno Setup') 'Inno Setup handler recognized'
    Check ($r.map['ELECTRON'] -eq '1') 'Inno installer detected as Electron payload'
    Check (-not [string]::IsNullOrWhiteSpace($r.map['APP_VERSION'])) ('Inno app version: ' + $r.map['APP_VERSION'])
} else {
    Write-Host "`n(Inno installer not found, skipping: $InnoInstaller)"
}

# --- inspect an Inno Setup 6.7 (modern record layout) installer ------------
if (Test-Path $ModernInnoInstaller) {
    Write-Host "`n== inspect Inno Setup 6.7 installer =="
    $r = Invoke-Cli @('--cli', 'inspect', $ModernInnoInstaller)
    Check ($r.exit -eq 0) 'Inno 6.7 inspect exit code 0'
    Check ($r.map['HANDLER'] -eq 'Inno Setup') 'Inno 6.7 handler recognized'
    Check ($r.map['KIND'] -match 'extractable') ('Inno 6.7 installer is extractable: ' + $r.map['KIND'])
    Check ($r.map['ELECTRON'] -eq '1') 'Inno 6.7 installer detected as Electron payload'
    Check ($r.map['__raw'] -match 'data version 6\.7\.') 'Inno 6.7 data version parsed'
    Check (-not [string]::IsNullOrWhiteSpace($r.map['APP_VERSION'])) ('Inno 6.7 app version: ' + $r.map['APP_VERSION'])
} else {
    Write-Host "`n(Inno Setup 6.7 installer not found, skipping: $ModernInnoInstaller)"
}

# --- inspect installed app exe ---------------------------------------------
$appExe = 'D:\Common\CodeTools\DeepSeek Harness\DeepSeek Harness.exe'
if (Test-Path $appExe) {
    Write-Host "`n== inspect installed app =="
    $r = Invoke-Cli @('--cli', 'inspect', $appExe)
    Check ($r.map['TYPE'] -eq 'installed') 'installed app recognized'
    Check ($r.map['ELECTRON'] -eq '1') 'installed app is Electron'
}

# --- apply with a synthetic package ----------------------------------------
Write-Host "`n== apply synthetic package =="
$applyDir = Join-Path $work 'apply'
$target = Join-Path $applyDir 'target'
$stage = Join-Path $applyDir 'stage'
New-Item -ItemType Directory -Force -Path (Join-Path $target 'data'), (Join-Path $stage 'resources') | Out-Null
Set-Content -LiteralPath (Join-Path $target 'version.dll') -Value 'SHIM-ORIGINAL' -Encoding ASCII
Set-Content -LiteralPath (Join-Path $target 'portable.ini') -Value 'PRESERVE_INI' -Encoding ASCII
Set-Content -LiteralPath (Join-Path $target 'data\marker.txt') -Value 'PRESERVE_DATA' -Encoding ASCII
Set-Content -LiteralPath (Join-Path $target 'App.exe') -Value 'OLD-EXE' -Encoding ASCII
Set-Content -LiteralPath (Join-Path $stage 'App.exe') -Value 'NEW-EXE' -Encoding ASCII
Set-Content -LiteralPath (Join-Path $stage 'resources\app.asar') -Value 'NEW-ASAR' -Encoding ASCII
Set-Content -LiteralPath (Join-Path $stage 'version.dll') -Value 'PAYLOAD-SHIM' -Encoding ASCII
Set-Content -LiteralPath (Join-Path $stage 'portable.ini') -Value 'PAYLOAD-INI' -Encoding ASCII
New-Item -ItemType Directory -Force -Path (Join-Path $stage 'data') | Out-Null
Set-Content -LiteralPath (Join-Path $stage 'data\leak.txt') -Value 'LEAK' -Encoding ASCII

$sevenZip = Find-7z
Check ($sevenZip -ne $null) '7z.exe available to build the test package'
if ($sevenZip) {
    & $sevenZip a -t7z (Join-Path $applyDir 'payload.7z') (Join-Path $stage '*') -y | Out-Null
    $r = Invoke-Cli @('--cli', 'apply', (Join-Path $applyDir 'payload.7z'), '--target', $target, '--engine', 'dll')
    Check ($r.exit -eq 0) 'apply exit code 0'
    Check ((Get-Content (Join-Path $target 'App.exe') -Raw).Trim() -eq 'NEW-EXE') 'new app executable copied'
    Check ((Get-Content (Join-Path $target 'version.dll') -Raw).Trim() -eq 'SHIM-ORIGINAL') 'version.dll preserved'
    Check ((Get-Content (Join-Path $target 'portable.ini') -Raw).Trim() -eq 'PRESERVE_INI') 'portable.ini preserved'
    Check ((Get-Content (Join-Path $target 'data\marker.txt') -Raw).Trim() -eq 'PRESERVE_DATA') 'data directory preserved'
    Check (-not (Test-Path (Join-Path $target 'data\leak.txt'))) 'payload data directory not copied'
    Check (Test-Path (Join-Path $target 'resources\app.asar')) 'resources copied'
    $backup = Get-ChildItem (Join-Path $target 'portable-shim-backup') -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
    Check ($backup -ne $null) 'backup directory created'
}

# --- full extraction (optional) --------------------------------------------
if ($Full -and (Test-Path $Installer)) {
    Write-Host "`n== full extraction, both engines =="
    foreach ($engine in @('dll', 'cli')) {
        $outDir = Join-Path $work ('out-' + $engine)
        $r = Invoke-Cli @('--cli', 'extract', $Installer, '-o', $outDir, '--engine', $engine)
        Check ($r.exit -eq 0) ($engine + ': extract exit code 0')
        Check (Test-Path (Join-Path $outDir 'resources\app.asar')) ($engine + ': app.asar extracted')
        $count = (Get-ChildItem $outDir -Recurse -File -ErrorAction SilentlyContinue | Measure-Object).Count
        Check ($count -gt 5000) ($engine + ': extracted file count ' + $count)
        Remove-Item -LiteralPath $outDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

# --- full Inno Setup extraction (optional) ---------------------------------
if ($Full -and (Test-Path $InnoInstaller)) {
    Write-Host "`n== full Inno Setup extraction =="
    $outDir = Join-Path $work 'out-inno'
    # cli is intentional: Inno Setup must switch to the built-in engine.
    $r = Invoke-Cli @('--cli', 'extract', $InnoInstaller, '-o', $outDir, '--engine', 'cli')
    Check ($r.exit -eq 0) 'Inno: extract exit code 0'
    Check ($r.map['ELECTRON'] -eq '1') 'Inno: extracted output is Electron'
    $marker = (Test-Path (Join-Path $outDir 'resources\app.asar')) -or
              (Test-Path (Join-Path $outDir 'resources\app\package.json')) -or
              (Test-Path (Join-Path $outDir 'LICENSE.electron.txt'))
    Check $marker 'Inno: Electron payload extracted'
    Check ($r.map['__raw'] -match 'checksums verified') 'Inno: payload checksums verified'
    Remove-Item -LiteralPath $outDir -Recurse -Force -ErrorAction SilentlyContinue
}

# --- full Inno Setup 6.7 extraction (optional) -----------------------------
if ($Full -and (Test-Path $ModernInnoInstaller)) {
    Write-Host "`n== full Inno Setup 6.7 extraction =="
    $outDir = Join-Path $work 'out-inno67'
    $r = Invoke-Cli @('--cli', 'extract', $ModernInnoInstaller, '-o', $outDir, '--engine', 'dll')
    Check ($r.exit -eq 0) 'Inno 6.7: extract exit code 0'
    Check ($r.map['__raw'] -match 'Inno Setup 6\.7\.0:') 'Inno 6.7: modern data version parsed'
    Check ($r.map['__raw'] -match 'checksums verified') 'Inno 6.7: payload checksums verified'
    Check (Test-Path (Join-Path $outDir 'resources\app\package.json')) 'Inno 6.7: Electron payload extracted'
    # A name that is a {code:...} script constant stays a literal without an
    # install-directory hint; the upgrade path resolves it (see the README).
    $scripted = @(Get-ChildItem $outDir -Recurse -File -Filter '*{code$*' -ErrorAction SilentlyContinue)
    Check ($scripted.Count -ge 1) ('Inno 6.7: scripted name kept literal without a hint (' + $scripted.Count + ')')
    Remove-Item -LiteralPath $outDir -Recurse -Force -ErrorAction SilentlyContinue
}

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue

Write-Host ''
if ($failures.Count -gt 0) {
    Write-Host ("FAILED: {0}/{1}" -f $failures.Count, $checks) -ForegroundColor Red
    $failures | ForEach-Object { Write-Host ("  - " + $_) }
    exit 1
}
Write-Host ("PASS: {0} checks" -f $checks) -ForegroundColor Green
exit 0
