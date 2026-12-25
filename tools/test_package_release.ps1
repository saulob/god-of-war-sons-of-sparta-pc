# Headless check of how tools\package-release.ps1 fails: a copy of the real script runs in a temporary project with stand-ins for the test
# gate and the packager, so nothing is built or packaged. A failed gate must build no package, a failed packaging step must not leave
# anything that looks like a release in dist\, and a successful run must still write the packages, their checksums and the notes.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_test_links.ps1')
. (Join-Path $PSScriptRoot '_stage_zip.ps1')
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$failures = New-Object System.Collections.Generic.List[string]
function Check([bool]$Ok, [string]$Name) {
    if ($Ok) { Write-Host "  [ok]   $Name" -ForegroundColor Green }
    else { Write-Host "  [fail] $Name" -ForegroundColor Red; $failures.Add($Name) }
}

$temp = New-SosTestDirectory 'package_release'
$shell = (Get-Process -Id $PID).Path
$version = '9.8.7'
$stem = "SonsOfSpartaPC-v$version-windows-x64"
$zip = "$stem.zip"

function New-Project([string]$Name) {
    $project = Join-Path $temp $Name
    $tools = Join-Path $project 'tools'
    New-Item -ItemType Directory -Force -Path $tools, (Join-Path $project 'packaging') | Out-Null
    foreach ($file in '_common.ps1', '_evidence.ps1', '_stage_zip.ps1', 'package-release.ps1') { Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination $tools }
    Set-Content -LiteralPath (Join-Path $project 'CMakeLists.txt') -Value "project(sons_of_sparta_pc VERSION $version LANGUAGES C CXX)"
    Set-Content -LiteralPath (Join-Path $project 'packaging\release-notes.md') -Value "v@VERSION@ @WINDOWS_ASSET@ @WINDOWS_SHA256@ @WINDOWS_EXE_SHA256@ @UPDATER_EXE_SHA256@ @LINUX_ASSET@ @LINUX_SHA256@`n@VIRUSTOTAL_STATUS@`n@WINDOWS_VIRUSTOTAL@ @WINDOWS_EXE_VIRUSTOTAL@ @UPDATER_EXE_VIRUSTOTAL@ @LINUX_VIRUSTOTAL@`n[@RECOMPLAUNCHER_UPGRADE@]"
    Set-Content -LiteralPath (Join-Path $tools 'test.ps1') -Value 'Add-Content -LiteralPath (Join-Path $PSScriptRoot ''..\ran.txt'') -Value ''tests''; exit [int]$env:SOS_STUB_TESTS'
    Set-Content -LiteralPath (Join-Path $tools 'package.ps1') -Value @'
param([switch]$VerifyOnly, [string]$Target = '')
. (Join-Path $PSScriptRoot '_stage_zip.ps1')
$ran = Join-Path $PSScriptRoot '..\ran.txt'
if ($VerifyOnly) {
    Add-Content -LiteralPath $ran -Value ('verify:' + (Split-Path -Leaf $Target))
    if ($env:SOS_STUB_VERIFY -eq '1') { exit 1 }
    exit 0
}
Add-Content -LiteralPath $ran -Value 'package'
$dist = Join-Path $PSScriptRoot '..\dist'
New-Item -ItemType Directory -Force -Path $dist | Out-Null
$name = 'SonsOfSpartaPC-v9.8.7-windows-x64'
$stage = Join-Path $dist $name
if (Test-Path -LiteralPath $stage) { Add-Content -LiteralPath $ran -Value 'stale-stage-present' }
New-Item -ItemType Directory -Force -Path $stage, (Join-Path $dist "$name-symbols") | Out-Null
Set-Content -LiteralPath (Join-Path $stage 'README.txt') -Value 'readme'
if ($env:SOS_STUB_STAGE -ne '0') {
    Set-Content -LiteralPath (Join-Path $stage 'sons_of_sparta.exe') -Value 'game program'
    Set-Content -LiteralPath (Join-Path $stage 'trg-updater.exe') -Value 'updater program'
}
Set-Content -LiteralPath (Join-Path $dist "$name-symbols\sons_of_sparta.debug") -Value 'symbols'
[void](New-ReleaseZip $stage (Join-Path $dist "$name.zip") $name)
if ($env:SOS_STUB_PACKAGE -eq '1') { exit 1 }
$hash = (Get-FileHash -LiteralPath (Join-Path $dist "$name.zip") -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -LiteralPath (Join-Path $dist "$name.zip.sha256") -Value "$hash  $name.zip"
exit 0
'@
    return $project
}

function Invoke-Release([string]$Project, [int]$TestsExit, [int]$PackageExit, [string[]]$Arguments, [switch]$WithoutPrograms, [switch]$FailVerify) {
    $env:SOS_STUB_TESTS = "$TestsExit"
    $env:SOS_STUB_PACKAGE = "$PackageExit"
    if ($WithoutPrograms) { $env:SOS_STUB_STAGE = '0' }
    if ($FailVerify) { $env:SOS_STUB_VERIFY = '1' }
    $savedPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = (& $shell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $Project 'tools\package-release.ps1') @Arguments 2>&1 | Out-String)
        $code = $LASTEXITCODE
    } finally { $ErrorActionPreference = $savedPreference }
    Remove-Item Env:\SOS_STUB_TESTS, Env:\SOS_STUB_PACKAGE, Env:\SOS_STUB_STAGE, Env:\SOS_STUB_VERIFY -ErrorAction SilentlyContinue
    $ran = if (Test-Path -LiteralPath (Join-Path $Project 'ran.txt')) { @(Get-Content -LiteralPath (Join-Path $Project 'ran.txt')) } else { @() }
    return [pscustomobject]@{ Code = $code; Output = $output; Ran = $ran }
}

function Get-DistFiles([string]$Project) {
    $dist = Join-Path $Project 'dist'
    if (-not (Test-Path -LiteralPath $dist)) { return @() }
    return @(Get-ChildItem -LiteralPath $dist -Force | ForEach-Object { $_.Name })
}

