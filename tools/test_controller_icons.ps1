# Headless test of the Xbox prompt icons on the game's own files (CUSA57767 1.00 and 1.01, when installed): resources.assets with
# resources.assets.resS and the Addressables icon bundle InputOverseer reads its icons from. Detecting the missing LASUP, LASDOWN,
# LASLEFT and LASRIGHT and the missing interaction icons (Button South/East/North Mask), preparing them from the game's own artwork
# into complete copies, validating the copies down to the glyph pixels, partial and unknown sources, the cache and its invalidation
# and the exact path redirection; then mutated copies of the production sources that must each fail. The game's files are only read.
# No game, launcher or window is started.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$tc = Resolve-Toolchain 'auto'
$env:PATH = "$($tc.Bin);$env:PATH"
$launcher = Join-Path $root 'launcher'

$script:BaselineObjects = ''
$script:BaselineSourceDir = ''
$script:BuildSeconds = 0.0

# The three units are compiled one object each. A mutation build reuses the baseline object of a unit whose dependency file
# does not list the mutated file (and, for the test unit, whose SOS_SOURCE_DIR is the baseline's), and links the rest.
function Build-IconsTest([string]$Workspace, [string]$Exe, [string]$SourceDir, [string]$Mutated = '', [string]$ObjectDir = '') {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $rootText = $SourceDir.Replace('\', '/')
    $baseline = $script:BaselineObjects
    if (-not $ObjectDir) { $ObjectDir = Split-Path $Exe -Parent }
    New-Item -ItemType Directory -Force -Path $ObjectDir | Out-Null
    $common = @('--target=x86_64-w64-mingw32', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-O2')
    $units = @(
        @{ Name = 'test'; Source = (Join-Path $root 'tests\controller_icons_tests.cpp'); Defines = @((Get-StringDefine 'SOS_SOURCE_DIR' $rootText)); BaselineOk = ($SourceDir -eq $script:BaselineSourceDir) },
        @{ Name = 'icons'; Source = (Join-Path $Workspace 'controller_icons.cpp'); Defines = @(); BaselineOk = $true },
        @{ Name = 'bundle'; Source = (Join-Path $Workspace 'icon_bundle.cpp'); Defines = @(); BaselineOk = $true }
    )
    $objects = @()
    foreach ($unit in $units) {
        $object = Join-Path $ObjectDir "$($unit.Name).o"
        $objects += $object
        if ($baseline -and $unit.BaselineOk -and $object -ne (Join-Path $baseline "$($unit.Name).o")) {
            $base = Join-Path $baseline "$($unit.Name).o"
            if (-not (Test-ObjectDependsOn $base $Mutated)) { Copy-Item -LiteralPath $base -Destination $object -Force; continue }
        }
        & (Join-Path $tc.Bin 'clang++.exe') @common @($unit.Defines) '-I' $Workspace '-I' $launcher '-MD' '-MF' "$object.d" '-c' $unit.Source '-o' $object | Out-Host
        if ($LASTEXITCODE -ne 0) { return $false }
    }
    & (Join-Path $tc.Bin 'clang++.exe') '--target=x86_64-w64-mingw32' @objects '-o' $Exe | Out-Host
    if ($LASTEXITCODE -ne 0) { return $false }
    $script:BuildSeconds += $clock.Elapsed.TotalSeconds
    return $true
}

# A workspace holds copies of the production units the test compiles; a mutation edits one of them.
function New-Workspace([string]$Name) {
    $folder = Join-Path $temp $Name
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    foreach ($file in @('controller_icons.cpp', 'controller_icons.h', 'icon_bundle.cpp', 'icon_bundle.h', 'icon_common.h')) { [void](Copy-ToWorkspace $folder (Join-Path $launcher $file) $file) }
    return $folder
}

# Each mutated run gets its own folder, removed as soon as it ends: the game copies it writes are over 1 GB.
function Test-IconsMutation([string]$What, [scriptblock]$Build, [string]$Exe) {
    $folder = New-SosTestDirectory 'icons_run'
    $env:SOS_ICONS_TEST_FAIL_FAST = '1'
    try { return Invoke-SosScratchTemp $folder { Test-MutationDetected $What $Build $Exe 180 } }
    finally {
        Remove-Item Env:\SOS_ICONS_TEST_FAIL_FAST -ErrorAction SilentlyContinue
        Remove-SosTestDirectory $folder -AllowSubdirectories
    }
}

$result = 0
$temp = New-SosTestDirectory 'icons'
try {
    $phase = [Diagnostics.Stopwatch]::StartNew()
    $exe = Join-Path $temp 'test_controller_icons.exe'
    if (-not (Build-IconsTest $launcher $exe $root '' (Join-Path $temp 'baseline'))) { throw 'could not compile the controller icons test' }
    $script:BaselineObjects = Join-Path $temp 'baseline'
    $script:BaselineSourceDir = $root
    Write-Host ('  [time] baseline build {0:0.0} s' -f $phase.Elapsed.TotalSeconds)
    $phase.Restart()
    $result = Invoke-SosScratchTemp $temp { & $exe | Out-Host; $LASTEXITCODE }
    Write-Host ('  [time] baseline run {0:0.0} s' -f $phase.Elapsed.TotalSeconds)
    $mutationClock = [Diagnostics.Stopwatch]::StartNew()
    $script:BuildSeconds = 0.0

    $hasGame = [bool](Find-BuildGameFile '1.00' 'Media\StreamingAssets\aa\PS4\0342107720d621839faadc2c6c3deb69.bundle')

    # Mutated copies: each must make the test fail. A mutation runs the stage that checks it (the baseline runs them all),
    # because every other stage writes more copies of the game's files.
    $mutations = @(
        @{ File = 'icon_common.h'; Old = '{"LASDOWN", "Xbox_LeftStick_Down"}, '; New = ''; What = 'LASDOWN is omitted'; Only = 'bundle' }
        @{ File = 'icon_bundle.cpp'; Old = 'Raw(TextMeshProHash(sprite.icon->sprite))}});'; New = 'Raw(TextMeshProHash(sprite.icon->sprite) + (std::string(sprite.icon->token) == "LASDOWN" ? 1u : 0u))}});'; What = 'the TextMeshPro hash of LASDOWN is wrong'; Only = 'bundle' }
        @{ File = 'icon_bundle.cpp'; Old = 'const auto glyphIndex = static_cast<std::uint32_t>(glyphs.items.size() + index);'; New = 'const auto glyphIndex = static_cast<std::uint32_t>(glyphs.items.size() + (index == 1 ? index + 1 : index));'; What = 'the glyph of LASDOWN points at the wrong atlas index'; Only = 'bundle' }
        @{ File = 'icon_bundle.cpp'; Old = '    rect.Floats({x, y, size, size});

    const Field& subMeshes'; New = '    rect.Floats({x, y + (sprite.icon->token[3] == ''D'' ? 1.0f : 0.0f), size, size});

    const Field& subMeshes'; What = 'the sprite rectangle of LASDOWN is wrong'; Only = 'bundle' }
        @{ File = 'icon_bundle.cpp'; Old = 'return pair.first == sprite.icon->token; });
        Recognise(source != playStationIcons.end()'; New = 'return pair.first == (std::string(sprite.icon->token) == "LASDOWN" ? "LASUP" : sprite.icon->token); });
        Recognise(source != playStationIcons.end()'; What = 'LASDOWN is copied from the left-stick-up artwork'; Only = 'bundle' }
        @{ File = 'icon_bundle.cpp'; Old = '            CopyCell(plan.playStation, sprite.source.x, sprite.source.y, patchedXbox, sprite.cell.x, sprite.cell.y);'; New = '            if (std::string(sprite.icon->token) != "LASDOWN") CopyCell(plan.playStation, sprite.source.x, sprite.source.y, patchedXbox, sprite.cell.x, sprite.cell.y);'; What = 'the LASDOWN cell stays blank'; Only = 'bundle' }
        @{ File = 'icon_bundle.cpp'; Old = '    for (const NewSprite& sprite : sprites) ids.push_back(sprite.id);
    std::sort'; New = '    for (const NewSprite& sprite : sprites) if (std::string(sprite.icon->token) != "LASDOWN") ids.push_back(sprite.id);
    std::sort'; What = 'LASDOWN is left out of the preload list'; Only = 'bundle' }
        @{ File = 'icon_common.h'; Old = '{"Button North Mask", kNorth}, '; New = ''; What = 'the interaction marker''s Button North Mask is not added (white-square fix removed)'; Only = 'bundle' }
        @{ File = 'icon_common.h'; Old = '{"Button South Mask", kSouth}'; New = '{"Button South Mask", kEast}'; What = 'the Xbox confirm mask uses the back sprite'; Only = 'bundle' }
        @{ File = 'icon_common.h'; Old = '{"Button North Mask Filled", -1}'; New = '{"Button North Mask Filled", kNorth}'; What = 'the marker fill uses a button glyph instead of its disc'; Only = 'bundle' }
        @{ File = 'icon_bundle.cpp'; Old = 'constexpr std::uint64_t kSourceFingerprint = 0x190d4048fbb3675d;'; New = 'constexpr std::uint64_t kSourceFingerprint = 0x190d4048fbb3675e;'; What = 'the bundle fingerprint no longer matches the analysed data'; Only = 'bundle' }
        @{ File = 'icon_bundle.cpp'; Old = '    bool owned = false;  // the output is only ours'; New = '    bool owned = true;  // the output is only ours'; What = 'a refused output is removed even when it is the source'; Only = 'bundle' }
        @{ File = 'controller_icons.cpp'; Old = 'constexpr std::size_t kMonoBehaviourHeader = 28;'; New = 'constexpr std::size_t kMonoBehaviourHeader = 27;'; What = 'the icon fingerprint skips the wrong MonoBehaviour header size'; Only = 'patch' }
        @{ File = 'controller_icons.cpp'; Old = '    return files.bundle.empty() || HasBundleIcons(files.bundle);'; New = '    return true;'; What = 'the bundle is not part of a valid prepared set'; Only = 'cache' }
        @{ File = 'controller_icons.cpp'; Old = '    if (!files.bundle.empty()) {
        identity.bundleSize'; New = '    if (false) {
        identity.bundleSize'; What = 'the bundle is not part of the cache identity'; Only = 'cache' }
        @{ File = 'controller_icons.cpp'; Old = '        Recognise(inspection.state == IconSetState::kMissing && bundleState == IconSetState::kMissing,'; New = '        Recognise(inspection.state == IconSetState::kMissing,'; What = 'a set with a complete bundle and the game''s own assets is patched further'; Only = 'states' }
        @{ File = 'controller_icons.cpp'; Old = '            progress->total = 3 * assets + 2 * streamed + bundle;'; New = '            progress->total = 2 * assets + 2 * streamed + bundle;'; What = 'the progress total leaves out the read-back of the written assets'; Only = 'progress' }
        @{ File = 'controller_icons.cpp'; Old = '        return IconPatchResult::kCancelled;'; New = '        return IconPatchResult::kFailed;'; What = 'a cancelled preparation is reported as a failure'; Only = 'progress' }
        @{ File = 'controller_icons.cpp'; Old = 'PatchControllerIcons(source, temporary, report, progress);'; New = 'PatchControllerIcons(source, temporary, report, (static_cast<void>(progress), nullptr));'; What = 'the cached preparation ignores its progress and cancel'; Only = 'progress' }
    )
    $index = 0
    $detected = 0
    foreach ($mutation in $mutations) {
        $index++
        if (-not $hasGame) { Write-Host "  [data] DATA UNAVAILABLE: mutation needs the game's icon files: $($mutation.What)"; continue }
        $workspace = New-Workspace "mutation$index"
        Edit-WorkspaceText (Join-Path $workspace $mutation.File) $mutation.Old $mutation.New
        $mutated = Join-Path $workspace 'test.exe'
        $env:SOS_ICONS_TEST_ONLY = $mutation.Only
        try {
            $ok = Test-IconsMutation $mutation.What { $global:LASTEXITCODE = if (Build-IconsTest $workspace $mutated $root $mutation.File) { 0 } else { 1 } } $mutated
        } finally { Remove-Item Env:\SOS_ICONS_TEST_ONLY -ErrorAction SilentlyContinue }
        if ($ok) { $detected++ } else { $result = 1 }
    }

    # The redirection mutations edit a copy of the sources the test reads as text: the test is then run on that tree alone.
    $textMutations = @(
        @{ File = 'src\loader.c'; Old = '            runtime_file_alias("/app0/Media/StreamingAssets/aa/PS4/0342107720d621839faadc2c6c3deb69.bundle", controller_icons.bundle) == 0)'; New = '            1)'; What = 'the prepared bundle is not served through the guest alias' }
        @{ File = 'src\loader.c'; Old = 'controller_icons.streamed[0] && controller_icons.bundle[0] &&'; New = 'controller_icons.streamed[0] &&'; What = 'the aliases are registered without checking that the bundle was prepared' }
        @{ File = 'launcher\launcher.cpp'; Old = '            std::snprintf(icons->bundle, sizeof(icons->bundle), "%s", bundle.c_str());'; New = ''; What = 'the launcher does not hand the prepared bundle to the loader' }
    )
    foreach ($mutation in $textMutations) {
        $index++
        if (-not $hasGame) { Write-Host "  [data] DATA UNAVAILABLE: mutation needs the game's icon files: $($mutation.What)"; continue }
        $fake = Join-Path $temp "tree$index"
        foreach ($file in @('src\loader.c', 'src\runtime_file.c', 'launcher\launcher.cpp', 'launcher\controller_icons.cpp', 'launcher\icon_bundle.cpp')) { [void](Copy-ToWorkspace $fake (Join-Path $root $file) $file) }
        Edit-WorkspaceText (Join-Path $fake $mutation.File) $mutation.Old $mutation.New
        $mutated = Join-Path $temp "tree$index.exe"
        $env:SOS_ICONS_TEST_ONLY = 'redirection'
        try { $ok = Test-IconsMutation $mutation.What { $global:LASTEXITCODE = if (Build-IconsTest $launcher $mutated $fake '' (Join-Path $temp "objects$index")) { 0 } else { 1 } } $mutated }
        finally { Remove-Item Env:\SOS_ICONS_TEST_ONLY -ErrorAction SilentlyContinue }
        if ($ok) { $detected++ } else { $result = 1 }
    }
    Write-Host ('  [time] mutations {0:0.0} s, of which compile and link {1:0.0} s' -f $mutationClock.Elapsed.TotalSeconds, $script:BuildSeconds)
    Write-Host "Controller icons mutations: $detected of $($mutations.Count + $textMutations.Count) rejected"
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $result
