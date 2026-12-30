# Automated tests for the software detection / upgrade feature.
# ASCII-only on purpose (Windows PowerShell 5.1 reads non-BOM files as ANSI).
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run-software-tests.ps1
#   ... -Online    also verify the live version feeds (Cursor / CodeBuddy / GitHub)
#   ... -KeepWork  keep the generated fixtures for manual inspection

param(
    [switch]$Online,
    [switch]$KeepWork
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'bin\electron-builder-checked.exe'
$work = Join-Path $PSScriptRoot 'work-software'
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
            if ($i -gt 0) {
                $key = $line.Substring(0, $i)
                if (-not $map.ContainsKey($key)) { $map[$key] = $line.Substring($i + 1) }
            }
        }

        $map['__raw'] = $text
        return @{ exit = $p.ExitCode; map = $map }
    } finally {
        Remove-Item Env:ELECTRON_BUILDER_CHECKED_CLI_LOG -ErrorAction SilentlyContinue
    }
}

# Returns the ROWn_* fields of the first row whose id matches, as a hashtable.
function Get-Row([hashtable]$map, [string]$id) {
    $count = 0
    [void][int]::TryParse($map['ROW_COUNT'], [ref]$count)
    for ($i = 0; $i -lt $count; $i++) {
        if ($map["ROW${i}_ID"] -eq $id) {
            $row = @{}
            $prefix = "ROW${i}_"
            foreach ($key in $map.Keys) {
                if ($key.StartsWith($prefix)) { $row[$key.Substring($prefix.Length)] = $map[$key] }
            }
            return $row
        }
    }
    return $null
}

function Count-Rows([hashtable]$map) {
    $count = 0
    [void][int]::TryParse($map['ROW_COUNT'], [ref]$count)
    return $count
}

function Write-TextFile([string]$path, [string]$text) {
    [IO.File]::WriteAllText($path, $text, (New-Object System.Text.UTF8Encoding($false)))
}

# Numeric comparison of dotted versions ("5.13.1" is greater than "5.12.3.0"):
# returns -1, 0 or 1. Used where a test must not assume the host install happens
# to be current (online version feeds move).
function Compare-DottedVersion([string]$left, [string]$right) {
    if (-not $left) { $left = '0' }
    if (-not $right) { $right = '0' }
    $a = $left.Split('.')
    $b = $right.Split('.')
    $n = [Math]::Max($a.Length, $b.Length)
    for ($i = 0; $i -lt $n; $i++) {
        $x = 0
        $y = 0
        if ($i -lt $a.Length) { [void][int]::TryParse($a[$i], [ref]$x) }
        if ($i -lt $b.Length) { [void][int]::TryParse($b[$i], [ref]$y) }
        if ($x -lt $y) { return -1 }
        if ($x -gt $y) { return 1 }
    }
    return 0
}

