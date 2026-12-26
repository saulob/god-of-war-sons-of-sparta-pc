# Static audit of the test scripts (tools\test_*.ps1) before anything is compiled or run: every mutation anchor (Old) must
# still be in its file, every repository file a script names must exist, and every quoted #include of a test source must
# resolve somewhere in the tree. A stale anchor found here costs a second, not the minutes the group would run first.
# Nothing is compiled or written. Works in Windows PowerShell 5.1 and PowerShell 7.

# The text of a constant expression: a string, a + of constants, a parenthesis, a variable the script assigned a constant.
function Get-ConstantText($Ast, [hashtable]$Variables) {
    if ($null -eq $Ast) { return $null }
    if ($Ast -is [System.Management.Automation.Language.StringConstantExpressionAst]) { return $Ast.Value }
    if ($Ast -is [System.Management.Automation.Language.ExpandableStringExpressionAst]) {
        if ($Ast.NestedExpressions.Count -eq 0) { return $Ast.Value }
        return $null
    }
    if ($Ast -is [System.Management.Automation.Language.ParenExpressionAst]) { return (Get-ConstantText $Ast.Pipeline $Variables) }
    if ($Ast -is [System.Management.Automation.Language.CommandExpressionAst]) { return (Get-ConstantText $Ast.Expression $Variables) }
    if ($Ast -is [System.Management.Automation.Language.PipelineAst]) {
        if ($Ast.PipelineElements.Count -ne 1 -or $Ast.PipelineElements[0] -isnot [System.Management.Automation.Language.CommandExpressionAst]) { return $null }
        return (Get-ConstantText $Ast.PipelineElements[0].Expression $Variables)
    }
    if ($Ast -is [System.Management.Automation.Language.BinaryExpressionAst] -and $Ast.Operator -eq 'Plus') {
        $left = Get-ConstantText $Ast.Left $Variables
        $right = Get-ConstantText $Ast.Right $Variables
        if ($null -eq $left -or $null -eq $right) { return $null }
        return $left + $right
    }
    if ($Ast -is [System.Management.Automation.Language.VariableExpressionAst] -and $Variables.ContainsKey($Ast.VariablePath.UserPath)) {
        return $Variables[$Ast.VariablePath.UserPath]
    }
    return $null
}

function Get-ScriptAst([string]$Path) {
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($Path, [ref]$null, [ref]$errors)
    if ($errors -and $errors.Count) { throw "$Path does not parse: $($errors[0].Message)" }
    return $ast
}

# Variables the script assigns one constant string to anywhere ($hostModule = 'src/host_module.c').
function Get-ConstantVariables($Ast) {
    $table = @{}
    $assignments = $Ast.FindAll({ param($node) $node -is [System.Management.Automation.Language.AssignmentStatementAst] -and $node.Left -is [System.Management.Automation.Language.VariableExpressionAst] }, $true)
    foreach ($assignment in $assignments) {
        $name = $assignment.Left.VariablePath.UserPath
        $text = Get-ConstantText $assignment.Right $table
        if ($null -ne $text -and $text.Length -lt 260) {
            if ($table.ContainsKey($name) -and $table[$name] -ne $text) { $table[$name] = $null } else { $table[$name] = $text }
        }
    }
    foreach ($name in @($table.Keys)) { if ($null -eq $table[$name]) { $table.Remove($name) } }
    return $table
}

# Every mutation of a script that names its file and the text it replaces: @{ File; Old; Line }.
function Get-MutationAnchors([string]$Path) {
    $ast = Get-ScriptAst $Path
    $variables = Get-ConstantVariables $ast
    $anchors = New-Object System.Collections.Generic.List[object]
    foreach ($table in $ast.FindAll({ param($node) $node -is [System.Management.Automation.Language.HashtableAst] }, $true)) {
        $entries = @{}
        foreach ($pair in $table.KeyValuePairs) {
            $key = Get-ConstantText $pair.Item1 $variables
            if ($key) { $entries[$key] = $pair.Item2 }
        }
        if (-not ($entries.ContainsKey('Old') -and $entries.ContainsKey('File'))) { continue }
        $old = Get-ConstantText $entries['Old'] $variables
        $file = Get-ConstantText $entries['File'] $variables
        if ($null -eq $old -or $null -eq $file -or -not $old.Trim() -or $file -notmatch '\.[A-Za-z]+$') { continue }
        $anchors.Add([pscustomobject]@{ File = $file; Old = $old; Line = $table.Extent.StartLineNumber })
    }
    return $anchors.ToArray()
}

