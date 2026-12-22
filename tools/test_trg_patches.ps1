# The TRG Launcher patch chain, checked with git alone against the pinned commit already fetched into
# third_party\trg-launcher: application in order, equality with the checkout the build uses, the stamp, files created
# twice, dependencies, rollback, a corrupted patch, line endings under every core.autocrlf, and whether the patched
# launcher.cpp agrees with itself. Nothing is built and the network is not used.
[CmdletBinding()]
param([int]$TimeoutSeconds = 120)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')

$deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
$checkout = Join-Path $root 'third_party\trg-launcher'
$patchDir = Join-Path $root 'gpu\patches\trg-launcher'
$pin = (-split ((Get-Content -LiteralPath (Join-Path $root 'gpu\deps.txt')) -match 'trg-launcher' | Select-Object -First 1))[2]
if (-not $pin) { throw 'gpu\deps.txt has no trg-launcher pin' }
if (-not (Test-Path -LiteralPath (Join-Path $checkout '.git'))) {
    throw 'third_party\trg-launcher is missing: run tools\build.ps1 once, which fetches and patches it'
}
$patches = @(Get-ChildItem -LiteralPath $patchDir -Filter '*.patch' -File | Sort-Object Name)

$script:failures = 0
$script:checks = 0
function Check([bool]$Condition, [string]$Text) {
    $script:checks++
    if ($Condition) { Write-Host "PASS $Text" } else { $script:failures++; Write-Host "FAIL $Text" }
    if ([DateTime]::UtcNow -gt $deadline) { throw "the patch checks took longer than $TimeoutSeconds s" }
}

$temp = New-SosTestDirectory 'trg_patches'
trap {
    if (Test-Path -LiteralPath $temp) { Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly }
    break
}

# Plain trees, never repositories: git apply works on them as patch(1) does, and repository discovery stops at $temp.
$savedCeiling = $env:GIT_CEILING_DIRECTORIES
$env:GIT_CEILING_DIRECTORIES = $temp
function Invoke-Git([string]$Dir, [string[]]$Arguments) {
    $ErrorActionPreference = 'Continue' # PowerShell 5.1 turns a native command's stderr into a terminating error
    Push-Location -LiteralPath $Dir
    try { $output = & git @Arguments 2>&1 } finally { Pop-Location }
    return [pscustomobject]@{ Ok = ($LASTEXITCODE -eq 0); Text = ($output | Out-String) }
}

# The pinned commit as the build checks it out (same line-ending conversion), from the local checkout, no network.
$archive = Join-Path $temp 'pin.tar'
& git -C $checkout archive --format=tar -o $archive $pin
if ($LASTEXITCODE -ne 0) { throw "third_party\trg-launcher does not hold the pinned commit $pin" }
# A GNU tar earlier in PATH reads C: as a remote host.
$tar = if ($env:SystemRoot -and (Test-Path -LiteralPath (Join-Path $env:SystemRoot 'System32\tar.exe'))) { Join-Path $env:SystemRoot 'System32\tar.exe' } else { 'tar' }
$script:trees = 0
function New-PinnedTree {
    $dir = Join-Path $temp ("tree" + $script:trees++)
    New-Item -ItemType Directory -Path $dir | Out-Null
    & $tar -xf $archive -C $dir
    if ($LASTEXITCODE -ne 0) { throw 'could not extract the pinned archive' }
    return $dir
}

function Apply-Patches([string]$Dir, $List, [switch]$Reverse) {
    foreach ($patch in $List) {
        $arguments = @('apply') + $(if ($Reverse) { @('-R') } else { @() }) + @($patch.FullName)
        $result = Invoke-Git $Dir $arguments
        if (-not $result.Ok) { return $patch.Name }
    }
    return $null
}

# Every file with its text: equal snapshots mean an unchanged tree. Reverse application writes the restored lines with
# the patch's LF endings into a checkout that autocrlf may have made CRLF, so CR is not compared.
function Get-Status([string]$Dir) {
    (Get-ChildItem -LiteralPath $Dir -Recurse -File | Sort-Object FullName |
        ForEach-Object { $_.FullName.Substring($Dir.Length + 1) + ':' + (Get-StringSha256 ([IO.File]::ReadAllText($_.FullName).Replace("`r", ''))) }) -join "`n"
}

