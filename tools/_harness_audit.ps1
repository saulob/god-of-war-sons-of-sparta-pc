# Static audit of the test scripts (tools\test_*.ps1) before anything is compiled or run: every mutation anchor (Old) must
# still be in its file, every repository file a script names must exist, and every quoted #include of a test source must
# resolve somewhere in the tree. A stale anchor found here costs a second, not the minutes the group would run first.
# Nothing is compiled or written. Works in Windows PowerShell 5.1 and PowerShell 7.

if (-not (Get-Command Import-ProcessTypes -ErrorAction SilentlyContinue)) { . (Join-Path $PSScriptRoot '_process.ps1') }

# The scripts one audit reads, each parsed once for all its checks. Null outside an audit: nothing outlives it.
$script:AuditScripts = $null
$script:AuditWorkers = 4

function Read-ScriptTree([string]$Path) {
    Import-ProcessTypes
    $full = [System.IO.Path]::GetFullPath($Path)
    if ($script:AuditScripts -and $script:AuditScripts.ContainsKey($full)) { return $script:AuditScripts[$full] }
    $tree = New-Object SosScriptTree $full
    if ($script:AuditScripts) { $script:AuditScripts[$full] = $tree }
    return $tree
}

function Get-ScriptTree([string]$Path) {
    $tree = Read-ScriptTree $Path
    if ($tree.Problem) { throw "$Path does not parse: $($tree.Problem)" }
    return $tree
}

# Every mutation of a script that names its file and the text it replaces: File, Old, Line.
function Get-MutationAnchors([string]$Path) { return (Get-ScriptTree $Path).Anchors() }

# Repository-relative files a script names for itself: File, Line.
function Get-NamedRepositoryFiles([string]$Path) { return (Get-ScriptTree $Path).NamedFiles() }

# Every file of the repository (tracked and untracked, not ignored) plus the fetched dependencies under third_party.
function Get-RepositoryFileSet([string]$Root) {
    Import-ProcessTypes
    $listing = @(& git -C $Root ls-files --cached --others --exclude-standard 2>$null)
    if ($LASTEXITCODE -ne 0) { throw 'git ls-files failed' }
    $files = New-Object SosRepositoryFiles $Root, ([string[]]$listing)
    foreach ($folder in 'third_party', 'gpu\third_party') { $files.AddSources($folder) }
    return $files
}

# Headers of sources that are fetched for the build and are not in the tree: the pinned FEX.
$script:ExternalIncludes = @{ 'src/guest_cpu_fex.cpp' = '^Common/(Config|HostFeatures)\.h$' }

# The helper libraries (tools\_*.ps1): the functions each defines and the files it dot-sources, and the first that defines each.
function Get-HelperLibraries([string]$Root) {
    $libraries = @{ Loads = @{}; Defined = @{}; Owners = @{}; Closures = @{} }
    foreach ($file in @(Get-ChildItem -LiteralPath (Join-Path $Root 'tools') -Filter '_*.ps1' -File -ErrorAction SilentlyContinue | Sort-Object Name)) {
        $tree = Read-ScriptTree $file.FullName
        $libraries.Defined[$file.Name] = @(foreach ($function in $tree.Functions) { $function.Name })
        $libraries.Loads[$file.Name] = $tree.DotSourcedNames()
        foreach ($function in $libraries.Defined[$file.Name]) { if (-not $libraries.Owners[$function]) { $libraries.Owners[$function] = $file.Name } }
    }
    return $libraries
}

# The files a library dot-sources; one that is not a helper library (build_game.ps1, updater_mutations.ps1) is read when asked for.
function Get-LibraryLoads([string]$Root, [string]$Name, $Libraries) {
    if ($null -eq $Libraries.Loads[$Name]) {
        $path = Join-Path (Join-Path $Root 'tools') $Name
        $Libraries.Loads[$Name] = $(if (Test-Path -LiteralPath $path -PathType Leaf) { , (Read-ScriptTree $path).DotSourcedNames() } else { , @() })
    }
    return $Libraries.Loads[$Name]
}

