# The game's collector stops its world with a signal per thread and waits, with no timeout, for as many acknowledgements:
# under a translating backend every thread must reach a delivery point. tests/translated_gc_stop_tests.cpp first shows the
# lost acknowledgement on the production thread, signal and synchronization code, then requires it.
# It needs Linux x86-64 (UbuntuBuild). Mutated copies of the production sources must fail with the text named here: a run
# that fails for another reason is no detection. No game, launcher, window, GPU or device.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$mutations = @(
    @{ Name = 'translated code is not stopped (v0.3.0)'; File = 'src/runtime_signal.c'
        Old = 'if (!guest_cpu_interrupt(sig, uc_void, deliver_translated)) __atomic'; New = '(void)uc_void; (void)deliver_translated; __atomic'
        Expect = "the held stop with the fix: 10 of 11 threads acknowledged the stop; missing: 'Job.Worker 0'" }
    @{ Name = 'the checks of translated code are never armed'; File = 'src/guest_interrupt.h'
        Old = 'if (!thread.armed && mprotect(thread.page, kPageSize, PROT_READ) == 0) thread.armed = true;'; New = ''
        Expect = "the held stop with the fix: 10 of 11 threads acknowledged the stop; missing: 'Job.Worker 0'" }
    @{ Name = "the translator's own store is taken for a check"; File = 'src/guest_interrupt.h'
        Old = 'if (!at_check) {'; New = 'if (at_check && !at_check) {'
        Expect = "the translator's own store passes over the armed page" }
    @{ Name = 'no signal is taken when a host call returns'; File = 'src/guest_host_return.h'
        Old = "  runtime_signal_deliver_pending();`n"; New = ''
        Expect = "missing: 'Job.Worker 1'" }
    @{ Name = 'the handler does not see the result of the call it interrupts'; File = 'src/guest_host_return.h'
        Old = "  state.gregs[GUEST_RAX] = out[0];`n  runtime_signal_deliver_pending();"; New = "  runtime_signal_deliver_pending();`n  state.gregs[GUEST_RAX] = out[0];"
        Expect = "a call's result is in the registers the handler scans" }
    @{ Name = 'a join does not take signals'; File = 'src/runtime_thread.c'
        Old = "        runtime_thread_wait_enter(runtime_thread_wake_condition,&changed,&lock);`n"; New = ''
        Expect = "missing: 'Loading.PreloadManager'" }
    @{ Name = 'a wait for a reader/writer lock does not take signals'; File = 'src/runtime_rwlock.c'
        Old = "        runtime_thread_wait_enter(runtime_thread_wake_condition,&r->changed,&r->gate);`n"; New = ''
        Expect = "missing: 'Requests Thread'" }
    @{ Name = 'a wait for a mutex does not take signals'; File = 'src/runtime_mutex.c'
        Old = "{ e = ECANCELED; break; }`n        runtime_signal_deliver_pending();"; New = '{ e = ECANCELED; break; }'
        Expect = "the held stop with the fix: 9 of 11 threads acknowledged the stop; missing: 'SaveDataDispatchQueue' 'SaveDataProcessQueue'" }
    @{ Name = 'a woken condition waiter takes its mutex back without taking signals'; File = 'src/runtime_mutex.c'
        Old = 'const int locked = lock_native(m, NULL);'; New = 'const int locked = pthread_mutex_lock(&m->native);'
        Expect = "the held stop with the fix: 10 of 11 threads acknowledged the stop; missing: 'SaveDataDispatchQueue'" }
    @{ Name = 'a wait slice or a stop ends a timed condition wait (v0.3.0)'; File = 'src/runtime_mutex.c'
        Old = 'for (const unsigned seen = c->wakes; !e && c->wakes == seen;) {'; New = 'for (int once = 1; !e && once; once = 0) {'
        Expect = 'a timed condition wait interrupted by many stops still ends at its deadline, as a timeout' }
    @{ Name = 'a wake is not counted'; File = 'src/runtime_mutex.c'
        Old = "    ++c->wakes;`n"; New = ''
        Expect = 'every thread makes progress again after the stops' }
    @{ Name = 'a wait for a static initializer does not take signals'; File = 'src/runtime.c'
        Old = '        runtime_signal_deliver_pending(); /* the thread that runs the initializer'; New = '        /* the thread that runs the initializer'
        Expect = "a stop while threads wait for another thread's initializer:" }
    @{ Name = 'a wait for a once routine does not take signals'; File = 'src/runtime_kernel.c'
        Old = '        runtime_signal_deliver_pending(); /* the thread that runs the routine'; New = '        /* the thread that runs the routine'
        Expect = "a stop while threads wait for another thread's initializer:" }
    @{ Name = 'the collector goes on one acknowledgement short'; File = 'src/runtime_sema.c'
        Old = 'if (w->need>s->count) {'; New = 'if (w->need>s->count+1) {'
        Expect = 'the collector keeps waiting at 10 of 11: nothing releases it early' }
    @{ Name = 'closing the game under a blocked reader/writer lock ends in an error'; File = 'src/runtime_rwlock.c'
        Old = '    case ECANCELED: code=85; break;'; New = '    '
        Expect = 'the runtime ended the process' }
)

if (-not (Test-WslCompiler)) {
    Write-GroupSkipped 'the translated stop test needs a C and C++ compiler in UbuntuBuild (Linux x86-64)'
    exit 0
}

