<#
.SYNOPSIS
  Headless tests of tools\online-instance.ps1: the -Build table, isolated user folders, settings and identity persistence,
  the production lobby endpoint and the instance environment. Every run uses a synthetic build tree under the temporary
  folder; -PrepareOnly writes only there and -WhatIf starts nothing.
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $repo 'tools\_common.ps1')
$script = Join-Path $repo 'tools\online-instance.ps1'
$checks = 0
$failures = 0
function Check([bool]$Condition, [string]$What) {
    $script:checks++
    if (-not $Condition) {
        $script:failures++
        Write-Host "FAIL: $What"
    }
}

$builds = [ordered]@{
    'CUSA57767-1.00' = 'CUSA57767-1.00'
    'CUSA57767-1.01' = 'CUSA57767-1.01'
}
$labels = @{
    'CUSA57767-1.00' = 'CUSA57767 1.00 USA'
    'CUSA57767-1.01' = 'CUSA57767 1.01 USA'
}
$tree = New-SosTestDirectory 'online_instance'
$instances = Join-Path $tree 'instance profiles'
$logsRoot = Join-Path $tree 'instance logs'
$copyFrom = Join-Path $tree 'main-user'

function New-BuildTree([string]$Root) {
    $bin = Join-Path $Root 'build\cmake\clang64\bin'
    New-Item -ItemType Directory -Force $bin | Out-Null
    $executable = Join-Path $bin 'sons_of_sparta.exe'
    [IO.File]::WriteAllBytes($executable, [byte[]]@())
    return $executable
}
function Prepare([string]$Folder, [string]$Scope, [string]$Root = $tree) {
    $app0 = Join-Path $Root "game\prepared\$Folder"
    New-Item -ItemType Directory -Force $app0, (Join-Path $Root "build\image\$Folder") | Out-Null
    [IO.File]::WriteAllText((Join-Path $app0 '.sos_view.json'), "{`n  `"version`": `"x`",`n  `"scope`": `"$Scope`"`n}`n")
    [IO.File]::WriteAllBytes((Join-Path $Root "build\image\$Folder\boot.bin"), [byte[]]@(1))
}
$exe = New-BuildTree $tree
foreach ($folder in $builds.Values) { Prepare $folder 'full' }

New-Item -ItemType Directory -Force (Join-Path $copyFrom 'savedata') | Out-Null
[IO.File]::WriteAllText((Join-Path $copyFrom 'sons_of_sparta.ini'),
    "online_enabled = 0`nonline_name = MainName`nonline_udp_port = 7300`nonline_lobby = ws://127.0.0.1:9999/`n")
[IO.File]::WriteAllText((Join-Path $copyFrom 'sos_online_identity.ini'), "main identity`n")
[IO.File]::WriteAllText((Join-Path $copyFrom 'savedata\slot'), "save`n")

function Environment { ("PATH=$env:PATH", "SOS_INSTANCE=$env:SOS_INSTANCE", "SOS_GAME_BUILD=$env:SOS_GAME_BUILD",
        "SOS_ONLINE=$env:SOS_ONLINE", "SOS_ONLINE_NAME=$env:SOS_ONLINE_NAME", "SOS_ONLINE_PORT=$env:SOS_ONLINE_PORT",
        "SOS_LOBBY=$env:SOS_LOBBY", "SOS_UPNP=$env:SOS_UPNP", "SOS_STUN=$env:SOS_STUN", "SOS_AUDIO=$env:SOS_AUDIO",
        "RECOMPLAUNCHER=$env:RECOMPLAUNCHER", "RECOMPLAUNCHER_DATA=$env:RECOMPLAUNCHER_DATA") -join "`n" }
function Run([hashtable]$Arguments, [switch]$WhatIf, [switch]$Start) {
    $global:LASTEXITCODE = 0
    $common = @{ Executable = $exe; InstanceRoot = $instances; LogsRoot = $logsRoot; CopyFrom = $copyFrom }
    if (-not $Start) { $common.PrepareOnly = $true }
    $lines = & $script @Arguments @common -WhatIf:$WhatIf 6>&1 2>&1 | ForEach-Object { "$_" }
    return @{ Text = $lines -join "`n"; Code = $global:LASTEXITCODE }
}
function Line([string]$Text, [string]$Label) {
    $match = [regex]::Match($Text, "(?m)^\s*$([regex]::Escape($Label)):\s*(.+?)\s*$")
    if ($match.Success) { return $match.Groups[1].Value }
    return ''
}
function Ini([string]$Path, [string]$Key) {
    if (-not (Test-Path -LiteralPath $Path)) { return '' }
    $match = [regex]::Match([IO.File]::ReadAllText($Path), "(?m)^\s*$([regex]::Escape($Key))\s*=\s*(.*?)\s*$")
    if ($match.Success) { return $match.Groups[1].Value }
    return ''
}