try {
    Write-Step 'A failed test gate builds no package and leaves nothing in dist'
    $project = New-Project 'gate-fails'
    New-Item -ItemType Directory -Force -Path (Join-Path $project 'dist') | Out-Null
    foreach ($stale in $zip, "$zip.sha256", "release-notes-v$version.md") { Set-Content -LiteralPath (Join-Path $project "dist\$stale") -Value 'older run' }
    New-Item -ItemType Directory -Force -Path (Join-Path $project "dist\$stem"), (Join-Path $project "dist\$stem-symbols"), (Join-Path $project 'dist\steam-artwork') | Out-Null
    Set-Content -LiteralPath (Join-Path $project "dist\$stem\sons_of_sparta.exe") -Value 'older game program'
    Set-Content -LiteralPath (Join-Path $project 'dist\steam-artwork\capsule.png') -Value 'artwork'
    $run = Invoke-Release $project 1 0 @('-SkipLinux')
    Check ($run.Code -ne 0) 'the exit code is not zero'
    Check ($run.Ran -contains 'tests' -and $run.Ran -notcontains 'package') 'the packager is not started after the failed gate'
    Check ((@(Get-DistFiles $project) -join ',') -eq 'steam-artwork') "dist holds nothing but the unrelated artwork, an older run's stage and files gone ($((Get-DistFiles $project) -join ', '))"
    Check (Test-Path -LiteralPath (Join-Path $project 'dist\steam-artwork\capsule.png') -PathType Leaf) 'the unrelated steam-artwork folder is untouched'
    Check ($run.Output -match 'RELEASE NOT PREPARED' -and $run.Output -match 'No package is built') 'the run says the release was not prepared and why'

    Write-Step 'A packaging step that fails after writing files leaves nothing that looks like a release'
    $project = New-Project 'package-fails'
    $run = Invoke-Release $project 0 1 @('-SkipLinux')
    Check ($run.Code -ne 0) 'the exit code is not zero'
    Check ($run.Ran -contains 'package') 'the packager ran'
    Check (@(Get-DistFiles $project).Count -eq 0) "dist is empty ($((Get-DistFiles $project) -join ', '))"
    $quarantine = @(Get-ChildItem -LiteralPath (Join-Path $project 'build\package-failed') -Recurse -File -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
    Check ($quarantine -contains $zip) 'the partial package was moved to build\package-failed'
    Check ($quarantine -contains 'sons_of_sparta.exe' -and $quarantine -contains 'sons_of_sparta.debug') 'the partial stage and its symbols were moved too'
    Check ($run.Output -match 'build\\package-failed') 'the run says where the artifacts went'

    Write-Step 'The tests can be skipped and a failed package is still not left in dist'
    $project = New-Project 'skip-tests'
    $run = Invoke-Release $project 1 1 @('-SkipLinux', '-SkipTests')
    Check ($run.Code -ne 0 -and $run.Ran -notcontains 'tests' -and @(Get-DistFiles $project).Count -eq 0) 'with -SkipTests the failed package still leaves dist empty'

    Write-Step 'A successful run still writes the package, its checksum and the notes'
    $project = New-Project 'succeeds'
    New-Item -ItemType Directory -Force -Path (Join-Path $project "dist\$stem"), (Join-Path $project 'dist\steam-artwork') | Out-Null
    Set-Content -LiteralPath (Join-Path $project "dist\$stem\old.dll") -Value 'stale'
    Set-Content -LiteralPath (Join-Path $project 'dist\steam-artwork\capsule.png') -Value 'artwork'
    New-Item -ItemType Directory -Force -Path (Join-Path $project 'docs') | Out-Null
    $warningLine = '> **Windows users upgrading from older releases:** extract the ZIP over your installation'
    Set-Content -LiteralPath (Join-Path $project "docs\release-$version.md") -Value @('# Upgrade', $warningLine, 'Maintainer text')
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    $files = @(Get-DistFiles $project)
    Check ($run.Code -eq 0) 'the exit code is zero'
    Check ($files -contains $zip -and $files -contains "$zip.sha256" -and $files -contains "release-notes-v$version.md") "dist holds the package, its checksum and the notes ($($files -join ', '))"
    Check ($files -contains $stem -and (Test-Path -LiteralPath (Join-Path $project "dist\$stem") -PathType Container)) 'the staged Windows folder stays in dist after a successful run'
    Check ($run.Ran -notcontains 'stale-stage-present' -and -not (Test-Path -LiteralPath (Join-Path $project "dist\$stem\old.dll"))) 'the stage of an older run is removed before packaging'
    Check ($files -contains "$stem-symbols" -and @(Get-ChildItem -LiteralPath (Join-Path $project "dist\$stem") -Recurse -File | Where-Object { $_.Extension -eq '.debug' }).Count -eq 0) 'the symbols stay beside the stage, outside the player folder'
    Check (Test-Path -LiteralPath (Join-Path $project 'dist\steam-artwork\capsule.png') -PathType Leaf) 'the unrelated steam-artwork folder is preserved'
    Check ($run.Ran -contains "verify:$stem" -and $run.Ran -contains "verify:$zip") 'the retained stage and the ZIP are both verified with package.ps1 -VerifyOnly'
    $archive = [IO.Compression.ZipFile]::OpenRead((Join-Path $project "dist\$zip"))
    try { $entries = @($archive.Entries | ForEach-Object { $_.FullName }) } finally { $archive.Dispose() }
    Check (@($entries | Where-Object { -not $_.StartsWith("$stem/") -or $_ -match '\.debug$|-symbols' }).Count -eq 0 -and $entries -contains "$stem/sons_of_sparta.exe" -and $entries -contains "$stem/trg-updater.exe") 'the ZIP holds the stage programs under one folder and no symbols'
    Check (@(Compare-ReleaseStageWithZip (Join-Path $project "dist\$stem") (Join-Path $project "dist\$zip") $stem).Count -eq 0) 'the ZIP of the run matches the retained stage'
    $notes = Get-Content -LiteralPath (Join-Path $project "dist\release-notes-v$version.md") -Raw
    $recorded = ((Get-Content -LiteralPath (Join-Path $project "dist\$zip.sha256") -Raw).Trim() -split '\s+')[0]
    Check ($notes -match [regex]::Escape($recorded) -and $notes -match [regex]::Escape($version)) 'the notes carry the version and the checksum of the package'
    Check (-not (Test-Path -LiteralPath (Join-Path $project 'build\package-failed'))) 'nothing was moved out of dist'
    $stageDir = Join-Path $project "dist\$stem"
    $gameSha = (Get-FileHash -LiteralPath (Join-Path $stageDir 'sons_of_sparta.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
    $updaterSha = (Get-FileHash -LiteralPath (Join-Path $stageDir 'trg-updater.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
    Check ($notes -match [regex]::Escape($gameSha) -and $notes -match [regex]::Escape($updaterSha)) 'the notes carry the checksums of the game program and the updater'
    Check ($notes.Contains("[$warningLine]") -and $notes -notmatch 'Maintainer text' -and $notes -notmatch '@RECOMPLAUNCHER_UPGRADE@') 'the manual upgrade warning of docs\release-<version>.md is carried into the notes, and only that line'

    $scan = @(Get-Content -LiteralPath (Join-Path $project "dist\virustotal-v$version.json") -Raw | ConvertFrom-Json | ForEach-Object { $_ })
    $scanHashes = @($scan | ForEach-Object { $_.sha256 })
    Check ($scan.Count -eq 4 -and @($scan | Where-Object { $_.virustotal -ne 'PENDING' }).Count -eq 0) 'the scan list has the four files, all PENDING'
    Check ($scanHashes -contains $recorded -and $scanHashes -contains $gameSha -and $scanHashes -contains $updaterSha) 'the scan list carries the hashes of this run'
    $scanPaths = @($scan | ForEach-Object { $_.path })
    $expectedPaths = @("dist\$zip", "dist\$stem\sons_of_sparta.exe", "dist\$stem\trg-updater.exe", "dist\SonsOfSpartaPC-v$version-x86_64.AppImage")
    Check ((@($expectedPaths | Where-Object { $scanPaths -notcontains $_ }).Count -eq 0) -and $scanPaths.Count -eq 4) "the scan list points at the dist files ($($scanPaths -join ', '))"
    $scanText = Get-Content -LiteralPath (Join-Path $project "dist\virustotal-v$version.txt") -Raw
    Check (($scanPaths -join "`n") -notmatch 'build\\package' -and $scanText -notmatch 'build\\package' -and $notes -notmatch 'build\\package') 'no manifest or note points at build\package'
    Check (-not (Test-Path -LiteralPath (Join-Path $project 'dist\virustotal'))) 'no dist\virustotal folder is made'

    Write-Step 'The notes list the Android package and take their body from docs\RELEASE_NOTES_v<version>.md'
    $project = New-Project 'android'
    $apk = "SonsOfSpartaPC-v$version-android-arm64.apk"
    Add-Content -LiteralPath (Join-Path $project 'packaging\release-notes.md') -Value '@RELEASE_NOTES@ @ANDROID_ASSET@ @ANDROID_SHA256@ @ANDROID_VIRUSTOTAL@'
    New-Item -ItemType Directory -Force -Path (Join-Path $project 'docs'), (Join-Path $project 'dist') | Out-Null
    Set-Content -LiteralPath (Join-Path $project "docs\RELEASE_NOTES_v$version.md") -Value 'Body of the notes with $HOME kept'
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    Check ($run.Code -ne 0 -and -not $run.Ran -and $run.Output -match 'build-android\.ps1') 'without the APK the run stops before the test gate and names the build command'
    Set-Content -LiteralPath (Join-Path $project "dist\$apk") -Value 'apk'
    $apkSha = (Get-FileHash -LiteralPath (Join-Path $project "dist\$apk") -Algorithm SHA256).Hash.ToLowerInvariant()
    Set-Content -LiteralPath (Join-Path $project "dist\$apk.sha256") -Value "$apkSha  $apk"
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    $notes = Get-Content -LiteralPath (Join-Path $project "dist\release-notes-v$version.md") -Raw
    $scan = @(Get-Content -LiteralPath (Join-Path $project "dist\virustotal-v$version.json") -Raw | ConvertFrom-Json | ForEach-Object { $_ })
    Check ($run.Code -eq 0 -and $notes.Contains('Body of the notes with $HOME kept') -and $notes.Contains($apk) -and $notes.Contains($apkSha)) 'the notes carry their body, the APK and its checksum'
    Check ($scan.Count -eq 5 -and @($scan | Where-Object { $_.sha256 -eq $apkSha -and $_.path -eq "dist\$apk" }).Count -eq 1) 'the scan list carries the APK'
    Set-Content -LiteralPath (Join-Path $project "dist\$apk.sha256") -Value (('0' * 64) + "  $apk")
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    Check ($run.Code -ne 0 -and $run.Output -match 'SHA-256 mismatch' -and (Test-Path -LiteralPath (Join-Path $project "dist\$apk"))) 'a stale APK checksum fails the run and keeps the APK'
    Set-Content -LiteralPath (Join-Path $project "dist\$apk.sha256") -Value "$apkSha  $apk"
    New-Item -ItemType Directory -Force -Path (Join-Path $project 'src') | Out-Null
    Set-Content -LiteralPath (Join-Path $project 'src\changed.c') -Value 'int changed;'
    (Get-Item -LiteralPath (Join-Path $project 'src\changed.c')).LastWriteTimeUtc = (Get-Item -LiteralPath (Join-Path $project "dist\$apk")).LastWriteTimeUtc.AddMinutes(1)
    $ranBefore = $run.Ran.Count
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    Check ($run.Code -ne 0 -and $run.Ran.Count -eq $ranBefore -and $run.Output -match 'older than src\\changed\.c') 'an APK older than a source file stops the run before the test gate'
    (Get-Item -LiteralPath (Join-Path $project 'src\changed.c')).LastWriteTimeUtc = (Get-Item -LiteralPath (Join-Path $project "dist\$apk")).LastWriteTimeUtc.AddMinutes(-1)
    New-Item -ItemType Directory -Force -Path (Join-Path $project 'android') | Out-Null
    $notices = Join-Path $project 'android\THIRD_PARTY_NOTICES.md'
    Set-Content -LiteralPath $notices -Value 'notices'
    (Get-Item -LiteralPath $notices).LastWriteTimeUtc = (Get-Item -LiteralPath (Join-Path $project "dist\$apk")).LastWriteTimeUtc.AddMinutes(1)
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    Check ($run.Code -ne 0 -and $run.Ran.Count -eq $ranBefore -and $run.Output -match 'older than android\\THIRD_PARTY_NOTICES\.md') 'an APK older than the notices it packages stops the run'

    Write-Step 'The release notes'
    $template = Get-Content -LiteralPath (Join-Path $root 'packaging\release-notes.md') -Raw -Encoding UTF8
    $released = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw), 'project\(sons_of_sparta_pc VERSION (\d+\.\d+\.\d+)').Groups[1].Value
    $body = Get-Content -LiteralPath (Join-Path $root "docs\RELEASE_NOTES_v$released.md") -Raw -Encoding UTF8
    Check ($template.StartsWith('@RELEASE_NOTES@')) 'the template starts with the notes of this version'
    $composed = $template.Replace('@RELEASE_NOTES@', $body)
    function Get-Section([string]$Title) { return [regex]::Match($composed, '(?ms)^## ' + [regex]::Escape($Title) + '\r?\n(.*?)(?=^## |\z)').Groups[1].Value }
    Check ($body.StartsWith("# God of War: Sons of Sparta PC v$released - Stability and Crash Fixes")) 'the title is the port name, the version and the headline'
    Check ($body -match 'unofficial PC port' -and $body -match 'not affiliated with or endorsed by Sony Interactive Entertainment, Santa Monica Studio') 'it calls the port unofficial and names who it is not affiliated with'
    Check ($released -ne '' -and $composed -notmatch '(?i)first release|first PC release|\bofficial\b') 'nothing is called official and nothing reads as the first release of the port'
    Check ($body -match '\*\*No game files are included\.\*\*' -and $body -match 'CUSA57767` USA \*\*1\.00\*\*' -and $body -match 'CUSA57767` USA \*\*1\.01\*\*') 'the no-game-files notice names both supported builds'
    $sections = @([regex]::Matches($composed, '(?m)^## (.+)$') | ForEach-Object { $_.Groups[1].Value.Trim() })
    Check (($sections -join '|') -eq 'Stability and crash fixes|Android|Bug fixes and diagnostics|Supported platforms|Known limitations|Validation|Installation and downloads|VirusTotal|Credits') "the sections are in order ($($sections -join ', '))"
    Check ($template.Contains('@RECOMPLAUNCHER_UPGRADE@')) 'the notes take the manual upgrade warning from the release run'

    $android = Get-Section 'Android'
    $limitations = Get-Section 'Known limitations'
    Check ($android -match 'automated tests only' -and $android -match 'awaiting confirmation on the devices where it was reported' -and $android -match 'Do not uninstall' -and $limitations -match 'one phone, a Motorola Edge 30 running Android 14' -and $body -match '4 KiB') 'the Android freeze awaits its devices, with the tested phone, the page size and the save warning'
    $highlights = $composed.Substring(0, [Math]::Max(0, $composed.IndexOf('## Supported platforms')))
    Check ($body -match 'contains \*\*fixes only\*\*' -and $highlights -match '## Stability and crash fixes' -and $highlights -notmatch '(?i)leaderboard|troph|remote play|recomplauncher|language selector|loading indicator|first official') 'only fixes are announced, and no feature of a previous release as new'
    $graphics = Get-Section 'Stability and crash fixes'
    Check ($graphics -match 'SOS-B8SL6N' -and $graphics -match 'awaiting player confirmation' -and "$graphics$android" -notmatch '(?i)\bfixed\b|\bsolved\b' -and $limitations -match 'Intel Gen9 fixes\*\* of v0\.3\.0 still need confirmation') 'the crash and freeze changes are described without claiming a fix, and Intel Gen9 stays unconfirmed'
    $reports = Get-Section 'Bug fixes and diagnostics'
    function Get-ReportRow([string]$Id) { return [regex]::Match($reports, '(?m)^\| [^|]*' + [regex]::Escape($Id) + '[^|]*\|.*$').Value }
    $issues = 'https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/'
    $reportLinks = @([regex]::Matches($composed, '\[SOS-[A-Z0-9]+\]\(([^)]+)\)') | ForEach-Object { $_.Groups[1].Value })
    Check ($reportLinks.Count -gt 0 -and @($reportLinks | Where-Object { $_ -notmatch ('^' + [regex]::Escape($issues) + '\d+#issuecomment-\d+$') }).Count -eq 0 -and $composed -notmatch '(?i)workers\.dev|/admin\b|[?&](token|key)=') 'a linked Bug Report points at a public issue comment and no private address is given'
    Check (@('SOS-B8SL6N', 'SOS-SYM9S8', 'SOS-CAKPCQ', 'SOS-T4JUYZ', 'SOS-LFGPUV', 'SOS-L2MHVS', 'SOS-8RNBA6', 'SOS-76NZYH' | Where-Object { -not $composed.Contains($_) }).Count -eq 0) 'the Bug Report IDs are kept'
    $issueLinks = @([regex]::Matches($composed, '\[#(\d+)\]\(([^)]+)\)'))
    Check (@($issueLinks | Where-Object { $_.Groups[2].Value -ne "$issues$($_.Groups[1].Value)" }).Count -eq 0 -and @('2', '3', '4', '9', '10', '13' | Where-Object { @($issueLinks | ForEach-Object { $_.Groups[1].Value }) -notcontains $_ }).Count -eq 0) 'every issue link matches its number and the open issues are linked'
    Check (@('SOS-B8SL6N', 'Android freeze report' | Where-Object { (Get-ReportRow $_) -notmatch 'awaiting player confirmation' }).Count -eq 0) 'the candidate fixes await player confirmation'
    $open = [regex]::Match($reports, '(?m)^These reports have no new change in this version and stay open: .*$').Value
    Check (@('SOS-SYM9S8', 'SOS-CAKPCQ', 'SOS-T4JUYZ', 'SOS-LFGPUV', 'SOS-L2MHVS', 'issues/2)', 'issues/4)', 'issues/9)', 'issues/10)', 'issues/13)' | Where-Object { -not $open.Contains($_) }).Count -eq 0) 'what has no change in this version says so'
    Check ((Get-Section 'Supported platforms') -match 'the online protocol did not change, so v0\.3\.0 and v0\.3\.1 can play together') 'it states which port versions play together'
    Check ($limitations -match 'Mali GPUs are unproven' -and $limitations -match 'two instances on one Windows PC and the 1\.01 build' -and $limitations -match 'not validated by playing' -and $limitations -match 'issues/3\)' -and $limitations -match 'need confirmation on real hardware' -and $limitations -match 'more graphics memory') 'the limitations keep Android, online, Intel, DLSS and the memory of high resolutions'

    $validation = Get-Section 'Validation'
    $pending = $validation -match '(?m)^Validation: PENDING\s*$'
    $groups = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $root 'tools\test.ps1') -Raw), "(?m)^    @\{ Name = '")).Count
    if ($pending) {
        Check ($validation -match 'Do not publish these notes while this line says PENDING' -and $validation -notmatch '\bPASS=\d|\bFAIL=\d|\d+ groups\b|passed in the full run|zero compiler warnings' -and ([regex]::Matches($validation, ': PENDING\s*$', 'Multiline')).Count -ge 5) 'the validation is pending and states no result of a run that has not happened'
    } else {
        Check ($validation.Contains("**$groups/$groups** test groups passed") -and $validation -match 'Windows x64\*\* package validated' -and $validation -match 'Linux x86_64\*\* AppImage validated' -and $validation -match 'Android ARM64\*\* release APK signed and validated' -and $validation -notmatch 'PENDING' -and $validation -match 'tested by hand') "the recorded validation names the $groups release gate groups and the three packages, and leaves play to hand testing"
    }
    $scan = Get-Section 'VirusTotal'
    Check ($scan.Trim() -ceq "- Windows ZIP: @WINDOWS_VIRUSTOTAL@`n- Linux AppImage: @LINUX_VIRUSTOTAL@`n- Android APK: @ANDROID_VIRUSTOTAL@") 'the VirusTotal section is the Windows ZIP, Linux AppImage and Android APK scans and nothing else'
    Check ([regex]::Matches($composed, '@[A-Z_]*VIRUSTOTAL[A-Z_]*@').Count -eq 3 -and $composed -notmatch '(?i)virustotal\.com|checked with VirusTotal' -and $validation -and $composed.Replace($validation, '') -notmatch 'PENDING') 'no other scan is asked for and the scan URLs come from the release run, never from the sources'
    $sha = [regex]::Match($composed, '(?ms)^### SHA-256\r?\n(.*?)(?=^## |\z)').Groups[1].Value
    Check (@(@(@('@WINDOWS_ASSET@', 'WINDOWS'), @('@LINUX_ASSET@', 'LINUX'), @('@ANDROID_ASSET@', 'ANDROID'), @('sons_of_sparta.exe', 'WINDOWS_EXE'), @('trg-updater.exe', 'UPDATER_EXE')) | Where-Object { -not $sha.Contains("| ``$($_[0])`` | ``@$($_[1])_SHA256@`` |") }).Count -eq 0 -and $sha.Contains('<sha256> <file name>')) 'the SHA-256 table pairs the five files with their hashes and explains the .sha256 format'
    $downloads = Get-Section 'Installation and downloads'
    $base = 'https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/'
    Check (@('@WINDOWS_ASSET@', '@LINUX_ASSET@', '@ANDROID_ASSET@' | Where-Object { -not ($downloads.Contains("($base$_)") -and $downloads.Contains("($base$_.sha256)")) }).Count -eq 0 -and $downloads.Contains('**sons_of_sparta.exe**')) 'the downloads point at this repository and version'
    Check ($composed -notmatch '(?i)\b\d+\s+(malicious|suspicious|detections?|engines?)\b|no detections|virus.free|malware.free|100% safe|guaranteed|\bclean\b') 'it gives no detection count and no safety claim'
    Check ($composed -notmatch '(?i)dragon|DragonsCrown') 'nothing in it names another port'
    $retired = '(?i)each PC runs its own game|no picture or sound is streamed|host-authoritative|state synchroni[sz]ation'
    Check ($composed -notmatch $retired -and $composed -notmatch '(?i)campaign[^.\r\n]*(local|online) co-?op(?! only)') 'the notes do not describe the retired online play and announce no co-op in the campaign'
    foreach ($name in 'RELEASE_NOTES', 'VERSION', 'RECOMPLAUNCHER_UPGRADE', 'WINDOWS_ASSET', 'WINDOWS_SHA256', 'WINDOWS_EXE_SHA256', 'UPDATER_EXE_SHA256', 'LINUX_ASSET', 'LINUX_SHA256', 'ANDROID_ASSET', 'ANDROID_SHA256', 'WINDOWS_VIRUSTOTAL', 'LINUX_VIRUSTOTAL') {
        Check ($template.Contains("@$name@")) "it takes @$name@ from the release run"
    }
    $upgradeDoc = Join-Path $root "docs\release-$released.md"
    Check ((Test-Path -LiteralPath $upgradeDoc -PathType Leaf) -and @(Get-Content -LiteralPath $upgradeDoc -Encoding UTF8 | Where-Object { $_.StartsWith('> **Windows users upgrading') }).Count -eq 1) "docs\release-$released.md holds the single manual upgrade warning the notes carry"

    Write-Step 'The README'
    $readme = Get-Content -LiteralPath (Join-Path $root 'README.md') -Raw -Encoding UTF8
    foreach ($badge in 'https://img.shields.io/github/v/release/saulob/god-of-war-sons-of-sparta-pc?', 'https://img.shields.io/github/downloads/saulob/god-of-war-sons-of-sparta-pc/total?', 'platforms-Windows%20%7C%20Linux%20%7C%20Steam%20Deck%20%7C%20Android') {
        Check ($readme.Contains($badge)) "the README has the badge $badge"
    }
    Check ($readme -notmatch '(?i)dragons-crown-pro-pc|DragonsCrownProPC|OpenCrown|Boss Battle|dragons_crown') 'the README links no other port and copies none of its features'
    Check ($readme.Contains('<a href="https://github.com/sponsors/saulob" target="_blank"><img src="https://img.shields.io/badge/GitHub%20Sponsors-Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white" alt="GitHub Sponsors"></a>')) 'the README has the GitHub Sponsors button'
    Check ($readme -match 'CUSA57767' -and $readme -match '1\.00' -and $readme -match '1\.01' -and $readme -match '\*\*The game itself is not included\*\*') 'the README names the supported builds and says the game is not included'
    Check ($readme -match '30, 60 \(Original, default\), 90, 120, 144, 165, 240 or Unlimited' -and $readme -match '21:9' -and $readme -match '32:9' -and $readme -match 'Kratos and Deimos') 'the README states the frame rates, True Ultrawide and The Pit co-op'
    $sectionNames = @([regex]::Matches($readme, '(?m)^## (.+)$') | ForEach-Object { $_.Groups[1].Value.Trim() })
    Check ($sectionNames.IndexOf("What's new in v$released") -eq 0 -and $sectionNames.IndexOf('Features') -eq 1 -and $sectionNames.IndexOf('Online play') -eq 2 -and $sectionNames.IndexOf('Leaderboards and statistics') -eq 3) "the README opens with what is new in v$released, the features, Online play and the leaderboards ($($sectionNames[0..3] -join ', '))"
    $new = [regex]::Match($readme, '(?ms)^## What''s new in v' + [regex]::Escape($released) + '\r?\n(.*?)(?=^## |\z)').Groups[1].Value
    $newItems = @('High resolutions', 'Android stability', 'Waits inside the game', 'Bug Reports')
    Check (@($newItems | Where-Object { -not $new.Contains("- **$_**") }).Count -eq 0 -and $new -match 'Motorola Edge 30' -and $new -match 'contains \*\*fixes only\*\*' -and $new -match 'Not yet confirmed on the devices of the reports' -and $new -match 'awaiting player confirmation' -and $new -notmatch '(?i)leaderboard|troph|remote play|recomplauncher') 'the README lists the fixes of this version with what is unconfirmed, and repeats no feature of a previous release as new'
    $featureTitles = @([regex]::Matches($readme, '(?m)^### (Online and community|Gameplay|Graphics and display|Controllers|Launcher and platforms)\s*$') | ForEach-Object { $_.Groups[1].Value })
    Check ($featureTitles.Count -eq 5) 'the features are grouped under online and community, gameplay, graphics, controllers and the launcher'
    $online = [regex]::Match($readme, '(?ms)^## Online play\r?\n(.*?)(?=^## |\z)').Groups[1].Value -replace '\s+', ' '
    Check ($online -match 'Exclusive Online Co-op in The Pit of Agonies' -and $online -match 'original game offers local co-op' -and $online -match 'integrated Remote Play' -and $online -match "host's PC runs the only copy of the game" -and $online -match 'guest receives' -and $online -match 'story campaign is single-player') 'the README explains local co-op, the integrated Remote Play and the exclusivity to The Pit'
    Check ($online -match 'Kratos' -and $online -match 'Deimos' -and $online -match 'friend codes' -and $online -match 'Invite Friend' -and $online -match 'Connection test' -and $online -match 'Disconnect' -and $online -match 'SESSION ENDED' -and $online -match 'HOST DISCONNECTED') 'it explains the characters, friends, invitations, the connection test and how a session is left or ends'
    Check ($online -match 'direct UDP' -and $online -match 'AES-256-GCM' -and $online -match 'there is no relayed play' -and $online -match 'H\.264' -and $online -match 'Remote control of the second player') 'it explains the encrypted peer-to-peer stream and the remote second controller'
    Check ($online -match "The guest's saves are protected" -and $online -match 'Cheats are disabled while Online play is On' -and $online -match '\(docs/ONLINE\.md\)') 'it states the guest save protection, the cheat lock and links the online documentation'
    Check ($online -match 'two instances on one Windows PC with the 1\.01 build' -and $online -match 'a Windows PC with an Android phone, both on 1\.00 and with 1\.00 on the phone and 1\.01 on the PC' -and $online -match 'Other mixes of 1\.00 and 1\.01 have passed automated tests only' -and $online -match 'two separate PCs, Linux and Steam Deck has \*\*not\*\* been validated') 'it states what was validated and what was not'
    $boardsReadme = [regex]::Match($readme, '(?ms)^## Leaderboards and statistics\r?\n(.*?)(?=^## |\z)').Groups[1].Value -replace '\s+', ' '
    Check ($boardsReadme -match 'Players' -and $boardsReadme -match 'My Records' -and $boardsReadme -match 'Participation is optional' -and $boardsReadme -match 'never cleared' -and $boardsReadme -match 'not anti-cheat') 'the README documents the leaderboards, optional participation and the integrity rules'
    Check ($readme -notmatch '(?i)starting with the next release|pending confirmation after submission' -and $readme -notmatch $retired) 'the README has no obsolete next-release wording and no retired online play'
    Check ($readme -match 'Windows users of any earlier release must install v' -and $readme -match 'recomplauncher\.json') 'the README explains the manual Windows upgrade and the RecompLauncher manifest'
    $packaged = (Get-Content -LiteralPath (Join-Path $root 'packaging\README.txt') -Raw -Encoding UTF8) -replace '\s+', ' '
    Check ($packaged -match 'Online co-op via Remote Play' -and $packaged -match 'Linux and Steam Deck are not validated' -and $packaged -match 'Worldwide Leaderboards' -and $packaged -notmatch $retired -and $packaged -notmatch '(?i)starting with the next release') 'the packaged README announces it with the same limits'
    Check ((Get-Content -LiteralPath (Join-Path $root 'docs\ONLINE.md') -Raw -Encoding UTF8) -notmatch '(?i)starting with the next release') 'the online documentation has no obsolete next-release wording'
    foreach ($link in [regex]::Matches($readme, '\]\((?!https?://|#)([^)#]+)') | ForEach-Object { $_.Groups[1].Value }) {
        Check (Test-Path -LiteralPath (Join-Path $root $link)) "the README link $link exists"
    }
    foreach ($image in [regex]::Matches($readme, 'src="(?!https?://)([^"]+)"') | ForEach-Object { $_.Groups[1].Value }) {
        Check (Test-Path -LiteralPath (Join-Path $root $image) -PathType Leaf) "the README image $image exists"
    }

    Write-Step 'Release notes for packages already in dist (-NotesOnly)'
    $project = New-Project 'notes-only'
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    $dist = Join-Path $project 'dist'
    $appImage = "SonsOfSpartaPC-v$version-x86_64.AppImage"
    Set-Content -LiteralPath (Join-Path $dist $appImage) -Value 'appimage'
    $appSha = (Get-FileHash -LiteralPath (Join-Path $dist $appImage) -Algorithm SHA256).Hash.ToLowerInvariant()
    Set-Content -LiteralPath (Join-Path $dist "$appImage.sha256") -Value "$appSha  $appImage"
    Check ($run.Code -eq 0) 'a full run prepared the fixture'
    $fresh = Get-Content -LiteralPath (Join-Path $dist "release-notes-v$version.md") -Raw
    Check ($fresh -match 'VirusTotal: PENDING' -and $fresh -notmatch 'checked with VirusTotal before publication' -and $fresh -notmatch '\[VirusTotal\]\(') 'a full run writes PENDING notes and links no scan'
    $paths = [ordered]@{
        "dist\$zip" = (Join-Path $dist $zip)
        "dist\$stem\sons_of_sparta.exe" = (Join-Path $dist "$stem\sons_of_sparta.exe")
        "dist\$stem\trg-updater.exe" = (Join-Path $dist "$stem\trg-updater.exe")
        "dist\$appImage" = (Join-Path $dist $appImage)
    }
    $before = @{}
    foreach ($key in $paths.Keys) { $item = Get-Item -LiteralPath $paths[$key]; $before[$key] = "$((Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash.ToLowerInvariant())|$($item.LastWriteTimeUtc.Ticks)" }
    function Write-Scans([hashtable]$Urls) {
        $entries = @(foreach ($key in $paths.Keys) { [ordered]@{ path = $key; sha256 = $before[$key].Split('|')[0]; virustotal = $(if ($Urls.ContainsKey($key)) { $Urls[$key] } else { 'PENDING' }) } })
        [IO.File]::WriteAllText((Join-Path $dist "virustotal-v$version.json"), (ConvertTo-Json -InputObject $entries -Depth 3))
    }
    function Get-Scans { return @(Get-Content -LiteralPath (Join-Path $dist "virustotal-v$version.json") -Raw | ConvertFrom-Json | ForEach-Object { $_ }) }
    $urls = @{}
    foreach ($key in $paths.Keys) { $urls[$key] = 'https://www.virustotal.com/gui/file/' + $before[$key].Split('|')[0] + $(if ($key -like '*trg-updater.exe') { '' } else { '?nocache=1' }) }

    Write-Scans $urls
    $ranBefore = @(Get-Content -LiteralPath (Join-Path $project 'ran.txt')).Count
    $run = Invoke-Release $project 0 0 @('-NotesOnly')
    $notes = Get-Content -LiteralPath (Join-Path $dist "release-notes-v$version.md") -Raw
    Check ($run.Code -eq 0 -and $run.Ran.Count -eq $ranBefore) "with four valid scans -NotesOnly succeeds and runs no test or packager ($($run.Output.Trim().Split("`n")[-1]))"
    Check ($notes -match "The exact final v$version release artifacts and executables were checked with VirusTotal before publication" -and $notes -match 'not an absolute guarantee of safety' -and $notes -notmatch 'PENDING') 'the notes say the exact files were checked, with the caveat, and nothing is PENDING'
    Check (@($urls.Values | Where-Object { -not $notes.Contains("[VirusTotal]($_)") }).Count -eq 0) 'each row links its own scan'
    $text = Get-Content -LiteralPath (Join-Path $dist "virustotal-v$version.txt") -Raw
    Check (@(Get-Scans | Where-Object { $_.virustotal -ne $urls[$_.path] }).Count -eq 0 -and @($urls.Values | Where-Object { -not $text.Contains($_) }).Count -eq 0) 'the JSON and TXT keep the four scan URLs'
    $after = @{}
    foreach ($key in $paths.Keys) { $item = Get-Item -LiteralPath $paths[$key]; $after[$key] = "$((Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash.ToLowerInvariant())|$($item.LastWriteTimeUtc.Ticks)" }
    Check (@($paths.Keys | Where-Object { $before[$_] -ne $after[$_] }).Count -eq 0) 'no package or program was touched'

    $partial = @{} + $urls
    $partial["dist\$stem\trg-updater.exe"] = 'https://www.virustotal.com/gui/file/' + ('0' * 64)
    $partial["dist\$appImage"] = 'https://example.com/gui/file/' + $appSha
    Write-Scans $partial
    $run = Invoke-Release $project 0 0 @('-NotesOnly')
    $notes = Get-Content -LiteralPath (Join-Path $dist "release-notes-v$version.md") -Raw
    $scans = @(Get-Scans)
    Check ($run.Code -eq 0 -and $notes -match 'VirusTotal: PENDING' -and $notes -notmatch 'checked with VirusTotal before publication') 'a scan of another hash or another site keeps the notes PENDING'
    Check (@($scans | Where-Object { $_.path -like '*trg-updater.exe' -or $_.path -like '*.AppImage' } | Where-Object { $_.virustotal -ne 'PENDING' }).Count -eq 0 -and @($scans | Where-Object { $_.virustotal -eq $urls[$_.path] }).Count -eq 2) 'only the two scans of the exact files are kept'

    Write-Scans $urls
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    $notes = Get-Content -LiteralPath (Join-Path $dist "release-notes-v$version.md") -Raw
    Check ($run.Code -eq 0 -and $notes -match 'VirusTotal: PENDING' -and @(Get-Scans | Where-Object { $_.virustotal -ne 'PENDING' }).Count -eq 0) 'a new full run starts PENDING again, whatever an older manifest said'

    Write-Scans $urls
    $run = Invoke-Release $project 0 0 @('-NotesOnly')
    Set-Content -LiteralPath (Join-Path $dist "$appImage.sha256") -Value (('0' * 64) + "  $appImage")
    $notesBefore = Get-Content -LiteralPath (Join-Path $dist "release-notes-v$version.md") -Raw
    $run = Invoke-Release $project 0 0 @('-NotesOnly')
    Check ($run.Code -ne 0 -and $run.Output -match 'Nothing in dist was changed' -and (Test-Path -LiteralPath (Join-Path $dist $appImage)) -and (Test-Path -LiteralPath (Join-Path $dist $stem)) -and (Get-Content -LiteralPath (Join-Path $dist "release-notes-v$version.md") -Raw) -eq $notesBefore) 'a checksum mismatch fails -NotesOnly without moving or rewriting anything'
    Set-Content -LiteralPath (Join-Path $dist "$appImage.sha256") -Value "$appSha  $appImage"
    Add-Content -LiteralPath (Join-Path $dist "$stem\trg-updater.exe") -Value 'changed after the ZIP'
    $run = Invoke-Release $project 0 0 @('-NotesOnly')
    Check ($run.Code -ne 0 -and $run.Output -match 'no longer matches' -and (Test-Path -LiteralPath (Join-Path $dist $zip)) -and (Get-Content -LiteralPath (Join-Path $dist "release-notes-v$version.md") -Raw) -eq $notesBefore) 'a stage that no longer matches the ZIP fails -NotesOnly without moving or rewriting anything'

    Write-Step 'The published notes and manifests carry only the scans the real template asks for'
    $project = New-Project 'published'
    $dist = Join-Path $project 'dist'
    New-Item -ItemType Directory -Force -Path $dist, (Join-Path $project 'docs') | Out-Null
    Copy-Item -LiteralPath (Join-Path $root 'packaging\release-notes.md') -Destination (Join-Path $project 'packaging\release-notes.md') -Force
    Set-Content -LiteralPath (Join-Path $project "docs\RELEASE_NOTES_v$version.md") -Value 'Body'
    foreach ($asset in $apk, $appImage) {
        Set-Content -LiteralPath (Join-Path $dist $asset) -Value $asset
        Set-Content -LiteralPath (Join-Path $dist "$asset.sha256") -Value "$((Get-FileHash -LiteralPath (Join-Path $dist $asset) -Algorithm SHA256).Hash.ToLowerInvariant())  $asset"
    }
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    $scans = @(Get-Scans)
    $published = @("dist\$zip", "dist\$appImage", "dist\$apk")
    Check ($run.Code -eq 0 -and (@($scans.path) -join '|') -eq ($published -join '|') -and @($scans | Where-Object { $_.virustotal -ne 'PENDING' }).Count -eq 0) "a full run lists the ZIP, the AppImage and the APK, all PENDING ($($run.Output.Trim().Split("`n")[-1]))"
    foreach ($scan in $scans) { $scan.virustotal = "https://www.virustotal.com/gui/file/$($scan.sha256)?nocache=1" }
    [IO.File]::WriteAllText((Join-Path $dist "virustotal-v$version.json"), (ConvertTo-Json -InputObject $scans -Depth 3))
    $run = Invoke-Release $project 0 0 @('-NotesOnly')
    $notes = Get-Content -LiteralPath (Join-Path $dist "release-notes-v$version.md") -Raw
    $recordedScans = @(Get-Scans)
    $links = @([regex]::Matches($notes, 'https://www\.virustotal\.com/[^)\s]+') | ForEach-Object { $_.Value })
    Check ($run.Code -eq 0 -and $links.Count -eq 3 -and ($links -join '|') -eq (@($scans.virustotal) -join '|') -and $notes -notmatch 'PENDING') 'the notes link exactly the three scans and hold no PENDING'
    $text = @(Get-Content -LiteralPath (Join-Path $dist "virustotal-v$version.txt"))
    Check ($recordedScans.Count -eq 3 -and $text.Count -eq 3 -and @($recordedScans | Where-Object { $_.virustotal -eq 'PENDING' }).Count -eq 0 -and ($text -join "`n") -notmatch 'PENDING|\.exe') 'the JSON and TXT hold the three scans and nothing else'

    Write-Step 'A staged program that is missing is a failure and leaves dist empty'
    $project = New-Project 'no-programs'
    $run = Invoke-Release $project 0 0 @('-SkipLinux') -WithoutPrograms
    Check ($run.Code -ne 0 -and @(Get-DistFiles $project).Count -eq 0 -and $run.Output -match 'staged Windows folder has no') 'the release is not prepared and dist is empty'

    Write-Step 'A checksum that does not match the package is a failure'
    $project = New-Project 'bad-checksum'
    Set-Content -LiteralPath (Join-Path $project 'tools\package.ps1') -Value @'