$failures = 0
function Report([string]$Name, [bool]$Ok) {
    if ($Ok) { Write-Host "  [ok]   $Name" } else { Write-Host "  [fail] $Name"; $script:failures++ }
}
function Convert-ToWslPath([string]$Path) {
    $converted = & wsl.exe -d UbuntuBuild -e wslpath -a ($Path.Replace('\', '/')) 2>$null
    if ($LASTEXITCODE -ne 0 -or -not $converted) { throw "wslpath failed for $Path" }
    return ($converted | Select-Object -First 1).Trim()
}
function Read-Result([string]$Name) {
    $code = Join-Path $temp "$Name.code"
    $log = Join-Path $temp "$Name.log"
    return [pscustomobject]@{
        Code = $(if (Test-Path -LiteralPath $code) { [int][IO.File]::ReadAllText($code).Trim() } else { -1 })
        Text = $(if (Test-Path -LiteralPath $log) { [IO.File]::ReadAllText($log) } else { '' }) }
}

$temp = New-SosTestDirectory 'gc_stop'
try {
    $names = @()
    for ($i = 0; $i -lt $mutations.Count; $i++) {
        $names += "m$i"
        $copy = Copy-ToWorkspace (Join-Path $temp "m$i") (Join-Path $root $mutations[$i].File) $mutations[$i].File
        Edit-WorkspaceText $copy $mutations[$i].Old $mutations[$i].New
    }
    # The unchanged sources run alone; the mutated copies, which mostly wait, four at a time.
    $runner = @'
set -u
root=$1
logs=$2
shift 2
COMPILERS
export CC="$GCC" CXX="$GXX"
build=$root/tests/translated_gc_stop_build.sh
work=$(mktemp -d /tmp/sos_gc_stop_XXXXXX) || exit 98
trap 'case "$work" in /tmp/sos_gc_stop_??????) rm -rf -- "$work" ;; esac' EXIT
sh "$build" "$root" "$work/base" > "$logs/build.log" 2>&1 || { echo 97 > "$logs/base.code"; exit 0; }
timeout -k 5 120 "$work/base/translated_gc_stop_tests" > "$logs/base.log" 2>&1
code=$?
echo $code > "$logs/base.code"
[ $code -eq 0 ] || exit 0
mutant() {
    if sh "$build" "$root" "$work/$1" "$logs/$1" "$work/base" > "$logs/$1.log" 2>&1; then
        timeout -k 5 60 "$work/$1/translated_gc_stop_tests" > "$logs/$1.log" 2>&1
        echo $? > "$logs/$1.code"
    else
        echo 97 > "$logs/$1.code"
    fi
}
running=0
for name in "$@"; do
    mutant "$name" &
    running=$((running + 1))
    if [ $running -ge 4 ]; then wait; running=0; fi
done
wait
'@
    $script = Join-Path $temp 'run.sh'
    [IO.File]::WriteAllText($script, $runner.Replace("`r`n", "`n").Replace('COMPILERS', $script:WslCompilers.Trim()) + "`n", (New-Object Text.UTF8Encoding($false)))
    $tempWsl = Convert-ToWslPath $temp
    $run = Invoke-TimedProgram 'wsl.exe' 600 "-d UbuntuBuild -e sh `"$tempWsl/run.sh`" `"$(Convert-ToWslPath $root)`" `"$tempWsl`" $($names -join ' ')"
    if ($run.Code -ne 0) { Write-Host $run.Text.TrimEnd(); throw "the Linux run ended with exit code $($run.Code)" }

    $built = Read-Result 'build'
    $base = Read-Result 'base'
    if ($built.Text.Trim()) { Write-Host $built.Text.TrimEnd() }
    if ($base.Code -eq 97) { throw 'the translated stop test did not compile in UbuntuBuild' }
    Report 'the test builds without a warning' (-not $built.Text.Trim())
    Write-Host $base.Text.TrimEnd()
    if ($base.Code -ge 124) { Write-Host "  [fail] the translated stop test ended with exit code $($base.Code)" }
    Report 'translated stop test (Linux x86-64)' ($base.Code -eq 0 -and $base.Text -match 'translated GC stop tests: \d+ checks, 0 failed')
    if ($base.Code -ne 0) {
        Write-Host '  [fail] mutations not run: the unchanged sources do not pass'
        exit ($failures + 1)
    }

    $detected = 0
    for ($i = 0; $i -lt $mutations.Count; $i++) {
        $m = $mutations[$i]
        $result = Read-Result "m$i"
        $problem = switch ($result.Code) {
            97 { 'did not compile'; break }
            { $_ -eq -1 } { 'left no result'; break }
            0 { 'was not detected' }
            { $_ -in 124, 137 } { 'timed out'; break }
            { Test-CrashOnly $_ $result.Text } { "crashed (exit $_)"; break }
            default { if (-not (Test-MutationReason $result.Text $m.Expect)) { "failed for another reason (exit $_)" } }
        }
        if ($problem) { Write-MutationFailure $m.Name $problem $m.File $m.Expect $result.Text; $failures++ }
        else { Write-Host "  mutation detected: $($m.Name)"; $detected++ }
    }
    Write-Host "translated stop mutations: $detected of $($mutations.Count) detected"
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $failures