$constants = [IO.File]::ReadAllText((Join-Path $repo 'src\online\constants.h'))
$production = [regex]::Match($constants, 'kDefaultServiceUrl\[\]\s*=\s*"([^"]+)"').Groups[1].Value
Check ($production -like 'wss://*workers.dev/lobby') "production lobby address: $production"

# 1-3: both supported builds, exact commands, distinct labels and folders.
$a = Run @{ Name = 'a'; Build = 'CUSA57767-1.01'; ForceOnline = $true; OnlineName = 'SauloA' }
$b = Run @{ Name = 'b'; Build = 'CUSA57767-1.01'; ForceOnline = $true; OnlineName = 'SauloB' }
Check ($a.Code -eq 0) "A starts (exit $($a.Code)): $($a.Text)"
Check ($b.Code -eq 0) "B starts (exit $($b.Code)): $($b.Text)"
Check ((Line $a.Text 'game build') -eq "$($labels['CUSA57767-1.01']) (pinned)") 'A uses 1.01'
Check ((Line $b.Text 'game build') -eq "$($labels['CUSA57767-1.01']) (pinned)") 'B uses 1.01'
$older = Run @{ Name = 'c'; Build = 'CUSA57767-1.00'; ForceOnline = $true }
Check ((Line $older.Text 'game build') -eq "$($labels['CUSA57767-1.00']) (pinned)") '1.00 can also be pinned'
Check ((Line $a.Text 'user folder') -eq (Join-Path $instances 'test-client-a')) 'A user folder'
Check ((Line $b.Text 'user folder') -eq (Join-Path $instances 'test-client-b')) 'B user folder'
Check ((Line $a.Text 'logs') -ne (Line $b.Text 'logs')) 'separate logs'
Check ((Line $a.Text 'online service') -eq "$production (production)") 'production shown'

# 4-7: settings, online names, ports and the production endpoint per instance.
$aIni = Join-Path $instances 'test-client-a\sons_of_sparta.ini'
$bIni = Join-Path $instances 'test-client-b\sons_of_sparta.ini'
Check ((Ini $aIni 'online_enabled') -eq '0') 'A does not persist the force flag'
Check ((Ini $bIni 'online_enabled') -eq '0') 'B does not persist the force flag'
[IO.File]::AppendAllText($aIni, "`nonline_connection_test_port = 7201`nonline_connection_test_result = 1:111010000:7201:100:1762900000:`nonline_connection_test_config = a:stun:1`n")
[IO.File]::AppendAllText($bIni, "`nonline_connection_test_port = 7202`nonline_connection_test_result = 1:111010000:7202:150:1762900001:`nonline_connection_test_config = b:stun:1`n")
Check ((Ini $aIni 'online_name') -eq 'SauloA') 'A online name'
Check ((Ini $bIni 'online_name') -eq 'SauloB') 'B online name'
Check ((Ini $aIni 'online_udp_port') -eq '7201') 'A default port'
Check ((Ini $bIni 'online_udp_port') -eq '7202') 'B default port'
Check ((Ini $aIni 'online_lobby') -eq $production) 'A writes the production endpoint'
Check ((Ini $bIni 'online_lobby') -eq $production) 'B writes the production endpoint'
Check (-not (Get-Command $script).Parameters.ContainsKey('Lobby')) 'no -Lobby override'
Check (Test-Path -LiteralPath (Join-Path $instances 'test-client-a\savedata\slot')) 'saves copied on first start'
Check (-not (Test-Path -LiteralPath (Join-Path $instances 'test-client-a\sos_online_identity.ini'))) 'identity not copied'

