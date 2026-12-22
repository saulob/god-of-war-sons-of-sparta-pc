# Compiles a test program one object per source and keeps every object by what it was made from, so that a harness that builds the
# same program many times (the baseline, then once per mutation) compiles only the units whose inputs changed, and a run in which
# nothing changed compiles nothing. Loaded by _mutation.ps1. The caller passes the arguments it would have given the compiler;
# whatever cannot be proven equal is compiled again, and anything this file cannot parse is built as the caller wrote it.
#
# An object is reused only when: the compiler, the toolchain packages, the compile flags (folders of the workspace named by
# -Roots counted as one place), the source content and the content of every header the compiler listed are all the same, and no
# header of that name has appeared in a folder searched for it (a mutated copy placed ahead of the original in -I).
# A flag that bakes a workspace path into the program (-DSOS_SOURCE_DIR=<workspace>) ties the object to that exact path.

if (-not (Get-Command Get-TextDigest -ErrorAction SilentlyContinue)) { . (Join-Path $PSScriptRoot '_test_cache.ps1') }

$script:ClangBuildStats = @{ Units = 0; Compiled = 0; Reused = 0; Builds = 0; Seconds = 0.0 }
$script:ClangValueFlags = '-o', '-I', '-L', '-include', '-isystem', '-iquote', '-idirafter', '-D', '-U', '-l', '-MF', '-MT', '-MQ', '-Xclang', '-Xlinker', '-imsvc', '-target', '-T'
$script:ClangLinkOnlyValueFlags = '-L', '-l', '-Xlinker', '-T'
$script:ClangPathValueFlags = '-I', '-isystem', '-iquote', '-idirafter', '-imsvc', '-include'

# The arguments of one compiler call split into what a compile needs, what only the link needs, the sources and the output.
# Ok is false for a call that is not a plain compile and link of C or C++ sources (a response file, -x, its own dependency files, -E, -S).
function Split-ClangArguments([string[]]$Arguments) {
    $parts = [ordered]@{ Ok = $true; Compile = (New-Object System.Collections.Generic.List[string]); Link = (New-Object System.Collections.Generic.List[string])
                         Sources = (New-Object System.Collections.Generic.List[string]); Inputs = (New-Object System.Collections.Generic.List[string]); Output = ''; CompileOnly = $false }
    $refused = '-x', '-E', '-S', '-M', '-MM', '-MD', '-MMD', '-MG', '-MP', '-save-temps', '-fsyntax-only', '-emit-llvm', '-flto', '-fprofile-generate', '-fprofile-use'
    for ($i = 0; $i -lt $Arguments.Count; $i++) {
        $token = [string]$Arguments[$i]
        if ($refused -contains $token -or $token.StartsWith('@') -or $token -match '^-x[A-Za-z]' -or $token -match '^-(MF|MT|MQ|flto|fprofile)') { $parts.Ok = $false; break }
        if ($token -eq '-c') { $parts.CompileOnly = $true; continue }
        if ($token -eq '-o') { if ($i + 1 -ge $Arguments.Count) { $parts.Ok = $false; break }; $parts.Output = [string]$Arguments[++$i]; continue }
        if ($script:ClangValueFlags -contains $token) {
            if ($i + 1 -ge $Arguments.Count) { $parts.Ok = $false; break }
            $value = [string]$Arguments[++$i]
            if ($script:ClangLinkOnlyValueFlags -contains $token) { $parts.Link.Add($token); $parts.Link.Add($value) } else { $parts.Compile.Add($token); $parts.Compile.Add($value) }
            continue
        }
        if ($token.StartsWith('-')) {
            if ($token -match '^-(l|L)' -or $token -match '^-Wl,' -or $token -match '^-static' -or $token -in '-shared', '-mconsole', '-mwindows', '-municode', '-nostdlib', '-rdynamic') { $parts.Link.Add($token) } else { $parts.Compile.Add($token) }
            continue
        }
        if ($token -match '\.(c|cc|cpp|cxx|C)$') { $parts.Sources.Add($token); continue }
        if ($token -match '\.(o|obj|a|lib|res)$') { $parts.Inputs.Add($token); continue }
        $parts.Ok = $false
        break
    }
    if ($parts.Ok -and (-not $parts.Output -or ($parts.CompileOnly -and $parts.Sources.Count -ne 1) -or -not $parts.Sources.Count)) { $parts.Ok = $false }
    return [pscustomobject]$parts
}