# The functions defined by the libraries that a dot-source of $Name brings in, directly or through another one.
function Get-LoadedFunctions([string]$Root, [string]$Name, $Libraries) {
    if ($null -eq $Libraries.Closures[$Name]) {
        $loaded = [ordered]@{ $Name = $true }
        for ($index = 0; $index -lt $loaded.Count; $index++) {
            foreach ($next in (Get-LibraryLoads $Root @($loaded.Keys)[$index] $Libraries)) { if ($null -eq $loaded[$next]) { $loaded[$next] = $true } }
        }
        $Libraries.Closures[$Name] = @(foreach ($library in $loaded.Keys) { if ($Libraries.Defined[$library]) { $Libraries.Defined[$library] } })
    }
    return $Libraries.Closures[$Name]
}

# Functions a script takes out of a helper library's syntax tree and defines itself with [scriptblock]::Create: only the functions
# it names in a FunctionDefinitionAst search, from a library whose file name the script spells out. A library too heavy to
# dot-source is used this way.
function Get-ExtractedHelpers($Tree, $Libraries) {
    foreach ($name in $Tree.SearchedFunctions()) {
        foreach ($library in $Libraries.Defined.Keys) { if ($Libraries.Defined[$library] -contains $name -and $Tree.Holds($library)) { $name; break } }
    }
}

# Helper functions a script calls without loading the library that defines them: found at once, not after its compiles.
function Get-MissingHelpers([string]$Root, [string]$Script, $Libraries) {
    if ((Split-Path $Script -Leaf) -like '_*') { return @() }
    $tree = Read-ScriptTree $Script
    $own = @(foreach ($function in $tree.Functions) { $function.Name }) + @(foreach ($name in $tree.DotSourcedNames()) { Get-LoadedFunctions $Root $name $Libraries }) + @(Get-ExtractedHelpers $tree $Libraries)
    $known = New-Object 'System.Collections.Generic.HashSet[string]' ([string[]]$own), ([StringComparer]::OrdinalIgnoreCase)
    return @(foreach ($call in $tree.CommandsOutside($known)) {
            $library = $Libraries.Owners[$call.Name]
            if ($library) { [pscustomobject]@{ Name = $call.Name; Line = $call.Line; Library = $library } }
        })
}

# A harness that includes Sirit needs the SPIR-V headers pinned with it, ahead of the toolchain's own copy: a system header
# hides a missing include on one host, and another version can disagree with the Sirit the port links. '' when it is right.
function Get-SpirvHeaderProblem([string]$Text) {
    $slashes = $Text -replace '\\', '/'
    $sirit = $slashes.IndexOf('third_party/sirit/include')
    if ($sirit -lt 0) { return '' }
    $pinned = $slashes.IndexOf('third_party/sirit/externals/SPIRV-Headers/include')
    if ($pinned -lt 0) { return 'includes Sirit without third_party/sirit/externals/SPIRV-Headers/include' }
    $system = [regex]::Match($slashes.Substring($sirit), '(\$prefix ''include''|-isystem\s|-I/usr)')
    if ($system.Success -and $sirit + $system.Index -lt $pinned) { return 'searches the toolchain headers before the pinned SPIR-V headers' }
    return ''
}