function New-FixtureApp([string]$dir, [string]$exeName, [string]$version, [switch]$NoElectronMarkers) {
    New-Item -ItemType Directory -Force -Path (Join-Path $dir 'resources\app'), (Join-Path $dir 'data') | Out-Null
    Set-Content -LiteralPath (Join-Path $dir $exeName) -Value ("OLD-EXE-" + $version) -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $dir 'version.dll') -Value 'SHIM-ORIGINAL' -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $dir 'portable.ini') -Value 'PRESERVE_INI' -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $dir 'data\marker.txt') -Value 'PRESERVE_DATA' -Encoding ASCII -NoNewline
    if ($NoElectronMarkers) {
        Remove-Item -LiteralPath (Join-Path $dir 'resources') -Recurse -Force
    } else {
        Set-Content -LiteralPath (Join-Path $dir 'resources\app\package.json') `
            -Value ('{"name":"fixture","version":"' + $version + '"}') -Encoding ASCII -NoNewline
        # Real Electron installs always ship the Chromium runtime next to the exe;
        # the partial-install guard relies on it, so fixtures look complete too.
        Set-Content -LiteralPath (Join-Path $dir 'resources.pak') -Value 'FIXTURE-PAK' -Encoding ASCII -NoNewline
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

# True when the release asset answers (HEAD, following GitHub's redirect to its CDN).
function Test-RemoteFile([string]$url) {
    if ([string]::IsNullOrEmpty($url)) { return $false }
    try {
        $resp = Invoke-WebRequest -Uri $url -Method Head -MaximumRedirection 5 -UseBasicParsing -TimeoutSec 60
        return ($resp.StatusCode -ge 200 -and $resp.StatusCode -lt 400)
    } catch {
        return $false
    }
}

if (-not (Test-Path $exe)) { throw "missing $exe (run build.ps1 first)" }

if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force }
New-Item -ItemType Directory -Force -Path $work | Out-Null
$tempDir = Join-Path $work 'temp'
New-Item -ItemType Directory -Force -Path $tempDir | Out-Null
$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$env:TEMP = $tempDir
$env:TMP = $tempDir
$oldDesktopDir = $env:ELECTRON_BUILDER_CHECKED_DESKTOP_DIR
$desktopDir = Join-Path $work 'desktop'
New-Item -ItemType Directory -Force -Path $desktopDir | Out-Null
$env:ELECTRON_BUILDER_CHECKED_DESKTOP_DIR = $desktopDir

try {
    # ------------------------------------------------------------------
    Write-Host "`n== configuration: defaults, template, invalid fallback =="
    # ------------------------------------------------------------------
    $pkgVersion = (Get-Content (Join-Path (Split-Path (Split-Path $exe)) 'package.json') -Raw | ConvertFrom-Json).version
    Check ((Get-Item $exe).VersionInfo.ProductVersion -eq $pkgVersion) ('portable exe ProductVersion matches package.json: ' + $pkgVersion)

    $missingCfg = Join-Path $work 'does-not-exist.ini'
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $missingCfg, '--offline')
    Check ($r.exit -eq 0) 'missing config: exit code 0'
    Check ($r.map['CONFIG_STATUS'] -eq 'defaults') 'missing config: CONFIG_STATUS=defaults'
    Check ([int]$r.map['COUNT'] -ge 1) ('default detection finds installed software (COUNT=' + $r.map['COUNT'] + ')')
    Check ($r.map['DETECT_STATUS'] -match '^(ready|partial-failure)$') ('default detection status: ' + $r.map['DETECT_STATUS'])
    $cursorExe = Join-Path $env:LOCALAPPDATA 'Programs\Cursor\Cursor.exe'
    $cursorExe2 = 'D:\Common\CodeTools\Cursor\Cursor.exe'
    if ((Test-Path $cursorExe) -or (Test-Path $cursorExe2)) {
        $row = Get-Row $r.map 'cursor'
        Check ($null -ne $row) 'default detection: Cursor row present'
        if ($row) { Check ($row['CURRENT'] -match '^\d+\.\d+') ('Cursor current version: ' + $row['CURRENT']) }
    }
    $zedExe = 'D:\Common\CodeTools\Zed\Zed.exe'
    if (Test-Path $zedExe) {
        $row = Get-Row $r.map 'zed'
        Check ($null -ne $row) 'default detection: Zed row present in the portable directory'
        if ($row) {
            $zedVersion = ((Get-Item -LiteralPath $zedExe).VersionInfo.ProductVersion -split '\+')[0]
            Check ($row['CURRENT'] -eq $zedVersion) `
                ('Zed current is the product version ' + $zedVersion + ' (got ' + $row['CURRENT'] + ')')
            Check ($row['BUTTON'] -ne 'unavailable') 'Zed has a configured upgrade source'
        }
    }
    $openbitfunExe = 'D:\Common\CodeTools\OpenBitFun\openbitfun-desktop.exe'
    if (Test-Path $openbitfunExe) {
        $row = Get-Row $r.map 'openbitfun'
        $openbitfunMeta = Join-Path (Split-Path $openbitfunExe) 'openbitfun-package.json'
        $openbitfunVersion = ''
        if (Test-Path $openbitfunMeta) {
            $openbitfunVersion = (Get-Content -LiteralPath $openbitfunMeta -Raw -Encoding UTF8 | ConvertFrom-Json).version
        }
        Check ($null -ne $row -and $openbitfunVersion -and $row['CURRENT'] -eq $openbitfunVersion) `
            ('OpenBitFun current version comes from openbitfun-package.json: ' + $row['CURRENT'])
        if ($row) {
            Check ($row['BUTTON'] -ne 'unavailable') 'OpenBitFun has a configured upgrade source'
            Check ($row['SOURCE'] -eq 'github-latest') 'OpenBitFun version source is github-latest'
        }
    }

    # Current version must be the product version (exe product metadata / product.json),
    # not the bundled VS Code base version stored in package.json.
    $codebuddyExe = 'D:\Common\CodeTools\CodeBuddy CN\CodeBuddy CN.exe'
    if (Test-Path $codebuddyExe) {
        $row = Get-Row $r.map 'codebuddy'
        $expected = (Get-Item $codebuddyExe).VersionInfo.ProductVersion
        Check ($null -ne $row -and $row['CURRENT'] -eq $expected) `
            ('CodeBuddy current is the product version ' + $expected + ' (got ' + $row['CURRENT'] + ')')
    }
    $traeExe = 'D:\Common\CodeTools\Trae\Trae.exe'
    if (Test-Path $traeExe) {
        $row = Get-Row $r.map 'trae'
        Check ($null -ne $row) 'default detection: Trae row present'
        if ($row) {
            Check ($row['BUTTON'] -ne 'unavailable') 'Trae has a configured upgrade source'
            $traeProduct = Join-Path (Split-Path $traeExe) 'resources\app\product.json'
            if (Test-Path $traeProduct) {
                $appVersion = (Get-Content -LiteralPath $traeProduct -Raw -Encoding UTF8 | ConvertFrom-Json).appVersion
                Check ($row['CURRENT'] -eq $appVersion) `
                    ('Trae current is the product appVersion ' + $appVersion + ' (got ' + $row['CURRENT'] + ')')
            }
        }
    }
    $edgeeverExe = 'C:\Users\euper\AppData\Local\Programs\@edgeeverdesktop\EdgeEver.exe'
    if (Test-Path $edgeeverExe) {
        $row = Get-Row $r.map 'edgeever'
        Check ($null -ne $row -and $row['BUTTON'] -ne 'unavailable') 'EdgeEver has a configured upgrade source'
    }
    $workbuddyExe = 'D:\Common\CodeTools\WorkBuddy\WorkBuddy.exe'
    if (Test-Path $workbuddyExe) {
        $row = Get-Row $r.map 'workbuddy'
        Check ($null -ne $row -and $row['BUTTON'] -ne 'unavailable') 'WorkBuddy has a configured upgrade source'
    }
    $hermesRow = Get-Row $r.map 'hermes'
    if ($hermesRow) {
        Check ($hermesRow['CURRENT_STATE'] -eq 'known') `
            ('Hermes current version is detected: ' + $hermesRow['CURRENT'])
        Check ($hermesRow['CURRENT'] -match '^\d+\.\d+') 'Hermes current version looks like a version'
    }

    # ------------------------------------------------------------------
    Write-Host "`n== portable build: no configuration/state files are created =="
    # ------------------------------------------------------------------
    Check (-not (Test-Path $missingCfg)) 'a missing --config file is never created'
    $r = Invoke-Cli @('--cli', 'software', 'list', '--offline')
    Check ($r.exit -eq 0) 'built-in catalogue run: exit code 0'
    Check ([string]::IsNullOrEmpty($r.map['CONFIG_PATH'])) 'built-in catalogue reports no config path'
    Check ($r.map['CONFIG_STATUS'] -eq 'defaults') 'built-in catalogue: CONFIG_STATUS=defaults'
    Check ([int]$r.map['COUNT'] -ge 1) 'built-in catalogue still detects the host software'
    $leftovers = @(Get-ChildItem $tempDir -Filter 'electron-builder-checked-*' -Force -ErrorAction SilentlyContinue)
    Check ($leftovers.Count -eq 0) 'no engine/temp residue after a CLI run'

    $badCfg = Join-Path $work 'invalid.ini'
    Write-TextFile $badCfg ("[detect]`r`nthis line has no separator`r`n[unterminated`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $badCfg, '--offline')
    Check ($r.exit -eq 0) 'invalid config: exit code 0 (no crash)'
    Check ($r.map['CONFIG_STATUS'] -eq 'fallback') 'invalid config: CONFIG_STATUS=fallback'
    Check (-not [string]::IsNullOrEmpty($r.map['CONFIG_MESSAGE'])) 'invalid config: explicit fallback message'
    Check ([int]$r.map['COUNT'] -ge 1) 'invalid config: default catalogue still detected'

    # ------------------------------------------------------------------
    Write-Host "`n== legacy auto-generated config: paths + update sources are merged =="
    # ------------------------------------------------------------------
    $legacyFixtureDir = Join-Path $work 'legacy\WorkBuddy'
    New-FixtureApp $legacyFixtureDir 'WorkBuddy.exe' '1.0.0'
    $legacyData = Join-Path $work 'data-legacy'
    New-Item -ItemType Directory -Force -Path $legacyData | Out-Null
    $legacyCfg = Join-Path $work 'legacy.ini'
    $legacyLines = @(
        ('; electron-builder-checked ' + [char]0x8F6F + [char]0x4EF6 + [char]0x68C0 + [char]0x6D4B + [char]0x914D + [char]0x7F6E)
        '; (auto-generated by an older build, before schemaVersion existed)'
        ''
        '[detect]'
        'catalog=1'
        'discover=0'
        ''
        '[software.workbuddy]'
        'name=WorkBuddy'
        ('path1=' + (Join-Path $legacyFixtureDir 'WorkBuddy.exe'))
        'versionSource=static'
        'downloadUrl=https://old.invalid/workbuddy.exe'
    )
    Write-TextFile $legacyCfg ($legacyLines -join "`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $legacyCfg, '--offline')
    Check ($r.map['CONFIG_MESSAGE'] -match 'schemaVersion') 'legacy auto-generated config reports an automatic migration'
    $row = Get-Row $r.map 'workbuddy'
    Check ($null -ne $row) 'legacy config software still detected'
    if ($row) {
        Check ($row['SOURCE'] -eq 'json-api') ('legacy update source replaced by the bundled one: ' + $row['SOURCE'])
        Check ($row['EXE'] -match 'legacy\\WorkBuddy') 'legacy user detection path preserved'
    }
    # A hand-written config (no auto-generated marker) keeps its explicit choices.
    $manualCfg = Join-Path $work 'manual.ini'
    $manualLines = @(
        '[detect]'
        'catalog=1'
        'discover=0'
        ''
        '[software.workbuddy]'
        'name=WorkBuddy'
        ('path1=' + (Join-Path $legacyFixtureDir 'WorkBuddy.exe'))
        'versionSource=static'
        'downloadUrl=https://old.invalid/workbuddy.exe'
    )
    Write-TextFile $manualCfg ($manualLines -join "`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $manualCfg, '--offline')
    $row = Get-Row $r.map 'workbuddy'
    Check ($null -ne $row -and $row['SOURCE'] -eq 'static') 'hand-written config keeps its explicit version source'

    # ------------------------------------------------------------------
    Write-Host "`n== catalogue: GitHub upgrade sources (Netcatty / Another Redis Desktop Manager) =="
    # ------------------------------------------------------------------
    # Both entries only override their detection path, so the bundled upgrade
    # source (GitHub releases/latest + asset template) is exercised even on a
    # machine where neither app is installed.
    $netcattyDir = Join-Path $work 'catalogue\Netcatty'
    $ardmDir = Join-Path $work 'catalogue\Another Redis Desktop Manager'
    New-FixtureApp $netcattyDir 'Netcatty.exe' '1.0.0'
    New-FixtureApp $ardmDir 'Another Redis Desktop Manager.exe' '2.0.0'
    $catalogueCfg = Join-Path $work 'catalogue.ini'
    Write-TextFile $catalogueCfg (@(
        '[software.netcatty]'
        ('path1=' + (Join-Path $netcattyDir 'Netcatty.exe'))
        ''
        '[software.ardm]'
        ('path1=' + (Join-Path $ardmDir 'Another Redis Desktop Manager.exe'))
    ) -join "`r`n")

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $catalogueCfg, '--offline')
    Check ($r.exit -eq 0) 'catalogue override list: exit code 0'
    Check ($r.map['CONFIG_STATUS'] -eq 'loaded') 'catalogue override config loaded'

    $row = Get-Row $r.map 'netcatty'
    Check ($null -ne $row) 'Netcatty catalogue entry is detected'
    if ($row) {
        Check ($row['NAME'] -eq 'Netcatty') ('Netcatty display name: ' + $row['NAME'])
        Check ($row['SOURCE'] -eq 'github-latest') ('Netcatty version source: ' + $row['SOURCE'])
        Check ($row['BUTTON'] -ne 'unavailable') 'Netcatty has a configured upgrade source'
        Check ($row['CURRENT'] -eq '1.0.0') ('Netcatty current version from the fixture: ' + $row['CURRENT'])
    }

    $row = Get-Row $r.map 'ardm'
    Check ($null -ne $row) 'Another Redis Desktop Manager catalogue entry is detected'
    if ($row) {
        Check ($row['NAME'] -eq 'Another Redis Desktop Manager') `
            ('Another Redis Desktop Manager display name: ' + $row['NAME'])
        Check ($row['SOURCE'] -eq 'github-latest') ('Another Redis Desktop Manager version source: ' + $row['SOURCE'])
        Check ($row['BUTTON'] -ne 'unavailable') 'Another Redis Desktop Manager has a configured upgrade source'
        Check ($row['CURRENT'] -eq '2.0.0') ('Another Redis Desktop Manager current version from the fixture: ' + $row['CURRENT'])
    }

    if ($Online) {
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $catalogueCfg)
        $row = Get-Row $r.map 'netcatty'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Netcatty latest from GitHub: ' + $row['LATEST'])
            Check ($row['LATEST'] -match '^\d+\.\d+\.\d+') 'Netcatty latest looks like a version'
            Check ($row['BUTTON'] -eq 'upgrade') `
                ('Netcatty fixture is older than the latest release: ' + $row['CURRENT'] + ' -> ' + $row['LATEST'])
            Check ($row['DOWNLOAD_URL'] -match '^https://github\.com/binaricat/Netcatty/releases/download/v(\d+\.\d+\.\d+)/Netcatty-\1-win-x64\.exe$') `
                ('Netcatty download URL follows the GitHub asset template: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'Netcatty release asset is reachable'
        }
        $row = Get-Row $r.map 'ardm'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Another Redis Desktop Manager latest from GitHub: ' + $row['LATEST'])
            Check ($row['BUTTON'] -eq 'up-to-date') `
                ('newer installed build is not offered a downgrade: ' + $row['CURRENT'] + ' vs ' + $row['LATEST'])
            Check ($row['DOWNLOAD_URL'] -match '^https://github\.com/qishibo/AnotherRedisDesktopManager/releases/download/v(\d+\.\d+\.\d+)/Another-Redis-Desktop-Manager-win-\1-x64\.exe$') `
                ('Another Redis Desktop Manager download URL follows the GitHub asset template: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'Another Redis Desktop Manager release asset is reachable'
        }
    }

    # ------------------------------------------------------------------
    Write-Host "`n== catalogue: OpenBitFun (openbitfun-package.json + GitHub latest) =="
    # ------------------------------------------------------------------
    $openbitfunDir = Join-Path $work 'catalogue\OpenBitFun'
    New-FixtureApp $openbitfunDir 'openbitfun-desktop.exe' '0.0.0' -NoElectronMarkers
    Write-TextFile (Join-Path $openbitfunDir 'openbitfun-package.json') `
        '{"schemaVersion":1,"version":"2.0.0-preview","displayName":"OpenBitFun","executable":"openbitfun-desktop.exe"}'
    $openbitfunCfg = Join-Path $work 'openbitfun-catalogue.ini'
    Write-TextFile $openbitfunCfg (@(
        '[software.openbitfun]'
        ('path1=' + (Join-Path $openbitfunDir 'openbitfun-desktop.exe'))
    ) -join "`r`n")

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $openbitfunCfg, '--offline')
    Check ($r.exit -eq 0) 'OpenBitFun catalogue override list: exit code 0'
    $row = Get-Row $r.map 'openbitfun'
    Check ($null -ne $row) 'OpenBitFun catalogue entry is detected without Electron markers'
    if ($row) {
        Check ($row['NAME'] -eq 'OpenBitFun') ('OpenBitFun display name: ' + $row['NAME'])
        Check ($row['SOURCE'] -eq 'github-latest') ('OpenBitFun version source: ' + $row['SOURCE'])
        Check ($row['CURRENT'] -eq '2.0.0-preview') ('OpenBitFun current version from openbitfun-package.json: ' + $row['CURRENT'])
        Check ($row['BUTTON'] -ne 'unavailable') 'OpenBitFun has a configured upgrade source'
    }

    if ($Online) {
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $openbitfunCfg)
        $row = Get-Row $r.map 'openbitfun'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('OpenBitFun latest from GitHub: ' + $row['LATEST'])
            Check ($row['LATEST'] -match '^\d+\.\d+\.\d+') 'OpenBitFun latest looks like a version'
            Check ($row['DOWNLOAD_URL'] -match '^https://github\.com/openBitFun/OpenBitFun/releases/download/v(\d+\.\d+\.\d+(?:-[0-9A-Za-z.\-]+)?)/OpenBitFun-Desktop-\1-windows-x64\.exe$') `
                ('OpenBitFun download URL follows the GitHub asset template: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'OpenBitFun release asset is reachable'
            Check ($row['BUTTON'] -ne 'unavailable') 'OpenBitFun latest can be compared with the product version'
        }
    }

    # ------------------------------------------------------------------
    Write-Host "`n== catalogue: ChatGPT desktop (owl-app.ini + Windows Store MSIX feeds) =="
    # ------------------------------------------------------------------
    # Override only path1: the real built-in ChatGPT entry stays in charge of the
    # display name, paths, version source, feed URLs and architecture.
    $chatgptDir = Join-Path $work 'catalogue\ChatGPT-Portable\app'
    New-FixtureApp $chatgptDir 'ChatGPT.exe' '1.0.0'
    New-Item -ItemType Directory -Force -Path (Join-Path $chatgptDir 'resources') | Out-Null
    Write-TextFile (Join-Path $chatgptDir 'resources\owl-app.ini') `
        ("[Owl]`r`nUserDataDirectoryName=Codex`r`nAppVersion=26.1218.51550`r`n")
    $chatgptCfg = Join-Path $work 'chatgpt-catalogue.ini'
    Write-TextFile $chatgptCfg (@(
        '[software.chatgpt]'
        ('path1=' + (Join-Path $chatgptDir 'ChatGPT.exe'))
    ) -join "`r`n")

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $chatgptCfg, '--offline')
    Check ($r.exit -eq 0) 'ChatGPT catalogue override list: exit code 0'
    $row = Get-Row $r.map 'chatgpt'
    Check ($null -ne $row) 'ChatGPT catalogue entry is detected in the portable app layout'
    if ($row) {
        Check ($row['NAME'] -eq 'ChatGPT') ('ChatGPT display name: ' + $row['NAME'])
        Check ($row['SOURCE'] -eq 'windows-store-msix') ('ChatGPT version source: ' + $row['SOURCE'])
        Check ($row['CURRENT'] -eq '26.1218.51550') ('ChatGPT current version comes from owl-app.ini: ' + $row['CURRENT'])
        Check ($row['CURRENT_STATE'] -eq 'known') 'ChatGPT current version state is known'
        Check ($row['BUTTON'] -ne 'unavailable') 'ChatGPT has a configured upgrade source'
    }

    $chatgptFeeds = Join-Path $work 'chatgpt-feeds'
    New-Item -ItemType Directory -Force -Path $chatgptFeeds | Out-Null
    $storeFeed = Join-Path $chatgptFeeds 'windows-store-update.json'
    $releaseFeed = Join-Path $chatgptFeeds 'windows-release.json'
    Write-TextFile $storeFeed ('{"schemaVersion":1,"buildVersion":"26.1218.6710.0",' +
        '"storeProductId":"9PLM9XGG6VKS","packageIdentity":"OpenAI.Codex","releaseVersion":"26.1218.51550"}')
    $x64MsixUrl = 'https://cdn.example.invalid/ChatGPT-x64-26.1218.6710.0.msix'
    $arm64MsixUrl = 'https://cdn.example.invalid/ChatGPT-arm64-26.1218.6710.0.msix'
    Write-TextFile $releaseFeed ('{"schemaVersion":1,"releaseDate":"2026-12-23T23:19:03Z",' +
        '"packageVersion":"26.1218.6710.0","packages":[' +
        '{"architecture":"arm64","downloadUrl":"' + $arm64MsixUrl + '"},' +
        '{"architecture":"x64","downloadUrl":"' + $x64MsixUrl + '"}]}')
    $storeFeedUrl = 'file:///' + ($storeFeed -replace '\\', '/')
    $releaseFeedUrl = 'file:///' + ($releaseFeed -replace '\\', '/')
    $chatgptFeedCfg = Join-Path $work 'chatgpt-feeds.ini'
    Write-TextFile $chatgptFeedCfg (@(
        '[detect]'
        'catalog=0'
        'discover=0'
        'roots='
        ''
        '[software.chatgpt]'
        'name=ChatGPT'
        ('path1=' + (Join-Path $chatgptDir 'ChatGPT.exe'))
        'versionSource=windows-store-msix'
        ('versionUrl=' + $storeFeedUrl)
        ('releaseFeedUrl=' + $releaseFeedUrl)
        'architecture=x64'
    ) -join "`r`n")

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $chatgptFeedCfg)
    $row = Get-Row $r.map 'chatgpt'
    Check ($null -ne $row -and $row['LATEST_STATE'] -eq 'known') 'ChatGPT reads both official-style MSIX manifests'
    if ($row) {
        Check ($row['LATEST'] -eq '26.1218.51550') ('ChatGPT latest is the release version, not the MSIX package build: ' + $row['LATEST'])
        Check ($row['DOWNLOAD_URL'] -eq $x64MsixUrl) ('ChatGPT selects the x64 package by architecture: ' + $row['DOWNLOAD_URL'])
        Check ($row['BUTTON'] -eq 'up-to-date' -and $row['STATUS'] -eq 'up-to-date') `
            ('ChatGPT same release version is up-to-date despite a newer package build: ' + $row['BUTTON'])
    }

    # A missing x64 package and a store/release manifest version mismatch must be
    # reported instead of producing a misleading "upgrade" action.
    $armOnlyFeed = Join-Path $chatgptFeeds 'windows-release-arm64-only.json'
    Write-TextFile $armOnlyFeed ('{"schemaVersion":1,"packageVersion":"26.1218.6710.0","packages":[' +
        '{"architecture":"arm64","downloadUrl":"' + $arm64MsixUrl + '"}]}')
    $mismatchFeed = Join-Path $chatgptFeeds 'windows-release-mismatch.json'
    Write-TextFile $mismatchFeed ('{"schemaVersion":1,"packageVersion":"26.1218.6711.0","packages":[' +
        '{"architecture":"x64","downloadUrl":"' + $x64MsixUrl + '"}]}')
    $badChatgptCfg = Join-Path $work 'chatgpt-bad-feeds.ini'
    Write-TextFile $badChatgptCfg (@(
        '[detect]'
        'catalog=0'
        'discover=0'
        'roots='
        ''
        '[software.chatgpt]'
        'name=ChatGPT'
        ('path1=' + (Join-Path $chatgptDir 'ChatGPT.exe'))
        'versionSource=windows-store-msix'
        ('versionUrl=' + $storeFeedUrl)
        ('releaseFeedUrl=file:///' + ($armOnlyFeed -replace '\\', '/'))
        'architecture=x64'
    ) -join "`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $badChatgptCfg)
    $row = Get-Row $r.map 'chatgpt'
    Check ($null -ne $row -and $row['LATEST_STATE'] -eq 'unknown' -and [string]::IsNullOrEmpty($row['DOWNLOAD_URL'])) `
        'ChatGPT missing x64 package leaves the latest version and download URL unknown'
    Check ($null -ne $row -and $row['LATEST_SOURCE'] -match 'x64') 'ChatGPT reports the missing x64 package'
    Write-TextFile $badChatgptCfg (@(
        '[detect]'
        'catalog=0'
        'discover=0'
        'roots='
        ''
        '[software.chatgpt]'
        'name=ChatGPT'
        ('path1=' + (Join-Path $chatgptDir 'ChatGPT.exe'))
        'versionSource=windows-store-msix'
        ('versionUrl=' + $storeFeedUrl)
        ('releaseFeedUrl=file:///' + ($mismatchFeed -replace '\\', '/'))
        'architecture=x64'
    ) -join "`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $badChatgptCfg)
    $row = Get-Row $r.map 'chatgpt'
    Check ($null -ne $row -and $row['LATEST_STATE'] -eq 'unknown' -and [string]::IsNullOrEmpty($row['DOWNLOAD_URL'])) `
        'ChatGPT mismatched store/release versions leave the latest version and download URL unknown'
    Check ($null -ne $row -and $row['LATEST_SOURCE'] -match 'packageVersion') 'ChatGPT reports the store/release version mismatch'

    if ($Online) {
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $chatgptCfg)
        $row = Get-Row $r.map 'chatgpt'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('ChatGPT latest from official MSIX feeds: ' + $row['LATEST'])
            Check ($row['LATEST'] -match '^\d+\.\d+\.\d+$') 'ChatGPT latest looks like a release version'
            Check ($row['DOWNLOAD_URL'] -match '^https://persistent\.oaistatic\.com/codex-app-prod/releases/\d+\.\d+\.\d+\.\d+/ChatGPT-x64\.msix$') `
                ('ChatGPT download URL points at the official x64 MSIX: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'ChatGPT MSIX release asset is reachable'
            $chatgptExpected = 'up-to-date'
            if ((Compare-DottedVersion $row['LATEST'] $row['CURRENT']) -gt 0) { $chatgptExpected = 'upgrade' }
            Check ($row['BUTTON'] -eq $chatgptExpected) `
                ('ChatGPT action matches its displayed versions (' + $row['CURRENT'] + ' vs ' + $row['LATEST'] + '): ' + $row['BUTTON'])
        }
    }

    # Synthetic MSIX with top-level Store metadata (which must NOT be copied into
    # the portable app directory) plus the real payload folder layout.
    $msixSevenZip = Find-7z
    Check ($null -ne $msixSevenZip) '7-Zip helper is available to build the synthetic MSIX'
    if ($msixSevenZip) {
        $msixStage = Join-Path $work 'chatgpt-msix-stage'
        $msixPayload = Join-Path $msixStage 'app'
        New-Item -ItemType Directory -Force -Path (Join-Path $msixPayload 'resources'), (Join-Path $msixPayload 'data') | Out-Null
        Write-TextFile (Join-Path $msixStage 'AppxManifest.xml') '<Identity Name="OpenAI.Codex" Version="26.1218.7000.0" ProcessorArchitecture="x64" />'
        Write-TextFile (Join-Path $msixStage 'AppxBlockMap.xml') '<BlockMap />'
        Write-TextFile (Join-Path $msixStage 'AppxSignature.p7x') 'SIGNATURE'
        Write-TextFile (Join-Path $msixStage '[Content_Types].xml') '<Types />'
        Write-TextFile (Join-Path $msixStage 'resources.pri') 'TOP-LEVEL-RESOURCE'
        Write-TextFile (Join-Path $msixPayload 'ChatGPT.exe') 'MSIX-NEW-EXE'
        Write-TextFile (Join-Path $msixPayload 'chrome.dll') 'MSIX-NEW-CHROME'
        Write-TextFile (Join-Path $msixPayload 'version.dll') 'PAYLOAD-SHIM'
        Write-TextFile (Join-Path $msixPayload 'portable.ini') 'PAYLOAD-INI'
        Write-TextFile (Join-Path $msixPayload 'resources\owl-app.ini') `
            ("[Owl]`r`nUserDataDirectoryName=Codex`r`nAppVersion=26.1218.60000`r`n")
        Write-TextFile (Join-Path $msixPayload 'data\leak.txt') 'LEAK'
        $msixDir = Join-Path $work 'chatgpt-msix'
        New-Item -ItemType Directory -Force -Path $msixDir | Out-Null
        $msixFile = Join-Path $msixDir 'ChatGPT-x64.msix'
        & $msixSevenZip a -tzip $msixFile (Join-Path $msixStage '*') -y | Out-Null
        Check (Test-Path -LiteralPath $msixFile) 'synthetic MSIX package created'
        $msixUrl = 'file:///' + ($msixFile -replace '\\', '/')

        $msixTargetRoot = Join-Path $work 'chatgpt-msix-target'
        $msixTarget = Join-Path $msixTargetRoot 'app'
        New-FixtureApp $msixTarget 'ChatGPT.exe' '1.0.0'
        New-Item -ItemType Directory -Force -Path (Join-Path $msixTarget 'resources') | Out-Null
        Write-TextFile (Join-Path $msixTarget 'resources\owl-app.ini') `
            ("[Owl]`r`nUserDataDirectoryName=Codex`r`nAppVersion=26.1218.51550`r`n")
        Write-TextFile (Join-Path $msixTarget 'chrome.dll') 'OLD-CHROME'
        Write-TextFile (Join-Path $msixTargetRoot 'ChatGPT-Portable.exe') 'PORTABLE-LAUNCHER-OUTSIDE-PAYLOAD'

        $upgradeStore = Join-Path $chatgptFeeds 'windows-store-update-upgrade.json'
        $upgradeRelease = Join-Path $chatgptFeeds 'windows-release-upgrade.json'
        Write-TextFile $upgradeStore ('{"schemaVersion":1,"buildVersion":"26.1218.7000.0",' +
            '"storeProductId":"9PLM9XGG6VKS","packageIdentity":"OpenAI.Codex","releaseVersion":"26.1218.60000"}')
        Write-TextFile $upgradeRelease ('{"schemaVersion":1,"packageVersion":"26.1218.7000.0","packages":[' +
            '{"architecture":"arm64","downloadUrl":"https://cdn.example.invalid/ChatGPT-arm64.msix"},' +
            '{"architecture":"x64","downloadUrl":"' + $msixUrl + '"}]}')
        $msixUpCfg = Join-Path $work 'chatgpt-msix-upgrade.ini'
        Write-TextFile $msixUpCfg (@(
            '[detect]'
            'catalog=0'
            'discover=0'
            'roots='
            ''
            '[software.chatgpt]'
            'name=ChatGPT'
            ('path1=' + (Join-Path $msixTarget 'ChatGPT.exe'))
            'versionSource=windows-store-msix'
            ('versionUrl=file:///' + ($upgradeStore -replace '\\', '/'))
            ('releaseFeedUrl=file:///' + ($upgradeRelease -replace '\\', '/'))
            'architecture=x64'
        ) -join "`r`n")

        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $msixUpCfg)
        $row = Get-Row $r.map 'chatgpt'
        Check ($null -ne $row -and $row['LATEST'] -eq '26.1218.60000' -and $row['BUTTON'] -eq 'upgrade') `
            ('ChatGPT portable fixture is offered the release upgrade: ' + $row['BUTTON'])
        $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'chatgpt', '--config', $msixUpCfg, '--no-backup')
        Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('ChatGPT MSIX upgrade succeeds: ' + $r.map['ERROR'])
        Check ($r.map['CURRENT_AFTER'] -eq '26.1218.60000') ('ChatGPT version refreshes after MSIX apply: ' + $r.map['CURRENT_AFTER'])
        Check ($r.map['__raw'] -match 'MSIX') 'ChatGPT upgrade log identifies the MSIX layout'
        Check ((Get-Content -LiteralPath (Join-Path $msixTarget 'ChatGPT.exe') -Raw) -eq 'MSIX-NEW-EXE') 'ChatGPT MSIX payload executable is applied'
        Check ((Get-Content -LiteralPath (Join-Path $msixTarget 'chrome.dll') -Raw) -eq 'MSIX-NEW-CHROME') 'ChatGPT MSIX payload DLL is applied'
        $msixOwl = Get-Content -LiteralPath (Join-Path $msixTarget 'resources\owl-app.ini') -Raw
        Check ($msixOwl -match 'AppVersion=26\.1218\.60000') 'ChatGPT MSIX payload owl-app.ini is applied'
        Check (-not (Test-Path -LiteralPath (Join-Path $msixTarget 'AppxManifest.xml'))) 'ChatGPT MSIX top-level manifest is not copied into the app directory'
        Check (-not (Test-Path -LiteralPath (Join-Path $msixTarget 'resources.pri'))) 'ChatGPT MSIX top-level resources are not copied into the app directory'
        Check (-not (Test-Path -LiteralPath (Join-Path $msixTarget 'app\ChatGPT.exe'))) 'ChatGPT MSIX payload folder is not nested under the app directory'
        Check ((Get-Content -LiteralPath (Join-Path $msixTarget 'data\marker.txt') -Raw) -eq 'PRESERVE_DATA') 'ChatGPT user data in the app directory is preserved'
        Check (-not (Test-Path -LiteralPath (Join-Path $msixTarget 'data\leak.txt'))) 'ChatGPT MSIX payload data folder does not overwrite user data'
        Check ((Get-Content -LiteralPath (Join-Path $msixTarget 'version.dll') -Raw) -eq 'SHIM-ORIGINAL') 'ChatGPT existing portable shim is preserved'
        Check ((Get-Content -LiteralPath (Join-Path $msixTarget 'portable.ini') -Raw) -eq 'PRESERVE_INI') 'ChatGPT existing portable.ini is preserved'
        Check ((Get-Content -LiteralPath (Join-Path $msixTargetRoot 'ChatGPT-Portable.exe') -Raw) -eq 'PORTABLE-LAUNCHER-OUTSIDE-PAYLOAD') `
            'ChatGPT portable launcher outside the payload folder is untouched'
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $msixUpCfg)
        $row = Get-Row $r.map 'chatgpt'
        Check ($null -ne $row -and $row['CURRENT'] -eq '26.1218.60000' -and $row['BUTTON'] -eq 'up-to-date') `
            ('ChatGPT is up-to-date after the MSIX upgrade: ' + $row['CURRENT'] + ' -> ' + $row['BUTTON'])
    }

    # ------------------------------------------------------------------
    Write-Host "`n== catalogue: Clash Party / Xiaomi MiMo / ImFile / Koodo Reader / MoonBeam =="
    # ------------------------------------------------------------------
    $clashDir = Join-Path $work 'catalogue\Clash Party'
    $mimoDir = Join-Path $work 'catalogue\Xiaomi MiMo'
    $imfileDir = Join-Path $work 'catalogue\imFile'
    $koodoDir = Join-Path $work 'catalogue\Koodo Reader'
    $moonbeamDir = Join-Path $work 'catalogue\MoonBeam'
    New-FixtureApp $clashDir 'Clash Party.exe' '1.0.0'
    New-FixtureApp $mimoDir 'Xiaomi MiMo.exe' '1.0.0'
    New-FixtureApp $imfileDir 'imFile.exe' '1.0.0'
    New-FixtureApp $koodoDir 'Koodo Reader.exe' '1.0.0'
    New-FixtureApp $moonbeamDir 'MoonBeam.exe' '1.0.0'
    $moreCfg = Join-Path $work 'more-catalogue.ini'
    Write-TextFile $moreCfg (@(
        '[software.clashparty]'
        ('path1=' + (Join-Path $clashDir 'Clash Party.exe'))
        ''
        '[software.mimo]'
        ('path1=' + (Join-Path $mimoDir 'Xiaomi MiMo.exe'))
        ''
        '[software.imfile]'
        ('path1=' + (Join-Path $imfileDir 'imFile.exe'))
        ''
        '[software.koodo]'
        ('path1=' + (Join-Path $koodoDir 'Koodo Reader.exe'))
        ''
        '[software.moonbeam]'
        ('path1=' + (Join-Path $moonbeamDir 'MoonBeam.exe'))
    ) -join "`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $moreCfg, '--offline')
    $expected = @{
        clashparty = @('Clash Party', 'github-latest')
        mimo = @('Xiaomi MiMo', 'json-api')
        imfile = @('ImFile', 'github-latest')
        koodo = @('Koodo Reader', 'github-latest')
        moonbeam = @('MoonBeam', 'github-latest')
    }
    foreach ($id in $expected.Keys) {
        $row = Get-Row $r.map $id
        Check ($null -ne $row) ($id + ' catalogue entry is detected')
        if ($row) {
            Check ($row['NAME'] -eq $expected[$id][0]) ($id + ' display name: ' + $row['NAME'])
            Check ($row['SOURCE'] -eq $expected[$id][1]) ($id + ' version source: ' + $row['SOURCE'])
            Check ($row['BUTTON'] -ne 'unavailable') ($id + ' has a configured upgrade source')
        }
    }

    if ($Online) {
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $moreCfg)
        $row = Get-Row $r.map 'clashparty'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Clash Party latest from GitHub: ' + $row['LATEST'])
            Check ($row['DOWNLOAD_URL'] -match '^https://github\.com/mihomo-party-org/clash-party/releases/download/v(\d+\.\d+\.\d+)/clash-party-windows-\1-x64-setup\.exe$') `
                ('Clash Party download URL follows the GitHub asset template: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'Clash Party release asset is reachable'
        }
        $row = Get-Row $r.map 'mimo'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Xiaomi MiMo latest from the official manifest: ' + $row['LATEST'])
            Check ($row['LATEST'] -match '^\d+\.\d+\.\d+') 'Xiaomi MiMo latest looks like a version'
            Check ($row['DOWNLOAD_URL'] -match '^https://mimocode-cdn\.xiaomimimo\.com/mimocode/mimodesktop/XiaomiMiMo-\d+\.\d+\.\d+-x64-setup\.\d+\.exe$') `
                ('Xiaomi MiMo download URL comes from the manifest win-x64 entry: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'Xiaomi MiMo setup asset is reachable'
        }
        $row = Get-Row $r.map 'imfile'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('ImFile latest from GitHub: ' + $row['LATEST'])
            Check ($row['DOWNLOAD_URL'] -match '^https://github\.com/imfile-io/imfile-desktop/releases/download/v(\d+\.\d+\.\d+)/imFile-Setup-\1-x64\.exe$') `
                ('ImFile download URL follows the GitHub asset template: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'ImFile release asset is reachable'
        }
        $row = Get-Row $r.map 'koodo'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Koodo Reader latest from GitHub: ' + $row['LATEST'])
            Check ($row['DOWNLOAD_URL'] -match '^https://github\.com/koodo-reader/koodo-reader/releases/download/v(\d+\.\d+\.\d+)/Koodo-Reader-\1-x64\.exe$') `
                ('Koodo Reader download URL follows the GitHub asset template: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'Koodo Reader release asset is reachable'
        }
        $row = Get-Row $r.map 'moonbeam'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('MoonBeam latest from GitHub: ' + $row['LATEST'])
            Check ($row['DOWNLOAD_URL'] -match '^https://github\.com/yelle233/MoonBeam/releases/download/v(\d+\.\d+\.\d+)/MoonBeam-\1-windows-x64\.exe$') `
                ('MoonBeam download URL follows the GitHub asset template: ' + $row['DOWNLOAD_URL'])
            Check (Test-RemoteFile $row['DOWNLOAD_URL']) 'MoonBeam release asset is reachable'
        }
    }

    # ------------------------------------------------------------------
    Write-Host "`n== version detection: app.asar package.json + partial leftover guard =="
    # ------------------------------------------------------------------
    # MoonBeam keeps Electron's untouched version resource (35.7.5) and stores the
    # real product version in resources\app.asar -> package.json (1.0.7).
    $asarAppDir = Join-Path $work 'asar\AsarApp'
    New-FixtureApp $asarAppDir 'AsarApp.exe' '1.0.0'
    Remove-Item -LiteralPath (Join-Path $asarAppDir 'resources\app') -Recurse -Force
    $asarPkg = '{"name":"asartest","version":"9.9.9"}'
    $asarPkgBytes = [Text.Encoding]::UTF8.GetBytes($asarPkg)
    $asarHeaderJson = '{"files":{"package.json":{"size":' + $asarPkgBytes.Length + ',"offset":"0"}}}'
    $asarHeaderBytes = [Text.Encoding]::UTF8.GetBytes($asarHeaderJson)
    $asarStream = New-Object System.IO.MemoryStream
    $asarWriter = New-Object System.IO.BinaryWriter($asarStream)
    $asarWriter.Write([uint32]4)
    $asarWriter.Write([uint32]($asarHeaderBytes.Length + 8))
    $asarWriter.Write([uint32]4)
    $asarWriter.Write([uint32]$asarHeaderBytes.Length)
    $asarWriter.Write($asarHeaderBytes)
    $asarPad = (4 - ($asarStream.Length % 4)) % 4
    if ($asarPad -gt 0) { $asarWriter.Write((New-Object byte[] $asarPad)) }
    $asarWriter.Write($asarPkgBytes)
    $asarWriter.Flush()
    [System.IO.File]::WriteAllBytes((Join-Path $asarAppDir 'resources\app.asar'), $asarStream.ToArray())
    $asarWriter.Close()

    # A folder that only kept the exe and app.asar (no Chromium runtime) is the
    # leftover of moving/updating the app while it was running: it cannot start.
    $partialRoot = Join-Path $work 'partial'
    $partialDir = Join-Path $partialRoot 'PartialApp'
    New-FixtureApp $partialDir 'PartialApp.exe' '1.0.0'
    Remove-Item -LiteralPath (Join-Path $partialDir 'resources.pak') -Force
    Set-Content -LiteralPath (Join-Path $partialDir 'resources\app.asar') -Value 'PARTIAL' -Encoding ASCII -NoNewline
    $partialComplete = Join-Path $partialRoot 'CompleteApp'
    New-FixtureApp $partialComplete 'CompleteApp.exe' '1.0.0'

    $asarCfg = Join-Path $work 'asar.ini'
    Write-TextFile $asarCfg (@(
        '[detect]'
        'catalog=0'
        'discover=0'
        'roots='
        ''
        '[software.asarapp]'
        'name=AsarApp'
        ('path1=' + (Join-Path $asarAppDir 'AsarApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ''
        '[software.partialapp]'
        'name=PartialApp'
        ('path1=' + (Join-Path $partialDir 'PartialApp.exe'))
        'requireElectron=1'
        'versionSource=static'
    ) -join "`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $asarCfg, '--offline')
    $row = Get-Row $r.map 'asarapp'
    Check ($null -ne $row) 'asar app fixture is detected'
    if ($row) {
        Check ($row['CURRENT'] -eq '9.9.9') ('current version comes from app.asar package.json: ' + $row['CURRENT'])
    }
    Check ($null -eq (Get-Row $r.map 'partialapp')) 'partial Electron leftover (no Chromium runtime) is not listed'

    $partialScanCfg = Join-Path $work 'partial-scan.ini'
    Write-TextFile $partialScanCfg (@(
        '[detect]'
        'catalog=0'
        ('roots=' + $partialRoot)
        'discover=1'
    ) -join "`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $partialScanCfg, '--offline')
    $scannedNames = @()
    for ($i = 0; $i -lt (Count-Rows $r.map); $i++) { $scannedNames += $r.map['ROW' + $i + '_NAME'] }
    $scannedJoined = $scannedNames -join ','
    Check ($scannedJoined -notmatch 'PartialApp') 'discovery skips the partial leftover'
    Check ($scannedJoined -match 'CompleteApp') ('discovery still lists the complete copy: ' + $scannedJoined)

    # ------------------------------------------------------------------
    Write-Host "`n== discovery: scanned copies keep the catalogue upgrade source =="
    # ------------------------------------------------------------------
    $discoverRoot = Join-Path $work 'discover'
    New-FixtureApp (Join-Path $discoverRoot 'Netcatty') 'Netcatty.exe' '1.0.0'
    $nestedKoodo = Join-Path $discoverRoot 'Group\Inner\Koodo Reader'
    New-FixtureApp $nestedKoodo 'Koodo Reader.exe' '1.0.0'
    $shallowCfg = Join-Path $work 'discover-shallow.ini'
    Write-TextFile $shallowCfg (@(
        '[detect]'
        ('customRoots=' + $discoverRoot)
        'discover=1'
        'catalog=1'
    ) -join "`r`n")
    $deepCfg = Join-Path $work 'discover-deep.ini'
    Write-TextFile $deepCfg (@(
        '[detect]'
        ('customRoots=' + $discoverRoot)
        'recursive=1'
        'discover=1'
        'catalog=1'
    ) -join "`r`n")

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $shallowCfg, '--offline')
    # The host may also have a real copy of the app; pick the scanned fixture row.
    $fixtureRow = $null
    for ($i = 0; $i -lt (Count-Rows $r.map); $i++) {
        $rowExe = $r.map['ROW' + $i + '_EXE']
        if ($rowExe -and $rowExe -match 'discover\\Netcatty') {
            $fixtureRow = @{
                ID = $r.map['ROW' + $i + '_ID']
                NAME = $r.map['ROW' + $i + '_NAME']
                EXE = $rowExe
                CAN_UPGRADE = $r.map['ROW' + $i + '_CAN_UPGRADE']
                SOURCE = $r.map['ROW' + $i + '_SOURCE']
                BUTTON = $r.map['ROW' + $i + '_BUTTON']
            }
        }
    }
    Check ($null -ne $fixtureRow) 'a scanned copy of a catalogued app is detected'
    if ($fixtureRow) {
        Check ($fixtureRow['ID'] -eq 'netcatty') ('scanned copy keeps the catalogue id: ' + $fixtureRow['ID'])
        Check ($fixtureRow['NAME'] -like 'Netcatty*') ('scanned copy keeps the catalogue name: ' + $fixtureRow['NAME'])
        Check ($fixtureRow['CAN_UPGRADE'] -eq '1') 'scanned copy keeps the upgrade source'
        Check ($fixtureRow['SOURCE'] -eq 'github-latest') ('scanned copy version source: ' + $fixtureRow['SOURCE'])
        Check ($fixtureRow['BUTTON'] -ne 'unavailable') 'scanned copy is not reported as unavailable'
    }
    $nestedRows = @(0..((Count-Rows $r.map) - 1) | Where-Object {
        $p = 'ROW' + $_ + '_EXE'
        $r.map.ContainsKey($p) -and $r.map[$p] -match 'Group\\Inner'
    })
    Check ($nestedRows.Count -eq 0) 'sub-directories are not scanned by default'

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $deepCfg, '--offline')
    $found = $null
    for ($i = 0; $i -lt (Count-Rows $r.map); $i++) {
        $rowExe = $r.map['ROW' + $i + '_EXE']
        if ($rowExe -and $rowExe -match 'Group\\Inner') { $found = $r.map['ROW' + $i + '_ID'] }
    }
    Check ($found -eq 'koodo') ('recursive custom path finds the nested app and maps it: ' + $found)

    # ------------------------------------------------------------------
    Write-Host "`n== fixtures =="
    # ------------------------------------------------------------------
    $apps = Join-Path $work 'apps'
    $goodDir = Join-Path $apps 'Good'
    $brokenDir = Join-Path $apps 'Broken'
    $derivedDir = Join-Path $apps 'Derived Tool'
    $badDir = Join-Path $apps 'Bad'
    $noUrlDir = Join-Path $apps 'NoUrl'
    $badPortableDir = Join-Path $apps 'BadPortable'
    $prodAppDir = Join-Path $apps 'ProdApp'
    $trimAppDir = Join-Path $apps 'TrimApp'
    $sameAppDir = Join-Path $apps 'SameApp'
    $waitAppDir = Join-Path $apps 'WaitApp'
    $launchAppDir = Join-Path $apps 'LaunchApp'
    $launchExistDir = Join-Path $apps 'LaunchExist'
    $launchTargetDir = Join-Path $apps 'LaunchTarget'
    $launchFailDir = Join-Path $apps 'LaunchFail'
    New-FixtureApp $goodDir 'Good.exe' '1.0.0'
    # An app directory that can host a real running process (used by the
    # "wait for the application to close" tests).
    New-FixtureApp $waitAppDir 'WaitApp.exe' '1.0.0'
    Copy-Item -LiteralPath (Join-Path $env:SystemRoot 'System32\cmd.exe') `
              -Destination (Join-Path $waitAppDir 'waitrun.exe') -Force
    New-FixtureApp $brokenDir 'Broken.exe' '1.0.0' -NoElectronMarkers
    New-FixtureApp $derivedDir 'Derived Tool.exe' '0.5.0'
    New-FixtureApp $badDir 'Bad.exe' '1.0.0'
    New-FixtureApp $noUrlDir 'NoUrl.exe' '1.0.0'
    New-FixtureApp $badPortableDir 'BadPortable.exe' '1.0.0'
    # A VS Code based product: package.json carries the bundled VS Code base version,
    # product.json carries the real product version.
    New-FixtureApp $prodAppDir 'ProdApp.exe' '9.9.9'
    # A version with a fourth build component: displayed as 7.8.9, compared in full.
    New-FixtureApp $trimAppDir 'TrimApp.exe' '7.8.9.4567'
    # Same displayed version, newer build component: must not offer an upgrade.
    New-FixtureApp $sameAppDir 'SameApp.exe' '5.11.3.0'
    New-FixtureApp $launchAppDir 'LaunchApp.exe' '1.0.0'
    New-FixtureApp $launchExistDir 'LaunchExist.exe' '1.0.0'
    New-FixtureApp $launchTargetDir 'LaunchTarget.exe' '1.0.0'
    New-FixtureApp $launchFailDir 'LaunchFail.exe' '1.0.0'
    foreach ($launchDir in @($launchAppDir, $launchExistDir, $launchTargetDir, $launchFailDir)) {
        Set-Content -LiteralPath (Join-Path $launchDir 'portable-launch.exe') -Value 'OLD-LAUNCHER' -Encoding ASCII -NoNewline
    }
    # Existing shortcuts that must stop the tool from creating another one:
    # one matched by the app name, one matched by its target living in the install dir.
    Set-Content -LiteralPath (Join-Path $desktopDir 'LaunchExist.lnk') -Value 'EXISTING-SHORTCUT' -Encoding ASCII -NoNewline
    $wshSetup = New-Object -ComObject WScript.Shell
    $targetSc = $wshSetup.CreateShortcut((Join-Path $desktopDir 'Custom Launcher.lnk'))
    $targetSc.TargetPath = Join-Path $launchTargetDir 'LaunchTarget.exe'
    $targetSc.Save()
    # install-stamp.json based version detection (Hermes Desktop style):
    # a locally built app only records the commit; the source repo stamp above it
    # carries displayVersion. A packaged app carries the version in its own stamp.
    $stampRepoDir = Join-Path $work 'stamp\repo'
    $stampAppDir = Join-Path $stampRepoDir 'apps\desktop\release\win-unpacked'
    New-FixtureApp $stampAppDir 'StampApp.exe' '0.0.0'
    Set-Content -LiteralPath (Join-Path $stampAppDir 'resources\install-stamp.json') `
        -Value '{"schemaVersion":1,"commit":"a428f5344f777ccafe389c79d5b09384abef1437","displayVersion":null,"baseVersion":null,"tag":null}' `
        -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $stampRepoDir 'install-stamp.json') `
        -Value '{"schemaVersion":2,"commit":"a428f5344f777ccafe389c79d5b09384abef1437","displayVersion":"9.8.7","baseVersion":"9.8.7"}' `
        -Encoding ASCII -NoNewline
    $packagedAppDir = Join-Path $apps 'PackagedApp'
    New-FixtureApp $packagedAppDir 'PackagedApp.exe' '0.0.0'
    Set-Content -LiteralPath (Join-Path $packagedAppDir 'resources\install-stamp.json') `
        -Value '{"schemaVersion":1,"displayVersion":"3.2.1","baseVersion":"3.2.1"}' `
        -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $prodAppDir 'resources\app\product.json') `
        -Value '{"appVersion":"2.5.0","tronBuildVersion":"9.9.9"}' -Encoding ASCII -NoNewline

    $sevenZip = Find-7z
    Check ($sevenZip -ne $null) '7z.exe available to build the synthetic upgrade package'
    if (-not $sevenZip) { throw '7z.exe is required for the upgrade tests' }

    $stage = Join-Path $work 'stage'
    New-Item -ItemType Directory -Force -Path (Join-Path $stage 'resources\app') | Out-Null
    Set-Content -LiteralPath (Join-Path $stage 'Good.exe') -Value 'NEW-EXE' -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $stage 'resources\app\package.json') `
        -Value '{"name":"fixture","version":"2.0.0"}' -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $stage 'resources\app.asar') -Value 'NEW-ASAR' -Encoding ASCII -NoNewline
Set-Content -LiteralPath (Join-Path $stage 'version.dll') -Value 'PAYLOAD-SHIM' -Encoding ASCII -NoNewline
Set-Content -LiteralPath (Join-Path $stage 'portable.ini') -Value 'PAYLOAD-INI' -Encoding ASCII -NoNewline
Set-Content -LiteralPath (Join-Path $stage 'portable-launch.exe') -Value 'PAYLOAD-LAUNCHER' -Encoding ASCII -NoNewline
    New-Item -ItemType Directory -Force -Path (Join-Path $stage 'data') | Out-Null
    Set-Content -LiteralPath (Join-Path $stage 'data\leak.txt') -Value 'LEAK' -Encoding ASCII -NoNewline
    $payload = Join-Path $work 'payload.7z'
    & $sevenZip a $payload (Join-Path $stage '*') -y | Out-Null
    Check (Test-Path $payload) 'synthetic upgrade package created'
    $payloadUrl = 'file:///' + ($payload -replace '\\', '/')

    $feed = Join-Path $work 'feed.json'
    Write-TextFile $feed ('{"version":"0.4.0.12345","url":"' + $payloadUrl + '"}')
    $feedUrl = 'file:///' + ($feed -replace '\\', '/')
    $sameFeed = Join-Path $work 'feed-same.json'
    Write-TextFile $sameFeed ('{"version":"5.11.3.999","url":"' + $payloadUrl + '"}')
    $sameFeedUrl = 'file:///' + ($sameFeed -replace '\\', '/')

    $customCfg = Join-Path $work 'custom.ini'
    $lines = @(
        '[detect]'
        'roots='
        'discover=0'
        'catalog=0'
        ('customRoots=' + (Join-Path $work 'no-such-root'))
        ''
        '[software.good]'
        'name=Good'
        ('path1=' + (Join-Path $goodDir 'Good.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.waitapp]'
        'name=WaitApp'
        ('path1=' + (Join-Path $waitAppDir 'WaitApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.broken]'
        'name=Broken'
        ('path1=' + (Join-Path $brokenDir 'Broken.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.missing]'
        'name=Missing'
        ('path1=' + (Join-Path $work 'apps\Missing\Missing.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.nopaths]'
        'name=NoPaths'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.derived]'
        ('path1=' + (Join-Path $derivedDir 'Derived Tool.exe'))
        'requireElectron=1'
        'versionSource=json-api'
        ('versionUrl=' + $feedUrl)
        'jsonVersionField=version'
        'jsonUrlField=url'
        ''
        '[software.bad]'
        'name=Bad'
        ('path1=' + (Join-Path $badDir 'Bad.exe'))
        'requireElectron=1'
        'versionSource=static'
        'downloadUrl=http://127.0.0.1:1/ebc-not-found.exe'
        ''
        '[software.nourl]'
        'name=NoUrl'
        ('path1=' + (Join-Path $noUrlDir 'NoUrl.exe'))
        'requireElectron=1'
        'versionSource=static'
        ''
        '[software.prodapp]'
        'name=ProdApp'
        ('path1=' + (Join-Path $prodAppDir 'ProdApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.trimapp]'
        'name=TrimApp'
        ('path1=' + (Join-Path $trimAppDir 'TrimApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.sameapp]'
        'name=SameApp'
        ('path1=' + (Join-Path $sameAppDir 'SameApp.exe'))
        'requireElectron=1'
        'versionSource=json-api'
        ('versionUrl=' + $sameFeedUrl)
        'jsonVersionField=version'
        'jsonUrlField=url'
        ''
        '[software.stampapp]'
        'name=StampApp'
        ('path1=' + (Join-Path $stampAppDir 'StampApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.packagedapp]'
        'name=PackagedApp'
        ('path1=' + (Join-Path $packagedAppDir 'PackagedApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.badportable]'
        'name=BadPortable'
        ('path1=' + (Join-Path $badPortableDir 'BadPortable.exe'))
        ('portableDir=' + (Join-Path $work 'missing-target'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.launchapp]'
        'name=LaunchApp'
        ('path1=' + (Join-Path $launchAppDir 'LaunchApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.launchexist]'
        'name=LaunchExist'
        ('path1=' + (Join-Path $launchExistDir 'LaunchExist.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.launchtarget]'
        'name=LaunchTarget'
        ('path1=' + (Join-Path $launchTargetDir 'LaunchTarget.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
        ''
        '[software.launchfail]'
        'name=LaunchFail'
        ('path1=' + (Join-Path $launchFailDir 'LaunchFail.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
    )
    Write-TextFile $customCfg ($lines -join "`r`n")

    # ------------------------------------------------------------------
    Write-Host "`n== detection: single failure isolation + version states =="
    # ------------------------------------------------------------------
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $customCfg)
    Check ($r.exit -eq 0) 'custom config list: exit code 0'
    Check ($r.map['CONFIG_STATUS'] -eq 'loaded') 'custom config loaded'
    Check ($r.map['CONFIG_MESSAGE'] -match 'no-such-root') 'missing custom detection path reported in CONFIG_MESSAGE'
    Check ($r.map['DETECT_STATUS'] -eq 'partial-failure') ('single failure does not break the list: ' + $r.map['DETECT_STATUS'])
    Check ($r.map['FAILED_COUNT'] -eq '2') ('failed count = 2 (Broken + NoPaths): ' + $r.map['FAILED_COUNT'])
    Check ((Count-Rows $r.map) -eq 17) ('row count = 17: ' + $r.map['ROW_COUNT'])

    $row = Get-Row $r.map 'good'
    Check ($null -ne $row) 'good row present'
    if ($row) {
        Check ($row['CURRENT'] -eq '1.0.0') ('good current version: ' + $row['CURRENT'])
        Check ($row['CURRENT_STATE'] -eq 'known') 'good current version state known'
        Check ($row['LATEST_STATE'] -eq 'unknown') 'offline: latest version unknown but current still shown'
        Check ($row['STATE'] -eq 'idle') 'good upgrade state idle'
        Check ($row['BUTTON'] -eq 'upgrade') 'good action button upgrade'
        Check ($row['IGNORED'] -eq '0') 'good not ignored'
    }

    $row = Get-Row $r.map 'broken'
    Check ($null -ne $row -and $row['DETECT_FAILED'] -eq '1') 'broken app reported as a failed row'
    if ($row) {
        Check ($row['BUTTON'] -eq 'detect-failed') 'failed row shows retry action'
        Check (-not [string]::IsNullOrEmpty($row['ERROR'])) 'failed row carries a reason'
    }

    $row = Get-Row $r.map 'nopaths'
    Check ($null -ne $row -and $row['DETECT_FAILED'] -eq '1') 'entry without detection path isolated as failed row'
    Check ($null -eq (Get-Row $r.map 'missing')) 'not-installed software is not listed'

    $row = Get-Row $r.map 'derived'
    Check ($null -ne $row) 'entry without name is detected'
    if ($row) {
        Check ($row['NAME'] -eq 'Derived Tool') ('name derived from detection path: ' + $row['NAME'])
        Check ($row['LATEST'] -eq '0.4.0') ('latest version display keeps only three components: ' + $row['LATEST'])
        Check ($row['LATEST_STATE'] -eq 'known') 'json version feed state known'
        Check ($row['BUTTON'] -eq 'up-to-date') 'older latest version does not offer a downgrade'
    }

    $row = Get-Row $r.map 'nourl'
    Check ($null -ne $row -and $row['BUTTON'] -eq 'unavailable') 'entry without download source is not upgradable'

    $row = Get-Row $r.map 'badportable'
    Check ($null -ne $row -and $row['PORTABLE_DIR'] -eq (Join-Path $work 'missing-target')) 'portable directory override honored'

    $row = Get-Row $r.map 'prodapp'
    Check ($null -ne $row) 'product.json fixture detected'
    if ($row) {
        Check ($row['CURRENT'] -eq '2.5.0') `
            ('product version wins over bundled base version (package.json 9.9.9): ' + $row['CURRENT'])
    }

    $row = Get-Row $r.map 'trimapp'
    Check ($null -ne $row) 'current-version trimming fixture detected'
    if ($row) {
        Check ($row['CURRENT'] -eq '7.8.9') `
            ('current version display keeps only three components: ' + $row['CURRENT'])
    }

    # Same displayed version with a newer build component: no upgrade offered.
    $row = Get-Row $r.map 'sameapp'
    Check ($null -ne $row) 'same-display-version fixture detected'
    if ($row) {
        Check ($row['CURRENT'] -eq '5.11.3') ('same-display current: ' + $row['CURRENT'])
        Check ($row['LATEST'] -eq '5.11.3') ('same-display latest: ' + $row['LATEST'])
        Check ($row['BUTTON'] -eq 'up-to-date') `
            ('same displayed versions are not offered as an upgrade: ' + $row['BUTTON'])
        Check ($row['STATUS'] -eq 'up-to-date') `
            ('same displayed versions show status up-to-date: ' + $row['STATUS'])
    }

    # install-stamp.json used as the current version source (Hermes Desktop style).
    $row = Get-Row $r.map 'stampapp'
    Check ($null -ne $row) 'source-stamp fixture detected'
    if ($row) {
        Check ($row['CURRENT'] -eq '9.8.7') `
            ('current version from the ancestor install-stamp.json: ' + $row['CURRENT'])
    }
    $row = Get-Row $r.map 'packagedapp'
    Check ($null -ne $row) 'packaged-stamp fixture detected'
    if ($row) {
        Check ($row['CURRENT'] -eq '3.2.1') `
            ('current version from the packaged install-stamp.json: ' + $row['CURRENT'])
    }

    # The status column must never disagree with the action button.
    $statusMismatch = 0
    for ($i = 0; $i -lt (Count-Rows $r.map); $i++) {
        $button = $r.map['ROW' + $i + '_BUTTON']
        $state = $r.map['ROW' + $i + '_STATUS']
        if (($button -eq 'up-to-date' -and $state -ne 'up-to-date') -or
            ($button -eq 'upgrade' -and $state -ne 'upgrade') -or
            ($button -eq 'unavailable' -and $state -ne 'unavailable')) {
            $statusMismatch++
        }
    }
    Check ($statusMismatch -eq 0) ('row status agrees with the action button for every row (' +
                                   $statusMismatch + ' mismatches)')

    # ------------------------------------------------------------------
    Write-Host "`n== auto discovery of unlisted Electron software =="
    # ------------------------------------------------------------------
    $scanRoot = Join-Path $work 'scanroot'
    New-FixtureApp (Join-Path $scanRoot 'AutoApp') 'AutoApp.exe' '1.0.0'
    $autoCfg = Join-Path $work 'auto.ini'
    $autoLines = @(
        '[detect]'
        'catalog=0'
        ('roots=' + $scanRoot)
        'discover=1'
        ''
    )
    Write-TextFile $autoCfg ($autoLines -join "`r`n")

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $autoCfg, '--offline')
    Check ((Count-Rows $r.map) -eq 1) ('discovery finds the unlisted fixture (rows=' + (Count-Rows $r.map) + ')')
    $autoId = $r.map['ROW0_ID']
    Check ($autoId -like 'auto:*') ('discovered row id: ' + $autoId)
    Check ($r.map['ROW0_BUTTON'] -eq 'unavailable') 'discovered software without source is not upgradable'
    Check ($r.map['IGNORED_COUNT'] -eq '0') 'ignore list starts empty in a portable CLI run (session-only)'

    # ------------------------------------------------------------------
    Write-Host "`n== upgrade: full pipeline, backup, refresh, temp cleanup =="
    # ------------------------------------------------------------------
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'good', '--config', $customCfg)
    Check ($r.exit -eq 0) 'upgrade exit code 0'
    Check ($r.map['OK'] -eq '1') 'upgrade OK=1'
    Check ($r.map['STAGES'] -eq 'verifying,downloading,extracting,backing-up,applying,succeeded') `
        ('upgrade state order: ' + $r.map['STAGES'])
    Check ($r.map['CURRENT_BEFORE'] -eq '1.0.0') 'upgrade reports current version before'
    Check ($r.map['CURRENT_AFTER'] -eq '2.0.0') ('upgrade refreshes current version: ' + $r.map['CURRENT_AFTER'])
    Check ($r.map['TEMP_EXISTS'] -eq '0') 'temporary download file cleaned up'
    Check ($r.map['EXTRACT_EXISTS'] -eq '0') 'temporary extract directory cleaned up'
    Check ($r.map['TEMP_CLEANED'] -eq '1') 'TEMP_CLEANED=1'
    Check ($r.map['TEMP_FILE'] -match 'electron-builder-checked-update-good-') 'unique temporary file naming'
    $leftovers = Get-ChildItem -LiteralPath $tempDir -Filter 'electron-builder-checked-*' -ErrorAction SilentlyContinue
    Check ($null -eq $leftovers) 'no electron-builder-checked temp files left behind'

    $targetPkg = Join-Path $goodDir 'resources\app\package.json'
    Check ((Get-Content -LiteralPath $targetPkg -Raw) -match '"version":"2.0.0"') 'portable package.json upgraded to 2.0.0'
    Check ((Get-Content -LiteralPath (Join-Path $goodDir 'Good.exe') -Raw) -eq 'NEW-EXE') 'new executable copied'
    Check ((Get-Content -LiteralPath (Join-Path $goodDir 'version.dll') -Raw) -eq 'SHIM-ORIGINAL') 'version.dll preserved'
    Check ((Get-Content -LiteralPath (Join-Path $goodDir 'portable.ini') -Raw) -eq 'PRESERVE_INI') 'portable.ini preserved'
    Check ((Get-Content -LiteralPath (Join-Path $goodDir 'data\marker.txt') -Raw) -eq 'PRESERVE_DATA') 'data directory preserved'
    Check (-not (Test-Path (Join-Path $goodDir 'data\leak.txt'))) 'payload data directory not copied'
    Check (-not (Test-Path -LiteralPath (Join-Path $goodDir 'portable-launch.exe'))) 'payload portable-launch.exe is not copied'
    Check (-not (Test-Path -LiteralPath (Join-Path $desktopDir 'Good.lnk'))) 'app without portable-launch.exe gets no desktop shortcut'
    $backup = Get-ChildItem -LiteralPath (Join-Path $goodDir 'portable-shim-backup') -Directory -ErrorAction SilentlyContinue |
              Select-Object -First 1
    Check ($null -ne $backup) 'backup directory created before overwrite'
    if ($backup) {
        Check ((Get-Content -LiteralPath (Join-Path $backup.FullName 'Good.exe') -Raw) -eq 'OLD-EXE-1.0.0') `
            'backup holds the previous executable (recoverable)'
    }

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $customCfg, '--offline')
    $row = Get-Row $r.map 'good'
    Check ($null -ne $row -and $row['CURRENT'] -eq '2.0.0') 'list refreshes the current version after upgrade'

    # ------------------------------------------------------------------
    Write-Host "`n== OpenCode Rune self-extracting installer (zstd/tar) =="
    # ------------------------------------------------------------------
    $runeOldDir = Join-Path $apps 'OpenCodeLegacy'
    New-FixtureApp $runeOldDir 'OpenCode.exe' '2.5.1'
    $runeStage = Join-Path $work 'rune-stage'
    New-Item -ItemType Directory -Force -Path (Join-Path $runeStage 'i18n') | Out-Null
    Set-Content -LiteralPath (Join-Path $runeStage 'opencode-desktop.exe') -Value 'NEW-OPENCODE-DESKTOP' -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $runeStage 'opencode-desktop.dll') -Value 'NEW-OPENCODE-DLL' -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $runeStage 'opencode-cli.version') -Value '2.6.3' -Encoding ASCII -NoNewline
    Set-Content -LiteralPath (Join-Path $runeStage 'i18n\zh-CN.json') -Value '{"ok":true}' -Encoding ASCII -NoNewline
    $rune7z = Join-Path $root 'res\7za.exe'
    $runeTar = Join-Path $work 'opencode-rune-payload.tar'
    Push-Location -LiteralPath $runeStage
    try { & $rune7z a -ttar $runeTar * | Out-Null } finally { Pop-Location }
    Check ((Test-Path -LiteralPath $runeTar) -and ((Get-Item -LiteralPath $runeTar).Length -ge 512)) 'synthetic Rune tar payload created'
    $runeZst = Join-Path $work 'opencode-rune-payload.zst'
    $zstdScript = Join-Path $work 'make-rune-zst.js'
    Write-TextFile $zstdScript @'