# A path with the workspace folders named by -Roots written as <R0>, <R1>...; the second value says whether it held one.
function ConvertTo-RootedText([string]$Text, [string[]]$Roots) {
    $result = $Text
    $found = $false
    for ($index = 0; $index -lt $Roots.Count; $index++) {
        $root = $Roots[$index]
        foreach ($form in @($root, $root.Replace('\', '/'))) {
            if ($form -and $result.IndexOf($form, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
                $result = $result -ireplace [regex]::Escape($form), "<R$index>"
                $found = $true
            }
        }
    }
    return @($result, $found)
}

# The files a make-format dependency list names, as full paths.
function Get-DependencyPaths([string]$DepFile) {
    if (-not (Test-Path -LiteralPath $DepFile -PathType Leaf)) { return $null }
    $text = ([IO.File]::ReadAllText($DepFile)) -replace '\\\r?\n', ' '
    $paths = New-Object System.Collections.Generic.List[string]
    foreach ($token in ($text -split '(?<!\\)\s+')) {
        if (-not $token -or $token.EndsWith(':')) { continue }
        $paths.Add([IO.Path]::GetFullPath(($token -replace '\\ ', ' ').Replace('/', '\')))
    }
    return @($paths | Select-Object -Unique)
}

# The toolchain packages as MSYS2 left them: any update touches its package database folder.
function Get-ToolchainPackageStamp([string]$CompilerPath) {
    try {
        $msys = Split-Path (Split-Path (Split-Path $CompilerPath -Parent) -Parent) -Parent
        $database = Join-Path $msys 'var\lib\pacman\local'
        if (Test-Path -LiteralPath $database -PathType Container) { return [string](Get-Item -LiteralPath $database).LastWriteTimeUtc.Ticks }
    } catch { $null = $_ }
    return 'none'
}

function Get-ClangBuildIdentity([string]$CompilerPath) {
    $toolchain = Get-EnvironmentIdentity 'toolchain'
    if (-not $toolchain) { return $null }
    $item = Get-Item -LiteralPath $CompilerPath
    return Get-PartsDigest @($toolchain, $item.Name, $item.Length, $item.LastWriteTimeUtc.Ticks, (Get-ToolchainPackageStamp $CompilerPath))
}

# The key of one unit and what its object depends on. Arguments naming a workspace path other than as a place to search for headers
# or as the source tie the object to that exact path.
function Get-UnitKey([string]$Identity, $Parts, [string]$Source, [string[]]$Roots) {
    $normalized = New-Object System.Collections.Generic.List[string]
    for ($i = 0; $i -lt $Parts.Compile.Count; $i++) {
        $token = $Parts.Compile[$i]
        if ($script:ClangPathValueFlags -contains $token -and $i + 1 -lt $Parts.Compile.Count) {
            $normalized.Add($token)
            $i++
            $normalized.Add((ConvertTo-RootedText $Parts.Compile[$i] $Roots)[0])
        } elseif ($token -match '^-(I|isystem|iquote|idirafter|imsvc)(.+)') {
            $normalized.Add((ConvertTo-RootedText $token $Roots)[0])
        } else {
            $normalized.Add($token)
        }
    }
    $rooted = ConvertTo-RootedText $Source $Roots
    return Get-PartsDigest @('unit-2', $Identity, ($normalized -join "`0"), $rooted[0], (Get-FileDigest $Source))
}

# What of the compile flags holds a workspace path other than as a place to search for headers: -D defines are listed by macro name and
# taken out of Stripped, any other flag makes the unit depend on the exact path (Other).
function Get-BakedDefines($Parts, [string[]]$Roots) {
    $names = New-Object System.Collections.Generic.List[string]
    $kept = New-Object System.Collections.Generic.List[string]
    $other = $false
    $list = $Parts.Compile
    for ($i = 0; $i -lt $list.Count; $i++) {
        $token = $list[$i]
        if ($script:ClangPathValueFlags -contains $token -and $i + 1 -lt $list.Count) { $kept.Add($token); $kept.Add($list[++$i]); continue }
        if ($token -match '^-(I|isystem|iquote|idirafter|imsvc)') { $kept.Add($token); continue }
        $name = $null
        $text = $token
        if ($token -eq '-D' -and $i + 1 -lt $list.Count) { $text = $list[$i + 1] } elseif ($token -match '^-D(.+)') { $text = $Matches[1] }
        if ($text -ne $token -or $token -match '^-D') { $name = if ($text -match '^([A-Za-z_][A-Za-z0-9_]*)=') { $Matches[1] } else { $null } }
        if ((ConvertTo-RootedText $text $Roots)[1]) {
            if ($name) { $names.Add($name); if ($token -eq '-D') { $i++ } } else { $other = $true; $kept.Add($token) }
        } else { $kept.Add($token) }
    }
    return [pscustomobject]@{ Names = @($names | Select-Object -Unique); Other = $other; Stripped = [pscustomobject]@{ Compile = @($kept.ToArray()) } }
}

# Whether none of the files an object was compiled from (the source and its headers) mentions a macro: then its value cannot change the object.
function Test-MacrosUnused([string]$Source, $Dependencies, [string[]]$Names, [string[]]$Roots) {
    $files = New-Object System.Collections.Generic.List[string]
    $files.Add($Source)
    foreach ($item in @($Dependencies)) {
        $path = [string]$item.p
        for ($index = 0; $index -lt $Roots.Count; $index++) { $path = $path.Replace("<R$index>", $Roots[$index]) }
        $files.Add($path)
    }
    foreach ($file in $files) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return $false }
        $text = [IO.File]::ReadAllText($file)
        foreach ($name in $Names) { if ($text.Contains($name)) { return $false } }
    }
    return $true
}

# The folders the compile flags search for headers, in the order given.
function Get-IncludeDirectories($Parts) {
    $dirs = New-Object System.Collections.Generic.List[string]
    $list = $Parts.Compile
    for ($i = 0; $i -lt $list.Count; $i++) {
        $token = $list[$i]
        $value = $null
        if ($script:ClangPathValueFlags -contains $token) {
            if ($i + 1 -lt $list.Count) { $i++; if ($token -ne '-include') { $value = $list[$i] } }
        } elseif ($token -match '^-(I|isystem|iquote|idirafter|imsvc)(.+)$') { $value = $Matches[2] }
        if ($value) { try { $dirs.Add([IO.Path]::GetFullPath($value).TrimEnd('\', '/')) } catch { $null = $_ } }
    }
    return @($dirs | Select-Object -Unique)
}

# How a header is looked up: its path below the searched folder that holds it (the longest) and that folder's place in the search
# order, or its file name and -1 when no searched folder holds it.
function Get-IncludeLookup([string]$Path, [string[]]$Directories) {
    $best = -1
    for ($index = 0; $index -lt $Directories.Count; $index++) {
        if ($Path.StartsWith($Directories[$index] + '\', [StringComparison]::OrdinalIgnoreCase) -and ($best -lt 0 -or $Directories[$index].Length -gt $Directories[$best].Length)) { $best = $index }
    }
    if ($best -ge 0) { return @($Path.Substring($Directories[$best].Length + 1), $best) }
    return @([IO.Path]::GetFileName($Path), -1)
}

# The dependency records of an object: header paths with the workspace folders abstracted, each with its digest and how it is looked
# up. The source itself is marked, since only headers can be shadowed.
function Get-UnitDependencies([string]$DepFile, [string]$Prefix, [string[]]$Roots, [string[]]$Directories = @(), [string]$Source = '') {
    $paths = Get-DependencyPaths $DepFile
    if ($null -eq $paths) { return $null }
    $sourcePath = if ($Source) { [IO.Path]::GetFullPath($Source) } else { '' }
    $list = New-Object System.Collections.Generic.List[object]
    foreach ($path in $paths) {
        if ($path.StartsWith($Prefix, [StringComparison]::OrdinalIgnoreCase)) { continue }
        $lookup = Get-IncludeLookup $path $Directories
        $digest = Get-FileDigest $path
        if (-not (Test-DigestValue $digest)) { return $null }
        $list.Add([ordered]@{ p = (ConvertTo-RootedText $path $Roots)[0]; d = $digest; r = $lookup[0]; w = $lookup[1]; s = [bool]($sourcePath -and $path -ieq $sourcePath) })
    }
    return @($list.ToArray())
}

# Whether every header is as it was and none is hidden by a file of the same name in a place searched before it: the folders ahead of
# the one that held it in the search order, and the folder of the source (a header found beside its includer is not searched for).
function Test-UnitDependencies($Dependencies, [string[]]$Roots, [string[]]$Directories = @(), [string]$Source = '') {
    $items = @($Dependencies)
    foreach ($item in $items) {
        if (-not (Test-RecordObject $item) -or -not (Test-RecordText $item 'p') -or -not (Test-DigestValue (Get-RecordField $item 'd')) -or -not (Test-RecordText $item 'r') -or
            -not (Test-RecordNumber $item 'w') -or (Get-RecordField $item 's') -isnot [bool]) { return $false }
    }
    $resolved = New-Object System.Collections.Generic.List[string]
    foreach ($item in $items) {
        $path = [string]$item.p
        for ($index = 0; $index -lt $Roots.Count; $index++) { $path = $path.Replace("<R$index>", $Roots[$index]) }
        if ((Get-FileDigest $path) -ne $item.d) { return $false }
        $resolved.Add($path)
    }
    $sourceFolder = if ($Source) { Split-Path ([IO.Path]::GetFullPath($Source)) -Parent } else { '' }
    for ($at = 0; $at -lt $items.Count; $at++) {
        $item = $items[$at]
        if ($item.s) { continue }
        $ahead = @(if ($item.w -gt 0) { $Directories[0..($item.w - 1)] })
        foreach ($directory in (@($ahead) + @($sourceFolder))) {
            if (-not $directory) { continue }
            $other = Join-Path $directory $item.r
            if ($other -ine $resolved[$at] -and [IO.File]::Exists($other)) { return $false }
        }
    }
    return $true
}

function Test-UnitEntryBody($Body) {
    return ((Test-RecordObject $Body) -and (Test-ArtifactMeta (Get-RecordField $Body 'meta')) -and (Test-RecordHas $Body 'deps') -and (Test-RecordHas $Body 'independentOf'))
}

# Builds the program the arguments describe (Compiler Arguments, as the harness would have run them) and returns whether it was built.
# Roots are the workspace folders the arguments name: copies of the same files in another run or another mutation count as one place.
# Sets $LASTEXITCODE to 0 or 1 and prints the compiler output, like the direct call.
function Invoke-ClangBuild([string]$Compiler, [string[]]$Arguments, [string[]]$Roots = @(), [int]$Timeout = 900) {
    $global:LASTEXITCODE = 0
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $parts = Split-ClangArguments $Arguments
    $identity = $null
    if ($parts.Ok -and (Get-TestCacheMode) -ne 'off') { try { $identity = Get-ClangBuildIdentity $Compiler } catch { $identity = $null } }
    if (-not $parts.Ok -or -not $identity) {
        & $Compiler @Arguments | Out-Host
        return ($global:LASTEXITCODE -eq 0)
    }
    $Roots = @($Roots | Where-Object { $_ } | ForEach-Object { [IO.Path]::GetFullPath($_).TrimEnd('\', '/') })
    $prefix = (Split-Path (Split-Path $Compiler -Parent) -Parent).TrimEnd('\') + '\'
    $work = Join-Path (Split-Path ([IO.Path]::GetFullPath($parts.Output)) -Parent) ('units_' + [IO.Path]::GetFileNameWithoutExtension($parts.Output))
    New-Item -ItemType Directory -Force -Path $work | Out-Null
    if (Get-Command Register-SosTestArtifactDirectory -ErrorAction SilentlyContinue) { $null = Register-SosTestArtifactDirectory $work }
    $baked = Get-BakedDefines $parts $Roots
    $directories = @(Get-IncludeDirectories $parts)
    $commands = New-Object System.Collections.Generic.List[object]
    $objects = New-Object System.Collections.Generic.List[string]
    $units = New-Object System.Collections.Generic.List[object]
    $reused = 0
    $index = 0
    foreach ($source in $parts.Sources) {
        $index++
        $object = if ($parts.CompileOnly) { [IO.Path]::GetFullPath($parts.Output) } else { Join-Path $work ('{0}_{1}.o' -f $index, [IO.Path]::GetFileNameWithoutExtension($source)) }
        $candidate = $baked.Names.Count -gt 0 -and -not $baked.Other
        $exactKey = $null
        $key = $null
        if ($baked.Names.Count -or $baked.Other) { $exactKey = Get-PartsDigest @('exact', (Get-UnitKey $identity $parts $source @()), $Roots) }
        if (-not $baked.Other) { $key = Get-UnitKey $identity $(if ($candidate) { $baked.Stripped } else { $parts }) $source $Roots }
        $restored = $false
        $storeKey = $null
        foreach ($lookup in @(@($key, $true), @($exactKey, $false))) {
            if (-not $lookup[0] -or $restored) { continue }
            $entry = Read-CacheEntry 'objects' $lookup[0]
            $body = if ($entry) { Get-RecordField $entry 'body' } else { $null }
            if (-not (Test-UnitEntryBody $body) -or -not (Test-UnitDependencies (Get-RecordField $body 'deps') $Roots $directories $source)) { continue }
            if ($candidate -and $lookup[1]) {
                $independent = @(Get-RecordField $body 'independentOf')
                if (@($baked.Names | Where-Object { $independent -notcontains $_ }).Count) { continue }
            }
            $restored = Restore-CacheArtifact "object-$($lookup[0])" (Get-RecordField $body 'meta') $object
        }
        if ($restored) { $reused++ } else {
            $depFile = "$object.d"
            Remove-Item -LiteralPath $object, $depFile -Force -ErrorAction SilentlyContinue
            $compileArguments = @($parts.Compile) + @('-MD', '-MF', $depFile, '-c', $source, '-o', $object)
            $commands.Add(@{ Exe = $Compiler; Arguments = $compileArguments; What = [IO.Path]::GetFileName($source) })
        }
        $objects.Add($object)
        $units.Add(@{ Key = $key; ExactKey = $exactKey; Candidate = $candidate; Object = $object; Source = $source; Restored = $restored })
    }
    $failed = @()
    if ($commands.Count) { $failed = @(Invoke-CompilerJobs $commands.ToArray() 4 $Timeout 60 -ExitCodeOnly) }
    $script:ClangBuildStats.Units += $parts.Sources.Count
    $script:ClangBuildStats.Reused += $reused
    $script:ClangBuildStats.Compiled += $commands.Count
    $script:ClangBuildStats.Builds++
    if ($failed.Count) {
        foreach ($line in $failed) { Write-Host $line }
        $global:LASTEXITCODE = 1
        return $false
    }
    foreach ($unit in $units) {
        if ($unit.Restored) { continue }
        if (-not (Test-Path -LiteralPath $unit.Object -PathType Leaf)) { $global:LASTEXITCODE = 1; return $false }
        try {
            $dependencies = Get-UnitDependencies "$($unit.Object).d" $prefix $Roots $directories $unit.Source
            if ($null -ne $dependencies) {
                $storeKey = $unit.Key
                $independentOf = @()
                if ($unit.Candidate) {
                    if (Test-MacrosUnused $unit.Source $dependencies $baked.Names $Roots) { $independentOf = @($baked.Names) } else { $storeKey = $unit.ExactKey }
                } elseif (-not $unit.Key) { $storeKey = $unit.ExactKey }
                $meta = Save-CacheArtifact "object-$storeKey" $unit.Object
                if ($meta) { $null = Write-CacheEntry 'objects' $storeKey ([ordered]@{ deps = @($dependencies); meta = $meta; independentOf = $independentOf }) }
            }
        } catch { $null = $_ }
    }
    if (-not $parts.CompileOnly) {
        $link = @($parts.Compile) + @($parts.Inputs) + @($objects) + @($parts.Link) + @('-Wno-unused-command-line-argument', '-o', $parts.Output)
        & $Compiler @link | Out-Host
        if ($global:LASTEXITCODE -ne 0) { return $false }
    }
    $script:ClangBuildStats.Seconds += $clock.Elapsed.TotalSeconds
    $caller = @(Get-PSCallStack | Where-Object { $_.ScriptName -and $_.ScriptName -notmatch '_clang_build\.ps1$|_mutation\.ps1$' } | Select-Object -First 1)
    $label = if ($caller.Count) { [IO.Path]::GetFileNameWithoutExtension($caller[0].ScriptName) } else { 'build' }
    Write-Host ('BUILD-PHASES|{0}|{1} builds, {2} units: {3} compiled, {4} reused|{5:0.0}s' -f $label, $script:ClangBuildStats.Builds, $script:ClangBuildStats.Units, $script:ClangBuildStats.Compiled, $script:ClangBuildStats.Reused, $script:ClangBuildStats.Seconds)
    return $true
}