# The whole audit of the given scripts. Returns findings: @{ Script; Line; Kind; Text }. No script is run.
# $Report is called with the number of scripts done and the total.
function Invoke-HarnessAudit([string]$Root, [string[]]$Scripts, $Files = $null, [scriptblock]$Report = $null) {
    Import-ProcessTypes
    $script:AuditScripts = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([StringComparer]::OrdinalIgnoreCase)
    try {
        $read = @($Scripts) + @(Get-ChildItem -LiteralPath (Join-Path $Root 'tools') -Filter '_*.ps1' -File -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
        $paths = [string[]]@($read | ForEach-Object { [System.IO.Path]::GetFullPath($_) } | Sort-Object -Unique)
        foreach ($tree in [SosScriptTree]::ReadMany($paths, $script:AuditWorkers)) { $script:AuditScripts[$tree.Path] = $tree }
        return @(Find-StaleReferences $Root $Scripts $Files $Report)
    } finally { $script:AuditScripts = $null }
}

function Find-StaleReferences([string]$Root, [string[]]$Scripts, $Files, $Report) {
    if ($null -eq $Files) { $Files = Get-RepositoryFileSet $Root }
    $findings = New-Object System.Collections.Generic.List[object]
    $seenIncludes = New-Object 'System.Collections.Generic.HashSet[string]'
    $texts = @{}
    $libraries = Get-HelperLibraries $Root
    $done = 0
    foreach ($script in $Scripts) {
        if ($Report) { & $Report $done $Scripts.Count }
        $done++
        $name = Split-Path $script -Leaf
        try { $anchors = @(Get-MutationAnchors $script); $named = @(Get-NamedRepositoryFiles $script) }
        catch { $findings.Add([pscustomobject]@{ Script = $name; Line = 0; Kind = 'parse'; Text = $_.Exception.Message }); continue }
        $spirv = Get-SpirvHeaderProblem (Read-ScriptTree $script).Text
        if ($spirv) { $findings.Add([pscustomobject]@{ Script = $name; Line = 0; Kind = 'include'; Text = $spirv }) }
        foreach ($missing in @(Get-MissingHelpers $Root $script $libraries | Sort-Object Name -Unique)) {
            $findings.Add([pscustomobject]@{ Script = $name; Line = $missing.Line; Kind = 'helper'; Text = "$($missing.Name) is defined in tools\$($missing.Library), which this script does not load" })
        }
        foreach ($anchor in $anchors) {
            $candidates = @($Files.Find($anchor.File))
            if ($candidates.Count -eq 0) {
                $findings.Add([pscustomobject]@{ Script = $name; Line = $anchor.Line; Kind = 'mutation file'; Text = "the mutated file $($anchor.File) is not in the repository" })
                continue
            }
            $expected = $anchor.Old.Replace("`r`n", "`n")
            $present = $false
            foreach ($candidate in $candidates) {
                if (-not $texts.ContainsKey($candidate)) { $texts[$candidate] = $Files.Read($candidate) }
                if ($texts[$candidate].Contains($expected)) { $present = $true; break }
            }
            if (-not $present) {
                $first = ($expected.Trim() -split "`n")[0].Trim()
                if ($first.Length -gt 110) { $first = $first.Substring(0, 110) + '...' }
                $findings.Add([pscustomobject]@{ Script = $name; Line = $anchor.Line; Kind = 'mutation anchor'; Text = "the anchor is no longer in $($anchor.File): $first" })
            }
        }
        foreach ($file in $named) {
            $found = $Files.Find($file.File)
            if ($found.Count -eq 0) {
                $findings.Add([pscustomobject]@{ Script = $name; Line = $file.Line; Kind = 'missing file'; Text = "$($file.File) is not in the repository" })
            } elseif ($file.File -match '\.(c|cc|cpp)$') {
                foreach ($problem in $Files.UnresolvedIncludes($found[0], $seenIncludes, $script:ExternalIncludes)) {
                    $findings.Add([pscustomobject]@{ Script = $name; Line = $file.Line; Kind = 'include'; Text = $problem })
                }
            }
        }
    }
    return $findings.ToArray()
}

function Format-AuditFinding($Finding) {
    $where = if ($Finding.Line) { "$($Finding.Script):$($Finding.Line)" } else { $Finding.Script }
    return "[fail] audit $($Finding.Kind): $where $($Finding.Text)"
}

# The test scripts a group runs, named in its block (Invoke-Helper 'test_x.ps1' ... or '..\tests\x_tests.ps1').
function Get-GroupScripts([string]$Root, $Step) {
    $found = New-Object System.Collections.Generic.List[string]
    foreach ($match in [regex]::Matches($Step.Block.ToString(), "'((?:\.\.[\\/]tests[\\/])?[A-Za-z0-9_.-]+\.ps1)'")) {
        $relative = $match.Groups[1].Value
        $path = Join-Path (Join-Path $Root 'tools') $relative
        if (Test-Path -LiteralPath $path -PathType Leaf) { $found.Add([IO.Path]::GetFullPath($path)) }
    }
    return @($found | Select-Object -Unique)
}

function Get-AuditScriptPaths([string]$Root) {
    $paths = New-Object System.Collections.Generic.List[string]
    foreach ($pattern in 'tools\test_*.ps1', 'tools\updater_mutations.ps1', 'tests\*.ps1') {
        $directory = Split-Path (Join-Path $Root $pattern) -Parent
        if (-not (Test-Path -LiteralPath $directory -PathType Container)) { continue }
        foreach ($file in Get-ChildItem -LiteralPath $directory -Filter (Split-Path $pattern -Leaf) -File) { $paths.Add($file.FullName) }
    }
    return $paths.ToArray()
}