function Get-SourceFiles([string]$Dir) {
    @(foreach ($part in 'include', 'src') {
        $base = Join-Path $Dir $part
        if (Test-Path -LiteralPath $base) {
            Get-ChildItem -LiteralPath $base -Recurse -File | ForEach-Object { $_.FullName.Substring($Dir.Length + 1) }
        }
    }) | Sort-Object
}

function Get-Text([string]$Path) { [IO.File]::ReadAllText($Path).Replace("`r", '') }

# What git apply cannot see: a patch written against another launcher adds code that applies and does not compile, or
# leaves ImGui's style stack unbalanced. Comments are blanked and literals replaced, so only code is read.
function Get-Code([string]$Text) {
    [regex]::Replace($Text, '//[^\n]*|/\*[\s\S]*?\*/|"(\\.|[^"\\\n])*"|''(\\.|[^''\\\n])*''',
        [System.Text.RegularExpressions.MatchEvaluator] { param($m) if ($m.Value.StartsWith('/')) { ' ' } else { '_' } })
}

# The top-level arguments of the parenthesis opened at $Open.
function Get-Arguments([string]$Code, [int]$Open) {
    $depth = 0
    $start = $Open + 1
    $list = @()
    for ($i = $Open; $i -lt $Code.Length; $i++) {
        $c = $Code[$i]
        if ('([{'.IndexOf($c) -ge 0) { $depth++ }
        elseif (')]}'.IndexOf($c) -ge 0) {
            $depth--
            if ($depth -eq 0) {
                $last = $Code.Substring($start, $i - $start)
                if ($last.Trim() -or $list.Count) { $list += $last }
                return [pscustomobject]@{ List = $list; End = $i }
            }
        } elseif ($c -eq ',' -and $depth -eq 1) {
            $list += $Code.Substring($start, $i - $start)
            $start = $i + 1
        }
    }
    return [pscustomobject]@{ List = $list; End = $Code.Length }
}

function Get-SourceProblems([string]$Source, [string]$Headers) {
    $code = Get-Code $Source
    $helpers = Get-Code ([regex]::Match($Source, '(?s)\nnamespace \{\n(.*?)\n\}  // namespace').Groups[1].Value)

    # Every call of a file-local helper passes an argument count its definition accepts.
    $accepted = @{}
    foreach ($match in [regex]::Matches($helpers, '(?m)^[A-Za-z][\w:<>\*& ]*?[ \*&](\w+)\(')) {
        $parameters = Get-Arguments $helpers ($match.Index + $match.Length - 1)
        if (-not $helpers.Substring([Math]::Min($parameters.End + 1, $helpers.Length)).TrimStart().StartsWith('{')) { continue }
        $required = @($parameters.List | Where-Object { $_ -notmatch '=' }).Count
        $accepted[$match.Groups[1].Value] = @($required, @($parameters.List).Count)
    }
    if ($accepted.Count -lt 10) { "only $($accepted.Count) file-local helpers were found" }
    foreach ($name in $accepted.Keys) {
        foreach ($call in [regex]::Matches($code, "(?<![\w.:>])$name\(")) {
            $line = $code.Substring(0, $call.Index).Split("`n")[-1]
            if ($line -match '^[A-Za-z]') { continue } # the definition
            $count = @((Get-Arguments $code ($call.Index + $call.Length - 1)).List).Count
            if ($count -lt $accepted[$name][0] -or $count -gt $accepted[$name][1]) { "$name called with $count arguments" }
        }
    }

    # Every constant it names is declared: a patch that replaced constants with theme fields leaves none behind.
    $all = $code + "`n" + (Get-Code $Headers)
    $declared = @{}
    foreach ($match in [regex]::Matches($all, '\bk[A-Z]\w*(?=\s*(\[[^\]]*\]\s*)?(=(?!=)|\{))')) { $declared[$match.Value] = $true }
    foreach ($enum in [regex]::Matches($all, '\benum\b[^{;]*\{([^}]*)\}')) {
        foreach ($match in [regex]::Matches($enum.Groups[1].Value, '\bk[A-Z]\w*')) { $declared[$match.Value] = $true }
    }
    [regex]::Matches($code, '\bk[A-Z]\w*') | ForEach-Object Value | Sort-Object -Unique |
        Where-Object { -not $declared.ContainsKey($_) } | ForEach-Object { "$_ is not declared" }

    # Each function pops what it pushes, and PushAccent is undone by PopAccent, never by a count of colours.
    foreach ($function in [regex]::Split($code, '(?m)^\}.*$')) {
        if ($function -match '(?m)^void (Push|Pop)Accent\(') { continue }
        $name = [regex]::Match($function, '(?m)^[A-Za-z][^\n(]*?([\w:~]+)\(').Groups[1].Value
        $linear = [regex]::Replace($function, '\{(?:(?!Push)[^{}])*\breturn\b[^{}]*\}', ' ') # early exits pop on their own path
        foreach ($stack in 'Color', 'Var') {
            $pushed = [regex]::Matches($linear, "PushStyle$stack\(").Count
            $popped = 0
            foreach ($pop in [regex]::Matches($linear, "PopStyle$stack\((\d*)\)")) {
                $popped += $(if ($pop.Groups[1].Value) { [int]$pop.Groups[1].Value } else { 1 })
            }
            if ($pushed -ne $popped) { "$name pushes $pushed style $stack entries and pops $popped" }
        }
        if ([regex]::Matches($function, 'PushAccent\(').Count -ne [regex]::Matches($function, 'PopAccent\(').Count) {
            "$name does not pair PushAccent with PopAccent"
        }
    }

    # The selected page of the sidebar, the bottom bar and its sheet: the action colours and their edge.
    if ($code -match 'selected\s*\?\s*t\.(accent|on_accent)\b') { 'a selected item uses the accent instead of the action colours' }
    foreach ($name in 'DrawSidebar', 'DrawNavBar', 'DrawSheet') {
        $body = [regex]::Match($code, "(?ms)^void Launcher::$name\(.*?^\}").Value
        if ($body -notmatch 'DrawActionEdge\(') { "$name draws no action edge" }
    }
}