param([switch]$VerifyOnly, [string]$Target = '')
$dist = Join-Path $PSScriptRoot '..\dist'
New-Item -ItemType Directory -Force -Path $dist | Out-Null
$name = 'SonsOfSpartaPC-v9.8.7-windows-x64'
New-Item -ItemType Directory -Force -Path (Join-Path $dist $name) | Out-Null
Set-Content -LiteralPath (Join-Path $dist "$name\sons_of_sparta.exe") -Value 'game program'
Set-Content -LiteralPath (Join-Path $dist "$name\trg-updater.exe") -Value 'updater program'
Set-Content -LiteralPath (Join-Path $dist "$name.zip") -Value 'zip'
Set-Content -LiteralPath (Join-Path $dist "$name.zip.sha256") -Value ('0' * 64 + "  $name.zip")
exit 0
'@
    $run = Invoke-Release $project 0 0 @('-SkipLinux')
    Check ($run.Code -ne 0 -and @(Get-DistFiles $project).Count -eq 0) 'the release is not prepared and dist is empty, the stage included'

    Write-Step 'A stage that fails -VerifyOnly is not a candidate'
    $project = New-Project 'verify-fails'
    $run = Invoke-Release $project 0 0 @('-SkipLinux') -FailVerify
    $quarantine = @(Get-ChildItem -LiteralPath (Join-Path $project 'build\package-failed') -Recurse -File -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
    Check ($run.Code -ne 0 -and @(Get-DistFiles $project).Count -eq 0 -and $quarantine -contains 'sons_of_sparta.exe') 'the release is not prepared and the stage is out of dist'
    Check (-not (Test-Path -LiteralPath (Join-Path $project 'dist\release-notes-v9.8.7.md'))) 'no notes are written for it'

    Write-Step 'The ZIP is checked against the stage it was made from'
    $fixture = Join-Path $temp 'zip-fixture'
    $fixtureStage = Join-Path $fixture $stem
    New-Item -ItemType Directory -Force -Path (Join-Path $fixtureStage 'assets\launcher'), (Join-Path $fixtureStage 'licenses') | Out-Null
    Set-Content -LiteralPath (Join-Path $fixtureStage 'sons_of_sparta.exe') -Value 'game program'
    Set-Content -LiteralPath (Join-Path $fixtureStage 'trg-updater.exe') -Value 'updater program'
    Set-Content -LiteralPath (Join-Path $fixtureStage 'assets\launcher\header-art.png') -Value 'image'
    Set-Content -LiteralPath (Join-Path $fixtureStage 'licenses\THIRD-PARTY-LICENSES.txt') -Value 'licenses'
    $fixtureZip = Join-Path $fixture "$stem.zip"
    $count = New-ReleaseZip $fixtureStage $fixtureZip $stem
    Check ($count -eq 4) 'the ZIP is made from every file of the stage'
    Check (@(Compare-ReleaseStageWithZip $fixtureStage $fixtureZip $stem).Count -eq 0) 'the ZIP and the stage match: names, count, sizes and contents'
    Set-Content -LiteralPath (Join-Path $fixtureStage 'trg-updater.exe') -Value 'updater PROGRAM'
    Check (@(Compare-ReleaseStageWithZip $fixtureStage $fixtureZip $stem) -join ';' -match 'content differs: trg-updater.exe') 'a changed file of the same size is found'
    Set-Content -LiteralPath (Join-Path $fixtureStage 'trg-updater.exe') -Value 'updater program'
    Set-Content -LiteralPath (Join-Path $fixtureStage 'extra.dll') -Value 'late'
    Check (@(Compare-ReleaseStageWithZip $fixtureStage $fixtureZip $stem) -join ';' -match 'missing from the ZIP: extra.dll') 'a file added to the stage after the ZIP is found'
    Remove-Item -LiteralPath (Join-Path $fixtureStage 'extra.dll')
    Remove-Item -LiteralPath (Join-Path $fixtureStage 'licenses\THIRD-PARTY-LICENSES.txt')
    Check (@(Compare-ReleaseStageWithZip $fixtureStage $fixtureZip $stem) -join ';' -match 'not in the stage: licenses/THIRD-PARTY-LICENSES.txt') 'a file missing from the stage is found'
    Set-Content -LiteralPath (Join-Path $fixtureStage 'licenses\THIRD-PARTY-LICENSES.txt') -Value 'licenses'
    $withoutFolder = Join-Path $fixture 'wrong-folder.zip'
    $wrong = [IO.Compression.ZipFile]::Open($withoutFolder, [IO.Compression.ZipArchiveMode]::Create)
    try { [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($wrong, (Join-Path $fixtureStage 'sons_of_sparta.exe'), 'sons_of_sparta.exe') } finally { $wrong.Dispose() }
    Check (@(Compare-ReleaseStageWithZip $fixtureStage $withoutFolder $stem).Count -gt 0) 'a ZIP without the wrapper folder is refused'

    Write-Step 'Only release candidates directly inside dist are removed'
    $dist = Join-Path $temp 'guard\dist'
    New-Item -ItemType Directory -Force -Path (Join-Path $dist $stem), (Join-Path $dist 'steam-artwork'), (Join-Path $temp 'guard\outside') | Out-Null
    Set-Content -LiteralPath (Join-Path $dist 'steam-artwork\capsule.png') -Value 'artwork'
    Set-Content -LiteralPath (Join-Path $temp "guard\outside\$stem") -Value 'not in dist'
    $refused = @{}
    foreach ($candidate in @{ root = $dist; parent = (Join-Path $dist '..'); artwork = (Join-Path $dist 'steam-artwork'); outside = (Join-Path $temp "guard\outside\$stem");
            nested = (Join-Path $dist "$stem\assets"); empty = ''; drive = ([IO.Path]::GetPathRoot($temp)); otherName = (Join-Path $dist 'SonsOfSpartaPC-windows-x64'); otherVersion = (Join-Path $dist 'SonsOfSpartaPC-v1.0.0-windows-x64') }.GetEnumerator()) {
        try { Remove-ReleaseCandidate $dist $candidate.Value $stem; $refused[$candidate.Key] = $false } catch { $refused[$candidate.Key] = $true }
    }
    Check (@($refused.Values | Where-Object { -not $_ }).Count -eq 0) "dist, its parent, the artwork, a path outside, a nested path, an empty path, a drive root and another name are refused ($(($refused.GetEnumerator() | Where-Object { -not $_.Value } | ForEach-Object { $_.Key }) -join ', '))"
    Check ((Test-Path -LiteralPath (Join-Path $dist 'steam-artwork\capsule.png')) -and (Test-Path -LiteralPath (Join-Path $temp "guard\outside\$stem")) -and (Test-Path -LiteralPath (Join-Path $dist $stem))) 'nothing was deleted by a refused call'
    $linkTarget = Join-Path $temp 'guard\link-target'
    New-Item -ItemType Directory -Force -Path $linkTarget | Out-Null
    Set-Content -LiteralPath (Join-Path $linkTarget 'keep.txt') -Value 'keep'
    $linked = Join-Path $dist "$stem-symbols"
    Use-SosTestJunction $linked $linkTarget {
        $linkRefused = $false
        try { Remove-ReleaseCandidate $dist $linked $stem } catch { $linkRefused = $true }
        Check ($linkRefused -and (Test-Path -LiteralPath (Join-Path $linkTarget 'keep.txt'))) 'a link that carries a candidate name is refused and its target is untouched'
    }
    Remove-ReleaseCandidate $dist (Join-Path $dist $stem) $stem
    Check (-not (Test-Path -LiteralPath (Join-Path $dist $stem)) -and (Test-Path -LiteralPath (Join-Path $dist 'steam-artwork\capsule.png'))) 'the stage is removed and the artwork stays'

    Write-Step 'The real scripts and the documentation'
    $package = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'package.ps1') -Raw
    $orchestrator = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'package-release.ps1') -Raw
    $security = Get-Content -LiteralPath (Join-Path $root 'docs\RELEASE_SECURITY.md') -Raw
    Check ($package -match '\$stageRoot = Join-Path \$distDir \$packageStem\r?\n' -and $package -match '\$symbolsDir = Join-Path \$distDir "\$packageStem-symbols"') 'package.ps1 stages in dist and keeps the symbols beside it'
    Check ($package -notmatch 'build\\package') 'package.ps1 has no private copy of the stage under build\package'
    Check ($package -match 'New-ReleaseZip \$stageRoot \$zipPath \$packageStem' -and $package -match 'Test-ReleaseZip \$zipPath \$packageStem \$version \$objdump \$stageRoot') 'package.ps1 makes the ZIP from the stage and compares it with that stage'
    Check ($package -match '(?s)finally \{\s+if \(-not \$completed\) \{.*Remove-ReleaseCandidate \$distDir \$old') 'package.ps1 removes the candidate when it fails'
    Check ($package -match '\$checkTarget = if \(\$Target\) \{ \$Target \} else \{ \$stageRoot \}') 'package.ps1 -VerifyOnly checks the retained stage by default'
    Check ($orchestrator -notmatch 'build\\package\\' -and $orchestrator -match '-VerifyOnly -Target \$target' -and $orchestrator -match 'foreach \(\$target in \$stage, ') 'package-release.ps1 reads the stage from dist and verifies the stage and the ZIP'
    Check ($orchestrator -notmatch 'Remove-Item[^\r\n]*\$stage\b' -and $orchestrator -match 'Remove-ReleaseCandidate \$distDir \$folder') 'package-release.ps1 removes the stage only before packaging and only through the guard'
    Check ($package -match 'Get-FFmpegFolderImportProblems \$Objdump \$Folder' -and $package -match 'Get-FFmpegLicenseProblems \(Join-Path \$Folder ''licenses\\ffmpeg''\)') 'package.ps1 checks the real imports and notices of the FFmpeg DLLs'
    Check ($package -match 'is owned by no MSYS2 package' -and $package -match 'has no licence folder') 'package.ps1 refuses a bundled MSYS2 DLL without a package or a licence folder'
    $notices = Join-Path $temp 'ffmpeg-notices'
    New-Item -ItemType Directory -Force -Path $notices | Out-Null
    Check (@(Get-FFmpegLicenseProblems $notices).Count -gt 0) 'an empty FFmpeg notice folder is refused'
    foreach ($name in 'BUILD.txt', 'LICENSE.md', 'COPYING.LGPLv2.1', 'COPYING.GPLv2', 'nv-codec-headers.txt', 'AMF-headers.txt') { Set-Content -LiteralPath (Join-Path $notices $name) -Value $name }
    Check (@(Get-FFmpegLicenseProblems $notices).Count -eq 1) 'the missing x264 notice is the only problem of an otherwise complete folder'
    Set-Content -LiteralPath (Join-Path $notices 'x264-COPYING.txt') -Value 'x264'
    Check (@(Get-FFmpegLicenseProblems $notices).Count -eq 0) 'a complete FFmpeg notice folder is accepted'
    foreach ($file in "dist\SonsOfSpartaPC-v<version>-windows-x64.zip", "dist\SonsOfSpartaPC-v<version>-windows-x64\sons_of_sparta.exe", "dist\SonsOfSpartaPC-v<version>-windows-x64\trg-updater.exe", "dist\SonsOfSpartaPC-v<version>-x86_64.AppImage") {
        Check ($security.Contains($file)) "RELEASE_SECURITY.md names $file"
    }
    Check ($security -notmatch 'build\\package' -and $security -match 'PENDING' -and $security -match 'not a guarantee') 'RELEASE_SECURITY.md has no build\package path and keeps PENDING and the no-guarantee wording'
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}

Write-Host ''
if ($failures.Count -gt 0) {
    Write-Host "$($failures.Count) check(s) failed." -ForegroundColor Red
    exit 1
}
Write-Host 'All package-release failure-path checks passed.'
exit 0
