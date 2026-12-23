#!/usr/bin/env bash
# tools/_validation.sh with synthetic steps, in a temporary folder: no build, no game, no network.
set -uo pipefail
root=$(cd -- "${1:-$(dirname -- "$0")/..}" && pwd)
# shellcheck source=../tools/_validation.sh
. "$root/tools/_validation.sh"

checks=0 failures=0
check() {
    checks=$((checks + 1))
    if ! eval "$1"; then failures=$((failures + 1)); echo "FAIL $2"; fi
}

work=$(mktemp -d "${TMPDIR:-/tmp}/sos-validation-tests-XXXXXX")
trap 'case $work in "${TMPDIR:-/tmp}"/sos-validation-tests-?*) rm -rf -- "$work" ;; esac' EXIT
export SOS_PROGRESS=0

gate_output() {
    printf 'LINUX-STEP|first|ms=1500\n'
    printf 'something.cpp:12: error: expected a semicolon\n'
    printf 'undefined reference to `missing_symbol'\''\n'
    printf 'LINUX-STEP|earlier|ms=40|cached=2026-12-01 10:00 UTC|ran=90000\n'
    printf 'LINUX-STEP|samerun|ms=30|reused=run|ran=70000\n'
    printf 'LINUX-STEP|second|FAIL|exit=3|ms=20\n'
    printf 'LINUX-STEP|third|FAIL|exit=139|ms=20\n'
    printf 'Android Java compile: SKIPPED (no JDK or Android SDK platform)\n'
    printf 'to stderr\n' >&2
    return 1
}
secret_output() {
    printf 'value %s\n' "$SOS_FAKE_TOKEN"
    printf 'keyPassword=hunter2hunter\n'
    printf 'UTF-8 ação\n'
}
crashing() { exit 139; }

(
    export SOS_FAKE_TOKEN=s3cr3t-value-123
    validation_start 'Test run' 'tools/build.sh --synthetic' 4 "$work/logs" >"$work/terminal"
    validation_step LINUX 'gate' 60 gate.log gate_output >>"$work/terminal"
    validation_step LINUX 'secrets' 60 secrets.log secret_output >>"$work/terminal"
    validation_step LINUX 'crash' 60 crash.log crashing >>"$work/terminal"
    validation_step LINUX 'slow' 1 slow.log sleep 30 >>"$work/terminal"
    code=0
    validation_finish >>"$work/terminal" || code=$?
    echo "$code" >"$work/code"
)
summary=$work/logs/latest/summary.txt
full=$work/logs/latest/validation.log

check '[[ $(cat "$work/code") == 1 ]]' 'a failed run exits 1'
check 'grep -q "^SONS OF SPARTA PC VALIDATION FAILED" "$summary"' 'the summary states the result'
check 'grep -q "first: PASS" "$summary" && grep -q "second: FAIL" "$summary" && grep -q "third: CRASH" "$summary"' 'each reported test step is listed'
check 'grep -q "earlier: PASS" "$summary" && grep -q "earlier.*CACHED PASS" "$full" "$summary"' 'a suite served from the Linux result cache is reported as CACHED PASS, not as a fresh pass'
check 'grep -q "samerun: PASS" "$summary" && grep -q "passed earlier in this validation run" "$full" "$summary"' 'a suite reused inside the same validation run says so'
check 'grep -q "slow: TIMEOUT" "$summary" && grep -q "crash: CRASH" "$summary"' 'a timeout and a crash are told apart'
check 'grep -q "error: expected a semicolon" "$summary" && grep -q "undefined reference" "$summary"' 'compile and link errors are extracted'
check 'grep -q "Android Java compile: no JDK" "$summary"' 'a skipped part says why'
check 'grep -q "to stderr" "$work/logs/run_001/gate.log"' 'standard error is captured'
check '! grep -rq -e s3cr3t-value-123 -e hunter2hunter "$work/logs"' 'no secret reaches any log or report'
check 'grep -q "ação" "$full"' 'UTF-8 is kept'
check '! sed "/^SONS OF SPARTA PC VALIDATION/q" "$work/terminal" | grep -q -e "expected a semicolon" -e "to stderr"' 'step output is not echoed to the terminal'