# Repository-relative files a script names for itself: Join-Path $root 'tests\x.cpp', and lists of such paths (the files a
# workspace copies). Paths of other trees (the TRG launcher's own src\) and regular expressions are not read as repository files.
function Get-NamedRepositoryFiles([string]$Path) {
    $ast = Get-ScriptAst $Path
    $pattern = '^(src|launcher|gpu|tests|tools|scripts|android|docs)[\\/][A-Za-z0-9_./\\+-]+\.(c|cc|cpp|h|hpp|inc|py|ps1|sh|cmake|json|java|md|txt)$'
    $variables = Get-ConstantVariables $ast
    $found = New-Object System.Collections.Generic.List[object]
    $add = {
        param($Value, $Line)
        if ($Value -and $Value -match $pattern -and $Value -notmatch '[*?]|\\\.|\\\\') { $found.Add([pscustomobject]@{ Path = $Value; Line = $Line }) }
    }
    foreach ($command in $ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] }, $true)) {
        $elements = @($command.CommandElements)
        if ($elements.Count -lt 3 -or $elements[0].Extent.Text -ne 'Join-Path') { continue }
        $base = $elements[1]
        if ($base -isnot [System.Management.Automation.Language.VariableExpressionAst] -or $base.VariablePath.UserPath -notmatch '(?i)^(script:)?(root|repo|reporoot|repositoryroot)$') { continue }
        & $add (Get-ConstantText $elements[2] $variables) $command.Extent.StartLineNumber
    }
    foreach ($list in $ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.ArrayLiteralAst] }, $true)) {
        $values = @($list.Elements | ForEach-Object { Get-ConstantText $_ $variables })
        if ($values.Count -lt 2 -or @($values | Where-Object { -not $_ -or $_ -notmatch $pattern }).Count) { continue }
        foreach ($value in $values) { & $add $value $list.Extent.StartLineNumber }
    }
    return $found.ToArray()
}

# Every file of the repository (tracked and untracked, not ignored) plus the fetched dependencies under third_party, as slash
# paths, with an index by file name for the suffix lookups.
function Get-RepositoryFileSet([string]$Root) {
    $listing = & git -C $Root ls-files --cached --others --exclude-standard 2>$null
    if ($LASTEXITCODE -ne 0) { throw 'git ls-files failed' }
    $set = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    foreach ($line in $listing) { if ($line) { [void]$set.Add(($line -replace '\\', '/')) } }
    $prefix = [IO.Path]::GetFullPath($Root).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    foreach ($relative in 'third_party', 'gpu\third_party') {
        $third = Join-Path $Root $relative
        if (-not (Test-Path -LiteralPath $third -PathType Container)) { continue }
        foreach ($file in [IO.Directory]::EnumerateFiles($third, '*', [IO.SearchOption]::AllDirectories)) {
            if ($file -match '\.(h|hpp|inc|c|cc|cpp)$') { [void]$set.Add(($file.Substring($prefix.Length) -replace '\\', '/')) }
        }
    }
    $byName = @{}
    foreach ($path in $set) {
        $leaf = $path.Substring($path.LastIndexOf('/') + 1).ToLowerInvariant()
        if (-not $byName.ContainsKey($leaf)) { $byName[$leaf] = New-Object System.Collections.Generic.List[string] }
        $byName[$leaf].Add($path)
    }
    return [pscustomobject]@{ Root = $Root; Set = $set; ByName = $byName }
}

function Find-RepositoryFile($Files, [string]$Relative) {
    $normal = (($Relative -replace '\\', '/') -replace '/{2,}', '/').TrimStart('/')
    if ($Files.Set.Contains($normal)) { return @($normal) }
    if ($Files.Root -and (Test-Path -LiteralPath (Join-Path $Files.Root $normal) -PathType Leaf)) { return @($normal) }
    $leaf = $normal.Substring($normal.LastIndexOf('/') + 1).ToLowerInvariant()
    if (-not $Files.ByName.ContainsKey($leaf)) { return @() }
    $suffix = '/' + $normal
    return @($Files.ByName[$leaf] | Where-Object { $_.EndsWith($suffix, [StringComparison]::OrdinalIgnoreCase) })
}