# Replaces the first call of $Old, to show the checks above are not vacuous.
function Get-Mutation([string]$Source, [string]$Old, [string]$New) {
    $at = $Source.IndexOf($Old)
    if ($at -lt 0) { return $Source }
    return $Source.Substring(0, $at) + $New + $Source.Substring($at + $Old.Length)
}

Check ($patches.Count -ge 28) "the chain has $($patches.Count) patches"
$numbers = @($patches | ForEach-Object { [int]$_.Name.Substring(0, 4) })
Check ((@($numbers | Sort-Object -Unique).Count -eq $numbers.Count) -and ($numbers[-1] -eq $numbers.Count)) 'patch numbers are unique and have no gap'

# A file created by two patches would make the second fail on a clean checkout or overwrite the first.
$created = @{}
$dupes = @()
foreach ($patch in $patches) {
    $lines = [IO.File]::ReadAllLines($patch.FullName)
    for ($i = 0; $i -lt $lines.Count - 1; $i++) {
        if ($lines[$i] -eq '--- /dev/null' -and $lines[$i + 1] -match '^\+\+\+ b/(.+?)\s*$') {
            $file = $Matches[1]
            if ($created.ContainsKey($file)) { $dupes += "$file ($($created[$file]), $($patch.Name))" } else { $created[$file] = $patch.Name }
        }
    }
}
Check ($dupes.Count -eq 0) "no file is created by two patches $($dupes -join ', ')"

$stamp = Join-Path $checkout '.sos_commit'
$expected = "$pin`n$(Get-PatchFingerprint $patches)"
Check ((Test-Path -LiteralPath $stamp) -and ([IO.File]::ReadAllText($stamp) -eq $expected)) 'third_party\trg-launcher is stamped with the pin and the fingerprint of these patches'

