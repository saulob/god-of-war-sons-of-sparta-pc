#requires -Version 5.1
# The link of libsos_android.so as lld resolves it: every object, the archive members they pull in, and what the NDK's
# shared libraries export. Shared by android-link-audit.ps1 and the android-link test group.

function Find-SosAndroidBuildDir([string]$Repo) {
    $found = Get-ChildItem -Path (Join-Path $Repo 'build\android\cxx\*\*\arm64-v8a\build.ninja') -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime | Select-Object -Last 1
    if ($found) { $found.DirectoryName }
}

function ConvertFrom-NinjaPaths([string]$Text) {
    foreach ($token in [regex]::Matches($Text, '(?:\$.|[^\s$])+')) {
        $token.Value -replace '\$([: $])', '$1'
    }
}

function Get-SosAndroidLink([string]$BuildDir) {
    $lines = [IO.File]::ReadAllLines((Join-Path $BuildDir 'build.ninja'))
    $start = -1
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i].StartsWith('build ') -and $lines[$i] -match 'libsos_android\.so: CXX_SHARED_LIBRARY_LINKER') {
            $start = $i; break
        }
    }
    if ($start -lt 0) { throw "no libsos_android.so link edge in $BuildDir\build.ninja" }
    $edge = $lines[$start].Substring($lines[$start].IndexOf('CXX_SHARED_LIBRARY_LINKER'))
    $explicit = ($edge -split ' \| ')[0] -split ' \|\| ' | Select-Object -First 1
    $objects = @(ConvertFrom-NinjaPaths $explicit | Where-Object { $_.EndsWith('.o') })
    $libraries = ''
    for ($i = $start + 1; $i -lt $lines.Count -and $lines[$i].StartsWith('  '); $i++) {
        if ($lines[$i] -match '^\s+LINK_LIBRARIES = (.*)$') { $libraries = $Matches[1] }
    }
    $tokens = @(ConvertFrom-NinjaPaths $libraries)
    $full = { param($path) if ([IO.Path]::IsPathRooted($path)) { $path } else { Join-Path $BuildDir $path } }
    $cache = Get-Content -LiteralPath (Join-Path $BuildDir 'CMakeCache.txt')
    $ndk = ($cache | Where-Object { $_ -match '^ANDROID_NDK:' } | Select-Object -First 1) -replace '^[^=]*=', ''
    $api = ($cache | Where-Object { $_ -match '^ANDROID_PLATFORM:' } | Select-Object -First 1) -replace '^[^=]*=android-', ''
    [pscustomobject]@{
        Objects  = @($objects | ForEach-Object { & $full $_ })
        Archives = @($tokens | Where-Object { $_.EndsWith('.a') } | ForEach-Object { & $full $_ })
        Shared   = @($tokens | Where-Object { $_.StartsWith('-l') } | ForEach-Object { $_.Substring(2) })
        Ndk      = $ndk
        Api      = $api
        Inputs   = @((@($objects) + @($tokens | Where-Object { $_.EndsWith('.a') })) | ForEach-Object { & $full $_ })
    }
}

# Parses `llvm-nm -A` output into units: one per object file or archive member.
function ConvertFrom-NmOutput([string[]]$Lines) {
    $units = [ordered]@{}
    foreach ($line in $Lines) {
        if ($line -notmatch '^(.*):\s+(?:[0-9a-fA-F]+\s+)?([A-Za-z])\s+(\S+)$') { continue }
        $name = $Matches[1]; $type = $Matches[2]; $symbol = $Matches[3] -replace '@.*$', ''
        if (-not $units.Contains($name)) {
            $units[$name] = @{ Name = $name; Defined = [Collections.Generic.List[string]]::new()
                Undefined = [Collections.Generic.List[string]]::new() }
        }
        if ($type -ceq 'U') { $units[$name].Undefined.Add($symbol) }
        elseif ($type -cmatch '^[TDBRGSCVWiu]$') { $units[$name].Defined.Add($symbol) }
    }
    @($units.Values)
}

