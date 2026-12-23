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