const fs = require('fs');
const zlib = require('zlib');
fs.writeFileSync(process.argv[3], zlib.zstdCompressSync(fs.readFileSync(process.argv[2])));
'@
    & node $zstdScript $runeTar $runeZst
    Check ((Test-Path -LiteralPath $runeZst) -and ((Get-Item -LiteralPath $runeZst).Length -gt 0)) 'synthetic Rune zstd payload created'
    $hostBytes = New-Object byte[] 256
    $hostBytes[0] = 0x4D
    $hostBytes[1] = 0x5A
    $zBytes = [IO.File]::ReadAllBytes($runeZst)
    $tailBytes = [Text.Encoding]::ASCII.GetBytes('RUNE-INSTALLER-TRAILER-METADATA')
    $setupBytes = New-Object byte[] ($hostBytes.Length + $zBytes.Length + $tailBytes.Length)
    [Array]::Copy($hostBytes, 0, $setupBytes, 0, $hostBytes.Length)
    [Array]::Copy($zBytes, 0, $setupBytes, $hostBytes.Length, $zBytes.Length)
    [Array]::Copy($tailBytes, 0, $setupBytes, $hostBytes.Length + $zBytes.Length, $tailBytes.Length)
    $runeSetup = Join-Path $work 'opencode-desktop-win-x64.exe'
    [IO.File]::WriteAllBytes($runeSetup, $setupBytes)
    $runeSetupUrl = 'file:///' + ($runeSetup -replace '\\', '/')
    $runeCfg = Join-Path $work 'rune.ini'
    Write-TextFile $runeCfg ((@(
        '[detect]'
        'roots='
        'discover=0'
        'catalog=0'
        ''
        '[software.opencode]'
        'name=OpenCode Desktop'
        ('path1=' + (Join-Path $runeOldDir 'OpenCode.exe'))
        'requireElectron=0'
        'versionSource=static'
        ('downloadUrl=' + $runeSetupUrl)
    ) -join "`r`n"))

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $runeCfg, '--offline')
    $row = Get-Row $r.map 'opencode'
    Check ($null -ne $row -and $row['CURRENT'] -eq '2.5.1') ('legacy OpenCode Electron install still detected: ' + $(if ($row) { $row['CURRENT'] } else { 'no row' }))
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'opencode', '--config', $runeCfg)
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('Rune installer upgrade succeeds: ' + $r.map['ERROR'])
    Check ($r.map['STAGES'] -eq 'verifying,downloading,extracting,backing-up,applying,succeeded') ('Rune upgrade state order: ' + $r.map['STAGES'])
    Check ($r.map['CURRENT_BEFORE'] -eq '2.5.1') ('Rune upgrade current before: ' + $r.map['CURRENT_BEFORE'])
    Check ($r.map['CURRENT_AFTER'] -eq '2.6.3') ('Rune upgrade reads opencode-cli.version: ' + $r.map['CURRENT_AFTER'])
    Check ($r.map['TEMP_CLEANED'] -eq '1') 'Rune upgrade cleans temporary files'
    Check ((Get-Content -LiteralPath (Join-Path $runeOldDir 'opencode-desktop.exe') -Raw) -eq 'NEW-OPENCODE-DESKTOP') 'Rune launcher extracted'
    Check ((Get-Content -LiteralPath (Join-Path $runeOldDir 'opencode-desktop.dll') -Raw) -eq 'NEW-OPENCODE-DLL') 'Rune dll extracted'
    Check ((Get-Content -LiteralPath (Join-Path $runeOldDir 'opencode-cli.version') -Raw).Trim() -eq '2.6.3') 'Rune version file extracted'
    Check ((Get-Content -LiteralPath (Join-Path $runeOldDir 'i18n\zh-CN.json') -Raw) -eq '{"ok":true}') 'Rune nested payload file extracted'
    Check ((Get-Content -LiteralPath (Join-Path $runeOldDir 'OpenCode.exe') -Raw) -eq 'OLD-EXE-2.5.1') 'legacy executable preserved during in-place Rune upgrade'
    Check ((Get-Content -LiteralPath (Join-Path $runeOldDir 'version.dll') -Raw) -eq 'SHIM-ORIGINAL') 'Rune upgrade preserves version.dll'
    Check ((Get-Content -LiteralPath (Join-Path $runeOldDir 'portable.ini') -Raw) -eq 'PRESERVE_INI') 'Rune upgrade preserves portable.ini'
    Check ((Get-Content -LiteralPath (Join-Path $runeOldDir 'data\marker.txt') -Raw) -eq 'PRESERVE_DATA') 'Rune upgrade preserves data directory'
    $leftovers = Get-ChildItem -LiteralPath $tempDir -Filter 'electron-builder-checked-*' -ErrorAction SilentlyContinue
    Check ($null -eq $leftovers) 'Rune upgrade leaves no electron-builder-checked temp files'

    $runeCfg2 = Join-Path $work 'rune-detect.ini'
    Write-TextFile $runeCfg2 ((@(
        '[detect]'
        'roots='
        'discover=0'
        'catalog=0'
        ''
        '[software.opencode]'
        'name=OpenCode Desktop'
        ('path1=' + (Join-Path $runeOldDir 'opencode-desktop.exe'))
        ('path2=' + (Join-Path $runeOldDir 'OpenCode.exe'))
        'requireElectron=0'
        'versionSource=static'
        ('downloadUrl=' + $runeSetupUrl)
    ) -join "`r`n"))
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $runeCfg2, '--offline')
    Check ((Count-Rows $r.map) -eq 1) ('new and legacy OpenCode executables in one folder yield one row (rows=' + (Count-Rows $r.map) + ')')
    if ((Count-Rows $r.map) -ge 1) {
        Check ($r.map['ROW0_EXE'] -like '*\opencode-desktop.exe') ('new Rune executable preferred: ' + $r.map['ROW0_EXE'])
        Check ($r.map['ROW0_CURRENT'] -eq '2.6.3') ('Rune layout detected without Electron markers: ' + $r.map['ROW0_CURRENT'])
    }

    # ------------------------------------------------------------------
    Write-Host "`n== upgrade download: transient HTTP failure is retried =="
    # ------------------------------------------------------------------
    $retryDir = Join-Path $apps 'RetryApp'
    New-FixtureApp $retryDir 'RetryApp.exe' '1.0.0'
    $retryPort = 0
    $probeRetry = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
    $probeRetry.Start()
    $retryPort = $probeRetry.LocalEndpoint.Port
    $probeRetry.Stop()
    $flakyScript = Join-Path $work 'flaky-download.ps1'
    Write-TextFile $flakyScript @'
