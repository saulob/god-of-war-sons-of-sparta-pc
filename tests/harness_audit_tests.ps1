# The static audit of the test scripts (tools\_harness_audit.ps1) on a synthetic tree: it must report a stale mutation anchor,
# a mutated or named file that does not exist and a quoted include that exists nowhere, and stay quiet when everything
# resolves. The last check runs it on the scripts of this repository. Nothing is compiled or run.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $root 'tools\_common.ps1')
. (Join-Path $root 'tools\_test_links.ps1')
. (Join-Path $root 'tools\_harness_audit.ps1')
$failures = 0
$checks = 0
function Check([bool]$Ok, [string]$What) {
    $script:checks++
    if (-not $Ok) { $script:failures++; Write-Output "FAIL $What" }
}

function New-FileSet([string]$Base, [string[]]$Paths) {
    $set = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    $byName = @{}
    foreach ($path in $Paths) {
        [void]$set.Add($path)
        $leaf = $path.Substring($path.LastIndexOf('/') + 1).ToLowerInvariant()
        if (-not $byName.ContainsKey($leaf)) { $byName[$leaf] = New-Object System.Collections.Generic.List[string] }
        $byName[$leaf].Add($path)
    }
    return [pscustomobject]@{ Root = $Base; Set = $set; ByName = $byName }
}