$full = New-PinnedTree
$failed = Apply-Patches $full $patches
Check (-not $failed) "every patch applies in order to the pinned commit $(if ($failed) { "(stopped at $failed)" })"
if (-not $failed) {
    $mine = Get-SourceFiles $full
    $theirs = Get-SourceFiles $checkout
    Check ((Compare-Object $mine $theirs | Measure-Object).Count -eq 0) 'the patched tree has the same source files as third_party\trg-launcher'
    $different = @($mine | Where-Object { (Test-Path -LiteralPath (Join-Path $checkout $_)) -and
        (Get-Text (Join-Path $full $_)) -ne (Get-Text (Join-Path $checkout $_)) })
    Check ($different.Count -eq 0) "the patched sources equal third_party\trg-launcher $($different -join ', ')"

    $source = Get-Text (Join-Path $full 'src\launcher.cpp')
    $headers = (Get-ChildItem -LiteralPath (Join-Path $full 'include\trg') -Filter '*.h' -File |
        ForEach-Object { Get-Text $_.FullName }) -join "`n"
    $problems = @(Get-SourceProblems $source $headers)
    Check ($problems.Count -eq 0) "the patched launcher.cpp agrees with itself $($problems -join '; ')"
    foreach ($mutation in @(
            @('PushAccent(theme(), scale_);', 'PushAccent(theme());', 'PushAccent called with 1 arguments'),
            @('SponsorButton("##sponsor_card", sponsor, t,', 'SponsorButton("##sponsor_card", sponsor,', 'SponsorButton called with 7 arguments'),
            @('theme.sponsor_hot);', 'kSponsorPinkHot);', 'kSponsorPinkHot is not declared'),
            @("PopAccent();`n  return r;", "ImGui::PopStyleColor(4);`n  return r;", 'does not pair PushAccent with PopAccent'),
            @('Col(selected ? t.action', 'Col(selected ? t.accent', 'a selected item uses the accent'))) {
        $found = @(Get-SourceProblems (Get-Mutation $source $mutation[0] $mutation[1]) $headers) -join '; '
        Check ($found.Contains($mutation[2])) "the source check reports: $($mutation[2])"
    }
}

$byName = @{}
foreach ($patch in $patches) { $byName[$patch.Name.Substring(0, 4)] = $patch }
function Before([string]$Number) { @($patches | Where-Object { $_.Name.Substring(0, 4) -lt $Number }) }

# The mobile refinement and the controller navigation patch build on the mobile layout.
$dependency = New-PinnedTree
$null = Apply-Patches $dependency (Before '0025')
$withoutLayout = Invoke-Git $dependency @('apply', '--check', $byName['0026'].FullName)
Check (-not $withoutLayout.Ok) '0026-mobile-refinement does not apply without 0025-mobile-layout'
$before = Get-Status $dependency
$failedAt = Apply-Patches $dependency @($byName['0026'])
Check (($failedAt -eq $byName['0026'].Name) -and ((Get-Status $dependency) -eq $before)) 'a patch that does not apply leaves the tree as it was'

# Reverse application, newest first, returns exactly to the desktop chain the mobile patches were written on.
$rollback = New-PinnedTree
$failed = Apply-Patches $rollback (Before '0022')
$desktop = Get-Status $rollback
Check (-not $failed) 'the desktop chain (0001-0021) applies and is recorded as the rollback point'
$mobile = @($patches | Where-Object { $_.Name.Substring(0, 4) -ge '0022' })
$failed = Apply-Patches $rollback $mobile
Check ((-not $failed) -and (Get-Status $rollback) -ne $desktop) 'the later patches apply on top of the desktop chain and change it'
[array]::Reverse($mobile)
$failed = Apply-Patches $rollback $mobile -Reverse
Check ((-not $failed) -and (Get-Status $rollback) -eq $desktop) "reverse application restores the desktop chain exactly $(if ($failed) { "(stopped at $failed)" })"

# A damaged patch fails atomically and changes the fingerprint, so the build fetches again instead of trusting the stamp.
$corrupt = New-PinnedTree
$null = Apply-Patches $corrupt (Before '0025')
$damaged = Join-Path $temp '0025-mobile-layout.patch'
$lines = [IO.File]::ReadAllLines($byName['0025'].FullName)
$hunks = @(for ($i = 0; $i -lt $lines.Count; $i++) { if ($lines[$i].StartsWith('@@')) { $i } })
$target = $hunks[[int]($hunks.Count / 2)] + 1
while ($target -lt $lines.Count -and -not $lines[$target].StartsWith(' ')) { $target++ }
$lines[$target] = ' this context line is not in the source'
[IO.File]::WriteAllLines($damaged, $lines)
$before = Get-Status $corrupt
$result = Invoke-Git $corrupt @('apply', $damaged)
Check ((-not $result.Ok) -and ((Get-Status $corrupt) -eq $before)) 'a corrupted patch is refused and nothing of it is applied'
$swapped = @($patches | ForEach-Object { if ($_.Name -eq $byName['0025'].Name) { Get-Item -LiteralPath $damaged } else { $_ } })
Check ((Get-PatchFingerprint $swapped) -ne (Get-PatchFingerprint $patches)) 'a changed patch changes the stamp fingerprint'

