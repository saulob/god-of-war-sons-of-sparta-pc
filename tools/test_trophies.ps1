# Headless test of the local trophies: TRP unpacking, trophy-list decryption, the Trophy Key, per-user progress, the
# sceNpTrophy* service (including the answers it keeps while no trophy list is readable), the NpToolkit2 register and
# unlock requests the game sends (the real libSceNpToolkit2 layer driven as the plugin drives it, persisting through the
# real service and read back by a new process), the notices of earned trophies and the Trophies page's content model, then
# mutated copies of the request path that must fail. Synthetic packs in a temporary folder; no game, launcher, window or
# audio device is started.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$temp = New-SosTestDirectory 'trophy'
$result = 1
try {
    $tc = Resolve-Toolchain 'auto'
    $clang = Join-Path $tc.Bin 'clang++.exe'
    $clangC = Join-Path $tc.Bin 'clang.exe'
    $trophySources = (Join-Path $root 'src\trophies').Replace('\', '/')
    $sourceRoot = $root.Replace('\', '/')
    $sources = @(
        'tests\trophy_tests.cpp',
        'launcher\trophy_content.cpp',
        'launcher\crypto_win.cpp',
        'gpu\shim\dcp_png.cpp',
        'src\runtime_np_toolkit2.c'
    ) + @('trophy_data', 'trophy_key', 'trophy_pack', 'trophy_runtime', 'trophy_service', 'trophy_store', 'trophy_view', 'trp_archive' |
        ForEach-Object { "src\trophies\$_.cpp" })
    $includes = @('-I', (Join-Path $root 'launcher'), '-I', (Join-Path $root 'src'), '-I', (Join-Path $root 'gpu\shim'))
    $defines = @((Get-StringDefine 'SOS_TROPHY_SOURCE_DIR' $trophySources), (Get-StringDefine 'SOS_SOURCE_ROOT' $sourceRoot))

    function Compile-Object([string]$Source, [string]$Object, [string[]]$Warnings, [string]$Workspace = $temp) {
        if ($Source.EndsWith('.c')) {
            $null = Invoke-ClangBuild $clangC (@('--target=x86_64-w64-mingw32', '-std=gnu11') + @($Warnings) + @('-O1', '-D_WIN32_WINNT=0x0A00', '-DNTDDI_VERSION=0x0A000007') + @($includes) + @('-pthread', '-c', $Source, '-o', $Object)) @($Workspace)
        } else {
            $null = Invoke-ClangBuild $clang (@('--target=x86_64-w64-mingw32', '-std=c++20') + @($Warnings) + @('-O1', '-pthread') + @($defines) + @($includes) + @('-c', $Source, '-o', $Object)) @($Workspace)
        }
        return $LASTEXITCODE -eq 0
    }

    # Every production source is compiled once; a mutant recompiles only the file it changes.
    $objects = Join-Path $temp 'objects'
    New-Item -ItemType Directory -Path $objects | Out-Null
    $baseline = @{}
    foreach ($relative in $sources) {
        $object = Join-Path $objects (($relative -replace '[\\/]', '_') + '.o')
        if (-not (Compile-Object (Join-Path $root $relative) $object @('-Wall', '-Wextra', '-Werror'))) { throw "could not compile $relative" }
        $baseline[$relative] = $object
    }
    function Link-TrophyTest([string]$Exe, [hashtable]$Replace = @{}) {
        $inputs = @($sources | ForEach-Object { if ($Replace.ContainsKey($_)) { $Replace[$_] } else { $baseline[$_] } })
        & $clang '--target=x86_64-w64-mingw32' $inputs '-pthread' '-lbcrypt' '-lpng' '-lz' '-o' $Exe
        return $LASTEXITCODE -eq 0
    }

    $env:PATH = "$($tc.Bin);$env:PATH"
    $run = Join-Path $temp 'run'
    New-Item -ItemType Directory -Path $run | Out-Null
    $exe = Join-Path $run 'test_trophies.exe'
    if (-not (Link-TrophyTest $exe)) { throw 'could not link the trophy test' }
    $pack = Find-BuildGameFile '1.00' 'sce_sys\npbind.dat'
    Write-GameFileEvidence '1.00' $pack 'the real trophy pack'
    if ($pack) { $env:SOS_TROPHY_GAME = Split-Path -Parent (Split-Path -Parent $pack) }

    $nl = [string][char]10
    $slash = [string][char]92
    $service = 'src' + $slash + 'trophies' + $slash + 'trophy_service.cpp'
    $runtime = 'src' + $slash + 'trophies' + $slash + 'trophy_runtime.cpp'
    $toolkit = 'src' + $slash + 'runtime_np_toolkit2.c'
    $announce = '        notices_.push_back({item->id, item->grade, item->name, np_comm_id_, TrophyIconPath(user_dir_, np_comm_id_, item->id)});'
    $mutations = @(
        @{ Name = 'the unlock request is answered signed out again'; File = $toolkit
           Old = '{"QJWQZHC0y4Q",(void *)trophy_unlock,'; New = '{"QJWQZHC0y4Q",(void *)submit_offline,' },
        @{ Name = 'the register request is answered signed out again'; File = $toolkit
           Old = '{"buMmdpEwRuM",(void *)trophy_register_pack,'; New = '{"buMmdpEwRuM",(void *)submit_offline,' },
        @{ Name = 'the unlock request carries another function type'; File = $toolkit
           Old = '#define TK2_FUNCTION_TROPHY_UNLOCK 98'; New = '#define TK2_FUNCTION_TROPHY_UNLOCK 99' },
        @{ Name = 'the trophy id is read from the wrong request field'; File = $toolkit
           Old = '#define UNLOCK_TROPHY_ID 0x18'; New = '#define UNLOCK_TROPHY_ID 0x14' },
        @{ Name = 'a user that is not logged in is not refused'; File = $toolkit
           Old = '        return asked>=LOCAL_USER_FIRST && asked<=LOCAL_USER_LAST ? NP_TROPHY_ERROR_USER_NOT_LOGGED_IN : NP_TROPHY_ERROR_INVALID_USER_ID;'; New = '        *user=fallback; return 0;' },
        @{ Name = 'a request without a user does not go to the initial user'; File = $toolkit
           Old = 'if (asked<0) *user=fallback;'; New = 'if (asked<0) return NP_TROPHY_ERROR_USER_NOT_LOGGED_IN;' },
        @{ Name = 'an unlock before init reaches the trophy service'; File = $toolkit
           Old = 'if (!ready) return TK2_ERROR_NOT_INITIALIZED;' + $nl + '    int32_t asked;'; New = 'int32_t asked;' },
        @{ Name = 'a failed write is reported as an unlock'; File = $service
           Old = '    if (const int32_t status = Persist(store, before)) {' + $nl + '        return status;' + $nl + '    }' + $nl + '    *platinum_id'
           New = '    Persist(store, before);' + $nl + '    *platinum_id' },
        @{ Name = 'a failed write keeps the unlock in memory'; File = $service
           Old = '    store = before;' + $nl + '    std::error_code ec;'; New = '    std::error_code ec;' },
        @{ Name = 'every failed write is reported as no room left'; File = $service
           Old = 'free_space_known && free_bytes < kProgressFileRoom ? err::kInsufficientSpace : err::kUnknown'; New = 'err::kInsufficientSpace' },
        @{ Name = 'a trophy is announced twice'; File = $service
           Old = $announce; New = $announce + $nl + $announce },
        @{ Name = 'the toolkit session survives a new configuration'; File = $runtime
           Old = '        session.handle = 0;' + $nl + '        session.contexts.clear();' + $nl + '    }' + $nl + '    Service().Configure'
           New = '    }' + $nl + '    Service().Configure' },
        @{ Name = 'a guest watching the host can unlock'; File = $runtime
           Old = 'return gate && gate() != 0;'; New = 'return false;' }
    )

    # The test's own working folders and anything a failing mutant leaves behind stay inside the owned folder.
    Invoke-SosScratchTemp $temp {
        & $exe
        $script:result = $LASTEXITCODE
        if ($script:result -ne 0) { return }
        $detected = 0
        foreach ($mutation in $mutations) {
            $folder = Join-Path $temp ('mut_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
            New-Item -ItemType Directory -Path $folder | Out-Null
            $copy = Copy-ToWorkspace $folder (Join-Path $root $mutation.File) $mutation.File
            Edit-WorkspaceText $copy $mutation.Old $mutation.New
            $mutantObject = Join-Path $folder 'mutant.o'
            $mutantExe = Join-Path $folder 'test_trophies.exe'
            $replace = @{ $mutation.File = $mutantObject }
            $build = {
                $ok = (Compile-Object $copy $mutantObject @('-w') $folder) -and (Link-TrophyTest $mutantExe $replace)
                $global:LASTEXITCODE = if ($ok) { 0 } else { 1 }
            }
            if (Test-MutationDetected $mutation.Name $build $mutantExe) { $detected++ } else { $script:result = 1 }
        }
        Write-Host "Trophy request mutations: $detected of $($mutations.Count) rejected"
    }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $result