function Resolve-SosLink($Objects, $Members, [Collections.Generic.HashSet[string]]$Exported) {
    $provider = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::Ordinal)
    foreach ($member in $Members) {
        foreach ($symbol in $member.Defined) { if (-not $provider.ContainsKey($symbol)) { $provider[$symbol] = $member } }
    }
    $defined = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $users = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::Ordinal)
    $loaded = [Collections.Generic.HashSet[object]]::new()
    $queue = [Collections.Generic.Queue[object]]::new()
    foreach ($object in $Objects) { [void]$loaded.Add($object); $queue.Enqueue($object) }
    while ($queue.Count) {
        $unit = $queue.Dequeue()
        foreach ($symbol in $unit.Defined) { [void]$defined.Add($symbol) }
        foreach ($symbol in $unit.Undefined) {
            if (-not $users.ContainsKey($symbol)) { $users[$symbol] = [Collections.Generic.List[string]]::new() }
            $users[$symbol].Add($unit.Name)
            if ($provider.ContainsKey($symbol) -and $loaded.Add($provider[$symbol])) { $queue.Enqueue($provider[$symbol]) }
        }
    }
    foreach ($symbol in $users.Keys) {
        if ($defined.Contains($symbol) -or $Exported.Contains($symbol)) { continue }
        # Defined by the linker itself.
        if ($symbol -match '^(__start_|__stop_|__dso_handle$|_GLOBAL_OFFSET_TABLE_$|_DYNAMIC$|__executable_start$|__ehdr_start$|_end$|__bss_start$|__bss_end__$|__init_array_|__fini_array_)') { continue }
        [pscustomobject]@{ Symbol = $symbol; Users = @($users[$symbol] | Select-Object -Unique) }
    }
}

function Get-SosUnresolvedSymbols($Link) {
    $toolchain = Join-Path $Link.Ndk 'toolchains\llvm\prebuilt\windows-x86_64'
    $nm = Join-Path $toolchain 'bin\llvm-nm.exe'
    if (-not (Test-Path -LiteralPath $nm)) { throw "llvm-nm not found: $nm" }
    $sysroot = Join-Path $toolchain 'sysroot\usr\lib\aarch64-linux-android'
    $runtime = (Get-ChildItem -Path (Join-Path $toolchain 'lib\clang\*\lib\linux') -Directory | Select-Object -Last 1).FullName
    $shared = @(Join-Path $sysroot 'libc++_shared.so')
    $archives = @($Link.Archives) + @(Join-Path $runtime 'libclang_rt.builtins-aarch64-android.a') +
        @(Join-Path $runtime 'aarch64\libunwind.a')
    foreach ($name in @($Link.Shared) + 'c' + 'm' + 'dl' | Select-Object -Unique) {
        $so = Join-Path $sysroot "$($Link.Api)\lib$name.so"
        if (Test-Path -LiteralPath $so) { $shared += $so; continue }
        $static = @((Join-Path $sysroot "lib$name.a"), (Join-Path $runtime "aarch64\lib$name.a")) |
            Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
        if (-not $static) { throw "-l$name has no library in the NDK sysroot for API $($Link.Api)" }
        $archives += $static
    }
    $exported = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($unit in ConvertFrom-NmOutput (& $nm -A -D --defined-only @shared)) {
        foreach ($symbol in $unit.Defined) { [void]$exported.Add($symbol) }
    }
    $read = {
        param([string[]]$Files)
        # Windows PowerShell stops on redirected native stderr, and some NDK archives draw a warning.
        $ErrorActionPreference = 'Continue'
        for ($at = 0; $at -lt $Files.Count; $at += 40) {
            & $nm -A @($Files[$at..([Math]::Min($at + 39, $Files.Count - 1))]) 2>$null
        }
    }
    $objects = ConvertFrom-NmOutput (& $read (@($Link.Objects) + @(Join-Path $sysroot "$($Link.Api)\crtbegin_so.o")))
    $members = ConvertFrom-NmOutput (& $read $archives)
    Resolve-SosLink $objects $members $exported | Sort-Object Symbol
}