# Line endings: the patches are LF like the repository (.gitattributes eol=lf) and apply inside a checkout made with any
# core.autocrlf, as Sync-GpuDependencies (Windows) and tools/build.sh (Linux) apply them. Settings are per command (-c).
$withCr = @($patches | Where-Object { [IO.File]::ReadAllBytes($_.FullName) -contains 13 } | ForEach-Object Name)
Check ($withCr.Count -eq 0) "no patch contains CR $($withCr -join ', ')"
# Blob ids compare exact bytes; console decoding of git show output would not.
$tracked = @((& git -C $root ls-files -s -- 'gpu/patches/trg-launcher/*.patch') | Where-Object { $_ })
$drift = @($tracked | ForEach-Object {
    $fields = $_ -split '\s+', 4
    $file = $_.Substring($_.IndexOf("`t") + 1)
    if ((& git -C $root hash-object --no-filters -- $file) -ne $fields[1]) { $file }
})
Check ($tracked.Count -gt 0 -and $drift.Count -eq 0) "the working copies of the committed patches hold the committed text $($drift -join ', ')"
$sync = [regex]::Match((Get-Content -Raw -LiteralPath (Join-Path $root 'tools\_common.ps1')), '(?s)function Sync-GpuDependencies.*?\n\}').Value
Check ($sync.Contains('-c core.autocrlf=false checkout --quiet FETCH_HEAD') -and $sync.Contains('-c core.autocrlf=false apply $patch.FullName')) 'Sync-GpuDependencies checks out and patches with core.autocrlf=false, whatever the user configured'
$crlfCopy = Join-Path $temp 'crlf-0019.patch'
[IO.File]::WriteAllText($crlfCopy, ([IO.File]::ReadAllText($byName['0019'].FullName)).Replace("`n", "`r`n"))
$repoRuns = 0
foreach ($mode in 'true', 'false', 'input') {
    $dir = Join-Path $temp ("repo" + $repoRuns++)
    $tree = Join-Path $dir 'tree'
    New-Item -ItemType Directory -Path $tree | Out-Null
    # The git directory is not named .git: the owned temp folder may hold no .git entry.
    $env:GIT_DIR = Join-Path $dir 'checkout.git'
    $env:GIT_WORK_TREE = $tree
    try {
        $ok = $true
        foreach ($step in @(@('init', '--quiet'), @('fetch', '--quiet', '--depth', '1', $checkout, $pin),
                            @('-c', 'advice.detachedHead=false', 'checkout', '--quiet', 'FETCH_HEAD'))) {
            if (-not (Invoke-Git $tree (@('-c', "core.autocrlf=$mode") + $step)).Ok) { $ok = $false; break }
        }
        $stopped = $null
        if ($ok) {
            foreach ($patch in $patches) {
                if ($mode -eq 'false' -and $patch.Name -eq $byName['0019'].Name) {
                    # Why the CR check above matters: in an LF checkout a CRLF copy of a patch has no matching context.
                    $refused = -not (Invoke-Git $tree @('-c', "core.autocrlf=$mode", 'apply', '--check', $crlfCopy)).Ok
                    Check $refused 'a CRLF copy of a patch does not apply to an LF checkout'
                }
                if (-not (Invoke-Git $tree @('-c', "core.autocrlf=$mode", 'apply', $patch.FullName)).Ok) { $stopped = $patch.Name; break }
            }
        }
        $same = $ok -and -not $stopped -and (@(Get-SourceFiles $tree | Where-Object {
            (Get-Text (Join-Path $tree $_)) -ne (Get-Text (Join-Path $checkout $_)) }).Count -eq 0)
        Check $same "with core.autocrlf=$mode the chain applies in a checkout and gives third_party\trg-launcher $(if ($stopped) { "(stopped at $stopped)" })"
        if ($mode -eq 'false' -and -not $stopped) {
            $again = Invoke-Git $tree @('-c', "core.autocrlf=$mode", 'apply', '--check', $patches[-1].FullName)
            Check (-not $again.Ok) 'applying the last patch again is refused'
        }
    } finally {
        Remove-Item Env:GIT_DIR, Env:GIT_WORK_TREE -ErrorAction SilentlyContinue
    }
}

Write-Host "$script:checks checks, $script:failures failures"
$env:GIT_CEILING_DIRECTORIES = $savedCeiling
Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
if ($script:failures -ne 0) { exit 1 }
exit 0