param([int]$Port, [string]$PayloadPath, [string]$RecordFile)
$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, $Port)
$listener.Start()
try {
    $hits = 0
    $deadline = (Get-Date).AddSeconds(40)
    while ((Get-Date) -lt $deadline) {
        if (-not $listener.Pending()) { Start-Sleep -Milliseconds 30; continue }
        $client = $listener.AcceptTcpClient()
        try {
            $stream = $client.GetStream()
            $stream.ReadTimeout = 5000
            $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::ASCII)
            $line = $reader.ReadLine()
            if ($line) {
                while ($true) {
                    $h = $reader.ReadLine()
                    if ($null -eq $h -or $h -eq '') { break }
                }
                $hits++
                Add-Content -LiteralPath $RecordFile -Value ('HIT ' + $hits) -Encoding ASCII
                if ($hits -eq 1) {
                    $head503 = "HTTP/1.1 503 Service Unavailable`r`nContent-Length: 0`r`nConnection: close`r`n`r`n"
                    $hb503 = [System.Text.Encoding]::ASCII.GetBytes($head503)
                    $stream.Write($hb503, 0, $hb503.Length)
                    $stream.Flush()
                } else {
                    $bytes = [System.IO.File]::ReadAllBytes($PayloadPath)
                    $head = "HTTP/1.1 200 OK`r`nContent-Type: application/octet-stream`r`nContent-Length: $($bytes.Length)`r`nConnection: close`r`n`r`n"
                    $hb = [System.Text.Encoding]::ASCII.GetBytes($head)
                    $stream.Write($hb, 0, $hb.Length)
                    $stream.Write($bytes, 0, $bytes.Length)
                    $stream.Flush()
                }
            }
        } catch {} finally { $client.Close() }
    }
} finally { $listener.Stop() }
'@
    $retryRecord = Join-Path $work 'flaky-download-requests.txt'
    $flakyProc = Start-Process -FilePath 'powershell.exe' -PassThru -WindowStyle Hidden -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $flakyScript,
        '-Port', $retryPort, '-PayloadPath', $payload, '-RecordFile', $retryRecord)
    $retryCfg = Join-Path $work 'retry-download.ini'
    Write-TextFile $retryCfg ((@(
        '[detect]'
        'roots='
        'discover=0'
        'catalog=0'
        ''
        '[software.retryapp]'
        'name=RetryApp'
        ('path1=' + (Join-Path $retryDir 'RetryApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=http://127.0.0.1:' + $retryPort + '/payload.7z')
    ) -join "`r`n"))
    try {
        Start-Sleep -Milliseconds 700
        $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'retryapp', '--config', $retryCfg, '--no-backup')
        Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('transient HTTP 503 download is retried: ' + $r.map['ERROR'])
        Check ($r.map['CURRENT_AFTER'] -eq '2.0.0') ('retried download applies payload: ' + $r.map['CURRENT_AFTER'])
        $retryHits = if (Test-Path $retryRecord) { @(Get-Content -LiteralPath $retryRecord).Count } else { 0 }
        Check ($retryHits -ge 2) ('download retry sent another request (hits=' + $retryHits + ')')
    } finally {
        if ($flakyProc -and -not $flakyProc.HasExited) { Stop-Process -Id $flakyProc.Id -Force -ErrorAction SilentlyContinue }
    }

    # ------------------------------------------------------------------
    Write-Host "`n== desktop shortcut for portable-launch.exe =="
    # ------------------------------------------------------------------
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'launchapp', '--config', $customCfg, '--no-backup')
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('launcher app upgrade succeeds: ' + $r.map['ERROR'])
    Check ((Get-Content -LiteralPath (Join-Path $launchAppDir 'portable-launch.exe') -Raw) -eq 'OLD-LAUNCHER') `
        'existing portable-launch.exe is preserved'
    $lnkPath = Join-Path $desktopDir 'LaunchApp.lnk'
    Check (Test-Path -LiteralPath $lnkPath) 'desktop shortcut created for portable-launch.exe'
    if (Test-Path -LiteralPath $lnkPath) {
        $wsh = New-Object -ComObject WScript.Shell
        $sc = $wsh.CreateShortcut($lnkPath)
        Check ($sc.TargetPath -ieq (Join-Path $launchAppDir 'portable-launch.exe')) `
            ('shortcut targets portable-launch.exe: ' + $sc.TargetPath)
        Check ($sc.WorkingDirectory -ieq $launchAppDir) ('shortcut working dir is install dir: ' + $sc.WorkingDirectory)
        Check ($sc.IconLocation -ieq ((Join-Path $launchAppDir 'portable-launch.exe') + ',0')) `
            ('shortcut icon points at the launcher: ' + $sc.IconLocation)
    }
    Check ($r.map['__raw'] -match 'LaunchApp\.lnk') 'upgrade log reports the created shortcut'

    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'launchexist', '--config', $customCfg, '--no-backup')
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('existing-shortcut app upgrade succeeds: ' + $r.map['ERROR'])
    Check ((Get-Content -LiteralPath (Join-Path $desktopDir 'LaunchExist.lnk') -Raw) -eq 'EXISTING-SHORTCUT') `
        'existing shortcut with the app name is left untouched'

    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'launchtarget', '--config', $customCfg, '--no-backup')
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('install-dir-shortcut app upgrade succeeds: ' + $r.map['ERROR'])
    Check (-not (Test-Path -LiteralPath (Join-Path $desktopDir 'LaunchTarget.lnk'))) `
        'existing shortcut targeting the install dir suppresses creation'

    $badDesktop = Join-Path $work 'desktop-file'
    Set-Content -LiteralPath $badDesktop -Value 'not a directory' -Encoding ASCII -NoNewline
    $savedDesktop = $env:ELECTRON_BUILDER_CHECKED_DESKTOP_DIR
    $env:ELECTRON_BUILDER_CHECKED_DESKTOP_DIR = $badDesktop
    try {
        $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'launchfail', '--config', $customCfg, '--no-backup')
    } finally {
        $env:ELECTRON_BUILDER_CHECKED_DESKTOP_DIR = $savedDesktop
    }
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('shortcut creation failure does not fail the upgrade: ' + $r.map['ERROR'])

    # ------------------------------------------------------------------
    Write-Host "`n== apply failure: installer kept for retry, backup kept, app not corrupted =="
    # ------------------------------------------------------------------
    $lockedPath = Join-Path $goodDir 'Good.exe'
    $lock = [System.IO.File]::Open($lockedPath, [System.IO.FileMode]::Open,
                                   [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::Read)
    try {
        $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'good', '--config', $customCfg)
    } finally {
        $lock.Close()
        $lock.Dispose()
    }
    Check ($r.exit -ne 0 -and $r.map['OK'] -eq '0') 'apply failure: upgrade reports failure'
    Check ($r.map['ERROR_CODE'] -eq 'apply-failed') ('apply failure error code: ' + $r.map['ERROR_CODE'])
    Check ($r.map['STAGES'] -match 'applying,failed$') ('apply failure happens at the apply stage: ' + $r.map['STAGES'])
    Check (-not [string]::IsNullOrEmpty($r.map['BACKUP_DIR'])) 'apply failure reports the backup directory for recovery'
    $lastBackup = Get-ChildItem -LiteralPath (Join-Path $goodDir 'portable-shim-backup') -Directory -ErrorAction SilentlyContinue |
                  Sort-Object Name | Select-Object -Last 1
    Check ($null -ne $lastBackup -and (Test-Path (Join-Path $lastBackup.FullName 'Good.exe'))) `
        'backup still holds restorable files after the failure'
    Check ((Get-Content -LiteralPath (Join-Path $goodDir 'Good.exe') -Raw) -eq 'NEW-EXE') `
        'locked application file was not corrupted'
    Check ($r.map['TEMP_EXISTS'] -eq '1' -and $r.map['INSTALLER_KEPT'] -eq '1') `
        'apply failure keeps the downloaded installer for retry'
    Check ($r.map['EXTRACT_EXISTS'] -eq '0') 'apply failure still removes the extract directory'
    $keptInstaller = $r.map['TEMP_FILE']
    Check ((-not [string]::IsNullOrEmpty($keptInstaller)) -and (Test-Path -LiteralPath $keptInstaller) -and `
           $keptInstaller -match 'electron-builder-checked-update-') `
        ('kept installer is a session temp file: ' + $keptInstaller)
    $keptSize = 0
    if (-not [string]::IsNullOrEmpty($keptInstaller) -and (Test-Path -LiteralPath $keptInstaller)) {
        $keptSize = (Get-Item -LiteralPath $keptInstaller).Length
    }
    Check ($keptSize -gt 0) ('kept installer is not empty: ' + $keptSize + ' bytes')

    # ------------------------------------------------------------------
    Write-Host "`n== retry: reused installer installs without downloading again =="
    # ------------------------------------------------------------------
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'good', '--config', $customCfg,
                      '--installer', $keptInstaller)
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('retry with the kept installer succeeds: ' + $r.map['ERROR'])
    Check ($r.map['REUSED_DOWNLOAD'] -eq '1') 'retry reuses the kept installer'
    Check ($r.map['TEMP_FILE'] -eq $keptInstaller) 'retry operates on the same installer file'
    Check ($r.map['TEMP_EXISTS'] -eq '0' -and $r.map['TEMP_CLEANED'] -eq '1') `
        'installer deleted automatically after a successful upgrade'
    Check ((Get-Content -LiteralPath (Join-Path $goodDir 'Good.exe') -Raw) -eq 'NEW-EXE') 'retry applied the payload'

    # ------------------------------------------------------------------
    Write-Host "`n== running app: wait for close, then continue installing =="
    # ------------------------------------------------------------------
    $waitProc = Start-Process -FilePath (Join-Path $waitAppDir 'waitrun.exe') `
                              -ArgumentList '/c ping -n 9 127.0.0.1 >nul' -PassThru -WindowStyle Hidden
    try {
        $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'waitapp', '--config', $customCfg,
                          '--no-backup', '--wait-for-close', '40')
    } finally {
        Get-Process -Id $waitProc.Id -ErrorAction SilentlyContinue | Stop-Process -Force
    }
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('upgrade waits for the running app and then succeeds: ' + $r.map['ERROR'])
    Check ($r.map['WAITING_FOR_CLOSE'] -eq '1') 'upgrade reports that it waited for the app to close'
    Check ($r.map['STAGES'] -match 'extracting,waiting-for-close,applying,succeeded') `
        ('waiting state is part of the pipeline: ' + $r.map['STAGES'])
    Check ($r.map['TEMP_EXISTS'] -eq '0') 'installer deleted after the waiting upgrade succeeded'

    # ------------------------------------------------------------------
    Write-Host "`n== running app: wait timeout keeps the installer for retry =="
    # ------------------------------------------------------------------
    $waitProc = Start-Process -FilePath (Join-Path $waitAppDir 'waitrun.exe') `
                              -ArgumentList '/c ping -n 12 127.0.0.1 >nul' -PassThru -WindowStyle Hidden
    try {
        $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'waitapp', '--config', $customCfg,
                          '--no-backup', '--wait-for-close', '1')
    } finally {
        Get-Process -Id $waitProc.Id -ErrorAction SilentlyContinue | Stop-Process -Force
    }
    Check ($r.exit -ne 0 -and $r.map['OK'] -eq '0') 'wait timeout fails the upgrade'
    Check ($r.map['ERROR_CODE'] -eq 'app-running') ('wait timeout error code: ' + $r.map['ERROR_CODE'])
    Check ($r.map['WAITING_FOR_CLOSE'] -eq '1') 'wait timeout reports the waiting state'
    Check ($r.map['INSTALLER_KEPT'] -eq '1') 'wait timeout keeps the installer for retry'
    $waitKept = $r.map['TEMP_FILE']
    Check ($r.map['EXTRACT_EXISTS'] -eq '0') 'wait timeout still removes the extract directory'
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'waitapp', '--config', $customCfg,
                      '--no-backup', '--wait-for-close', '40', '--installer', $waitKept)
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('retry after the app closed succeeds: ' + $r.map['ERROR'])
    Check ($r.map['REUSED_DOWNLOAD'] -eq '1') 'retry after the app closed reuses the installer'
    Check ($r.map['TEMP_EXISTS'] -eq '0') 'installer deleted after the retried upgrade succeeded'

    # ------------------------------------------------------------------
    Write-Host "`n== official updater: in-place upgrade, no download, no system drive =="
    # ------------------------------------------------------------------
    # Hermes Desktop has no installable payload: the tool must delegate to the
    # application's own updater and keep the existing install directory.  cmd.exe
    # stands in for that updater so the pipeline is exercised deterministically.
    $cmdExe = Join-Path $env:SystemRoot 'System32\cmd.exe'
    $officialDir = Join-Path $work 'apps\OfficialApp'
    $officialFailDir = Join-Path $work 'apps\OfficialFailApp'
    $officialMissingDir = Join-Path $work 'apps\OfficialMissingApp'
    $officialEnvDir = Join-Path $work 'apps\OfficialEnvApp'
    $officialDeniedDir = Join-Path $work 'apps\OfficialDeniedApp'
    New-FixtureApp $officialDir 'OfficialApp.exe' '1.0.0'
    Set-Content -LiteralPath (Join-Path $officialDir 'portable-launch.exe') -Value 'OLD-LAUNCHER' -Encoding ASCII -NoNewline
    New-FixtureApp $officialFailDir 'OfficialFailApp.exe' '1.0.0'
    New-FixtureApp $officialMissingDir 'OfficialMissingApp.exe' '1.0.0'
    New-FixtureApp $officialEnvDir 'OfficialEnvApp.exe' '1.0.0'
    New-FixtureApp $officialDeniedDir 'OfficialDeniedApp.exe' '1.0.0'
    # An updater reached through ".." segments (the Hermes entry points from
    # apps\desktop\release\win-unpacked back up to bin\hermes.exe): the reported path
    # must be the resolved absolute one, because the error tells the user to run it.
    $officialRelDir = Join-Path $work 'apps\OfficialRelApp'
    $officialRelUpdater = Join-Path $officialRelDir 'updater.exe'
    New-FixtureApp $officialRelDir 'OfficialRelApp.exe' '1.0.0'
    New-Item -ItemType Directory -Force -Path (Join-Path $officialRelDir 'deep\nested') | Out-Null
    Copy-Item -LiteralPath $cmdExe -Destination $officialRelUpdater -Force
    $officialCfg = Join-Path $work 'official.ini'
    Write-TextFile $officialCfg (@(
        '[detect]'
        'catalog=0'
        'discover=0'
        'roots='
        ''
        '[software.official]'
        'name=OfficialApp'
        ('path1=' + (Join-Path $officialDir 'OfficialApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        'mechanism=official-updater'
        ('updaterPath=' + $cmdExe)
        'updaterArgs=/c echo official-updater-ran'
        'updaterTimeoutSeconds=60'
        ''
        '[software.officialfail]'
        'name=OfficialFailApp'
        ('path1=' + (Join-Path $officialFailDir 'OfficialFailApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        'mechanism=official-updater'
        ('updaterPath=' + $cmdExe)
        'updaterArgs=/c exit 3'
        'updaterTimeoutSeconds=60'
        ''
        '[software.officialmissing]'
        'name=OfficialMissingApp'
        ('path1=' + (Join-Path $officialMissingDir 'OfficialMissingApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        'mechanism=official-updater'
        'updaterPath=bin\no-such-updater.exe'
        ''
        '[software.officialc]'
        'name=OfficialCApp'
        ('path1=' + (Join-Path $env:SystemRoot 'System32\notepad.exe'))
        'requireElectron=0'
        'versionSource=static'
        'mechanism=official-updater'
        ('updaterPath=' + $cmdExe)
        'updaterArgs=/c exit 0'
        ''
        '[software.officialenv]'
        'name=OfficialEnvApp'
        ('path1=' + (Join-Path $officialEnvDir 'OfficialEnvApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        'mechanism=official-updater'
        ('updaterPath=' + $cmdExe)
        'updaterArgs=/c echo %EBC_TEST_HOME%>pinned.txt'
        'updaterHomeEnv=EBC_TEST_HOME'
        'updaterTimeoutSeconds=60'
        ''
        '[software.officialdenied]'
        'name=OfficialDeniedApp'
        ('path1=' + (Join-Path $officialDeniedDir 'OfficialDeniedApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        'mechanism=official-updater'
        'updaterPath=updater.exe'
        'updaterArgs=/c exit 0'
        'updaterTimeoutSeconds=60'
        ''
        '[software.officialrel]'
        'name=OfficialRelApp'
        ('path1=' + (Join-Path $officialRelDir 'OfficialRelApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        'mechanism=official-updater'
        'updaterPath=deep\nested\..\..\updater.exe'
        'updaterArgs=/c exit 0'
        'updaterTimeoutSeconds=60'
    ) -join "`r`n")
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $officialCfg, '--offline')
    Check ($r.map['ROW0_MECHANISM'] -eq 'official-updater') ('official entry reports its mechanism: ' + $r.map['ROW0_MECHANISM'])
    Check ($r.map['ROW0_BUTTON'] -eq 'upgrade') ('official entry is upgradable without a download URL: ' + $r.map['ROW0_BUTTON'])

    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'official', '--config', $officialCfg, '--no-backup')
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('official updater upgrade succeeds: ' + $r.map['ERROR'])
    Check ($r.map['MECHANISM'] -eq 'official-updater') 'upgrade reports the official-updater mechanism'
    Check ($r.map['STAGES'] -match 'running-updater,succeeded') ('official path runs the updater: ' + $r.map['STAGES'])
    Check ($r.map['UPDATER_EXIT'] -eq '0') ('updater exit code reported: ' + $r.map['UPDATER_EXIT'])
    Check ($r.map['TEMP_FILE'] -eq '') 'official path downloads nothing'
    Check ((Get-Content -LiteralPath (Join-Path $officialDir 'OfficialApp.exe') -Raw) -eq 'OLD-EXE-1.0.0') `
        'official path leaves the install directory untouched'
    Check ($r.map['LOG_COUNT'] -match '^\d+$') 'official path logs the updater run'
    $officialLnk = Join-Path $desktopDir 'OfficialApp.lnk'
    Check (Test-Path -LiteralPath $officialLnk) 'official updater path also creates the desktop shortcut'
    if (Test-Path -LiteralPath $officialLnk) {
        $wsh = New-Object -ComObject WScript.Shell
        $sc = $wsh.CreateShortcut($officialLnk)
        Check ($sc.TargetPath -ieq (Join-Path $officialDir 'portable-launch.exe')) `
            ('official path shortcut targets portable-launch.exe: ' + $sc.TargetPath)
    }

    # ".." segments are resolved before use, so the reported path is one a user can
    # paste straight into a terminal (the error hint prints it verbatim).
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'officialrel', '--config', $officialCfg, '--no-backup')
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('relative updater path is resolved and run: ' + $r.map['ERROR'])
    Check ($r.map['UPDATER_EXE'] -eq $officialRelUpdater) ('relative updater path reports the absolute target: ' + $r.map['UPDATER_EXE'])
    Check ($r.map['UPDATER_EXE'] -notmatch '\.\.') ('relative updater path keeps no ".." segments: ' + $r.map['UPDATER_EXE'])

    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'officialfail', '--config', $officialCfg, '--no-backup')
    Check ($r.exit -ne 0 -and $r.map['OK'] -eq '0') 'failing official updater fails the upgrade'
    Check ($r.map['ERROR_CODE'] -eq 'updater-failed') ('failing updater error code: ' + $r.map['ERROR_CODE'])
    Check ($r.map['UPDATER_EXIT'] -eq '3') ('failing updater exit code reported: ' + $r.map['UPDATER_EXIT'])
    # A launcher that dies silently cannot reach its own runtime often enough that the
    # error must say so and hand back the exact command to run manually.
    Check ($r.map['ERROR'] -match ([char]0x6CA1 + [char]0x6709 + [char]0x4EFB + [char]0x4F55 + [char]0x8F93 + [char]0x51FA)) `
        ('silent updater failure explains the empty output: ' + $r.map['ERROR'])
    Check ($r.map['ERROR'] -match ([char]0x624B + [char]0x52A8 + [char]0x8FD0 + [char]0x884C)) `
        ('silent updater failure names the manual command: ' + $r.map['ERROR'])
    Check ($r.map['ERROR'] -match [regex]::Escape($cmdExe)) `
        ('silent updater failure repeats the updater path: ' + $r.map['ERROR'])

    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'officialmissing', '--config', $officialCfg, '--no-backup')
    Check ($r.map['OK'] -eq '0' -and $r.map['ERROR_CODE'] -eq 'updater-missing') `
        ('missing updater is reported before running anything: ' + $r.map['ERROR_CODE'])

    # An updater file the current account cannot read (created by another account or
    # by an elevated process) must be reported as a permission problem with a repair
    # hint, not as an opaque CreateProcess "error code 5".
    $deniedUpdater = Join-Path $officialDeniedDir 'updater.exe'
    Copy-Item -LiteralPath $cmdExe -Destination $deniedUpdater -Force
    $deniedSid = ([Security.Principal.WindowsIdentity]::GetCurrent()).User.Value
    $denyArg = '*' + $deniedSid + ':(RX)'
    & icacls $deniedUpdater /deny $denyArg *> $null
    Check ($LASTEXITCODE -eq 0) 'denied-updater fixture: deny ACE applied'
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'officialdenied', '--config', $officialCfg, '--no-backup')
    & icacls $deniedUpdater /remove:d ('*' + $deniedSid) *> $null
    Check ($r.exit -ne 0 -and $r.map['OK'] -eq '0') 'unreadable updater fails the upgrade'
    Check ($r.map['ERROR_CODE'] -eq 'updater-failed') ('unreadable updater error code: ' + $r.map['ERROR_CODE'])
    Check ($r.map['UPDATER_EXIT'] -eq '-1') ('unreadable updater never starts: ' + $r.map['UPDATER_EXIT'])
    Check ($r.map['ERROR'] -match [regex]::Escape($deniedUpdater)) ('unreadable updater is named in the error: ' + $r.map['ERROR'])
    Check ($r.map['ERROR'] -match ([char]0x62D2 + [char]0x7EDD + [char]0x8BBF + [char]0x95EE)) `
        ('unreadable updater reports access denied in words: ' + $r.map['ERROR'])
    Check ($r.map['ERROR'] -match ([char]0x4FEE + [char]0x590D + [char]0x5B89 + [char]0x88C5 + [char]0x76EE + [char]0x5F55 + [char]0x6743 + [char]0x9650)) `
        ('unreadable updater error carries a repair hint: ' + $r.map['ERROR'])
    Check ((Get-Content -LiteralPath (Join-Path $officialDeniedDir 'OfficialDeniedApp.exe') -Raw) -eq 'OLD-EXE-1.0.0') `
        'unreadable updater leaves the install directory untouched'

    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'officialc', '--config', $officialCfg, '--no-backup')
    Check ($r.map['OK'] -eq '0' -and $r.map['ERROR_CODE'] -eq 'system-drive-refused') `
        ('system drive installs are refused: ' + $r.map['ERROR_CODE'])
    Check ($r.map['TEMP_FILE'] -eq '') 'system drive refusal downloads nothing'

    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'officialenv', '--config', $officialCfg, '--no-backup')
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') ('env-pinned updater succeeds: ' + $r.map['ERROR'])
    $pinned = Join-Path $officialEnvDir 'pinned.txt'
    Check (Test-Path -LiteralPath $pinned) 'updater runs in the existing install directory'
    if (Test-Path -LiteralPath $pinned) {
        $pinnedValue = (Get-Content -LiteralPath $pinned -Raw).Trim()
        Check ($pinnedValue -ieq $officialEnvDir) ('updaterHomeEnv is pinned to the install directory: ' + $pinnedValue)
    }

    # The built-in hermes entry must NOT pin HERMES_HOME: that variable is the app's
    # per-user data root (%LOCALAPPDATA%\hermes), not the install directory.  Pinning it
    # at win-unpacked made the launcher build a second runtime inside the app directory
    # and refuse to update the real checkout.
    $softwareSrc = Join-Path $root 'src\software.cpp'
    Check (Test-Path -LiteralPath $softwareSrc) 'src\software.cpp is available for the catalogue guard'
    if (Test-Path -LiteralPath $softwareSrc) {
        $pinnedHermes = Select-String -LiteralPath $softwareSrc -Pattern 'updaterHomeEnv\s*=\s*L"HERMES_HOME"'
        Check ($null -eq $pinnedHermes) 'the built-in hermes entry does not pin HERMES_HOME'
    }

    # ------------------------------------------------------------------
    Write-Host "`n== proxy configuration: CLI override > config file > system =="
    # ------------------------------------------------------------------
    $proxyAppDir = Join-Path $apps 'ProxyApp'
    New-FixtureApp $proxyAppDir 'ProxyApp.exe' '1.0.0'
    $proxyPort = 0
    $probe = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
    $probe.Start()
    $proxyPort = $probe.LocalEndpoint.Port
    $probe.Stop()

    function New-ProxyCfg([string]$name, [string[]]$proxyLines) {
        $path = Join-Path $work $name
        $all = @(
            '[detect]'
            'roots='
            'discover=0'
            'catalog=0'
            ''
            '[software.proxyapp]'
            'name=ProxyApp'
            ('path1=' + (Join-Path $proxyAppDir 'ProxyApp.exe'))
            'requireElectron=0'
            'versionSource=json-api'
            'versionUrl=http://proxy-test.invalid/feed.json'
            'jsonVersionField=version'
            'jsonUrlField=url'
        )
        if ($proxyLines.Count -gt 0) {
            $all += ''
            $all += '[proxy]'
            $all += $proxyLines
        }
        Write-TextFile $path ($all -join "`r`n")
        return $path
    }

    $proxyCfgEmpty = New-ProxyCfg 'proxy-none.ini' @()
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--offline')
    Check ($r.exit -eq 0) 'proxy default: list exits 0'
    Check ($r.map['PROXY_MODE'] -eq 'system') ('proxy default is system: ' + $r.map['PROXY_MODE'])
    Check ($r.map['PROXY_SOURCE'] -eq 'system') ('proxy default source is system: ' + $r.map['PROXY_SOURCE'])
    Check ($r.map['PROXY_SERVER'] -eq '') 'proxy default has no explicit endpoint'

    $proxyCfgHttp = New-ProxyCfg 'proxy-http.ini' @('mode=http', 'host=127.0.0.1', 'port=18080')
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgHttp, '--offline')
    Check ($r.exit -eq 0) 'proxy http config: list exits 0'
    Check ($r.map['PROXY_MODE'] -eq 'http') ('proxy http config mode: ' + $r.map['PROXY_MODE'])
    Check ($r.map['PROXY_SERVER'] -eq '127.0.0.1:18080') ('proxy http config endpoint: ' + $r.map['PROXY_SERVER'])
    Check ($r.map['PROXY_SOURCE'] -eq 'config') ('proxy http config source: ' + $r.map['PROXY_SOURCE'])

    $proxyCfgSocks = New-ProxyCfg 'proxy-socks.ini' @('mode=socks5', 'host=127.0.0.1', 'port=1080')
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgSocks, '--offline')
    Check ($r.map['PROXY_MODE'] -eq 'socks5') ('proxy socks5 config mode: ' + $r.map['PROXY_MODE'])
    Check ($r.map['PROXY_SERVER'] -eq '127.0.0.1:1080') ('proxy socks5 config endpoint: ' + $r.map['PROXY_SERVER'])
    Check ($r.map['PROXY_SOURCE'] -eq 'config') ('proxy socks5 config source: ' + $r.map['PROXY_SOURCE'])

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgHttp, '--offline', '--proxy', 'socks5://127.0.0.1:19999')
    Check ($r.exit -eq 0) 'CLI proxy overrides config: exits 0'
    Check ($r.map['PROXY_MODE'] -eq 'socks5') ('CLI override mode: ' + $r.map['PROXY_MODE'])
    Check ($r.map['PROXY_SERVER'] -eq '127.0.0.1:19999') ('CLI override endpoint: ' + $r.map['PROXY_SERVER'])
    Check ($r.map['PROXY_SOURCE'] -eq 'cli') ('CLI override source: ' + $r.map['PROXY_SOURCE'])
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgHttp, '--offline', '--proxy', 'http://127.0.0.1:18888')
    Check ($r.map['PROXY_MODE'] -eq 'http' -and $r.map['PROXY_SERVER'] -eq '127.0.0.1:18888') 'CLI http proxy overrides config'

    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgHttp, '--offline', '--proxy', 'system')
    Check ($r.map['PROXY_MODE'] -eq 'system') ('CLI --proxy system restores system proxy: ' + $r.map['PROXY_MODE'])
    Check ($r.map['PROXY_SOURCE'] -eq 'cli') ('CLI --proxy system source: ' + $r.map['PROXY_SOURCE'])
    Check ($r.map['PROXY_SERVER'] -eq '') 'CLI --proxy system clears endpoint'

    $proxyCfgBad = New-ProxyCfg 'proxy-bad.ini' @('mode=http', 'host=', 'port=18080')
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgBad, '--offline')
    Check ($r.exit -eq 0) 'invalid proxy config does not fail the command'
    Check ($r.map['PROXY_MODE'] -eq 'system') 'invalid proxy config falls back to system'
    Check ($r.map['CONFIG_MESSAGE'] -match '\[proxy\]') ('invalid proxy config reports a warning: ' + $r.map['CONFIG_MESSAGE'])
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--offline', '--proxy', 'http://')
    Check ($r.exit -ne 0) 'invalid --proxy fails with non-zero exit'
    Check ($r.map['ERROR'] -match 'proxy') ('invalid --proxy reports ERROR: ' + $r.map['ERROR'])
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--offline', '--proxy')
    Check ($r.exit -ne 0) 'missing --proxy value fails with non-zero exit'
    Check ($r.map['ERROR'] -match 'proxy') ('missing --proxy value reports ERROR: ' + $r.map['ERROR'])
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--offline', '--proxy', 'http://alice@127.0.0.1:18080')
    Check ($r.exit -ne 0) 'proxy username without password fails with non-zero exit'
    Check ($r.map['ERROR'] -match 'proxy') ('proxy username without password reports ERROR: ' + $r.map['ERROR'])
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--offline', '--proxy', 'http://:secret@127.0.0.1:18080')
    Check ($r.exit -ne 0) 'proxy password without username fails with non-zero exit'
    $proxyCfgBadAuth = New-ProxyCfg 'proxy-bad-auth.ini' @('mode=http', 'host=127.0.0.1', 'port=18080', 'username=alice')
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgBadAuth, '--offline')
    Check ($r.exit -eq 0) 'invalid proxy credentials config does not fail the command'
    Check ($r.map['PROXY_MODE'] -eq 'system') 'invalid proxy credentials config falls back to system'
    Check ($r.map['CONFIG_MESSAGE'] -match '\[proxy\]') ('invalid proxy credentials config reports a warning: ' + $r.map['CONFIG_MESSAGE'])
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--offline', '--proxy', 'http://alice:p%40ss@127.0.0.1:18080')
    Check ($r.exit -eq 0) ('percent-encoded CLI proxy credentials parse: exit=' + $r.exit)
    Check ($r.map['PROXY_MODE'] -eq 'http' -and $r.map['PROXY_SERVER'] -eq '127.0.0.1:18080') 'CLI proxy credentials are not exposed in PROXY_SERVER'
    $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--offline', '--proxy', 'socks5://bob:s3cret@127.0.0.1:1080')
    Check ($r.exit -eq 0) ('SOCKS5 CLI proxy credentials parse: exit=' + $r.exit)
    Check ($r.map['PROXY_MODE'] -eq 'socks5' -and $r.map['PROXY_SERVER'] -eq '127.0.0.1:1080') 'SOCKS5 CLI credentials are not exposed in PROXY_SERVER'

    $httpProxyScript = Join-Path $work 'mock-http-proxy.ps1'
    Write-TextFile $httpProxyScript @'
