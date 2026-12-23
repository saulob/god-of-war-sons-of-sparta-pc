# The environment of one public tools\test.ps1 invocation. The session id and the cache mode belong to that invocation only: they
# are set for it, handed to the processes it starts, and put back when it ends, so that a later command of the same PowerShell
# never inherits -Fresh or the session of an earlier run. Works in Windows PowerShell 5.1 and 7.

$script:TestScopeVariables = 'SOS_TEST_SESSION', 'SOS_TEST_CACHE_MODE', 'SOS_TEST_SCOPE', 'SOS_FEX_ONLY', 'SOS_DEPS_FILE', 'SOS_GPU_PRODUCTION_CURRENT', 'SOS_VALIDATION_SUITES', 'ANDROID_SERIAL', 'TEMP', 'TMP'

# A variable that was not set is removed, not set to an empty text: its name would still be part of the settings of every group key.
function Set-ScopeVariable([string]$Name, $Value) {
    if ($null -eq $Value) { Remove-Item -LiteralPath "Env:$Name" -ErrorAction SilentlyContinue } else { Set-Item -LiteralPath "Env:$Name" -Value $Value }
}

# A run started by a validation run or by another run's worker shares that run's session; any other start is a public one.
function Test-PublicTestRun([string]$GroupWorker, [int]$ProcessId) {
    return -not ($env:SOS_VALIDATION_CHILD -or $GroupWorker -or $env:SOS_TEST_SCOPE -eq "$ProcessId")
}

# Returns what the variables held before, for Exit-TestScope. A leftover -Fresh of an earlier run is not honored; the cache stays off
# only when the caller turned it off.
function Enter-TestScope([bool]$Fresh, [int]$ProcessId) {
    $saved = @{}
    foreach ($name in $script:TestScopeVariables) { $saved[$name] = [Environment]::GetEnvironmentVariable($name) }
    $mode = if ($Fresh) { 'rerun' } elseif ("$($saved['SOS_TEST_CACHE_MODE'])".Trim().ToLowerInvariant() -eq 'off') { 'off' } else { $null }
    Set-ScopeVariable 'SOS_TEST_SESSION' ([guid]::NewGuid().ToString('N').Substring(0, 12))
    Set-ScopeVariable 'SOS_TEST_CACHE_MODE' $mode
    Set-ScopeVariable 'SOS_TEST_SCOPE' "$ProcessId"
    return $saved
}

function Exit-TestScope($Saved) {
    foreach ($name in $script:TestScopeVariables) { Set-ScopeVariable $name $Saved[$name] }
}
