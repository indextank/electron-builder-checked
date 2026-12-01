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
$tempDir = Join-Path $work 'temp'
New-Item -ItemType Directory -Force -Path $tempDir | Out-Null
$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$env:TEMP = $tempDir
$env:TMP = $tempDir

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
    New-FixtureApp $goodDir 'Good.exe' '1.0.0'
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
    Check ((Count-Rows $r.map) -eq 12) ('row count = 12: ' + $r.map['ROW_COUNT'])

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
    Write-Host "`n== apply failure: backup kept, temp cleaned, app not corrupted =="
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
    Check ($r.map['TEMP_EXISTS'] -eq '0' -and $r.map['EXTRACT_EXISTS'] -eq '0') `
        'temporary files cleaned after apply failure'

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
    Write-Host "`n== GUI: tabs, click regions, ignore persistence, dialog centering, resize =="
    # ------------------------------------------------------------------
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
            [EbcWin]::PostMessage($dlg, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null  # WM_CLOSE
            Start-Sleep -Milliseconds 800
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
        Start-Sleep -Milliseconds 700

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
            Start-Sleep -Milliseconds 700
            $statusText = [EbcWin]::WindowTextById($mainHwnd, 2007)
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
            Check ($row['BUTTON'] -eq 'up-to-date') `
                ('WorkBuddy same displayed version is not upgradable: ' + $row['BUTTON'])
            Check ($row['STATUS'] -eq 'up-to-date') ('WorkBuddy status column: ' + $row['STATUS'])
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
            Check ($row['BUTTON'] -eq 'up-to-date') `
                ('CodeBuddy same displayed version is not upgradable: ' + $row['BUTTON'])
            Check ($row['STATUS'] -eq 'up-to-date') ('CodeBuddy status column: ' + $row['STATUS'])
        }
    }
}
finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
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