# a/b/../c.h -> a/c.h
function Resolve-RelativePath([string]$Path) {
    $parts = New-Object System.Collections.Generic.List[string]
    foreach ($part in ($Path -replace '\\', '/').Split('/')) {
        if ($part -eq '..') { if ($parts.Count) { $parts.RemoveAt($parts.Count - 1) } }
        elseif ($part -and $part -ne '.') { $parts.Add($part) }
    }
    return ($parts -join '/')
}

function Read-AuditText([string]$Root, [string]$Relative) {
    return ([IO.File]::ReadAllText((Join-Path $Root $Relative))).Replace("`r`n", "`n")
}

# Headers of sources that are fetched for the build and are not in the tree: the pinned FEX.
$script:ExternalIncludes = @{ 'src/guest_cpu_fex.cpp' = '^Common/(Config|HostFeatures)\.h$' }

# Quoted includes of a C or C++ file that resolve nowhere: beside the includer, or under any folder of the tree.
function Get-UnresolvedIncludes([string]$Root, $Files, [string]$Relative, $Seen) {
    $problems = New-Object System.Collections.Generic.List[string]
    $stack = New-Object System.Collections.Generic.Stack[string]
    $stack.Push($Relative)
    while ($stack.Count) {
        $current = $stack.Pop()
        if (-not $Seen.Add($current)) { continue }
        $text = Read-AuditText $Root $current
        foreach ($match in [regex]::Matches($text, '(?m)^\s*#\s*include\s+"([^"]+)"')) {
            $name = $match.Groups[1].Value
            if ($script:ExternalIncludes.ContainsKey($current) -and $name -match $script:ExternalIncludes[$current]) { continue }
            $beside = Resolve-RelativePath (([IO.Path]::GetDirectoryName($current) -replace '\\', '/') + '/' + $name)
            $resolved = @(if ($Files.Set.Contains($beside)) { $beside } else { Find-RepositoryFile $Files $name })
            if ($resolved.Count -eq 0) { $problems.Add("${current}: #include `"$name`" exists nowhere in the tree"); continue }
            $next = $resolved[0]
            if ($next -match '\.(h|hpp|inc)$' -and $next -notmatch '(^|/)third_party/' -and -not $Seen.Contains($next)) { $stack.Push($next) }
        }
    }
    return $problems.ToArray()
}

# The string values a variable can have at a use: the items of an enclosing foreach, or a constant list assigned to it.
function Get-VariableConstants($Tree, $Use, [string]$Name, [int]$Depth = 0) {
    $values = New-Object System.Collections.Generic.List[string]
    if ($Depth -gt 3) { return @() }
    $isString = { param($n) $n -is [System.Management.Automation.Language.StringConstantExpressionAst] }
    for ($node = $Use.Parent; $node; $node = $node.Parent) {
        if ($node -is [System.Management.Automation.Language.ForEachStatementAst] -and $node.Variable.VariablePath.UserPath -eq $Name) {
            foreach ($item in $node.Condition.FindAll($isString, $true)) { $values.Add($item.Value) }
            foreach ($source in $node.Condition.FindAll({ param($n) $n -is [System.Management.Automation.Language.VariableExpressionAst] }, $true)) {
                foreach ($item in @(Get-VariableConstants $Tree $node $source.VariablePath.UserPath ($Depth + 1))) { $values.Add($item) }
            }
        }
    }
    foreach ($assignment in $Tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.AssignmentStatementAst] }, $true)) {
        if ($assignment.Left -is [System.Management.Automation.Language.VariableExpressionAst] -and $assignment.Left.VariablePath.UserPath -eq $Name) {
            foreach ($item in $assignment.Right.FindAll($isString, $true)) { $values.Add($item.Value) }
        }
    }
    return $values.ToArray()
}

# The script files a script dot-sources, by file name: literal names, and names built from a variable that holds constants.
function Get-DotSourcedNames($Tree) {
    $names = New-Object System.Collections.Generic.List[string]
    $dots = $Tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] -and $n.InvocationOperator -eq [System.Management.Automation.Language.TokenKind]::Dot }, $true)
    foreach ($dot in $dots) {
        foreach ($text in $dot.FindAll({ param($n) $n -is [System.Management.Automation.Language.StringConstantExpressionAst] }, $true)) {
            if ($text.Value -match '\.ps1$') { $names.Add([IO.Path]::GetFileName($text.Value.Replace('\', '/'))) }
        }
        foreach ($text in $dot.FindAll({ param($n) $n -is [System.Management.Automation.Language.ExpandableStringExpressionAst] }, $true)) {
            $candidates = @($text.Value)
            foreach ($variable in @($text.NestedExpressions | Where-Object { $_ -is [System.Management.Automation.Language.VariableExpressionAst] })) {
                $name = $variable.VariablePath.UserPath
                $values = @(Get-VariableConstants $Tree $text $name)
                $candidates = @(foreach ($candidate in $candidates) {
                        if (-not $values.Count) { continue }
                        foreach ($value in $values) { $candidate.Replace("`${$name}", $value).Replace("`$$name", $value) }
                    })
            }
            foreach ($candidate in $candidates) {
                if ($candidate -match '\.ps1$' -and $candidate -notmatch '\$') { $names.Add([IO.Path]::GetFileName($candidate.Replace('\', '/'))) }
            }
        }
    }
    return @($names | Select-Object -Unique)
}

# The helper libraries (tools\_*.ps1): the functions each defines and the files it dot-sources.
function Get-HelperLibraries([string]$Root) {
    $libraries = @{}
    foreach ($file in @(Get-ChildItem -LiteralPath (Join-Path $Root 'tools') -Filter '_*.ps1' -File -ErrorAction SilentlyContinue)) {
        $tokens = $null; $errors = $null
        $tree = [System.Management.Automation.Language.Parser]::ParseFile($file.FullName, [ref]$tokens, [ref]$errors)
        $defined = @($tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true) | ForEach-Object { $_.Name })
        $libraries[$file.Name] = [pscustomobject]@{ Defined = $defined; Loads = @(Get-DotSourcedNames $tree) }
    }
    return $libraries
}

# The files a library dot-sources when it is not one of the helper libraries (build_game.ps1, updater_mutations.ps1).
function Get-LibraryLoads([string]$Root, [string]$Name) {
    $path = Join-Path (Join-Path $Root 'tools') $Name
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return @() }
    $tokens = $null; $errors = $null
    return @(Get-DotSourcedNames ([System.Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)))
}

# Functions a script takes out of a helper library's syntax tree and defines itself with [scriptblock]::Create: only the functions
# it names in a FunctionDefinitionAst search, from a library whose file name the script spells out, and only when it also creates
# the script block. A library too heavy to dot-source is used this way.
function Get-ExtractedHelpers($Tree, $Libraries) {
    $creates = @($Tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.InvokeMemberExpressionAst] -and $n.Static -and $n.Member.Extent.Text -eq 'Create' -and $n.Expression.Extent.Text -match '(?i)^\[(System\.Management\.Automation\.)?scriptblock\]$' }, $true))
    if ($creates.Count -eq 0) { return @() }
    $strings = @($Tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.StringConstantExpressionAst] }, $true) | ForEach-Object { $_.Value })
    $found = New-Object System.Collections.Generic.List[string]
    $searches = $Tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.InvokeMemberExpressionAst] -and $n.Member.Extent.Text -in 'Find', 'FindAll' -and $n.Arguments.Count -ge 1 -and $n.Arguments[0] -is [System.Management.Automation.Language.ScriptBlockExpressionAst] -and $n.Arguments[0].Extent.Text -match 'FunctionDefinitionAst' }, $true)
    foreach ($search in $searches) {
        foreach ($match in [regex]::Matches($search.Arguments[0].Extent.Text, "\.Name\s+-eq\s+'([^']+)'")) {
            $name = $match.Groups[1].Value
            $owners = @($Libraries.Keys | Where-Object { $Libraries[$_].Defined -contains $name })
            if (@($owners | Where-Object { $strings -contains $_ }).Count) { $found.Add($name) }
        }
    }
    return @($found | Select-Object -Unique)
}

# Helper functions a script calls without loading the library that defines them: found at once, not after its compiles.
function Get-MissingHelpers([string]$Root, [string]$Script, $Libraries) {
    if ((Split-Path $Script -Leaf) -like '_*') { return @() }
    $tokens = $null; $errors = $null
    $tree = [System.Management.Automation.Language.Parser]::ParseFile($Script, [ref]$tokens, [ref]$errors)
    $own = @($tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true) | ForEach-Object { $_.Name })
    $loaded = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    $pending = New-Object System.Collections.Generic.Queue[string]
    foreach ($name in (Get-DotSourcedNames $tree)) { $pending.Enqueue($name) }
    while ($pending.Count) {
        $name = $pending.Dequeue()
        if (-not $loaded.Add($name)) { continue }
        $next = if ($Libraries.ContainsKey($name)) { $Libraries[$name].Loads } else { Get-LibraryLoads $Root $name }
        foreach ($item in $next) { $pending.Enqueue($item) }
    }
    $available = @($loaded | ForEach-Object { if ($Libraries.ContainsKey($_)) { $Libraries[$_].Defined } }) + @(Get-ExtractedHelpers $tree $Libraries)
    $missing = New-Object System.Collections.Generic.List[object]
    foreach ($call in $tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] }, $true)) {
        $name = $call.GetCommandName()
        if (-not $name -or $own -contains $name -or $available -contains $name) { continue }
        $owner = @($Libraries.Keys | Where-Object { $Libraries[$_].Defined -contains $name } | Sort-Object)
        if ($owner.Count) { $missing.Add([pscustomobject]@{ Name = $name; Line = $call.Extent.StartLineNumber; Library = $owner[0] }) }
    }
    return $missing.ToArray()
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
function Invoke-HarnessAudit([string]$Root, [string[]]$Scripts, $Files = $null) {
    if ($null -eq $Files) { $Files = Get-RepositoryFileSet $Root }
    $findings = New-Object System.Collections.Generic.List[object]
    $seenIncludes = New-Object 'System.Collections.Generic.HashSet[string]'
    $texts = @{}
    $libraries = Get-HelperLibraries $Root
    foreach ($script in $Scripts) {
        $name = Split-Path $script -Leaf
        try { $anchors = @(Get-MutationAnchors $script); $named = @(Get-NamedRepositoryFiles $script) }
        catch { $findings.Add([pscustomobject]@{ Script = $name; Line = 0; Kind = 'parse'; Text = $_.Exception.Message }); continue }
        $spirv = Get-SpirvHeaderProblem ([IO.File]::ReadAllText($script))
        if ($spirv) { $findings.Add([pscustomobject]@{ Script = $name; Line = 0; Kind = 'include'; Text = $spirv }) }
        foreach ($missing in @(Get-MissingHelpers $Root $script $libraries | Sort-Object Name -Unique)) {
            $findings.Add([pscustomobject]@{ Script = $name; Line = $missing.Line; Kind = 'helper'; Text = "$($missing.Name) is defined in tools\$($missing.Library), which this script does not load" })
        }
        foreach ($anchor in $anchors) {
            $candidates = @(Find-RepositoryFile $Files $anchor.File)
            if ($candidates.Count -eq 0) {
                $findings.Add([pscustomobject]@{ Script = $name; Line = $anchor.Line; Kind = 'mutation file'; Text = "the mutated file $($anchor.File) is not in the repository" })
                continue
            }
            $expected = $anchor.Old.Replace("`r`n", "`n")
            $present = $false
            foreach ($candidate in $candidates) {
                if (-not $texts.ContainsKey($candidate)) { $texts[$candidate] = Read-AuditText $Root $candidate }
                if ($texts[$candidate].Contains($expected)) { $present = $true; break }
            }
            if (-not $present) {
                $first = ($expected.Trim() -split "`n")[0].Trim()
                if ($first.Length -gt 110) { $first = $first.Substring(0, 110) + '...' }
                $findings.Add([pscustomobject]@{ Script = $name; Line = $anchor.Line; Kind = 'mutation anchor'; Text = "the anchor is no longer in $($anchor.File): $first" })
            }
        }
        foreach ($file in $named) {
            if (@(Find-RepositoryFile $Files $file.Path).Count -eq 0) {
                $findings.Add([pscustomobject]@{ Script = $name; Line = $file.Line; Kind = 'missing file'; Text = "$($file.Path) is not in the repository" })
            } elseif ($file.Path -match '\.(c|cc|cpp)$') {
                $relative = @(Find-RepositoryFile $Files $file.Path)[0]
                foreach ($problem in (Get-UnresolvedIncludes $Root $Files $relative $seenIncludes)) {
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
