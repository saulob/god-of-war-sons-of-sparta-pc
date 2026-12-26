# What the Linux checks of a group need from UbuntuBuild. A missing item fails the group and the preflight:
# those checks are never skipped into a pass.
if (-not (Get-Command Invoke-Wsl -ErrorAction SilentlyContinue)) { . (Join-Path $PSScriptRoot '_test_runner.ps1') }

$script:RecompilerNeeds = @{ Compiler = 'clang++'; Language = 'c++'; Programs = @('clang++', 'spirv-val', 'spirv-dis')
    Headers = @('fmt/format.h', 'Zydis/Zydis.h', 'boost/container/small_vector.hpp', 'boost/icl/interval_set.hpp') }
$script:LinuxTestNeeds = [ordered]@{
    'cpu-compat' = @{ Compiler = 'gcc-13'; Language = 'c'; Programs = @('gcc-13'); Headers = @('Zydis/Zydis.h') }
    'interpolation-spirv' = $script:RecompilerNeeds
    'intel-arc-linux' = $script:RecompilerNeeds
}

# The release is linked against this glibc: a newer one would raise what the AppImage needs.
$script:ReleaseGlibc = '2.31'
$script:LinuxToolchain = $null
$script:LinuxToolchainCheck = $null

# Whether a group compiles in UbuntuBuild, from its block and the scripts it runs.
function Test-UsesLinuxToolchain([string]$Block, [string[]]$Scripts = @()) {
    $texts = @($Block) + @($Scripts | Where-Object { $_ } | ForEach-Object { [IO.File]::ReadAllText($_) })
    return [bool](@($texts | Where-Object { $_ -match '(?m)^[^#\r\n'']*\b(Test-WslCompiler|Get-MissingLinuxNeeds)\b|\$script:WslCompilers\b|/tools/link_interface_check\.sh' }).Count)
}

function Get-LinuxToolchainCommand { return @('-d', 'UbuntuBuild', '--exec', 'sh', '-c', ($script:WslToolchainSource + 'sos_check_linux_toolchain')) }

# Starts the check that Get-LinuxToolchain waits for, so that other work goes on meanwhile.
function Start-LinuxToolchainCheck { if (-not $script:LinuxToolchain -and -not $script:LinuxToolchainCheck) { $script:LinuxToolchainCheck = Start-Wsl (Get-LinuxToolchainCommand) } }

# The port's compiler as UbuntuBuild resolves it now, proven by compiling each standard. Nothing is installed or changed.
function Get-LinuxToolchain([scriptblock]$Wsl) {
    if (-not $Wsl) {
        if (-not $script:LinuxToolchain) {
            $started = $script:LinuxToolchainCheck
            $script:LinuxToolchainCheck = $null
            $script:LinuxToolchain = Get-LinuxToolchain { param($Arguments) Complete-Wsl $(if ($started) { $started } else { Start-Wsl $Arguments }) 90 }
        }
        return $script:LinuxToolchain
    }
    try { $run = & $Wsl (Get-LinuxToolchainCommand) }
    catch { $run = @{ Code = -1; Lines = @() } }
    $value = @{}
    $standards = @()
    $messages = @()
    foreach ($line in @($run.Lines)) {
        if ($line -match '^standard=(.*)$') { $standards += $Matches[1] }
        elseif ($line -match '^([a-z0-9_]+)=(.*)$') { $value[$Matches[1]] = $Matches[2].Trim() }
        else { $messages += $line }
    }
    $reason = if (-not $value['distro']) { if ($messages.Count) { $messages -join ' ' } else { 'UbuntuBuild did not answer' } }
    elseif ($value['distro'] -ne 'UbuntuBuild') { "the checks ran in the distribution '$($value['distro'])', not in UbuntuBuild" }
    elseif ($value['glibc'] -ne $script:ReleaseGlibc) { "the distribution has glibc $($value['glibc']); the release is built with $($script:ReleaseGlibc)" }
    elseif ($value['family'] -ne 'clang' -or [int]$value['major'] -lt 20) { "$($value['cxx_name']) is $($value['family']) $($value['major']); the port is built with Clang 20 or newer" }
    elseif ($run.Code -ne 0) { "$($value['cc_name']) cannot build every standard: $(@($standards | Where-Object { $_ -match 'failed' }) -join '; ')" }
    else { '' }
    $selection = if (-not $value['cc_name']) { '' } elseif ($value['cc_name'] -eq 'clang') { 'the plain clang is the port''s Clang' } else { "the plain clang is not Clang 20 or newer: $($value['cc_name']) was selected" }
    $report = @(
        "Linux toolchain: WSL distribution $($value['distro']), glibc $($value['glibc']), $($value['machine'])"
        "  CC  $($value['cc_name']) = $($value['cc_path']) ($($value['cc_version']))"
        "  CXX $($value['cxx_name']) = $($value['cxx_path']); $($value['stdlib'])"
        "  standards: $($standards -join ', ')"
        "  $(if ($reason) { "rejected: $reason" } else { "accepted: $selection" })")
    $identity = @($value.Keys | Sort-Object | ForEach-Object { "$_=$($value[$_])" })
    if ($identity.Count) { $identity += "selection=$($script:WslCompilers)", [IO.File]::ReadAllText((Join-Path $PSScriptRoot '_linux_toolchain.sh')) }
    return [pscustomobject]@{ Passed = (-not $reason); Reason = $reason; Lines = $report; Identity = ($identity -join "`n") }
}

# Headers are looked up by the compiler, wherever they are installed; nothing is compiled.
function Get-MissingLinuxNeeds([string]$Group, [scriptblock]$Wsl = { param($Arguments) Invoke-Wsl $Arguments }) {
    $need = $script:LinuxTestNeeds[$Group]
    if (-not $need) { throw "no Linux needs are declared for $Group" }
    $checks = @($need.Programs | ForEach-Object { "command -v $_ >/dev/null || echo 'program $_'" })
    $checks += @($need.Headers | ForEach-Object { "echo '#include <$_>' | $($need.Compiler) -E -x $($need.Language) - >/dev/null 2>&1 || echo 'header $_'" })
    try { $run = & $Wsl @('-d', 'UbuntuBuild', '--exec', 'sh', '-c', (($checks + 'echo checked') -join '; ')) }
    catch { $run = @{ Code = -1; Lines = @() } }
    $lines = @($run.Lines)
    if ($run.Code -ne 0 -or $lines -notcontains 'checked') { return 'the WSL distribution UbuntuBuild (no answer)' }
    return @($lines | Where-Object { $_ -ne 'checked' })
}