$temp = New-SosTestDirectory 'harness_audit'
try {
    $files = [ordered]@{
        'src/a.c' = "#include `"a.h`"`nint a(void) { return 1; }`n"
        'src/a.h' = "#include `"b.h`"`n"
        'src/b.h' = "#pragma once`n"
        'src/broken.c' = "#include `"nowhere.h`"`n"
        'src/uses_relative.c' = "#include `"../src/b.h`"`n"
        'src/hdr.h' = "#include `"b.h`"`n#include `"c.h`"`n"
        'src/c.h' = "#pragma once`n"
        'tests/t.cpp' = "int main() { return 0; }`n"
    }
    foreach ($name in $files.Keys) {
        $path = Join-Path $temp $name
        New-Item -ItemType Directory -Force -Path (Split-Path $path -Parent) | Out-Null
        [IO.File]::WriteAllText($path, $files[$name])
    }
    $set = New-FileSet $temp @($files.Keys)

    function Invoke-Audit([string]$Script) {
        $path = Join-Path $temp 'tools\test_x.ps1'
        New-Item -ItemType Directory -Force -Path (Split-Path $path -Parent) | Out-Null
        [IO.File]::WriteAllText($path, $Script)
        return ,@(Invoke-HarnessAudit $temp @($path) $set)
    }

    $clean = Invoke-Audit @'
$m = @{ Name = 'one'; File = 'src/a.c'; Old = 'return 1;'; New = 'return 2;' }
$x = Join-Path $root 'src\a.c'
$y = Join-Path $root 'src\uses_relative.c'
'@
    Check ($clean.Count -eq 0) 'a script whose anchors, files and includes resolve has no finding'

    [IO.File]::WriteAllText((Join-Path $temp 'tools\_mutation.ps1'), "function Invoke-TimedProgram([string]`$File) { }`n")
    [IO.File]::WriteAllText((Join-Path $temp 'tools\_gpu.ps1'), ". (Join-Path `$PSScriptRoot '_mutation.ps1')`n")
    $unloaded = Invoke-Audit "`$r = Invoke-TimedProgram 'x.exe'`n"
    Check ($unloaded.Count -eq 1 -and $unloaded[0].Kind -eq 'helper' -and $unloaded[0].Line -eq 1 -and $unloaded[0].Text -match 'Invoke-TimedProgram.*_mutation\.ps1') 'a helper called without loading its library is reported'
    Check ((Invoke-Audit ". (Join-Path `$PSScriptRoot '_mutation.ps1')`n`$r = Invoke-TimedProgram 'x.exe'`n").Count -eq 0) 'a helper from a loaded library is not a finding'
    Check ((Invoke-Audit ". (Join-Path `$PSScriptRoot '_gpu.ps1')`n`$r = Invoke-TimedProgram 'x.exe'`n").Count -eq 0) 'a helper from a library loaded by another library is not a finding'
    [IO.File]::WriteAllText((Join-Path $temp 'tools\plain_lib.ps1'), ". (Join-Path `$PSScriptRoot '_mutation.ps1')`n")
    $call = "`$r = Invoke-TimedProgram 'x.exe'`n"
    Check ((Invoke-Audit ("`$tools = Join-Path `$PSScriptRoot '..\tools'`nforeach (`$file in '_common', '_mutation') {`n    . (Join-Path `$tools `"`$file.ps1`")`n}`n" + $call)).Count -eq 0) 'libraries loaded by a foreach over names with an interpolated file name are found'
    Check ((Invoke-Audit ("`$names = '_gpu', '_other'`nforeach (`$n in `$names) { . (Join-Path `$PSScriptRoot `"`${n}.ps1`") }`n" + $call)).Count -eq 0) 'a foreach over a variable that holds the names is resolved, with braces too'
    Check ((Invoke-Audit ("function Load {`n    . (Join-Path `$PSScriptRoot '_mutation.ps1')`n}`n" + $call)).Count -eq 0) 'an indented dot-source inside a function counts'
    Check ((Invoke-Audit (". (Join-Path `$root 'tools\_mutation.ps1')`n" + $call)).Count -eq 0) 'a library named by a relative tools path counts'
    Check ((Invoke-Audit (". (Join-Path `$PSScriptRoot 'plain_lib.ps1')`n" + $call)).Count -eq 0) 'a library loaded by a plain script it dot-sources counts'
    Check ((Invoke-Audit ("foreach (`$file in '_common', '_other') {`n    . (Join-Path `$PSScriptRoot `"`$file.ps1`")`n}`n" + $call)).Count -eq 1) 'a foreach that never names the defining library still reports the helper'
    Check ((Invoke-Audit ("foreach (`$file in `$unknown) {`n    . (Join-Path `$PSScriptRoot `"`$file.ps1`")`n}`n" + $call)).Count -eq 1) 'a dot-source whose names cannot be resolved is not trusted'
    Check ((Invoke-Audit "function Invoke-TimedProgram { }`nInvoke-TimedProgram 'x'`n").Count -eq 0) 'a helper the script defines itself is not a finding'

    function New-Extraction([string]$Library = '_mutation.ps1', [string]$Name = 'Invoke-TimedProgram', [bool]$Create = $true, [bool]$Search = $true, [string]$Called = 'Invoke-TimedProgram') {
        $lines = @("`$tree = [Management.Automation.Language.Parser]::ParseFile((Join-Path `$PSScriptRoot '$Library'), [ref]`$null, [ref]`$null)")
        if ($Search) { $lines += "`$f = `$tree.Find({ param(`$node) `$node -is [Management.Automation.Language.FunctionDefinitionAst] -and `$node.Name -eq '$Name' }, `$true)" } else { $lines += "`$f = `$tree" }
        $lines += $(if ($Create) { '. ([scriptblock]::Create($f.Extent.Text))' } else { '$text = $f.Extent.Text' })
        $lines += "`$r = $Called 'x.exe'"
        return ($lines -join "`n") + "`n"
    }
    Check ((Invoke-Audit (New-Extraction)).Count -eq 0) 'a function taken from a library syntax tree and defined with a script block is not a finding'
    Check ((Invoke-Audit (New-Extraction -Create $false)).Count -eq 1) 'a function found in a syntax tree but never defined is still reported'
    Check ((Invoke-Audit (New-Extraction -Search $false)).Count -eq 1) 'a script block created without a search for the function is still reported'
    Check ((Invoke-Audit (New-Extraction -Library '_gpu.ps1')).Count -eq 1) 'a function searched in a library that does not define it is still reported'
    Check ((Invoke-Audit (New-Extraction -Name 'Other-Function')).Count -eq 1) 'a function that is not the one searched for is still reported'
    Check ((Invoke-Audit ((New-Extraction) -replace "'_mutation.ps1'", "`$library")).Count -eq 1) 'a library the script does not spell out is not trusted'

    $stale = Invoke-Audit @'
$m = @{ Name = 'one'; File = 'src/a.c'; Old = 'return 7;'; New = 'return 2;' }
'@
    Check ($stale.Count -eq 1 -and $stale[0].Kind -eq 'mutation anchor' -and $stale[0].Text -match 'return 7') 'a mutation anchor that left its file is reported'
    Check ((Format-AuditFinding $stale[0]) -match '^\[fail\] audit mutation anchor: test_x\.ps1:1 ') 'the finding is a [fail] line with script and line'

    $anchorAcrossLines = Invoke-Audit "`$m = @{ File = 'src/a.c'; Old = `"int a(void) {`n    return 1;`"; New = 'x' }"
    Check ($anchorAcrossLines.Count -eq 1) 'a multi-line anchor with changed indentation is reported'

    $crlf = Invoke-Audit "`$m = @{ File = 'src/a.c'; Old = `"int a(void) { return 1; }`"; New = 'x' }"
    Check ($crlf.Count -eq 0) 'an anchor that is in the file passes whatever its line endings'

    $variable = Invoke-Audit @'
$target = 'src/a.c'
$old = 'return 9;'
$m = @{ File = $target; Old = $old; New = 'x' }
'@
    Check ($variable.Count -eq 1 -and $variable[0].Kind -eq 'mutation anchor') 'anchors held in variables are resolved'

    $missingFile = Invoke-Audit @'
$m = @{ File = 'src/gone.c'; Old = 'x'; New = 'y' }
'@
    Check ($missingFile.Count -eq 1 -and $missingFile[0].Kind -eq 'mutation file') 'a mutated file that does not exist is reported'

    $named = Invoke-Audit @'
$x = Join-Path $root 'tests\missing_tests.cpp'
'@
    Check ($named.Count -eq 1 -and $named[0].Kind -eq 'missing file' -and $named[0].Text -match 'missing_tests\.cpp') 'a repository file the script names is checked'

    $include = Invoke-Audit @'
$x = Join-Path $root 'src\broken.c'
'@
    Check ($include.Count -eq 1 -and $include[0].Kind -eq 'include' -and $include[0].Text -match 'nowhere\.h') 'a quoted include that exists nowhere is reported'

    $dynamic = Invoke-Audit @'
$m = @{ File = $unknownPath; Old = $unknownText; New = 'x' }
'@
    Check ($dynamic.Count -eq 0) 'what cannot be known statically is not guessed'

    $broken = Invoke-Audit '$x = @{ File = '
    Check ($broken.Count -eq 1 -and $broken[0].Kind -eq 'parse') 'a script that does not parse is a finding, not a crash'

    $sirit = "'-I', (Join-Path `$gpu 'third_party/sirit/include')"
    $pinned = "'-I', (Join-Path `$gpu 'third_party/sirit/externals/SPIRV-Headers/include')"
    $toolchain = "'-I', (Join-Path `$prefix 'include')"
    $unpinned = Invoke-Audit "`$x = @($sirit, $toolchain)`n"
    Check ($unpinned.Count -eq 1 -and $unpinned[0].Kind -eq 'include' -and $unpinned[0].Text -match 'SPIRV-Headers') 'a harness that includes Sirit without its pinned SPIR-V headers is reported'
    Check ((Invoke-Audit "`$x = @($sirit, $toolchain, $pinned)`n").Count -eq 1) 'the toolchain headers before the pinned SPIR-V headers are reported'
    Check ((Invoke-Audit "`$x = @($sirit, $pinned, $toolchain)`n").Count -eq 0) 'the pinned SPIR-V headers ahead of the toolchain are no finding'

    $paths = @(Get-GroupScripts $temp ([pscustomobject]@{ Name = 'g'; Block = { Invoke-Helper 'test_x.ps1' 'host' } }))
    Check ($paths.Count -eq 1 -and (Split-Path $paths[0] -Leaf) -eq 'test_x.ps1') 'the script of a group is found from its block'
    Check ((Resolve-RelativePath 'a/b/../c/./d.h') -eq 'a/c/d.h') 'relative include paths are normalised'

    $synthetic = @'
$x = Join-Path $fixture 'src/only_in_fixture.cpp'
Set-TreeFile 'tests/only_in_fixture.cpp' 'int a;'
'@
    Check ((Invoke-Audit $synthetic).Count -eq 0) 'files of a tree the script builds are accepted'
    $mixed = Invoke-Audit ($synthetic + "`n`$y = Join-Path `$repo 'tests\gone_tests.cpp'`nforeach (`$f in 'src/gone_a.c', 'src/gone_b.c') { }")
    Check ($mixed.Count -eq 3 -and @($mixed | Where-Object { $_.Kind -eq 'missing file' -and $_.Text -match 'gone_' }).Count -eq 3) 'missing repository files beside synthetic ones are still reported, joined or listed'

    [IO.File]::WriteAllText((Join-Path $temp 'tests\bad_tests.ps1'), "`$x = Join-Path `$root 'tests\gone_tests.cpp'`n")
    $named = @(Get-GroupScripts $temp ([pscustomobject]@{ Name = 'g'; Block = { Invoke-Helper '..\tests\bad_tests.ps1' 'host' } }))
    $byRunner = @(Invoke-HarnessAudit $temp $named $set)
    $bySuite = @(Invoke-HarnessAudit $temp @(Get-AuditScriptPaths $temp) $set | Where-Object { $_.Script -eq 'bad_tests.ps1' })
    Check ($byRunner.Count -eq 1 -and $bySuite.Count -eq 1 -and $byRunner[0].Text -eq $bySuite[0].Text) "a script under tests gets the same finding from the runner audit and from the suite audit ($($byRunner.Count) and $($bySuite.Count))"
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}