# 8-11: identity and settings survive a repeated launch; a manual online name is kept.
$identity = Join-Path $instances 'test-client-a\sos_online_identity.ini'
[IO.File]::WriteAllText($identity, "player=ABCD-2345`ntoken=kept`n")
$repeat = Run @{ Name = 'a'; Build = 'CUSA57767-1.01'; ForceOnline = $true }
Check ($repeat.Code -eq 0) 'A repeats'
Check ((Ini $aIni 'online_connection_test_port') -eq '7201' -and
    (Ini $aIni 'online_connection_test_result') -eq '1:111010000:7201:100:1762900000:' -and
    (Ini $aIni 'online_connection_test_config') -eq 'a:stun:1') 'A keeps its Connection Test after ForceOnline'
Check ((Ini $bIni 'online_connection_test_result') -eq '1:111010000:7202:150:1762900001:') 'B test remains separate'
Check ([IO.File]::ReadAllText($identity) -eq "player=ABCD-2345`ntoken=kept`n") 'identity kept'
Check ((Ini $aIni 'online_name') -eq 'SauloA') 'online name kept without -OnlineName'
Check ((Ini $aIni 'online_udp_port') -eq '7201') 'port kept'
Check ((Ini $bIni 'online_name') -eq 'SauloB') 'B settings untouched by A'
Check ((Ini $bIni 'render_resolution') -eq '720p' -and (Ini $bIni 'smaa') -eq '0') 'B uses the light profile'
Check ((Ini $aIni 'render_resolution') -eq '') 'A keeps its graphics settings'
$lightText = [IO.File]::ReadAllText($bIni).Replace('window_width = 1280', 'window_width = 1100')
[IO.File]::WriteAllText($bIni, $lightText)
$restored = Run @{ Name = 'b'; Build = 'CUSA57767-1.01'; ForceOnline = $true; Resources = 'Normal' }
Check ($restored.Code -eq 0 -and (Ini $bIni 'window_width') -eq '1100' -and (Ini $bIni 'smaa') -eq '') `
    "Normal lifts only light settings still in effect (width=$(Ini $bIni 'window_width'), SMAA=$(Ini $bIni 'smaa'))"

# 12-13: the build table is exact and refuses unknown or unprepared builds.
$partial = Join-Path $tree 'partial'
$partialExe = New-BuildTree $partial
Prepare 'CUSA57767-1.00' 'full' $partial
$missing = & $script -Name a -Build 'CUSA57767-1.01' -Executable $partialExe -InstanceRoot $instances -LogsRoot $logsRoot -CopyFrom $copyFrom -PrepareOnly 6>&1 2>&1 | ForEach-Object { "$_" }
Check ($LASTEXITCODE -eq 1 -and ($missing -join "`n") -match 'Build CUSA57767-1\.01 is not prepared') 'unprepared build refused'
$unknownText = ''
try {
    & $script -Name a -Build 'CUSA99999-1.00' -Executable $exe -InstanceRoot $instances -LogsRoot $logsRoot -CopyFrom $copyFrom -PrepareOnly 6>&1 2>&1 | ForEach-Object { $unknownText += "$_`n" }
} catch {
    $unknownText = "$_"
}
Check ($unknownText -match 'CUSA99999-1\.00') 'unknown build refused'

# 14-16: -WhatIf writes nothing and the caller's environment is restored.
$before = Environment
$dry = Run @{ Name = 'd'; Build = 'CUSA57767-1.00'; ForceOnline = $true; OnlineName = 'Dry' } -WhatIf -Start
Check ($dry.Code -eq 0) "WhatIf run parses and exits 0: $($dry.Text)"
Check (-not (Test-Path -LiteralPath (Join-Path $instances 'test-client-d'))) 'WhatIf creates no instance folder'
Check (-not (Test-Path -LiteralPath (Join-Path $logsRoot 'test-client-d'))) 'WhatIf creates no log folder'
Check ((Environment) -eq $before) 'process environment restored'

# 17: every instance script parses.
foreach ($file in $script, $PSCommandPath) {
    $errors = $null
    [System.Management.Automation.Language.Parser]::ParseFile($file, [ref]$null, [ref]$errors) | Out-Null
    Check ($errors.Count -eq 0) "$file parses"
}

