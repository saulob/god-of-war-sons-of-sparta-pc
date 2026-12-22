# Directory junctions that a harness creates on purpose. The scenario that needs one creates and removes it (Use-SosTestJunction);
# only the link is ever deleted, and a link that was replaced or retargeted is left in place and stops the run. Needs _common.ps1.
if (-not (Get-Variable -Name SosTestJunctions -Scope Script -ErrorAction SilentlyContinue)) {
    $script:SosTestJunctions = [Collections.Generic.Dictionary[string, string]]::new([StringComparer]::OrdinalIgnoreCase)
}

function Test-SosOwnedLocation([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path).TrimEnd('\')
    foreach ($registry in @($script:SosTestDirectories, $script:SosBuildFixtures)) {
        foreach ($owner in $registry.Keys) {
            if ($full -ieq $owner -or $full.StartsWith($owner + '\', [StringComparison]::OrdinalIgnoreCase)) { return $true }
        }
    }
    return $false
}

function New-SosTestJunction([string]$Path, [string]$Target) {
    if (-not [IO.Path]::IsPathRooted($Path)) { throw "unsafe link path: '$Path'" }
    $leaf = [IO.Path]::GetFileName([IO.Path]::GetFullPath($Path).TrimEnd('\'))
    if (-not $leaf -or $leaf -in '.', '..') { throw "unsafe link path: '$Path'" }
    $parent = Get-SosCanonicalDirectory ([IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($Path).TrimEnd('\')))
    $destination = (Get-SosCanonicalDirectory $Target).FullName
    $link = Join-Path $parent.FullName $leaf
    foreach ($place in $link, $destination) {
        if (-not (Test-SosOwnedLocation $place) -or (Test-SosRepositoryOverlap $place)) { throw "refusing a link outside the owned test directories: $link -> $destination" }
    }
    if (Get-Item -LiteralPath $link -Force -ErrorAction SilentlyContinue) { throw "the link path already exists: $link" }
    $script:SosTestJunctions[$link] = $destination
    try { $null = New-Item -ItemType Junction -Path $link -Target $destination -ErrorAction Stop }
    catch {
        if (-not (Get-Item -LiteralPath $link -Force -ErrorAction SilentlyContinue)) { [void]$script:SosTestJunctions.Remove($link) }
        throw
    }
    return $link
}

function Remove-SosTestJunction([string]$Path) {
    $link = [IO.Path]::GetFullPath($Path).TrimEnd('\')
    $destination = $null
    if (-not $script:SosTestJunctions.TryGetValue($link, [ref]$destination)) { throw "refusing to remove a link this run did not create: $Path" }
    $item = Get-Item -LiteralPath $link -Force -ErrorAction SilentlyContinue
    if ($null -eq $item) { [void]$script:SosTestJunctions.Remove($link); return }
    if ($item -isnot [IO.DirectoryInfo] -or -not ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $item.LinkType -ne 'Junction' -or
        @($item.Target).Count -ne 1 -or ([string]@($item.Target)[0]).TrimEnd('\') -ne $destination) {
        throw "refusing to remove a link that is no longer the one this run created: $Path"
    }
    [IO.Directory]::Delete($link)
    [void]$script:SosTestJunctions.Remove($link)
}

# The body runs in the caller's dynamic scope: the parameter and local names here are unusual so they never shadow the body's variables.
function Use-SosTestJunction([string]$JunctionPath, [string]$JunctionTarget, [scriptblock]$JunctionBody) {
    $createdJunction = New-SosTestJunction $JunctionPath $JunctionTarget
    try { & $JunctionBody $createdJunction } finally { Remove-SosTestJunction $createdJunction }
}