# Cleanup of the harnesses: every folder is created and removed through the ownership helpers, never by a raw recursive delete.
# The fixtures below reproduce what each family of harness leaves behind (objects, executables, mutation folders, installs); all
# of them live in an owned folder and nothing outside it is touched.
function Test-Refused([scriptblock]$Action) {
    try { $null = & $Action 6>$null; return $false } catch { return $true }
}
function Write-Text([string]$Path, [string]$Text = 'x') {
    $null = New-Item -ItemType Directory -Force -Path (Split-Path $Path -Parent)
    [IO.File]::WriteAllText($Path, $Text)
}

function Invoke-ChildShell([string]$Shell, [string]$Script, [string[]]$Arguments) {
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $text = & $Shell -NoProfile -ExecutionPolicy Bypass -File $Script @Arguments 2>&1 | Out-String; return [pscustomobject]@{ Code = $LASTEXITCODE; Output = $text } } finally { $ErrorActionPreference = $saved }
}

$strangerTemp = $null
$isolation = New-SosTestDirectory 'isolation'
try {
    $fixtureBuild = Join-Path $isolation 'repo\build'
    $null = New-Item -ItemType Directory -Force -Path $fixtureBuild
    $keep = Join-Path $fixtureBuild 'keep.txt'
    Write-Text $keep 'keep'
    $target = Join-Path $isolation 'outside'
    Write-Text (Join-Path $target 'precious.txt') 'precious'
    $precious = Join-Path $target 'precious.txt'

    # Build fixtures (the install and update harnesses): created per run, removed by the run that created them.
    $fixture = New-SosBuildFixture 'install' $fixtureBuild
    Write-Text (Join-Path $fixture 'game\data\a.bin')
    Write-Text (Join-Path $fixture 'updates\1.01\b.bin')
    $readOnly = Join-Path $fixture 'game\ro.bin'
    Write-Text $readOnly 'ro'
    [IO.File]::SetAttributes($readOnly, [IO.FileAttributes]::ReadOnly)
    $second = New-SosBuildFixture 'install' $fixtureBuild
    Check ($fixture -ne $second -and (Split-Path $fixture -Parent) -eq (Split-Path $second -Parent)) 'two runs of one harness get two different fixture folders'
    Remove-SosBuildFixture $fixture
    Check (-not (Test-Path -LiteralPath $fixture) -and (Test-Path -LiteralPath $second) -and (Test-Path -LiteralPath $keep)) 'a build fixture is removed with its read-only files and neither the other run''s fixture nor the data beside it'
    Remove-SosBuildFixture $fixture
    Check $true 'a fixture that is gone is no error'
    Remove-SosBuildFixture $second

    Check ((Test-Refused { New-SosBuildFixture '' $fixtureBuild }) -and (Test-Refused { New-SosBuildFixture '..' $fixtureBuild }) -and (Test-Refused { New-SosBuildFixture 'a\b' $fixtureBuild })) 'an empty, parent or nested fixture name is refused'
    Check (Test-Refused { New-SosBuildFixture 'x' (Join-Path $isolation 'missing') }) 'a fixture base that does not exist is refused'

    $stranger = Join-Path $fixtureBuild ('sos_install_test_' + [guid]::NewGuid().ToString('N'))
    Write-Text (Join-Path $stranger 'theirs.txt') 'theirs'
    Check ((Test-Refused { Remove-SosBuildFixture $stranger }) -and (Test-Path -LiteralPath (Join-Path $stranger 'theirs.txt'))) 'a fixture folder of another run, with a valid name, is refused and untouched'
    Check ((Test-Refused { Remove-SosBuildFixture $fixtureBuild }) -and (Test-Refused { Remove-SosBuildFixture (Split-Path $fixtureBuild -Parent) }) -and (Test-Refused { Remove-SosBuildFixture $isolation }) -and (Test-Path -LiteralPath $keep)) 'the build folder, its parent and an ancestor are refused as fixtures'
    Check ((Test-Refused { Remove-SosBuildFixture $root }) -and (Test-Path -LiteralPath (Join-Path $root '.git'))) 'the project root is refused as a fixture and its .git is untouched'
    [IO.Directory]::Delete($stranger, $true)

    $link = New-SosBuildFixture 'link' $fixtureBuild
    [IO.Directory]::Delete($link)
    Use-SosTestJunction $link $target {
        Check ((Test-Refused { Remove-SosBuildFixture $link }) -and (Test-Path -LiteralPath $precious)) 'a fixture replaced by a junction is refused and its target is untouched'
    }
    Remove-SosBuildFixture $link

    $inner = New-SosBuildFixture 'inner' $fixtureBuild
    Use-SosTestJunction (Join-Path $inner 'link') $target {
        Check ((Test-Refused { Remove-SosBuildFixture $inner }) -and (Test-Path -LiteralPath $precious) -and (Test-Path -LiteralPath $inner)) 'a junction inside a fixture stops the removal and its target is untouched'
    }
    $null = New-Item -ItemType Directory -Path (Join-Path $inner '.claude')
    try { Check ((Test-Refused { Remove-SosBuildFixture $inner }) -and (Test-Path -LiteralPath (Join-Path $inner '.claude'))) 'a .claude folder inside a fixture is never removed' }
    finally { [IO.Directory]::Delete((Join-Path $inner '.claude')) }
    Write-Text (Join-Path $inner '.git\HEAD') 'ref'
    try { Check ((Test-Refused { Remove-SosBuildFixture $inner }) -and (Test-Path -LiteralPath (Join-Path $inner '.git\HEAD'))) 'a .git folder with contents inside a fixture is never removed' }
    finally { Remove-Item -LiteralPath (Join-Path $inner '.git') -Recurse -Force }
    Remove-SosBuildFixture $inner

    # The .git stand-in of the build harnesses is an empty folder; anything with contents, a file or a link is a real repository.
    $owned = New-SosTestDirectory 'git_fixture'
    $null = New-Item -ItemType Directory -Force -Path (Join-Path $owned 'dep\.git'), (Join-Path $owned 'empty\.git')
    Remove-SosTestDirectory $owned -AllowSubdirectories
    Check (-not (Test-Path -LiteralPath $owned)) 'an empty .git stand-in folder is removed with its owned directory'
    $owned = New-SosTestDirectory 'git_fixture'
    Write-Text (Join-Path $owned 'dep\.git\config') 'cfg'
    try { Check ((Test-Refused { Remove-SosTestDirectory $owned -AllowSubdirectories -ClearReadOnly }) -and (Test-Path -LiteralPath (Join-Path $owned 'dep\.git\config'))) 'a .git folder with contents is refused whatever the switches' }
    finally { Remove-Item -LiteralPath (Join-Path $owned 'dep\.git') -Recurse -Force }
    Write-Text (Join-Path $owned 'dep\.git') 'gitdir: elsewhere'
    try { Check ((Test-Refused { Remove-SosTestDirectory $owned -AllowSubdirectories }) -and (Test-Path -LiteralPath (Join-Path $owned 'dep\.git'))) 'a .git file is refused' }
    finally { Remove-Item -LiteralPath (Join-Path $owned 'dep\.git') -Force }
    Use-SosTestJunction (Join-Path $owned 'dep\.git') $target {
        Check ((Test-Refused { Remove-SosTestDirectory $owned -AllowSubdirectories }) -and (Test-Path -LiteralPath $precious)) 'a .git junction is refused and its target is untouched'
    }
    $null = New-Item -ItemType Directory -Path (Join-Path $owned 'dep\.claude')
    try { Check ((Test-Refused { Remove-SosTestDirectory $owned -AllowSubdirectories }) -and (Test-Path -LiteralPath (Join-Path $owned 'dep\.claude'))) 'an empty .claude folder is refused as well' }
    finally { [IO.Directory]::Delete((Join-Path $owned 'dep\.claude')) }
    Remove-SosTestDirectory $owned -AllowSubdirectories
    Check (-not (Test-Path -LiteralPath $owned)) 'the directory is removed once the unexpected entries are gone'

    # Paths a harness must never be able to remove: everything around its own folder.
    $base = Split-Path $isolation -Parent
    Check ((Test-Refused { Remove-SosTestDirectory $base -AllowSubdirectories }) -and (Test-Path -LiteralPath $isolation)) 'the temp base is refused'
    Check ((Test-Refused { Remove-SosTestDirectory $root -AllowSubdirectories }) -and (Test-Path -LiteralPath (Join-Path $root '.git'))) 'the project root is refused and its .git is untouched'
    Check ((Test-Refused { Remove-SosTestDirectory (Join-Path $root 'build') -AllowSubdirectories }) -and (Test-Refused { Remove-SosTestDirectory (Join-Path $root '.git') -AllowSubdirectories }) -and (Test-Refused { Remove-SosTestDirectory (Join-Path $root '.claude') -AllowSubdirectories })) 'folders of the repository are refused'
    Check ((Test-Refused { Remove-SosTestDirectory ([IO.Path]::GetPathRoot($isolation)) -AllowSubdirectories }) -and (Test-Refused { Remove-SosTestDirectory '' -AllowSubdirectories }) -and (Test-Refused { Remove-SosTestDirectory '.' -AllowSubdirectories }) -and (Test-Refused { Remove-SosTestDirectory (Join-Path $isolation '..') -AllowSubdirectories })) 'a drive root, an empty path and relative paths are refused'
    Check ((Test-Refused { Remove-SosTestDirectory $target -AllowSubdirectories }) -and (Test-Path -LiteralPath $precious)) 'a folder inside the owned directory that is not an owned directory itself is refused'
    $strangerTemp = Join-Path $base ('sos_stranger_test_' + [guid]::NewGuid().ToString('N'))
    Write-Text (Join-Path $strangerTemp 'theirs.txt') 'theirs'
    Check ((Test-Refused { Remove-SosTestDirectory $strangerTemp -AllowSubdirectories }) -and (Test-Path -LiteralPath (Join-Path $strangerTemp 'theirs.txt'))) 'a folder with a valid name that this run did not create is refused and untouched'

    $lost = New-SosTestDirectory 'lost'
    Write-Text (Join-Path $lost 'a.txt')
    [void]$script:SosTestDirectories.Remove($lost)
    Check ((Test-Refused { Remove-SosTestDirectory $lost -AllowSubdirectories }) -and (Test-Path -LiteralPath (Join-Path $lost 'a.txt'))) 'a directory whose registration was lost is refused'
    $script:SosTestDirectories[$lost] = $base
    Remove-SosTestDirectory $lost -AllowSubdirectories
    Check (-not (Test-Path -LiteralPath $lost)) 'a registered directory is removed'

    # What a harness leaves: compile output, executables, logs, mutation folders, copied fixtures, read-only files.
    $compile = New-SosTestDirectory 'compile'
    $units = Join-Path $compile 'units_sample'
    $null = New-Item -ItemType Directory -Path $units
    foreach ($leaf in '0_a.o', '0_a.o.d', '12_b.cpp.o', '12_b.cpp.o.d') { Write-Text (Join-Path $units $leaf) }
    foreach ($leaf in 'tests.exe', 'tests.o', 'tests.d', 'run.log', 'compile.rsp', 'deps.d', 'sample.ready') { Write-Text (Join-Path $compile $leaf) }
    Check (Test-Refused { Remove-SosTestDirectory $compile }) 'a compiler folder that was not registered is refused without the subdirectory switch'
    Check (Register-SosTestArtifactDirectory $units) 'the object folder of a compile is registered'
    Remove-SosTestDirectory $compile
    Check (-not (Test-Path -LiteralPath $compile)) 'registered object folders, executables and logs are removed without the subdirectory switch'

    $compile = New-SosTestDirectory 'compile'
    $units = Join-Path $compile 'units_sample'
    $null = New-Item -ItemType Directory -Path $units
    Write-Text (Join-Path $units '0_a.o')
    Write-Text (Join-Path $units 'stray.txt')
    [void](Register-SosTestArtifactDirectory $units)
    Check ((Test-Refused { Remove-SosTestDirectory $compile }) -and (Test-Path -LiteralPath (Join-Path $units 'stray.txt'))) 'an unexpected file in an object folder is refused'
    Remove-SosTestDirectory $compile -AllowSubdirectories
    Check (-not (Test-Path -LiteralPath $compile)) 'the subdirectory switch removes it with the rest'

    $compile = New-SosTestDirectory 'compile'
    $null = New-Item -ItemType Directory -Path (Join-Path $compile 'surprise')
    Write-Text (Join-Path $compile 'a.exe')
    Check ((Test-Refused { Remove-SosTestDirectory $compile }) -and (Test-Path -LiteralPath (Join-Path $compile 'surprise')) -and (Test-Path -LiteralPath (Join-Path $compile 'a.exe'))) 'an unexpected folder is refused and nothing is removed'
    Remove-SosTestDirectory $compile -AllowSubdirectories

    $mutation = New-SosTestDirectory 'mutation'
    foreach ($leaf in 'm_1\src\a.cpp', 'm_1\build\a.o', 'mut_2\deep\er\file.txt', 'copy\launcher\game_profile.cpp', 'cache\entries\one.json') { Write-Text (Join-Path $mutation $leaf) }
    $copy = Join-Path $mutation 'copy\launcher\game_profile.cpp'
    [IO.File]::SetAttributes($copy, [IO.FileAttributes]::ReadOnly)
    $before = @(Get-ChildItem -LiteralPath $mutation -Recurse -Force).Count
    $locked = Test-Refused { $script:SosRemoveAttempts = 2; Remove-SosTestDirectory $mutation -AllowSubdirectories }
    Check ($locked -and (Test-Path -LiteralPath $copy)) 'a read-only file is not removed without the read-only switch and stays in place'
    Remove-SosTestDirectory $mutation -AllowSubdirectories -ClearReadOnly
    $script:SosRemoveAttempts = 20
    Check (-not (Test-Path -LiteralPath $mutation) -and $before -ge 10) 'mutation folders, copied fixtures and read-only files are removed with the read-only switch'

    # A hard link to a game file removes the link only, and a failure during cleanup leaves everything in place and says so.
    $install = New-SosTestDirectory 'install'
    $sourceFile = Join-Path $target 'game.bin'
    Write-Text $sourceFile 'game'
    $null = New-Item -ItemType HardLink -Path (Join-Path $install 'game.bin') -Target $sourceFile
    $heldPath = Join-Path $install 'held.bin'
    Write-Text $heldPath 'held'
    $stream = [IO.File]::Open($heldPath, 'Open', 'Read', 'None')
    $output = $null
    $savedAttempts = $script:SosRemoveAttempts; $savedDelay = $script:SosRemoveDelayMilliseconds
    $script:SosRemoveAttempts = 2; $script:SosRemoveDelayMilliseconds = 10
    try { $output = @(& { try { Remove-SosTestDirectory $install -AllowSubdirectories } catch { 'THROWN' } } 6>&1 | ForEach-Object { "$_" }) } finally { $stream.Dispose(); $script:SosRemoveAttempts = $savedAttempts; $script:SosRemoveDelayMilliseconds = $savedDelay }
    Check (($output -contains 'THROWN') -and @($output | Where-Object { $_ -like 'CLEANUP|FAILED|*held.bin|*' }).Count -eq 1 -and (Test-Path -LiteralPath $heldPath) -and (Test-Path -LiteralPath $sourceFile)) 'a file that stays locked stops the cleanup with a CLEANUP|FAILED line, and the folder stays where it is'
    Remove-SosTestDirectory $install -AllowSubdirectories
    Check (-not (Test-Path -LiteralPath $install) -and (Get-Content -LiteralPath $sourceFile -Raw) -eq 'game') 'after the lock ends the folder is removed and the file it was hard-linked to is intact'

    # Link fixtures: the scenario that creates a junction removes it, on success, on an exception and on an early return, and only the link.
    $linkOwner = New-SosTestDirectory 'link_fixture'
    $linkDestination = Join-Path $linkOwner 'destination'
    $sentinel = Join-Path $linkDestination 'sentinel.txt'
    Write-Text $sentinel 'sentinel'
    $linkPath = Join-Path $linkOwner 'link'
    function Test-LinkFixtureIntact { return ((Test-Path -LiteralPath $sentinel) -and (Get-Content -LiteralPath $sentinel -Raw) -eq 'sentinel' -and -not (Test-Path -LiteralPath $linkPath)) }
    function Test-LinkRegistered([string]$Link) { return $script:SosTestJunctions.ContainsKey([IO.Path]::GetFullPath($Link).TrimEnd('\')) }
    $seen = @{}
    Use-SosTestJunction $linkPath $linkDestination { param($made) $seen.Link = (Get-Item -LiteralPath $made -Force).LinkType; $seen.Sentinel = Test-Path -LiteralPath (Join-Path $made 'sentinel.txt') }
    Check ($seen.Link -eq 'Junction' -and $seen.Sentinel) 'a link fixture is a junction that reaches its target while the scenario runs'
    Check ((Test-LinkFixtureIntact) -and -not (Test-LinkRegistered $linkPath)) 'the scenario removes its own junction, keeps the sentinel and forgets the link'
    $thrown = $null
    try { Use-SosTestJunction $linkPath $linkDestination { throw 'scenario failed right after the link' } } catch { $thrown = $_.Exception.Message }
    Check ($thrown -eq 'scenario failed right after the link' -and (Test-LinkFixtureIntact) -and -not (Test-LinkRegistered $linkPath)) 'an exception right after the junction is created still removes it and is not hidden'
    Use-SosTestJunction $linkPath $linkDestination { return }
    Check ((Test-LinkFixtureIntact) -and -not (Test-LinkRegistered $linkPath)) 'a scenario that returns early removes its junction'
    $assertions = @{ Failed = 0 }
    Use-SosTestJunction $linkPath $linkDestination { $assertions.Failed++ }
    Check ($assertions.Failed -eq 1 -and (Test-LinkFixtureIntact)) 'a scenario with a failed assertion removes its junction before the shared cleanup'
    Use-SosTestJunction $linkPath $linkDestination { param($made) [IO.Directory]::Delete($made) }
    Check ((Test-LinkFixtureIntact) -and -not (Test-LinkRegistered $linkPath)) 'a link the scenario already removed is no error'

    # The failure of the full run: a junction left to the shared cleanup stops it at the link, names it and touches nothing else.
    $left = $null
    try {
        $left = New-SosTestJunction $linkPath $linkDestination
        $shared = $null
        try { Remove-SosTestDirectory $linkOwner -AllowSubdirectories } catch { $shared = $_.Exception.Message }
        Check ($shared -like "unexpected contents in test directory: *$linkPath" -and (Test-Path -LiteralPath $sentinel) -and (Test-Path -LiteralPath $left)) 'a junction left to the shared cleanup is refused by name, and the link and its target stay'
    } finally {
        if ($left) { Remove-SosTestJunction $left }
    }
    Check (Test-LinkFixtureIntact) 'removing the left junction by its exact path keeps the target and its sentinel'

    # What the helper never touches: an unknown link, a link replaced by another entry or by another junction, and anything outside the owned folders.
    $unknown = New-SosTestJunction $linkPath $linkDestination
    try {
        [void]$script:SosTestJunctions.Remove($unknown)
        Check ((Test-Refused { Remove-SosTestJunction $unknown }) -and (Test-Path -LiteralPath $unknown) -and (Test-Path -LiteralPath $sentinel)) 'a junction this run did not create is refused and stays'
        Check ((Test-Refused { Remove-SosTestDirectory $linkOwner -AllowSubdirectories }) -and (Test-Path -LiteralPath $sentinel)) 'an unregistered junction is still refused by the shared cleanup'
    } finally {
        $script:SosTestJunctions[$unknown] = $linkDestination
        Remove-SosTestJunction $unknown
    }
    $replaced = New-SosTestJunction $linkPath $linkDestination
    try {
        [IO.Directory]::Delete($replaced)
        Write-Text (Join-Path $replaced 'theirs.txt') 'theirs'
        Check ((Test-Refused { Remove-SosTestJunction $replaced }) -and (Test-Path -LiteralPath (Join-Path $replaced 'theirs.txt'))) 'a link replaced by a folder is refused and the folder stays'
    } finally {
        Remove-Item -LiteralPath (Join-Path $replaced 'theirs.txt') -Force
        [IO.Directory]::Delete($replaced)
        Remove-SosTestJunction $replaced
    }
    $otherDestination = Join-Path $linkOwner 'other'
    Write-Text (Join-Path $otherDestination 'other.txt') 'other'
    $elsewhere = New-SosTestJunction $linkPath $otherDestination
    try {
        $script:SosTestJunctions[$elsewhere] = $linkDestination
        Check ((Test-Refused { Remove-SosTestJunction $elsewhere }) -and (Test-Path -LiteralPath $elsewhere) -and (Test-Path -LiteralPath (Join-Path $otherDestination 'other.txt'))) 'a link that now points elsewhere is refused and stays'
    } finally {
        $script:SosTestJunctions[$elsewhere] = $otherDestination
        Remove-SosTestJunction $elsewhere
    }
    Check ((Test-LinkFixtureIntact) -and (Test-Path -LiteralPath (Join-Path $otherDestination 'other.txt'))) 'after the retargeted link is removed by its exact path neither target is touched'
    $outsideLink = Join-Path $base ('sos_outside_link_' + [guid]::NewGuid().ToString('N'))
    Check ((Test-Refused { New-SosTestJunction $outsideLink $linkDestination }) -and -not (Test-Path -LiteralPath $outsideLink)) 'a link outside the owned folders is never created'
    Check ((Test-Refused { New-SosTestJunction $linkPath $base }) -and (Test-Refused { New-SosTestJunction $linkPath $root }) -and (Test-Refused { New-SosTestJunction (Join-Path $root 'build\sos_link') $linkDestination }) -and -not (Test-Path -LiteralPath $linkPath)) 'a target outside the owned folders, the repository as a target and a link inside the repository are refused'
    Check ((Test-Refused { New-SosTestJunction 'relative\link' $linkDestination }) -and (Test-Refused { New-SosTestJunction (Join-Path $linkOwner 'missing\link') $linkDestination }) -and (Test-Refused { New-SosTestJunction $linkPath (Join-Path $linkOwner 'missing') })) 'a relative path and a missing parent or target are refused'
    Check ((Test-Refused { Remove-SosTestJunction $linkPath }) -and (Test-Refused { Remove-SosTestJunction $linkDestination }) -and (Test-Path -LiteralPath $sentinel)) 'a path that was never registered as a link cannot be removed by the link helper'
    Remove-SosTestDirectory $linkOwner -AllowSubdirectories
    Check (-not (Test-Path -LiteralPath $linkOwner)) 'the owned folder of the link fixtures is removed without residue'

    # Two folders of one harness, and a second process that does not own this run's folders.
    $one = New-SosTestDirectory 'twin'
    $two = New-SosTestDirectory 'twin'
    Write-Text (Join-Path $two 'b.txt')
    Remove-SosTestDirectory $one -AllowSubdirectories
    Check ($one -ne $two -and -not (Test-Path -LiteralPath $one) -and (Test-Path -LiteralPath (Join-Path $two 'b.txt'))) 'concurrent folders of the same harness have distinct names and removing one leaves the other'
    $shell = (Get-Process -Id $PID).Path
    $childScript = Join-Path $isolation 'child.ps1'
    Write-Text $childScript @'
param([string]$Common, [string]$Foreign)
. $Common
$mine = New-SosTestDirectory 'child'
$refused = $false
try { Remove-SosTestDirectory $Foreign -AllowSubdirectories } catch { $refused = $true }
Remove-SosTestDirectory $mine -AllowSubdirectories
if ($refused -and -not (Test-Path -LiteralPath $mine)) { exit 0 }
exit 7
'@
    $childOutput = Invoke-ChildShell $shell $childScript @((Join-Path $root 'tools\_common.ps1'), $two)
    Check ($childOutput.Code -eq 0 -and (Test-Path -LiteralPath (Join-Path $two 'b.txt'))) 'another process refuses to remove this run''s folder and removes only its own'
    Remove-SosTestDirectory $two -AllowSubdirectories

    # The shape every harness uses: removal in finally, whatever ends the script, with the exit code kept.
    $exitScript = Join-Path $isolation 'exit.ps1'
    Write-Text $exitScript @'
param([string]$Common, [string]$Mode, [string]$Marker)
. $Common
$temp = New-SosTestDirectory 'exit'
Set-Content -LiteralPath $Marker -Value $temp
try {
    New-Item -ItemType Directory -Path (Join-Path $temp 'units_x\deep') | Out-Null
    Set-Content -LiteralPath (Join-Path $temp 'units_x\deep\a.o') -Value 'x'
    if ($Mode -eq 'throw') { throw 'could not compile' }
    if ($Mode -eq 'exit') { exit 5 }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}
exit 0
'@
    foreach ($mode in 'ok', 'throw', 'exit') {
        $marker = Join-Path $isolation "marker_$mode.txt"
        $preference = $ErrorActionPreference
        $child = Invoke-ChildShell $shell $exitScript @((Join-Path $root 'tools\_common.ps1'), $mode, $marker)
        $code = $child.Code
        Check ($ErrorActionPreference -eq $preference) "the error preference is restored after a child that ends by '$mode'"
        if ($mode -eq 'throw') { Check ($child.Output -match 'could not compile') 'the error text of a failing child stays available' }
        $left = (Get-Content -LiteralPath $marker -Raw).Trim()
        $expected = @{ ok = 0; throw = 1; exit = 5 }[$mode]
        Check ($code -eq $expected -and -not (Test-Path -LiteralPath $left)) "a harness that ends by '$mode' removes its folder and exits with $expected (got $code)"
    }
    Check (Test-Path -LiteralPath $keep) 'the data beside the fixtures survived every case'
} finally {
    if ($strangerTemp -and (Test-Path -LiteralPath $strangerTemp)) { [IO.Directory]::Delete($strangerTemp, $true) }
    Remove-SosTestDirectory $isolation -AllowSubdirectories -ClearReadOnly
}

# Contract of the scripts: the folder is removed in a finally block, a trap or a helper function, never only on the success path, and no
# script passes a switch that the helper no longer has or deletes a fixed fixture folder.
$harnessOwned = @()
$cleanupProblems = @()
foreach ($script in Get-ChildItem -LiteralPath (Join-Path $root 'tools') -Filter 'test_*.ps1' -File) {
    $tokens = $null; $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseFile($script.FullName, [ref]$tokens, [ref]$errors)
    $commands = @($ast.FindAll({ param($node) $node -is [Management.Automation.Language.CommandAst] }, $true))
    $creates = @($commands | Where-Object { $_.GetCommandName() -eq 'New-SosTestDirectory' })
    if ($creates.Count -eq 0) { continue }
    $harnessOwned += $script.Name
    $removals = @($commands | Where-Object { $_.GetCommandName() -eq 'Remove-SosTestDirectory' })
    $safe = @($removals | Where-Object {
        $node = $_.Parent; $found = $false
        while ($node -and -not $found) {
            if ($node -is [Management.Automation.Language.FunctionDefinitionAst]) { $found = $true }
            elseif ($node -is [Management.Automation.Language.TryStatementAst] -and $node.Finally -and $_.Extent.StartOffset -ge $node.Finally.Extent.StartOffset -and $_.Extent.EndOffset -le $node.Finally.Extent.EndOffset) { $found = $true }
            $node = $node.Parent
        }
        $found
    })
    $trap = @($ast.FindAll({ param($node) $node -is [Management.Automation.Language.TrapStatementAst] }, $true))
    if ($removals.Count -eq 0 -or ($safe.Count -eq 0 -and $trap.Count -eq 0)) { $cleanupProblems += $script.Name }
    $text = [IO.File]::ReadAllText($script.FullName)
    if ($text -match 'AllowFixtureGit' -or $text -match "build\\+test-install") { $cleanupProblems += "$($script.Name) (fixed fixture or removed switch)" }
}
Check ($harnessOwned.Count -ge 56) "the scripts that own a test directory are found ($($harnessOwned.Count))"
Check ($cleanupProblems.Count -eq 0) "every harness removes its folder in a finally block or a trap ($($cleanupProblems -join ', '))"
# A folder named in the source is outside the group's own one, where the runner sees what a test leaves behind.
$fixedTemp = @()
foreach ($file in @(Get-ChildItem -LiteralPath (Join-Path $root 'tools') -Filter 'test_*' -File) + @(Get-ChildItem -LiteralPath (Join-Path $root 'tests') -Recurse -File)) {
    if ($file.Extension -notin '.c', '.cpp', '.h', '.ps1', '.sh', '.py', '.java' -or $file.Name -in 'harness_audit_tests.ps1', 'test_install.ps1') { continue }
    if ([IO.File]::ReadAllText($file.FullName) -match '(?i)[A-Z]:[\\/]+ClaudeTemp') { $fixedTemp += $file.Name }
}
Check ($fixedTemp.Count -eq 0) "no test creates its files in a fixed temporary folder ($($fixedTemp -join ', '))"
$updaterProblems = @()
foreach ($name in 'update_tests', 'update_network_tests', 'update_http_tests', 'update_helper_tests') {
    $text = [IO.File]::ReadAllText((Join-Path $root "tests\$name.cpp"))
    if (-not $text.Contains('#include "update_test_folder.h"') -or -not $text.Contains('FolderFailures()')) { $updaterProblems += "$name does not report what it leaves behind" }
    if ($name -ne 'update_tests' -and $text -notmatch '\bRunScenario\(') { $updaterProblems += "$name names no scenario" }
    if ($text -match '(?s)(prefix|Workspaces?\w*)[^;]{0,80}"trg-update-"' -and $name -eq 'update_network_tests') { $updaterProblems += "$name looks for workspaces by a name the port does not use" }
}
if (-not [IO.File]::ReadAllText((Join-Path $root 'tools\test_updater.ps1')).Contains('$info.EnvironmentVariables[$name] = $TempFolder')) { $updaterProblems += 'the updater mutants share a temporary folder' }
Check ($updaterProblems.Count -eq 0) "the updater suites own their folders and name what they leave ($($updaterProblems -join '; '))"
$rawCleanup = @()
foreach ($script in Get-ChildItem -LiteralPath (Join-Path $root 'tools') -Filter 'test_*.ps1' -File) {
    $text = [IO.File]::ReadAllText($script.FullName)
    if ($text -match "E:\\ClaudeTemp\\opencode" -and $text -match 'Remove-Item[^|#\r\n]*\$temp\b[^|#\r\n]*-Recurse' -and $text -notmatch 'New-SosTestDirectory') { $rawCleanup += $script.Name }
}
$linkProblems = @()
$linkTool = 'mk' + 'link'
$linkScripts = @(Get-ChildItem -LiteralPath (Join-Path $root 'tools') -Filter '*.ps1' -File) + @(Get-ChildItem -LiteralPath (Join-Path $root 'tests') -Filter '*.ps1' -File)
foreach ($script in $linkScripts) {
    if ($script.Name -eq '_test_links.ps1') { continue }
    $tree = [Management.Automation.Language.Parser]::ParseFile($script.FullName, [ref]$null, [ref]$null)
    $loadsLinks = [IO.File]::ReadAllText($script.FullName).Contains('_test_links.ps1')
    foreach ($command in @($tree.FindAll({ param($node) $node -is [Management.Automation.Language.CommandAst] }, $true))) {
        $name = $command.GetCommandName()
        $text = $command.Extent.Text
        if (($name -eq 'New-Item' -and $text -match '(?i)-(ItemType|Type)\s+[''"]?(Junction|SymbolicLink|SymLink)\b') -or $text -match $linkTool) { $linkProblems += "$($script.Name): a link created outside the link helper"; continue }
        if ($name -notin 'New-SosTestJunction', 'Use-SosTestJunction') { continue }
        if (-not $loadsLinks) { $linkProblems += "$($script.Name): uses the link helper without loading it"; continue }
        if ($name -eq 'Use-SosTestJunction') { continue }
        $guarded = $false
        for ($node = $command.Parent; $node -and -not $guarded; $node = $node.Parent) {
            if ($node -is [Management.Automation.Language.TryStatementAst] -and $node.Finally -and $node.Finally.Extent.Text.Contains('Remove-SosTestJunction') -and $command.Extent.EndOffset -le $node.Finally.Extent.StartOffset) { $guarded = $true }
            elseif ($node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -in 'Refused', 'Test-Refused') { $guarded = $true }
            elseif ($node -is [Management.Automation.Language.StatementBlockAst] -or $node -is [Management.Automation.Language.NamedBlockAst]) {
                $following = @($node.Statements | Where-Object { $_.Extent.StartOffset -ge $command.Extent.EndOffset } | Select-Object -First 1)
                if ($following.Count -and $following[0] -is [Management.Automation.Language.TryStatementAst] -and $following[0].Finally -and $following[0].Finally.Extent.Text.Contains('Remove-SosTestJunction')) { $guarded = $true }
            }
        }
        if (-not $guarded) { $linkProblems += "$($script.Name): a junction created without a finally that removes it (line $($command.Extent.StartLineNumber))" }
    }
}
Check ($linkProblems.Count -eq 0) "every junction a harness creates goes through the link helper and is removed by the scenario that created it ($(@($linkProblems | Select-Object -Unique) -join '; '))"
$guardedAside = @('test_install.ps1')
Check (@($rawCleanup | Where-Object { $guardedAside -notcontains $_ }).Count -eq 0) "no harness removes its scratch folder by a raw recursive delete ($((@($rawCleanup | Where-Object { $guardedAside -notcontains $_ })) -join ', '))"

# Contracts between harnesses and the sources they link that broke a run before: each was a failure minutes into a group.
function Read-RepoText([string]$Relative) { [IO.File]::ReadAllText((Join-Path $root $Relative)).Replace("`r`n", "`n") }
$thread = Read-RepoText 'src\runtime_thread.c'
$stubs = Read-RepoText 'tools\startup_profile_stubs.c'
Check (($thread -notmatch 'runtime_is_cancelled') -or ($stubs -match '(?m)^int runtime_is_cancelled\(void\)')) 'the stubs linked with runtime_thread.c define runtime_is_cancelled'
$compatGpu = Read-RepoText 'tests\vulkan_compat_gpu_tests.cpp'
Check ($compatGpu -match 'extern "C" FILE\* sos_stderr_stream\(void\)') 'the Vulkan GPU harness defines sos_stderr_stream, which dcp_win_compat.h routes stderr through'
$diagnostics = Read-RepoText 'tests\android\AndroidDiagnosticsTests.java'
Check ($diagnostics -match 'pinRejected\([^)]*int api, long pageSize\)' -and $diagnostics -match 'installPinned\(source, dir, pin, api, pageSize\)') 'the Android Java tests call the pinned driver install with the page size they pass'
$androidScript = Read-RepoText 'tools\test_android.ps1'
Check (@([regex]::Matches($androidScript, 'Invoke-TimedProgram \$(java|javac) ')).Count -ge 3 -and @([regex]::Matches($androidScript, 'UsePerfData')).Count -ge 3) 'every JVM the Android tests start runs without hsperfdata, which would be test residue'
$launcherTests = Read-RepoText 'tests\launcher_tests.cpp'
Check ($launcherTests -notmatch 'names\.size\(\) == \d+' -and $launcherTests -notmatch 'names\.back\(\) == "00') 'the launcher tests hardcode neither the number of TRG patches nor which is last'

foreach ($folder in 'tools', 'tests') {
    foreach ($file in Get-ChildItem (Join-Path $root $folder) -Filter '*.sh' -File) {
        $problem = Get-SpirvHeaderProblem ([IO.File]::ReadAllText($file.FullName))
        Check (-not $problem) "the Linux harness $($file.Name) uses the pinned SPIR-V headers $problem"
    }
}

$runner = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $root 'tools\test.ps1'), [ref]$null, [ref]$null)
$blocks = @($runner.FindAll({ param($n) $n -is [System.Management.Automation.Language.HashtableAst] }, $true) | ForEach-Object {
        if (@($_.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Name' }).Count) { @($_.KeyValuePairs | Where-Object { $_.Item1.Extent.Text -eq 'Block' }) | ForEach-Object { $_.Item2.Extent.Text } }
    })
$groupScripts = @($blocks | ForEach-Object { Get-GroupScripts $root ([pscustomobject]@{ Block = $_ }) } | Select-Object -Unique)
$audited = @(Get-AuditScriptPaths $root)
$outside = @($groupScripts | Where-Object { $audited -notcontains $_ } | ForEach-Object { Split-Path $_ -Leaf })
Check ($blocks.Count -gt 100 -and $groupScripts.Count -gt 50 -and $outside.Count -eq 0) "every script a group of the runner audits is audited here ($($outside -join ', '))"
$real = @(Invoke-HarnessAudit $root $audited)
Check ($real.Count -eq 0) "the test scripts of this repository have no stale anchor, missing file or unresolved include ($($real.Count) found)"
$real | Select-Object -First 10 | ForEach-Object { Write-Output (Format-AuditFinding $_) }

Write-Output "harness audit tests: $checks checks, $failures failed"
if ($failures) { exit 1 }
exit 0