$sources = @('tests/online_instance_probe.cpp', 'launcher/game_process.cpp', 'src/online/instance.cpp',
    'src/online/game_socket.cpp', 'src/online/udp_transport.cpp', 'src/online/net_addr.cpp', 'src/online/relay_frame.cpp') |
    ForEach-Object { Join-Path $repo $_ }
$tc = Resolve-Toolchain 'auto'
& (Join-Path $tc.Bin 'clang++.exe') '--target=x86_64-w64-mingw32' '-std=c++20' '-Wall' '-Wextra' '-Werror' '-mwindows' `
    '-I' (Join-Path $repo 'src') '-I' (Join-Path $repo 'launcher') @sources '-lws2_32' '-o' $exe
if ($LASTEXITCODE -ne 0) { throw 'could not compile the headless instance probe' }

$udpA = [Net.Sockets.UdpClient]::new(0)
$udpB = [Net.Sockets.UdpClient]::new(0)
$portA = $udpA.Client.LocalEndPoint.Port
$portB = $udpB.Client.LocalEndPoint.Port
$udpA.Dispose()
$udpB.Dispose()
$env:SOS_LOBBY = 'ws://127.0.0.1:9999/'
$env:RECOMPLAUNCHER = '1'
$env:RECOMPLAUNCHER_DATA = $copyFrom
$beforeLaunch = Environment
$launchedA = Run @{ Name = 'a'; Build = 'CUSA57767-1.01'; ForceOnline = $true; OnlineName = 'SauloA'; Port = $portA } -Start
$launchedB = Run @{ Name = 'b'; Build = 'CUSA57767-1.01'; ForceOnline = $true; OnlineName = 'SauloB'; Port = $portB } -Start
Check ($launchedA.Code -eq 0 -and $launchedB.Code -eq 0 -and (Environment) -eq $beforeLaunch) 'both probes start and preserve the calling environment'
function Wait-ForFile([string]$Path) {
    for ($i = 0; $i -lt 100 -and -not (Test-Path -LiteralPath $Path -PathType Leaf); ++$i) { Start-Sleep -Milliseconds 30 }
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "headless instance did not write $Path" }
    $data = @{}
    foreach ($line in Get-Content -LiteralPath $Path) {
        $key, $value = $line -split '=', 2
        $data[$key] = $value.Trim()
    }
    return $data
}

foreach ($item in @(@{ Name = 'a'; Port = $portA; Online = 'SauloA' }, @{ Name = 'b'; Port = $portB; Online = 'SauloB' })) {
    $label = $item.Name
    $profile = Join-Path $instances "test-client-$label"
    $logDir = Join-Path $logsRoot "test-client-$label"
    foreach ($stage in 'launcher', 'game') {
        $data = Wait-ForFile (Join-Path $logDir "$stage.txt")
        Check ($data.user -eq $profile -and $data.logs -eq $logDir) "$label $stage receives isolated paths with spaces"
        Check ($data.SOS_INSTANCE -eq $label -and $data.suffix -eq "[$label]" -and $data.SOS_GAME_BUILD -eq 'CUSA57767-1.01') "$label $stage receives its build and title suffix"
        Check ($data.SOS_ONLINE -eq '1' -and $data.SOS_ONLINE_NAME -eq $item.Online -and $data.SOS_ONLINE_PORT -eq $item.Port) "$label $stage receives the requested Online settings"
        Check ($data.SOS_LOBBY -eq $production -and -not $data.RECOMPLAUNCHER -and -not $data.RECOMPLAUNCHER_DATA) "$label $stage uses the production Worker and standalone paths"
        if ($label -eq 'b') { Check ($data.SOS_AUDIO -eq 'none') "$label $stage receives the silent timer sink" }
    }
}
[IO.File]::WriteAllText((Join-Path $logsRoot 'release'), '')
foreach ($label in 'a', 'b') { $null = Wait-ForFile (Join-Path $logsRoot "test-client-$label\done.txt") }
Check ($portA -ne $portB) 'both native gameplay sockets bound distinct ports concurrently'
Check ([IO.File]::ReadAllText((Join-Path $copyFrom 'savedata\slot')) -eq "save`n") 'main profile save intact'
Remove-SosTestDirectory $tree -AllowSubdirectories
Write-Host "online instance tests: $checks checks, $failures failures"
exit ([int]($failures -gt 0))