param([int]$Port, [string]$RecordFile, [string]$AuthUser = '', [string]$AuthPass = '')
$expectedAuth = ''
if ($AuthUser -ne '') {
    $expectedAuth = 'Basic ' + [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($AuthUser + ':' + $AuthPass))
}
$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, $Port)
$listener.Start()
try {
    $deadline = (Get-Date).AddSeconds(40)
    while ((Get-Date) -lt $deadline) {
        if (-not $listener.Pending()) { Start-Sleep -Milliseconds 40; continue }
        $client = $listener.AcceptTcpClient()
        try {
            $stream = $client.GetStream()
            $stream.ReadTimeout = 5000
            $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::ASCII)
            $line = $reader.ReadLine()
            if ($line) {
                Add-Content -LiteralPath $RecordFile -Value $line -Encoding ASCII
                $authHeader = ''
                while ($true) {
                    $h = $reader.ReadLine()
                    if ($null -eq $h -or $h -eq '') { break }
                    if ($h -like 'Proxy-Authorization:*') { $authHeader = $h.Substring(20).Trim() }
                }
                if ($expectedAuth -ne '' -and $authHeader -cne $expectedAuth) {
                    Add-Content -LiteralPath $RecordFile -Value ('AUTH-FAIL ' + $authHeader) -Encoding ASCII
                    $head407 = "HTTP/1.1 407 Proxy Authentication Required`r`nProxy-Authenticate: Basic realm=`"mock`"`r`nContent-Length: 0`r`nConnection: close`r`n`r`n"
                    $hb407 = [System.Text.Encoding]::ASCII.GetBytes($head407)
                    $stream.Write($hb407, 0, $hb407.Length)
                    $stream.Flush()
                    continue
                }
                if ($expectedAuth -ne '') { Add-Content -LiteralPath $RecordFile -Value 'AUTH-OK' -Encoding ASCII }
                $body = '{"version":"9.9.9","url":"http://127.0.0.1:1/nope.exe"}'
                $bytes = [System.Text.Encoding]::UTF8.GetBytes($body)
                $head = "HTTP/1.1 200 OK`r`nContent-Type: application/json`r`nContent-Length: $($bytes.Length)`r`nConnection: close`r`n`r`n"
                $hb = [System.Text.Encoding]::ASCII.GetBytes($head)
                $stream.Write($hb, 0, $hb.Length)
                $stream.Write($bytes, 0, $bytes.Length)
                $stream.Flush()
            }
        } catch {} finally { $client.Close() }
    }
} finally { $listener.Stop() }
'@
    $httpRecord = Join-Path $work 'proxy-http-requests.txt'
    $httpProc = Start-Process -FilePath 'powershell.exe' -PassThru -WindowStyle Hidden -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $httpProxyScript,
        '-Port', $proxyPort, '-RecordFile', $httpRecord)
    try {
        Start-Sleep -Milliseconds 800
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--proxy', ('http://127.0.0.1:' + $proxyPort))
        Check ($r.exit -eq 0) ('HTTP proxy request succeeds: exit=' + $r.exit)
        $prow = Get-Row $r.map 'proxyapp'
        Check ($null -ne $prow -and $prow['LATEST'] -eq '9.9.9') ('HTTP proxy response used for version feed: ' + $(if ($prow) { $prow['LATEST'] } else { 'no row' }))
        $seen = if (Test-Path $httpRecord) { Get-Content -LiteralPath $httpRecord -Raw } else { '' }
        Check ($seen -match 'proxy-test\.invalid/feed\.json') ('HTTP proxy received the feed request: ' + $seen.Trim())
    } finally {
        if ($httpProc -and -not $httpProc.HasExited) { Stop-Process -Id $httpProc.Id -Force -ErrorAction SilentlyContinue }
    }

    # System proxy mode must resolve the current user's static Windows proxy
    # (Internet Settings) directly, not a stale auto-proxy cache.  Temporarily
    # point the current user's proxy at a mock server and restore it afterwards.
    $sysPort = 0
    $probeSys = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
    $probeSys.Start()
    $sysPort = $probeSys.LocalEndpoint.Port
    $probeSys.Stop()
    $sysRecord = Join-Path $work 'proxy-system-requests.txt'
    $sysProc = Start-Process -FilePath 'powershell.exe' -PassThru -WindowStyle Hidden -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $httpProxyScript,
        '-Port', $sysPort, '-RecordFile', $sysRecord)
    $inetPath = 'Software\Microsoft\Windows\CurrentVersion\Internet Settings'
    $inetKey = $null
    $savedInet = @{}
    try {
        Start-Sleep -Milliseconds 800
        $inetKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($inetPath, $true)
        Check ($null -ne $inetKey) 'system proxy test can open current user Internet Settings'
        if ($null -ne $inetKey) {
            $inetNames = $inetKey.GetValueNames()
            foreach ($name in @('ProxyEnable', 'ProxyServer', 'ProxyOverride', 'AutoConfigURL', 'AutoDetect')) {
                $exists = ($inetNames -contains $name)
                $kind = [Microsoft.Win32.RegistryValueKind]::String
                $value = $null
                if ($exists) {
                    $kind = $inetKey.GetValueKind($name)
                    $value = $inetKey.GetValue($name, $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
                }
                $savedInet[$name] = @{ Exists = $exists; Kind = $kind; Value = $value }
            }
            $inetKey.SetValue('ProxyEnable', 1, [Microsoft.Win32.RegistryValueKind]::DWord)
            $inetKey.SetValue('ProxyServer', ('127.0.0.1:' + $sysPort), [Microsoft.Win32.RegistryValueKind]::String)
            $inetKey.SetValue('ProxyOverride', '', [Microsoft.Win32.RegistryValueKind]::String)
            $inetKey.SetValue('AutoDetect', 0, [Microsoft.Win32.RegistryValueKind]::DWord)
            if ($inetNames -contains 'AutoConfigURL') { $inetKey.DeleteValue('AutoConfigURL', $false) }

            $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--proxy', 'system')
            Check ($r.exit -eq 0) ('system proxy request succeeds: exit=' + $r.exit)
            $srow = Get-Row $r.map 'proxyapp'
            Check ($null -ne $srow -and $srow['LATEST'] -eq '9.9.9') ('system proxy response used for version feed: ' + $(if ($srow) { $srow['LATEST'] } else { 'no row' }))
            $seenSystem = if (Test-Path $sysRecord) { Get-Content -LiteralPath $sysRecord -Raw } else { '' }
            Check ($seenSystem -match 'proxy-test\.invalid/feed\.json') ('system proxy received the feed request: ' + $seenSystem.Trim())
        }
    } finally {
        if ($null -ne $inetKey) {
            foreach ($name in $savedInet.Keys) {
                $saved = $savedInet[$name]
                if ($saved.Exists) {
                    $inetKey.SetValue($name, $saved.Value, $saved.Kind)
                } else {
                    $inetKey.DeleteValue($name, $false)
                }
            }
            $inetKey.Close()
        }
        if ($sysProc -and -not $sysProc.HasExited) { Stop-Process -Id $sysProc.Id -Force -ErrorAction SilentlyContinue }
    }

    $authHttpPort = 0
    $probeAuth = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
    $probeAuth.Start()
    $authHttpPort = $probeAuth.LocalEndpoint.Port
    $probeAuth.Stop()
    $authHttpRecord = Join-Path $work 'proxy-http-auth-requests.txt'
    $authHttpProc = Start-Process -FilePath 'powershell.exe' -PassThru -WindowStyle Hidden -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $httpProxyScript,
        '-Port', $authHttpPort, '-RecordFile', $authHttpRecord, '-AuthUser', 'alice', '-AuthPass', 'secret')
    try {
        Start-Sleep -Milliseconds 800
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--proxy', ('http://alice:secret@127.0.0.1:' + $authHttpPort))
        Check ($r.exit -eq 0) ('authenticated HTTP proxy request succeeds: exit=' + $r.exit)
        $arow = Get-Row $r.map 'proxyapp'
        Check ($null -ne $arow -and $arow['LATEST'] -eq '9.9.9') ('authenticated HTTP proxy feed response: ' + $(if ($arow) { $arow['LATEST'] } else { 'no row' }))
        $aseen = if (Test-Path $authHttpRecord) { Get-Content -LiteralPath $authHttpRecord -Raw } else { '' }
        Check ($aseen -match 'AUTH-OK') ('HTTP proxy received valid Basic credentials: ' + $aseen.Trim())
        $authCfg = New-ProxyCfg 'proxy-http-auth.ini' @('mode=http', 'host=127.0.0.1', ('port=' + $authHttpPort), 'username=alice', 'password=secret')
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $authCfg)
        Check ($r.exit -eq 0) 'HTTP proxy credentials from config succeed'
        $crow = Get-Row $r.map 'proxyapp'
        Check ($null -ne $crow -and $crow['LATEST'] -eq '9.9.9') 'HTTP proxy config credentials are applied to requests'
        Check ($r.map['PROXY_SERVER'] -eq ('127.0.0.1:' + $authHttpPort)) 'HTTP proxy config hides credentials from PROXY_SERVER'
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--proxy', ('http://alice:wrong@127.0.0.1:' + $authHttpPort))
        $wrow = Get-Row $r.map 'proxyapp'
        Check ($r.exit -eq 0 -and ($null -eq $wrow -or $wrow['LATEST'] -ne '9.9.9')) 'wrong HTTP proxy password is rejected by the proxy'
    } finally {
        if ($authHttpProc -and -not $authHttpProc.HasExited) { Stop-Process -Id $authHttpProc.Id -Force -ErrorAction SilentlyContinue }
    }

    $socksScript = Join-Path $work 'mock-socks-proxy.ps1'
    Write-TextFile $socksScript @'
param([int]$Port, [string]$RecordFile, [string]$AuthUser = '', [string]$AuthPass = '')
function Read-Exact($stream, [int]$count) {
    $buf = New-Object byte[] $count
    $off = 0
    while ($off -lt $count) {
        $n = $stream.Read($buf, $off, $count - $off)
        if ($n -le 0) { return $null }
        $off += $n
    }
    return $buf
}
$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, $Port)
$listener.Start()
try {
    $deadline = (Get-Date).AddSeconds(40)
    while ((Get-Date) -lt $deadline) {
        if (-not $listener.Pending()) { Start-Sleep -Milliseconds 40; continue }
        $client = $listener.AcceptTcpClient()
        try {
            $stream = $client.GetStream()
            $stream.ReadTimeout = 5000
            $h = Read-Exact $stream 2
            if ($null -eq $h -or $h[0] -ne 5) { continue }
            $methods = Read-Exact $stream ([int]$h[1])
            if ($null -eq $methods) { continue }
            if ($AuthUser -ne '') {
                $offersUserPass = $false
                foreach ($m in $methods) { if ([int]$m -eq 2) { $offersUserPass = $true } }
                if (-not $offersUserPass) {
                    $stream.Write([byte[]]@(5, 255), 0, 2)
                    continue
                }
                $stream.Write([byte[]]@(5, 2), 0, 2)
                $sub = Read-Exact $stream 2
                if ($null -eq $sub -or $sub[0] -ne 1) { continue }
                $ulen = [int]$sub[1]
                $unameBytes = Read-Exact $stream $ulen
                $plenBytes = Read-Exact $stream 1
                if ($null -eq $unameBytes -or $null -eq $plenBytes) { continue }
                $passBytes = Read-Exact $stream ([int]$plenBytes[0])
                if ($null -eq $passBytes) { continue }
                $uname = [System.Text.Encoding]::ASCII.GetString($unameBytes)
                $passwd = [System.Text.Encoding]::ASCII.GetString($passBytes)
                if ($uname -cne $AuthUser -or $passwd -cne $AuthPass) {
                    Add-Content -LiteralPath $RecordFile -Value 'SOCKS-AUTH-FAIL' -Encoding ASCII
                    $stream.Write([byte[]]@(1, 1), 0, 2)
                    continue
                }
                Add-Content -LiteralPath $RecordFile -Value 'SOCKS-AUTH-OK' -Encoding ASCII
                $stream.Write([byte[]]@(1, 0), 0, 2)
            } else {
                $stream.Write([byte[]]@(5, 0), 0, 2)
            }
            $req = Read-Exact $stream 4
            if ($null -eq $req -or $req[1] -ne 1) { continue }
            $atyp = [int]$req[3]
            $hostText = ''
            if ($atyp -eq 1) {
                $ip = Read-Exact $stream 4
                $hostText = (($ip | ForEach-Object { $_.ToString() }) -join '.')
            } elseif ($atyp -eq 3) {
                $ln = Read-Exact $stream 1
                $nameBytes = Read-Exact $stream ([int]$ln[0])
                $hostText = [System.Text.Encoding]::ASCII.GetString($nameBytes)
            } elseif ($atyp -eq 4) {
                $ip6 = Read-Exact $stream 16
                $hostText = 'ipv6'
            } else { continue }
            $portBytes = Read-Exact $stream 2
            $targetPort = ([int]$portBytes[0] * 256) + [int]$portBytes[1]
            Add-Content -LiteralPath $RecordFile -Value ("$hostText`:$targetPort") -Encoding ASCII
            $stream.Write([byte[]]@(5, 0, 0, 1, 127, 0, 0, 1), 0, 8)
            $stream.Write([byte[]]@(0, 0), 0, 2)
            $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::ASCII)
            $line = $reader.ReadLine()
            if ($line) {
                Add-Content -LiteralPath $RecordFile -Value $line -Encoding ASCII
                while ($true) {
                    $hl = $reader.ReadLine()
                    if ($null -eq $hl -or $hl -eq '') { break }
                }
                $body = '{"version":"8.8.8","url":"http://127.0.0.1:1/nope.exe"}'
                $bytes = [System.Text.Encoding]::UTF8.GetBytes($body)
                $head = "HTTP/1.1 200 OK`r`nContent-Type: application/json`r`nContent-Length: $($bytes.Length)`r`nConnection: close`r`n`r`n"
                $hb = [System.Text.Encoding]::ASCII.GetBytes($head)
                $stream.Write($hb, 0, $hb.Length)
                $stream.Write($bytes, 0, $bytes.Length)
                $stream.Flush()
            }
        } catch {} finally { $client.Close() }
    }
} finally { $listener.Stop() }
'@
    $socksPort = 0
    $probe2 = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
    $probe2.Start()
    $socksPort = $probe2.LocalEndpoint.Port
    $probe2.Stop()
    $socksRecord = Join-Path $work 'proxy-socks-requests.txt'
    $socksProc = Start-Process -FilePath 'powershell.exe' -PassThru -WindowStyle Hidden -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $socksScript,
        '-Port', $socksPort, '-RecordFile', $socksRecord)
    try {
        Start-Sleep -Milliseconds 800
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--proxy', ('socks5://127.0.0.1:' + $socksPort))
        Check ($r.exit -eq 0) ('SOCKS5 proxy request succeeds: exit=' + $r.exit)
        $srow = Get-Row $r.map 'proxyapp'
        Check ($null -ne $srow -and $srow['LATEST'] -eq '8.8.8') ('SOCKS5 proxy response used for version feed: ' + $(if ($srow) { $srow['LATEST'] } else { 'no row' }))
        $sseen = if (Test-Path $socksRecord) { Get-Content -LiteralPath $socksRecord -Raw } else { '' }
        Check ($sseen -match 'proxy-test\.invalid:80') ('SOCKS5 CONNECT targeted the feed host: ' + $sseen.Trim())
        Check ($sseen -match 'GET /feed\.json HTTP/1\.1') 'SOCKS5 tunnel carried the HTTP request (origin form inside the tunnel)'
    } finally {
        if ($socksProc -and -not $socksProc.HasExited) { Stop-Process -Id $socksProc.Id -Force -ErrorAction SilentlyContinue }
    }

    $authSocksPort = 0
    $probeAuth2 = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
    $probeAuth2.Start()
    $authSocksPort = $probeAuth2.LocalEndpoint.Port
    $probeAuth2.Stop()
    $authSocksRecord = Join-Path $work 'proxy-socks-auth-requests.txt'
    $authSocksProc = Start-Process -FilePath 'powershell.exe' -PassThru -WindowStyle Hidden -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $socksScript,
        '-Port', $authSocksPort, '-RecordFile', $authSocksRecord, '-AuthUser', 'bob', '-AuthPass', 's3cret')
    try {
        Start-Sleep -Milliseconds 800
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--proxy', ('socks5://bob:s3cret@127.0.0.1:' + $authSocksPort))
        Check ($r.exit -eq 0) ('authenticated SOCKS5 proxy request succeeds: exit=' + $r.exit)
        $asrow = Get-Row $r.map 'proxyapp'
        Check ($null -ne $asrow -and $asrow['LATEST'] -eq '8.8.8') ('authenticated SOCKS5 proxy feed response: ' + $(if ($asrow) { $asrow['LATEST'] } else { 'no row' }))
        $asseen = if (Test-Path $authSocksRecord) { Get-Content -LiteralPath $authSocksRecord -Raw } else { '' }
        Check ($asseen -match 'SOCKS-AUTH-OK') ('SOCKS5 proxy completed username/password sub-negotiation: ' + $asseen.Trim())
        $r = Invoke-Cli @('--cli', 'software', 'list', '--config', $proxyCfgEmpty, '--proxy', ('socks5://bob:wrong@127.0.0.1:' + $authSocksPort))
        $wsrow = Get-Row $r.map 'proxyapp'
        Check ($r.exit -eq 0 -and ($null -eq $wsrow -or $wsrow['LATEST'] -ne '8.8.8')) 'wrong SOCKS5 password is rejected by the proxy'
    } finally {
        if ($authSocksProc -and -not $authSocksProc.HasExited) { Stop-Process -Id $authSocksProc.Id -Force -ErrorAction SilentlyContinue }
    }

    # ------------------------------------------------------------------
    Write-Host "`n== upgrade failure: download failure never extracts or applies =="
    # ------------------------------------------------------------------
    $badPkg = Join-Path $badDir 'resources\app\package.json'
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'bad', '--config', $customCfg)
    Check ($r.exit -ne 0) 'download failure: non-zero exit code'
    Check ($r.map['OK'] -eq '0') 'download failure: OK=0'
    Check ($r.map['ERROR_CODE'] -eq 'download-failed') ('download failure error code: ' + $r.map['ERROR_CODE'])
    Check ($r.map['STAGES'] -eq 'verifying,downloading,failed') ('download failure never enters extract/apply: ' + $r.map['STAGES'])
    Check ($r.map['TEMP_EXISTS'] -eq '0') 'download failure leaves no temp file'
    Check ($r.map['EXTRACT_DIR'] -eq '') 'download failure creates no extract directory'
    Check (-not (Test-Path (Join-Path $badDir 'portable-shim-backup'))) 'download failure creates no backup'
    Check ((Get-Content -LiteralPath $badPkg -Raw) -match '"version":"1.0.0"') 'download failure keeps the current version'
    Check ((Get-Content -LiteralPath (Join-Path $badDir 'Bad.exe') -Raw) -eq 'OLD-EXE-1.0.0') 'download failure keeps application files'

    # ------------------------------------------------------------------
    Write-Host "`n== upgrade validation failures =="
    # ------------------------------------------------------------------
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'badportable', '--config', $customCfg)
    Check ($r.exit -ne 0 -and $r.map['OK'] -eq '0') 'missing portable directory: upgrade rejected'
    Check ($r.map['ERROR_CODE'] -eq 'portable-dir-missing') ('missing portable directory error code: ' + $r.map['ERROR_CODE'])
    Check ($r.map['STAGES'] -eq 'verifying,failed') 'validation failure stops before downloading'
    Check ($r.map['TEMP_FILE'] -eq '') 'validation failure creates no temporary file'

    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'nourl', '--config', $customCfg)
    Check ($r.exit -ne 0 -and $r.map['OK'] -eq '0') 'missing download URL: upgrade rejected'
    Check ($r.map['ERROR_CODE'] -eq 'download-url-missing') ('missing download URL error code: ' + $r.map['ERROR_CODE'])

    # ------------------------------------------------------------------
    Write-Host "`n== concurrency guard =="
    # ------------------------------------------------------------------
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'good', '--config', $customCfg, '--concurrency-check')
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') 'concurrency check: first upgrade succeeds'
    Check ($r.map['SECOND_START'] -eq 'blocked') ('second concurrent upgrade blocked: ' + $r.map['SECOND_START'])
    Check ($r.map['STAGES'] -match 'succeeded$') 'first upgrade completes after the blocked attempt'

    # A different software item must not be blocked by an in-flight upgrade.
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'good', '--config', $customCfg, '--concurrency-check', '--second', 'derived')
    Check ($r.exit -eq 0 -and $r.map['OK'] -eq '1') 'parallel check: first upgrade succeeds'
    Check ($r.map['SECOND_START'] -eq 'allowed') ('different software may upgrade concurrently: ' + $r.map['SECOND_START'])

    # ------------------------------------------------------------------
    Write-Host "`n== upgrade: versioned layout activation record (WorkBuddy style) =="
    # ------------------------------------------------------------------
    # WorkBuddy 5.12.3+ keeps every release in versions/<ver>/ and only starts a
    # version listed in activation.record.  The official installer writes that
    # record; a file-copy upgrade must do the same or the launcher refuses with
    # "The application cannot start safely."
    $vlAppDir = Join-Path $work 'apps\VersionedApp'
    New-FixtureApp $vlAppDir 'VersionedApp.exe' '1.0.0'
    function New-VersionedPayload([string]$version) {
        $stage = Join-Path $work ('vl-stage-' + $version)
        if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
        $versionDir = Join-Path $stage ('versions\' + $version)
        New-Item -ItemType Directory -Force -Path $versionDir | Out-Null
        Set-Content -LiteralPath (Join-Path $stage 'VersionedApp.exe') -Value ('VL-EXE-' + $version) -Encoding ASCII -NoNewline
        Set-Content -LiteralPath (Join-Path $versionDir 'app.bin') -Value ('VL-APP-' + $version) -Encoding ASCII -NoNewline
        Set-Content -LiteralPath (Join-Path $versionDir '.versioned-layout-complete.json') `
            -Value ('{"version":"' + $version + '","executable":"app.bin","inventory":[]}') -Encoding ASCII -NoNewline
        $payload = Join-Path $work ('vl-payload-' + $version + '.7z')
        if (Test-Path $payload) { Remove-Item $payload -Force }
        & $sevenZip a $payload (Join-Path $stage '*') -y | Out-Null
        return 'file:///' + ($payload -replace '\\', '/')
    }
    function New-VersionedConfig([string]$feedUrl) {
        $cfg = Join-Path $work 'versioned.ini'
        Write-TextFile $cfg (@(
            '[detect]'
            'discover=0'
            'catalog=0'
            'roots='
            ''
            '[software.versioned]'
            'name=VersionedApp'
            ('path1=' + (Join-Path $vlAppDir 'VersionedApp.exe'))
            'requireElectron=1'
            'versionSource=json-api'
            ('versionUrl=' + $feedUrl)
            'jsonVersionField=version'
            'jsonUrlField=url'
        ) -join "`r`n")
        return $cfg
    }

    $feedUrl1 = Join-Path $work 'vl-feed-1.json'
    $vlUrl1 = New-VersionedPayload '9.9.9'
    Write-TextFile $feedUrl1 ('{"version":"9.9.9","url":"' + $vlUrl1 + '"}')
    $vlCfg = New-VersionedConfig ('file:///' + ($feedUrl1 -replace '\\', '/'))
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'versioned', '--config', $vlCfg, '--no-backup')
    Check ($r.map['OK'] -eq '1') ('versioned layout upgrade succeeds: ' + $r.map['ERROR'])
    $recordPath = Join-Path $vlAppDir 'activation.record'
    Check (Test-Path $recordPath) 'activation.record is written for a versioned layout'
    if (Test-Path $recordPath) {
        $record = @(Get-Content -LiteralPath $recordPath)
        Check ($record.Count -eq 6 -and $record[0] -eq 'WB-ACTIVATION-1') ('activation.record magic: ' + $record[0])
        Check ($record[1] -eq '1') ('first activation uses revision 1: ' + $record[1])
        Check ($record[2] -eq 'healthy') ('activation state is healthy: ' + $record[2])
        Check ($record[3] -eq '9.9.9') ('activation points at the staged version: ' + $record[3])
        Check ($record[4] -eq '-') ('healthy record line 5 is the empty pending slot: ' + $record[4])
        Check ($record[5] -eq '0') ('healthy record line 6 is zero failed attempts: ' + $record[5])
    }
    $bytes1 = [IO.File]::ReadAllBytes($recordPath)
    Check ([Text.Encoding]::ASCII.GetString($bytes1) -eq "WB-ACTIVATION-1`n1`nhealthy`n9.9.9`n-`n0`n") 'activation.record is exactly six LF-terminated lines'
    Check ($bytes1[0] -ne 0xEF -and $bytes1[$bytes1.Length - 1] -eq 0x0A) 'activation.record has no BOM and ends with LF'

    # A second version bumps the revision.  Line 5 must stay "-": WorkBuddy 5.13.1's
    # launcher validator requires exactly "-" in a healthy record; writing the old
    # version there made the app refuse to start with "cannot start safely".
    $feedUrl2 = Join-Path $work 'vl-feed-2.json'
    $vlUrl2 = New-VersionedPayload '9.9.10'
    Write-TextFile $feedUrl2 ('{"version":"9.9.10","url":"' + $vlUrl2 + '"}')
    $vlCfg2 = New-VersionedConfig ('file:///' + ($feedUrl2 -replace '\\', '/'))
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'versioned', '--config', $vlCfg2, '--no-backup')
    Check ($r.map['OK'] -eq '1') ('second versioned upgrade succeeds: ' + $r.map['ERROR'])
    if (Test-Path $recordPath) {
        $record = @(Get-Content -LiteralPath $recordPath)
        Check ($record.Count -eq 6) ('second activation writes exactly six lines: ' + $record.Count)
        Check ($record[1] -eq '2') ('second activation increments the revision: ' + $record[1])
        Check ($record[3] -eq '9.9.10') ('second activation points at the new version: ' + $record[3])
        Check ($record[4] -eq '-') ('second activation keeps the pending slot empty: ' + $record[4])
        Check ($record[5] -eq '0') ('second activation keeps zero failed attempts: ' + $record[5])
    }
    Check ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($recordPath)) -eq "WB-ACTIVATION-1`n2`nhealthy`n9.9.10`n-`n0`n") 'second activation record bytes match the canonical format'

    # --- record repair and strict validation --------------------------------
    # A record damaged by the old tool (old version in line 5) is healed on the
    # next activation; its numeric revision counter is preserved.
    [IO.File]::WriteAllText($recordPath, "WB-ACTIVATION-1`n5`nhealthy`n9.9.10`n9.9.9`n0`n", [Text.Encoding]::ASCII)
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'versioned', '--config', $vlCfg2, '--no-backup')
    Check ($r.map['OK'] -eq '1') ('damaged record upgrade succeeds: ' + $r.map['ERROR'])
    Check ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($recordPath)) -eq "WB-ACTIVATION-1`n6`nhealthy`n9.9.10`n-`n0`n") 'damaged healthy record is rewritten canonically with preserved revision'

    # A canonical record for the active version is left byte-for-byte untouched
    # (re-running the same upgrade must not bump the revision).
    $same = "WB-ACTIVATION-1`n42`nhealthy`n9.9.10`n-`n0`n"
    [IO.File]::WriteAllBytes($recordPath, [Text.Encoding]::ASCII.GetBytes($same))
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'versioned', '--config', $vlCfg2, '--no-backup')
    Check ($r.map['OK'] -eq '1') ('same-version upgrade succeeds: ' + $r.map['ERROR'])
    Check ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($recordPath)) -eq $same) 'valid record is not rewritten and revision is not bumped'
    Check (-not (Test-Path (Join-Path $vlAppDir 'activation.record.ebc-tmp'))) 'no temporary activation record is left behind'

    # Every non-canonical edge case is treated as invalid and rewritten.  A
    # structurally valid revision is preserved (and incremented); malformed
    # structure or revision restarts at 1.
    $badRecords = @(
        @{ name = 'missing trailing newline'; text = "WB-ACTIVATION-1`n7`nhealthy`n9.9.10`n-`n0"; rev = 1 },
        @{ name = 'CRLF line endings'; text = "WB-ACTIVATION-1`r`n7`r`nhealthy`r`n9.9.10`r`n-`r`n0`r`n"; rev = 1 },
        @{ name = 'extra trailing blank line'; text = "WB-ACTIVATION-1`n7`nhealthy`n9.9.10`n-`n0`n`n"; rev = 1 },
        @{ name = 'non-numeric revision'; text = "WB-ACTIVATION-1`nabc`nhealthy`n9.9.10`n-`n0`n"; rev = 1 },
        @{ name = 'overflowing revision'; text = "WB-ACTIVATION-1`n99999999999999999999`nhealthy`n9.9.10`n-`n0`n"; rev = 1 },
        @{ name = 'negative revision'; text = "WB-ACTIVATION-1`n-5`nhealthy`n9.9.10`n-`n0`n"; rev = 1 },
        @{ name = 'too large revision'; text = "WB-ACTIVATION-1`n4294967295`nhealthy`n9.9.10`n-`n0`n"; rev = 1 },
        @{ name = 'pending state'; text = "WB-ACTIVATION-1`n10`npending`n9.9.10`n9.9.9`n0`n"; rev = 11 },
        @{ name = 'non-zero attempt counter'; text = "WB-ACTIVATION-1`n11`nhealthy`n9.9.10`n-`n1`n"; rev = 12 }
    )
    foreach ($case in $badRecords) {
        [IO.File]::WriteAllText($recordPath, $case.text, [Text.Encoding]::ASCII)
        $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'versioned', '--config', $vlCfg2, '--no-backup')
        Check ($r.map['OK'] -eq '1') ('upgrade with ' + $case.name + ' succeeds: ' + $r.map['ERROR'])
        $expected = "WB-ACTIVATION-1`n$($case.rev)`nhealthy`n9.9.10`n-`n0`n"
        Check ([IO.File]::ReadAllText($recordPath) -eq $expected) ('record with ' + $case.name + ' is rewritten canonically')
    }

    # The record version comes from the extracted payload first: even if an older
    # version directory in the target has a newer marker mtime, the new version wins.
    $vlUrl3 = New-VersionedPayload '9.9.11'
    $feedUrl3 = Join-Path $work 'vl-feed-3.json'
    Write-TextFile $feedUrl3 ('{"version":"9.9.11","url":"' + $vlUrl3 + '"}')
    $vlCfg3 = New-VersionedConfig ('file:///' + ($feedUrl3 -replace '\\', '/'))
    [IO.File]::WriteAllText($recordPath, "WB-ACTIVATION-1`n20`nhealthy`n9.9.10`n-`n0`n", [Text.Encoding]::ASCII)
    $oldMarker = Join-Path $vlAppDir 'versions\9.9.9\.versioned-layout-complete.json'
    if (Test-Path -LiteralPath $oldMarker) { (Get-Item -LiteralPath $oldMarker).LastWriteTime = (Get-Date).AddDays(2) }
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'versioned', '--config', $vlCfg3, '--no-backup')
    Check ($r.map['OK'] -eq '1') ('third versioned upgrade succeeds: ' + $r.map['ERROR'])
    Check ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($recordPath)) -eq "WB-ACTIVATION-1`n21`nhealthy`n9.9.11`n-`n0`n") 'activation uses the version from the extracted payload'

    # If activation.record cannot be replaced, the upgrade must fail instead of
    # reporting success.  A directory in its place makes MoveFileExW fail without
    # requiring any particular permissions.
    Remove-Item -LiteralPath $recordPath -Force
    New-Item -ItemType Directory -Path $recordPath | Out-Null
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'versioned', '--config', $vlCfg3, '--no-backup')
    Check ($r.exit -ne 0 -and $r.map['OK'] -eq '0') 'unwritable activation record fails the upgrade'
    Check ($r.map['ERROR_CODE'] -eq 'apply-failed') ('activation failure error code: ' + $r.map['ERROR_CODE'])
    Check ($r.map['ERROR'] -match 'activation\.record') ('activation failure names the record: ' + $r.map['ERROR'])
    Check (Test-Path -LiteralPath $recordPath -PathType Container) 'failed activation write leaves the existing path untouched'
    Check (-not (Test-Path (Join-Path $vlAppDir 'activation.record.ebc-tmp'))) 'failed activation write deletes the temporary record'
    Check ($r.map['INSTALLER_KEPT'] -eq '1') 'activation failure keeps the installer for retry'
    $failedInstaller = $r.map['TEMP_FILE']
    Remove-Item -LiteralPath $recordPath -Recurse -Force
    $r = Invoke-Cli @('--cli', 'software', 'upgrade', 'versioned', '--config', $vlCfg3, '--no-backup', '--installer', $failedInstaller)
    Check ($r.map['OK'] -eq '1') ('upgrade succeeds after the activation path is fixed: ' + $r.map['ERROR'])
    Check ($r.map['REUSED_DOWNLOAD'] -eq '1') 'retry after the activation failure reuses the kept installer'
    Check ($r.map['TEMP_EXISTS'] -eq '0') 'installer deleted after the activation retry succeeded'
    Check ([IO.File]::ReadAllText($recordPath) -eq "WB-ACTIVATION-1`n1`nhealthy`n9.9.11`n-`n0`n") 'recovery writes a canonical activation record'
    Check (-not (Test-Path (Join-Path $goodDir 'activation.record'))) 'flat payloads do not get an activation record'

    # ------------------------------------------------------------------
    Write-Host "`n== GUI: tabs, click regions, ignore persistence, dialog centering, resize =="
    # ------------------------------------------------------------------
    # A leftover instance from an earlier run wins the single-instance mutex and
    # makes every GUI check fail; close it before starting the test instance.
    Get-Process electron-builder-checked -ErrorAction SilentlyContinue |
        ForEach-Object { $_.CloseMainWindow() | Out-Null }
    Start-Sleep -Milliseconds 800
    Get-Process electron-builder-checked -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Sleep -Milliseconds 300
    Add-Type @"
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class EbcWin {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc cb, IntPtr lp);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, EnumWindowsProc cb, IntPtr lp);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr hWnd, StringBuilder sb, int max);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr hWnd, StringBuilder sb, int max);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT rc);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hWnd, out RECT rc);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr hWnd, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr hWnd, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hWnd, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] public static extern int GetDlgCtrlID(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool GetScrollInfo(IntPtr hWnd, int bar, ref SCROLLINFO si);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] public struct SCROLLINFO { public uint cbSize; public uint fMask; public int nMin, nMax, nPage, nPos, nTrackPos; }

    public static List<string> VisibleTitles() {
        var list = new List<string>();
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            var sb = new StringBuilder(512); GetWindowText(h, sb, 512);
            if (sb.Length > 0) list.Add(sb.ToString());
            return true;
        }, IntPtr.Zero);
        return list;
    }
    public static int CountTitlesForPid(uint pid) {
        int count = 0;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            uint p; GetWindowThreadProcessId(h, out p);
            if (p != pid || !IsWindowVisible(h)) return true;
            var sb = new StringBuilder(512); GetWindowText(h, sb, 512);
            if (sb.Length > 0 && sb.ToString().IndexOf("electron-builder-checked", StringComparison.OrdinalIgnoreCase) >= 0)
                count++;
            return true;
        }, IntPtr.Zero);
        return count;
    }
    public static IntPtr FindMain(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            uint p; GetWindowThreadProcessId(h, out p);
            if (p == pid && IsWindowVisible(h)) {
                var sb = new StringBuilder(512); GetWindowText(h, sb, 512);
                if (sb.ToString().StartsWith("electron-builder-checked")) { found = h; return false; }
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }
    public static IntPtr FindChildById(IntPtr parent, int id) {
        IntPtr found = IntPtr.Zero;
        EnumChildWindows(parent, delegate(IntPtr h, IntPtr l) {
            if (GetDlgCtrlID(h) == id) { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
    public static IntPtr FindDialog(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            uint p; GetWindowThreadProcessId(h, out p);
            if (p != pid) return true;
            var cls = new StringBuilder(128); GetClassName(h, cls, 128);
            if (cls.ToString() == "EbcPathsDialog") { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
    public static int CountWindowsWithTitle(string part, uint excludePid) {
        int count = 0;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            uint p; GetWindowThreadProcessId(h, out p);
            if (p == excludePid) return true;
            var sb = new StringBuilder(512); GetWindowText(h, sb, 512);
            if (sb.ToString().IndexOf(part, StringComparison.OrdinalIgnoreCase) >= 0) count++;
            return true;
        }, IntPtr.Zero);
        return count;
    }
    public static void CloseWindowsWithTitle(string part, uint excludePid) {
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            uint p; GetWindowThreadProcessId(h, out p);
            if (p == excludePid) return true;
            var sb = new StringBuilder(512); GetWindowText(h, sb, 512);
            if (sb.ToString().IndexOf(part, StringComparison.OrdinalIgnoreCase) >= 0)
                PostMessage(h, 0x0010, IntPtr.Zero, IntPtr.Zero);
            return true;
        }, IntPtr.Zero);
    }
    public static void ClickAt(IntPtr h, int x, int y) {
        IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
        PostMessage(h, 0x0201, (IntPtr)1, lp);
        PostMessage(h, 0x0202, IntPtr.Zero, lp);
    }
    public static void ButtonClick(IntPtr button) {
        PostMessage(button, 0x00F5, IntPtr.Zero, IntPtr.Zero);
    }
    public static int CheckState(IntPtr box) {
        return (int)SendMessage(box, 0x00F0, IntPtr.Zero, IntPtr.Zero);   // BM_GETCHECK
    }
    public static int ItemCount(IntPtr list) {
        return (int)SendMessage(list, 0x1004, IntPtr.Zero, IntPtr.Zero); // LVM_GETITEMCOUNT
    }
    public static int ColumnWidth(IntPtr list, int index) {
        return (int)SendMessage(list, 0x101D, (IntPtr)index, IntPtr.Zero); // LVM_GETCOLUMNWIDTH
    }
    public static bool IsEnabledById(IntPtr parent, int id) {
        IntPtr h = FindChildById(parent, id);
        return h != IntPtr.Zero && IsWindowEnabled(h);
    }
    public static string WindowTextById(IntPtr parent, int id) {
        IntPtr h = FindChildById(parent, id);
        if (h == IntPtr.Zero) return "";
        var sb = new StringBuilder(2048); GetWindowText(h, sb, 2048);
        return sb.ToString();
    }
    // GetWindowText cannot read the text of an EDIT control owned by another
    // process; WM_GETTEXT is marshalled by the system and can.  SendMessageW is
    // required here: the generic SendMessage above maps to SendMessageA, which
    // would hand the control an ANSI buffer and return ANSI bytes.
    [DllImport("user32.dll", EntryPoint = "SendMessageW", CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessageW(IntPtr hWnd, uint msg, IntPtr wp, IntPtr lp);
    public static string EditTextById(IntPtr parent, int id) {
        IntPtr h = FindChildById(parent, id);
        if (h == IntPtr.Zero) return "";
        int len = (int)SendMessageW(h, 0x000E, IntPtr.Zero, IntPtr.Zero);   // WM_GETTEXTLENGTH
        if (len <= 0) return "";
        IntPtr buf = Marshal.AllocHGlobal((len + 1) * 2);
        try {
            SendMessageW(h, 0x000D, (IntPtr)(len + 1), buf);                // WM_GETTEXT
            return Marshal.PtrToStringUni(buf) ?? "";
        } finally {
            Marshal.FreeHGlobal(buf);
        }
    }
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hWnd);
    public static string ListGeometry(IntPtr list) {
        RECT cr; GetClientRect(list, out cr);
        int sum = 0;
        for (int i = 0; i < 5; i++) sum += ColumnWidth(list, i);
        SCROLLINFO hsi = new SCROLLINFO(); hsi.cbSize = (uint)Marshal.SizeOf(typeof(SCROLLINFO)); hsi.fMask = 0x17;
        GetScrollInfo(list, 0, ref hsi);
        bool hNeeded = hsi.nPage > 0 && hsi.nMax >= (int)hsi.nPage;
        return cr.Right + "|" + sum + "|" + (hNeeded ? "1" : "0") + "|" + hsi.nPos;
    }
    public static string RectStr(IntPtr h) {
        RECT rc; GetWindowRect(h, out rc);
        return rc.Left + "|" + rc.Top + "|" + rc.Right + "|" + rc.Bottom;
    }
    public static string CenterOffset(IntPtr dlg, IntPtr main) {
        RECT d; GetWindowRect(dlg, out d);
        RECT m; GetWindowRect(main, out m);
        int dx = ((d.Left + d.Right) / 2) - ((m.Left + m.Right) / 2);
        int dy = ((d.Top + d.Bottom) / 2) - ((m.Top + m.Bottom) / 2);
        return dx + "|" + dy;
    }
}
"@
    # deterministic GUI fixtures: one Electron app, no catalogue, no discovery
    $guiAppDir = Join-Path $work 'gui\apps\GuiApp'
    New-FixtureApp $guiAppDir 'GuiApp.exe' '1.0.0'
    $guiCfgPath = Join-Path $work 'gui.ini'
    $guiCfg = @(
        '[detect]'
        'catalog=0'
        'roots='
        'discover=0'
        ''
        '[software.guiapp]'
        'name=GuiApp'
        ('path1=' + (Join-Path $guiAppDir 'GuiApp.exe'))
        'requireElectron=1'
        'versionSource=static'
        ('downloadUrl=' + $payloadUrl)
    ) -join "`r`n"
    Write-TextFile $guiCfgPath $guiCfg

    $gui = Start-Process -FilePath $exe -ArgumentList @('--software', '--config', $guiCfgPath) -PassThru
    try {
        $mainHwnd = [IntPtr]::Zero
        for ($i = 0; $i -lt 100 -and $mainHwnd -eq [IntPtr]::Zero; $i++) {
            Start-Sleep -Milliseconds 100
            $mainHwnd = [EbcWin]::FindMain([uint32]$gui.Id)
        }
        Check ($mainHwnd -ne [IntPtr]::Zero) 'single main window created'
        $ownWindows = [EbcWin]::CountTitlesForPid([uint32]$gui.Id)
        Check ($ownWindows -eq 1) ('software UI embedded in the main window (own top-level windows=' + $ownWindows + ')')
        Check (([EbcWin]::FindChildById($mainHwnd, 1022)) -ne [IntPtr]::Zero) 'tab-row author/version/GitHub badge present'

        # the license dialog button was removed from the toolbar
        Check (([EbcWin]::FindChildById($mainHwnd, 2030)) -eq [IntPtr]::Zero) `
            'license dialog button removed'

        # only one instance may run: a second launch exits instead of opening a window
        $second = Start-Process -FilePath $exe -ArgumentList @('--software', '--config', $guiCfgPath) -PassThru
        $secondExited = $false
        for ($i = 0; $i -lt 80; $i++) {
            Start-Sleep -Milliseconds 100
            if ($second.HasExited) { $secondExited = $true; break }
        }
        Check $secondExited 'second launch exits immediately (single instance)'
        if (-not $second.HasExited) { Stop-Process -Id $second.Id -Force }
        Start-Sleep -Milliseconds 500
        Check (([EbcWin]::CountTitlesForPid([uint32]$gui.Id)) -eq 1) `
            'the running instance keeps exactly one window after a second launch'

        $tab = [EbcWin]::FindChildById($mainHwnd, 1019)
        Check ($tab -ne [IntPtr]::Zero) 'main window hosts the tab control'
        if ($tab -ne [IntPtr]::Zero) {
            $tabCount = [int][EbcWin]::SendMessage($tab, 0x1304, [IntPtr]::Zero, [IntPtr]::Zero)  # TCM_GETITEMCOUNT
            Check ($tabCount -eq 2) ('two tabs: installer + software (count=' + $tabCount + ')')
        }
        Check (([EbcWin]::FindChildById($mainHwnd, 1001)) -ne [IntPtr]::Zero) 'original input edit preserved'
        Check (([EbcWin]::FindChildById($mainHwnd, 1009)) -ne [IntPtr]::Zero) 'original detect button preserved'

        $list = [IntPtr]::Zero
        for ($i = 0; $i -lt 200 -and $list -eq [IntPtr]::Zero; $i++) {
            Start-Sleep -Milliseconds 100
            $list = [EbcWin]::FindChildById($mainHwnd, 2001)
        }
        Check ($list -ne [IntPtr]::Zero) 'software list view embedded'
        $items = 0
        for ($i = 0; $i -lt 150; $i++) {
            $items = [EbcWin]::ItemCount($list)
            if ($items -gt 0) { break }
            Start-Sleep -Milliseconds 100
        }
        Check ($items -eq 1) ('fixture software row detected (items=' + $items + ')')

        # no horizontal scrollbar at the default window size
        $geom = ([EbcWin]::ListGeometry($list)).Split('|')
        Check ($geom[2] -eq '0') ('no horizontal scrollbar at default size (client=' + $geom[0] + ', columns=' + $geom[1] + ')')

        $header = [EbcWin]::SendMessage($list, 0x101F, [IntPtr]::Zero, [IntPtr]::Zero)  # LVM_GETHEADER
        $headerRect = ([EbcWin]::RectStr($header)).Split('|')
        $rowY = ([int]$headerRect[3] - [int]$headerRect[1]) + 14
        $client = ([EbcWin]::ListGeometry($list)).Split('|')
        $nameWidth = [EbcWin]::ColumnWidth($list, 0)

        # custom-paths dialog opens centered on the main window
        $pathsButton = [EbcWin]::FindChildById($mainHwnd, 2004)
        [EbcWin]::ButtonClick($pathsButton)
        $dlg = [IntPtr]::Zero
        for ($i = 0; $i -lt 80 -and $dlg -eq [IntPtr]::Zero; $i++) {
            Start-Sleep -Milliseconds 100
            $dlg = [EbcWin]::FindDialog([uint32]$gui.Id)
        }
        Check ($dlg -ne [IntPtr]::Zero) 'custom detection paths dialog opens'
        if ($dlg -ne [IntPtr]::Zero) {
            $offset = ([EbcWin]::CenterOffset($dlg, $mainHwnd)).Split('|')
            Check ([Math]::Abs([int]$offset[0]) -le 3 -and [Math]::Abs([int]$offset[1]) -le 3) `
                ('dialog is centered on the main window (offset=' + $offset[0] + ',' + $offset[1] + ')')
            # sub-directory traversal option is offered and reaches the detection config
            $recurse = [EbcWin]::FindChildById($dlg, 2016)
            Check ($recurse -ne [IntPtr]::Zero) 'custom paths dialog offers the sub-directory option'
            if ($recurse -ne [IntPtr]::Zero) {
                Check ([EbcWin]::CheckState($recurse) -eq 0) 'sub-directory option is off by default'
                [EbcWin]::ButtonClick($recurse)
                Start-Sleep -Milliseconds 250
                Check ([EbcWin]::CheckState($recurse) -eq 1) 'sub-directory option can be enabled'
                $okButton = [EbcWin]::FindChildById($dlg, 1)
                [EbcWin]::ButtonClick($okButton)
                Start-Sleep -Milliseconds 1500
                $logText = [EbcWin]::EditTextById($mainHwnd, 2009)
                Check ($logText -match ([char]0x5305 + [char]0x542B + [char]0x5B50 + [char]0x76EE + [char]0x5F55)) `
                    'accepting the dialog reports the recursive scan'
                # the choice stays active for the session
                [EbcWin]::ButtonClick($pathsButton)
                $dlg2 = [IntPtr]::Zero
                for ($i = 0; $i -lt 80 -and $dlg2 -eq [IntPtr]::Zero; $i++) {
                    Start-Sleep -Milliseconds 100
                    $dlg2 = [EbcWin]::FindDialog([uint32]$gui.Id)
                }
                Check ($dlg2 -ne [IntPtr]::Zero) 'custom detection paths dialog re-opens'
                if ($dlg2 -ne [IntPtr]::Zero) {
                    $recurse2 = [EbcWin]::FindChildById($dlg2, 2016)
                    Check ($recurse2 -ne [IntPtr]::Zero -and [EbcWin]::CheckState($recurse2) -eq 1) `
                        'recursive option stays selected in this session'
                    [EbcWin]::PostMessage($dlg2, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null  # WM_CLOSE
                    Start-Sleep -Milliseconds 900
                }
            } else {
                [EbcWin]::PostMessage($dlg, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
                Start-Sleep -Milliseconds 800
            }
        }

        # clicking the name text opens the folder; clicking the empty part of the name cell does not
        [EbcWin]::CloseWindowsWithTitle('GuiApp', [uint32]$gui.Id)
        Start-Sleep -Milliseconds 500
        [EbcWin]::ClickAt($list, 20, $rowY)
        $openedByName = 0
        for ($i = 0; $i -lt 30; $i++) {
            Start-Sleep -Milliseconds 100
            $openedByName = [EbcWin]::CountWindowsWithTitle('GuiApp', [uint32]$gui.Id)
            if ($openedByName -gt 0) { break }
        }
        Check ($openedByName -gt 0) 'clicking the software name opens its folder'
        [EbcWin]::CloseWindowsWithTitle('GuiApp', [uint32]$gui.Id)
        # Explorer may close slowly; wait until no folder window is left so the next
        # assertion measures the blank click only.
        for ($i = 0; $i -lt 30; $i++) {
            Start-Sleep -Milliseconds 100
            if ([EbcWin]::CountWindowsWithTitle('GuiApp', [uint32]$gui.Id) -eq 0) { break }
        }

        $blankX = [Math]::Max(120, $nameWidth - 30)
        [EbcWin]::ClickAt($list, $blankX, $rowY)
        Start-Sleep -Milliseconds 1500
        $openedByBlank = [EbcWin]::CountWindowsWithTitle('GuiApp', [uint32]$gui.Id)
        Check ($openedByBlank -eq 0) ('clicking the empty part of the name cell opens nothing (x=' + $blankX + ')')
        [EbcWin]::CloseWindowsWithTitle('GuiApp', [uint32]$gui.Id)

        # upgrade via the green upgrade button: payload applied and the row's current
        # version is refreshed automatically afterwards
        for ($i = 0; $i -lt 50 -and -not [EbcWin]::IsEnabledById($mainHwnd, 2002); $i++) { Start-Sleep -Milliseconds 100 }
        $colSum = 0
        for ($i = 0; $i -lt 5; $i++) { $colSum += [EbcWin]::ColumnWidth($list, $i) }
        [EbcWin]::ClickAt($list, ($colSum - 160), $rowY)
        $fixturePkg = Join-Path $guiAppDir 'resources\app\package.json'
        $upgraded = $false
        for ($i = 0; $i -lt 400; $i++) {
            Start-Sleep -Milliseconds 100
            $content = Get-Content -LiteralPath $fixturePkg -Raw -ErrorAction SilentlyContinue
            if ($content -match '"version":"2.0.0"') { $upgraded = $true; break }
        }
        Check $upgraded 'GUI upgrade applies the payload to the fixture directory'
        if ($upgraded) {
            # The status line is written after the row's version is re-detected, so poll
            # for it instead of trusting one fixed sleep (a loaded machine misses it).
            $statusText = ''
            for ($i = 0; $i -lt 60; $i++) {
                Start-Sleep -Milliseconds 100
                $statusText = [EbcWin]::WindowTextById($mainHwnd, 2007)
                if ($statusText -match '2\.0\.0') { break }
            }
            Check ($statusText -match '2\.0\.0') ('GUI status shows the refreshed current version (' + $statusText + ')')
            Check ([EbcWin]::ItemCount($list) -eq 1) 'row remains listed after the upgrade'
        }

        # ignore then re-detect: the ignored software must stay hidden
        [EbcWin]::ClickAt($list, ([int]$client[0] - 50), $rowY)
        Start-Sleep -Seconds 2
        $afterIgnore = [EbcWin]::ItemCount($list)
        Check ($afterIgnore -eq 0) ('ignore hides the row (items=' + $afterIgnore + ')')
        Check (@(Get-ChildItem $work -Recurse -Filter 'software-ignore.ini' -Force -ErrorAction SilentlyContinue).Count -eq 0) 'no ignore file is created (portable session-only state)'
        $refresh = [EbcWin]::FindChildById($mainHwnd, 2002)
        [EbcWin]::ButtonClick($refresh)
        Start-Sleep -Seconds 6
        $afterRefresh = [EbcWin]::ItemCount($list)
        Check ($afterRefresh -eq 0) ('ignored software stays hidden after re-detect (items=' + $afterRefresh + ')')

        # resize while the software tab is active: layout stays valid, nothing disappears
        $mr = ([EbcWin]::RectStr($mainHwnd)).Split('|')
        for ($i = 0; $i -lt 2; $i++) {
            [EbcWin]::SetWindowPos($mainHwnd, [IntPtr]::Zero, [int]$mr[0], [int]$mr[1],
                                   ([int]$mr[2] - [int]$mr[0]) + 30, ([int]$mr[3] - [int]$mr[1]) + 20, 0x0004) | Out-Null
            Start-Sleep -Milliseconds 400
        }
        Start-Sleep -Seconds 1
        $geomAfter = ([EbcWin]::ListGeometry($list)).Split('|')
        Check ($geomAfter[2] -eq '0') ('no horizontal scrollbar after resize (client=' + $geomAfter[0] + ', columns=' + $geomAfter[1] + ')')
        $panel = [EbcWin]::FindChildById($mainHwnd, 2014)
        $listRect = ([EbcWin]::RectStr($list)).Split('|')
        $panelRect = ([EbcWin]::RectStr($panel)).Split('|')
        $inside = ([int]$listRect[0] -ge [int]$panelRect[0]) -and ([int]$listRect[1] -ge [int]$panelRect[1]) -and
                  ([int]$listRect[2] -le [int]$panelRect[2]) -and ([int]$listRect[3] -le [int]$panelRect[3])
        Check $inside 'software list stays inside the page after resize'
    } finally {
        if (-not $gui.HasExited) { $gui.CloseMainWindow() | Out-Null }
        Start-Sleep -Milliseconds 700
        if (-not $gui.HasExited) { Stop-Process -Id $gui.Id -Force }
        [EbcWin]::CloseWindowsWithTitle('GuiApp', [uint32]$gui.Id)
    }

    $tempLeft = @(Get-ChildItem $tempDir -Filter 'electron-builder-checked-*' -Force -ErrorAction SilentlyContinue)
    Check ($tempLeft.Count -eq 0) 'GUI close leaves no engine/temp residue (portable)'

    if ($Online) {
        Write-Host "`n== live version feeds (online) =="
        $r = Invoke-Cli @('--cli', 'software', 'list')
        Check ($r.exit -eq 0) 'online list exit code 0'
        $row = Get-Row $r.map 'cursor'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Cursor latest from download redirect: ' + $row['LATEST'])
            Check ($row['LATEST'] -match '^\d+\.\d+\.\d+') 'Cursor latest looks like a version'
        }
        $row = Get-Row $r.map 'codebuddy'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('CodeBuddy latest from JSON feed: ' + $row['LATEST'])
        }
        $row = Get-Row $r.map 'zed'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Zed latest from GitHub: ' + $row['LATEST'])
        }
        $row = Get-Row $r.map 'opencode'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('OpenCode latest from download redirect: ' + $row['LATEST'])
        }
        $row = Get-Row $r.map 'qoder'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') 'Qoder latest no longer reports unknown'
            Check ($row['CURRENT_STATE'] -eq 'known') 'Qoder current version is still shown'
        }
        $row = Get-Row $r.map 'trae'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Trae latest from official update API: ' + $row['LATEST'])
            Check ($row['LATEST'] -match '^\d+\.\d+') 'Trae latest looks like a product version'
        }
        $row = Get-Row $r.map 'edgeever'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('EdgeEver latest from GitHub: ' + $row['LATEST'])
        }
        $row = Get-Row $r.map 'workbuddy'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('WorkBuddy latest from JSON feed: ' + $row['LATEST'])
            Check ($row['LATEST'] -match '^\d+\.\d+\.\d+$') 'WorkBuddy latest displays only three components'
            # The official feed moves over time, so the expected action follows the
            # displayed versions instead of assuming the host install is current
            # (the same-version rule itself is covered by the offline fixture).
            Check ($row['CURRENT_STATE'] -eq 'known') ('WorkBuddy current version is shown: ' + $row['CURRENT'])
            if ($row['CURRENT_STATE'] -eq 'known') {
                $expected = 'up-to-date'
                if ((Compare-DottedVersion $row['LATEST'] $row['CURRENT']) -gt 0) { $expected = 'upgrade' }
                Check ($row['BUTTON'] -eq $expected) `
                    ('WorkBuddy action matches its displayed versions (' + $row['CURRENT'] + ' vs ' + $row['LATEST'] + '): ' + $row['BUTTON'])
                Check ($row['STATUS'] -eq $expected) ('WorkBuddy status column: ' + $row['STATUS'])
            }
        }
        $row = Get-Row $r.map 'qoder'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Qoder latest from official update API: ' + $row['LATEST'])
        }
        $row = Get-Row $r.map 'dsh'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('DeepSeek Harness latest from update feed: ' + $row['LATEST'])
        }
        $row = Get-Row $r.map 'hermes'
        if ($row) {
            Check ($row['LATEST_STATE'] -eq 'known') ('Hermes latest from GitHub: ' + $row['LATEST'])
        }
        $row = Get-Row $r.map 'codebuddy'
        if ($row) {
            Check ($row['LATEST'] -match '^\d+\.\d+\.\d+$') 'CodeBuddy latest displays only three components'
            # The host may run an older build than the served latest (4.12.4 vs
            # 5.0.0), so only equal displayed versions must suppress the upgrade.
            $expectedCodeBuddy = if ($row['CURRENT'] -eq $row['LATEST']) { 'up-to-date' } else { 'upgrade' }
            Check ($row['BUTTON'] -eq $expectedCodeBuddy) `
                ('CodeBuddy action matches its displayed versions (' + $row['CURRENT'] + ' vs ' + $row['LATEST'] + '): ' + $row['BUTTON'])
            Check ($row['STATUS'] -eq $expectedCodeBuddy) ('CodeBuddy status column: ' + $row['STATUS'])
        }
    }
}
finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    if ($null -eq $oldDesktopDir) {
        Remove-Item Env:ELECTRON_BUILDER_CHECKED_DESKTOP_DIR -ErrorAction SilentlyContinue
    } else {
        $env:ELECTRON_BUILDER_CHECKED_DESKTOP_DIR = $oldDesktopDir
    }
    if ($KeepWork) {
        Write-Host "`n(fixtures kept in $work)"
    } elseif (Test-Path $work) {
        Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host ''
if ($failures.Count -gt 0) {
    Write-Host ("FAILED: {0}/{1}" -f $failures.Count, $checks) -ForegroundColor Red
    $failures | ForEach-Object { Write-Host ("  - " + $_) }
    exit 1
}
Write-Host ("PASS: {0} checks" -f $checks) -ForegroundColor Green
exit 0