(
    validation_start 'Second run' 'tools/build.sh' 2 "$work/logs" >"$work/terminal2"
    validation_step LINUX 'fine' 60 fine.log true >>"$work/terminal2"
    validation_skip ANDROID 'Android packages' android.log 'Windows only' >>"$work/terminal2"
    code=0
    validation_finish >>"$work/terminal2" || code=$?
    echo "$code" >"$work/code2"
)
check '[[ $(cat "$work/code2") == 0 ]] && grep -q "^SONS OF SPARTA PC VALIDATION PASSED" "$summary"' 'a run with only unsupported steps skipped passes'
check 'grep -q "\[skipped\] Android packages: Windows only" "$summary"' 'the unsupported step is never reported as passed'
check '[[ -f $work/logs/run_001/summary.txt && -f $work/logs/run_002/summary.txt ]]' 'earlier runs are kept'

(
    validation_start 'Stopped run' 'tools/build.sh' 2 "$work/logs" >"$work/terminal3"
    trap validation_abort EXIT
    partial() { echo 'started work'; kill -USR1 "$1"; sleep 30; }
    trap 'exit 130' USR1
    validation_step LINUX 'long' 60 long.log partial "$BASHPID" >>"$work/terminal3"
)
check 'grep -q "^SONS OF SPARTA PC VALIDATION INTERRUPTED" "$summary" && grep -q "long: INTERRUPTED" "$summary"' 'an interrupted run keeps a partial report'
check 'grep -q "started work" "$work/logs/run_003/long.log"' 'the output before the interruption is kept'

(
    set -e
    validation_start 'Unreadable log' 'tools/build.sh' 1 "$work/logs" >"$work/terminal4"
    trap validation_abort EXIT
    sed() {
        if [[ $1 == -n && ! -e $work/read_failed ]]; then : >"$work/read_failed"; return 4; fi
        command sed "$@"
    }
    slow_lines() { echo 'line one'; sleep 1; echo 'line two'; }
    validation_step LINUX 'lines' 60 lines.log slow_lines >>"$work/terminal4"
    validation_finish >>"$work/terminal4"
)
check '[[ -e $work/read_failed ]] && grep -q "^SONS OF SPARTA PC VALIDATION PASSED" "$summary"' 'one failed read of the step log does not stop the run'
check '[[ $(grep -c "line one" "$full") == 1 && $(grep -c "line two" "$full") == 1 ]]' 'the lines of a failed read are copied once'

# The suite filter of tools/build.sh on its own functions.
eval "$(sed -n -e '/^selected() {/,/^}/p' -e '/^skip_suite() {/,/^}/p' -e '/^run_suite() {/,/^}/p' -e '/^product_prepare() {/,/^}/p' -e '/^launcher_core_run() {/p' "$root/tools/build.sh")"
now_ms() { echo 0; }
tmp=$work tc_enabled=0 tc_run_note=''
tc_serve() { return 1; }
tc_store() { :; }
linux_step() { echo "LINUX-STEP|$1|$2"; }
declare -A only_ran=()
only=first,thi* pass=0 fail=0 skipped=0
IFS=, read -r -a only_patterns <<<"$only"
{ run_suite first true; run_suite second false; skip_suite third missing-dependency 'no tool'; skip_suite fourth hardware 'no device'; } >"$work/filter"
check '[[ $pass == 1 && $fail == 0 && $skipped == 1 ]]' '--only runs and counts the named suites alone'
check 'grep -qx "third: SKIPPED (missing-dependency: no tool)" "$work/filter" && ! grep -q "LINUX-STEP|third" "$work/filter"' 'a skipped suite is never reported as a result'
check '! grep -q -e second -e fourth "$work/filter" && [[ -n ${only_ran["p:thi*"]:-} && -z ${only_ran["p:second"]:-} ]]' 'the other suites leave no line'
mkdir -p "$work/out"
(
    build_dir=$work/out
    ffmpeg_prepare() { echo ffmpeg; }
    configure_product() { echo configure; : >"$build_dir/build.ninja"; }
    ninja() { echo "ninja $*"; }
    only='' && product_prepare a && echo idle
    only=launcher-core && launcher_core_run echo ran
    product_prepare sirit
    rm -f -- "$build_dir/build.ninja"
    configure_product() { return 1; }
    product_prepare b || echo refused
) >"$work/product"
printf '%s\n' idle ffmpeg configure "ninja -C $work/out sos_launcher_core sos_online sos_keys sos_startup_phase" ran \
    "ninja -C $work/out sirit" ffmpeg refused >"$work/product.expected"
check 'cmp -s "$work/product" "$work/product.expected"' '--only configures once, builds the targets a suite links and runs nothing when that fails'

echo "validation_sh tests: $checks checks, $failures failed"
((failures == 0))
