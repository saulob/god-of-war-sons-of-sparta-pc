#!/usr/bin/env bash
# The Linux result cache (tools/_test_cache.sh) and its use in tools/build.sh, on synthetic suites in a temporary folder:
# no build, no game, no network, no real checkout needed.
set -uo pipefail
root=$(cd -- "${1:-$(dirname -- "$0")/..}" && pwd)

checks=0 failures=0
check() {
    checks=$((checks + 1))
    if ! eval "$1"; then failures=$((failures + 1)); echo "FAIL $2"; fi
}

work_base=${TMPDIR:-/tmp}
work=$(mktemp -d "$work_base/sos-cache-sh-tests-XXXXXX")
trap 'case $work in "$work_base"/sos-cache-sh-tests-?*) rm -rf -- "$work" ;; esac' EXIT
export TMPDIR=$work
digest_a=$(printf 'a' | sha256sum | cut -d' ' -f1)
digest_b=$(printf 'b' | sha256sum | cut -d' ' -f1)

fresh_cache() {
    unset SOS_TEST_CACHE_MODE SOS_TEST_SESSION SOS_TREE_DIGEST
    export SOS_TEST_CACHE="$work/cache$1"
    rm -rf -- "$SOS_TEST_CACHE"
    export SOS_TREE_DIGEST=$digest_a SOS_TEST_SESSION=session-one
}

CC=true CXX=true config=Release ff_prefix='' build_dir=''
# shellcheck source=../tools/_test_cache.sh
. "$root/tools/_test_cache.sh"
export root

reset_counters() { tc_hits_cached=0 tc_hits_session=0 tc_stored=0 tc_names_cached=(); }

# ---- a stored suite is served: as run now in its own session, as CACHED PASS from an earlier one
fresh_cache 1
tc_init
check '((tc_enabled))' 'the cache is on with a tree digest'
check '[[ $tc_root == "$work/cache1/linux" ]]' 'the cache lives under the cache folder'
printf 'all good\n' >"$work/out"
tc_store alpha 1200 "$work/out"
check '((tc_stored == 1))' 'a passing suite is stored'
reset_counters
line=$(tc_serve alpha); status=$?
check '((status == 0))' 'a stored suite is served in its own session'
check '[[ $line == *"already passed in this validation run"* && $line == *"LINUX-STEP|alpha|ms=1200|reused=run"* ]]' 'a same-session result is reported as run now'
SOS_TEST_SESSION=session-two tc_init
line=$(tc_serve alpha); status=$?
check '((status == 0))' 'an earlier session result is served'
check '[[ $line == *"CACHED PASS (passed in run session-one"* && $line == *"LINUX-STEP|alpha|ms=0|cached="* && $line == *"|ran=1200"* ]]' 'CACHED PASS names the original run and keeps its duration'
tc_serve alpha >/dev/null
check '((tc_hits_cached == 1 && ${#tc_names_cached[@]} == 1))' 'cached hits are counted and listed (the counters only change in the shell that serves)'
check '[[ $(tc_report) == *"CACHED PASS (earlier evidence)"* ]]' 'the consolidated report counts cached suites'

# ---- invalidation by tree, settings, configuration, toolchain
export SOS_TREE_DIGEST=$digest_b
SOS_TEST_SESSION=session-two tc_init
tc_serve alpha >/dev/null; status=$?; check '((status != 0))' 'a changed tree digest is a miss'
export SOS_TREE_DIGEST=$digest_a
SOS_TEST_SESSION=session-two tc_init
tc_serve alpha >/dev/null; status=$?; check '((status == 0))' 'the original tree digest hits again'
SOS_PRIVATE_SWITCH=1 tc_init
tc_serve alpha >/dev/null; status=$?; check '((status != 0))' 'a SOS_ setting is part of the key'
SOS_TEST_CACHE_MODE=use SOS_RUN_OWNER=x SOS_COMPILE_SLOTS=2 tc_init
tc_serve alpha >/dev/null; status=$?; check '((status == 0))' 'runner-control settings are not part of the key'
config=RelWithDebInfo tc_init
tc_serve alpha >/dev/null; status=$?; check '((status != 0))' 'the build configuration is part of the key'
config=Release
tc_init
check '[[ $(tc_key alpha) != $(tc_key beta) ]]' 'two suites never share a key'

# ---- -Fresh (rerun), off, and no digest
SOS_TEST_SESSION=session-two SOS_TEST_CACHE_MODE=rerun tc_init
note=$(tc_serve alpha); status=$?; check '((status != 0))' 'rerun ignores earlier results'
SOS_TEST_SESSION=session-one SOS_TEST_CACHE_MODE=rerun tc_init
tc_serve alpha >/dev/null; status=$?; check '((status == 0))' 'rerun still reuses what passed in this validation run'
SOS_TEST_CACHE_MODE=off tc_init
check '((!tc_enabled))' 'off disables the cache'
tc_serve alpha >/dev/null; status=$?; check '((status != 0))' 'a disabled cache serves nothing'
reset_counters; tc_store alpha 5 "$work/out"; check '((tc_stored == 0))' 'a disabled cache stores nothing'
git() { return 1; }
SOS_TREE_DIGEST=nothex SOS_TEST_CACHE_MODE=use tc_init 2>/dev/null
check '((!tc_enabled))' 'an invalid digest and a tree git cannot read disable the cache'
unset -f git

# ---- timing-sensitive suites run again, hardware-free ones do not
fresh_cache 2
tc_init
tc_store frame-pacing 90 "$work/out"
tc_store alpha 90 "$work/out"
SOS_TEST_SESSION=session-three tc_init
tc_serve frame-pacing >/dev/null; status=$?; check '((status != 0))' 'a timing-sensitive suite is never served from an earlier run'
tc_serve frame-pacing >/dev/null; check '[[ $tc_run_note == *"timing-sensitive"* ]]' 'and says why it runs'
SOS_TEST_SESSION=session-two tc_init
check '[[ $(tc_serve alpha) == *CACHED* ]]' 'the others are served'
tc_init
tc_serve frame-pacing >/dev/null; status=$?; check '((status == 0))' 'a timing-sensitive suite is reused inside its own validation run'

# ---- partial evidence is not stored
fresh_cache 3
tc_init
reset_counters
printf '  [skip] stream engine: the benchmark was not run\n' >"$work/skip.out"
tc_store skippy 10 "$work/skip.out"
printf '  [data] DATA UNAVAILABLE: x\n' >"$work/data.out"
tc_store dataless 10 "$work/data.out"
printf 'x: SKIPPED (missing-dependency: no tool)\n' >"$work/skipped.out"
tc_store skipped 10 "$work/skipped.out"
check '((tc_stored == 0))' 'a suite that skipped a part is not stored'
tc_serve skippy >/dev/null; status=$?; check '((status != 0))' 'and is run again'

# ---- damaged records are misses and are removed
fresh_cache 4
tc_init
tc_store beta 33 "$work/out"
record=$(tc_record_path beta "$(tc_key beta)")
check '[[ -f $record ]]' 'the record is a file named by the key'
printf 'tampered=1\n' >>"$record"
tc_serve beta >/dev/null; status=$?; check '((status != 0))' 'a modified record is a miss'
check '[[ ! -e $record ]]' 'and is removed'
tc_store beta 33 "$work/out"
head -c 20 "$record" >"$record.cut" && mv -f -- "$record.cut" "$record"
tc_serve beta >/dev/null; status=$?; check '((status != 0))' 'a truncated record is a miss'
printf '' >"$record"
tc_serve beta >/dev/null; status=$?; check '((status != 0))' 'an empty record is a miss'
tc_store beta 33 "$work/out"
check '[[ $(tc_serve beta) == *"already passed"* ]]' 'the suite is stored again after the damage'

# ---- a record with a valid check but another schema, another suite or no session is a miss
write_record() {
    local body check
    body=$(printf 'schema=%s\nsuite=%s\nkey=%s\nsession=%s\ncreated=%s\ncreatedText=t\nms=1' "$1" "$2" "$(tc_key beta)" "$3" "$4")
    check=$(tc_text_sha "$body")
    printf '%s\ncheck=%s\n' "$body" "$check" >"$record"
}
for variant in "9 beta s1 100" "$tc_schema other s1 100" "$tc_schema beta '' 100" "$tc_schema beta s1 x"; do
    eval "write_record $variant"
    tc_serve beta >/dev/null; status=$?; check '((status != 0))' "a record of another schema, suite or shape ($variant) is a miss"
done
write_record "$tc_schema" beta session-one 100
check '[[ $(tc_serve beta) == *"already passed"* ]]' 'a well-formed record is served'

# ---- records of a suite are pruned to the newest few
fresh_cache 5
tc_init
for n in 1 2 3 4 5 6 7; do
    export SOS_TREE_DIGEST=$(printf 'tree%s' "$n" | sha256sum | cut -d' ' -f1)
    tc_init
    tc_store gamma 1 "$work/out"
    sleep 0.05
done
check '(($(ls "$tc_root/records/gamma"/*.rec | wc -l) == 4))' 'a suite keeps its newest four records'
check '[[ ! -e $tc_root/records/gamma/.prune.lock ]]' 'the prune lock is released'

# ---- concurrent writers leave one whole record and no debris
fresh_cache 6
tc_init
for n in 1 2 3 4 5 6 7 8; do (tc_store delta "$n" "$work/out") & done
wait
check '[[ -z $(find "$tc_root" -name ".tmp-*" -print -quit) ]]' 'no temporary file is left behind'
SOS_TEST_SESSION=session-two tc_init
check '[[ $(tc_serve delta) == *"CACHED PASS"* ]]' 'the record that remains is whole'

# ---- the tree read here: tracked files by blob, changed and new ones by content, deleted ones left out
fake_root=$work/tree
mkdir -p "$fake_root"
printf 'one' >"$fake_root/changed.txt"; printf 'new' >"$fake_root/new.txt"
git() {
    local args=("$@") i
    for ((i = 0; i < ${#args[@]}; i++)); do [[ ${args[i]} == ls-files ]] && break; done
    case "${args[*]:i}" in
        'ls-files -s') printf '100644 %s 0\tchanged.txt\n100644 %s 0\tdeleted.txt\n100644 %s 0\tsame.txt\n' "$digest_a" "$digest_a" "$digest_b" ;;
        'ls-files -d') printf 'deleted.txt\n' ;;
        'ls-files -m -o --exclude-standard') printf 'changed.txt\nnew.txt\n' ;;
        *) return 1 ;;
    esac
}
root=$fake_root
unset SOS_TREE_DIGEST
first=$(tc_tree_digest)
printf 'two' >"$fake_root/changed.txt"
second=$(tc_tree_digest)
rm -f "$fake_root/new.txt"
third=$(tc_tree_digest)
root=$(cd -- "${1:-$(dirname -- "$0")/..}" && pwd)
check '[[ $first == local:* && $first != "$second" && $second != "$third" ]]' 'an edit of a changed file or a removed new file changes the tree digest'
check '[[ ${#first} == 70 ]]' 'the digest is a SHA-256 tagged with where it was read'
git() { return 1; }
tc_tree_digest >/dev/null 2>&1; status=$?; check '((status != 0))' 'a tree that git cannot read gives no digest'
unset -f git
export SOS_TREE_DIGEST=$digest_a
check '[[ $(tc_tree_digest) == "host:$digest_a" ]]' 'a digest from the Windows runner is taken as it is'

# ---- run_suite of tools/build.sh uses the cache and stores only passing suites (the real function, synthetic suites)
fresh_cache 7
tc_init
eval "$(sed -n '/^run_suite() {/,/^}/p' "$root/tools/build.sh")"
tmp=$work/runtmp; mkdir -p "$tmp"
pass=0 fail=0 skipped=0 only=''
selected() { return 0; }
now_ms() { date +%s%3N; }
linux_step() { printf 'LINUX-STEP|%s|%s\n' "$1" "$2"; }
suite_ok() { echo "ran ok"; }
suite_bad() { echo "ran bad"; return 3; }
suite_skip() { echo "  [skip] part"; }
runs=0
suite_count() { runs=$((runs + 1)); echo "counted"; }
run_suite okay suite_ok >"$work/o1"; run_suite bad suite_bad >"$work/o2"; run_suite skipper suite_skip >"$work/o3"
check '((pass == 2 && fail == 1))' 'run_suite counts passes and failures'
check 'grep -q "ran ok" "$work/o1" && grep -q "LINUX-STEP|bad|3" "$work/o2"' 'the suites run and report as before'
SOS_TEST_SESSION=session-later tc_init
pass=0 fail=0
run_suite okay suite_count >"$work/o4"; run_suite bad suite_bad >"$work/o5"; run_suite skipper suite_skip >"$work/o6"
check '((runs == 0 && pass == 2 && fail == 1))' 'a passed suite is not run again, a failed or partial one is'
check 'grep -q "CACHED PASS" "$work/o4" && ! grep -q "CACHED PASS" "$work/o5" && ! grep -q "CACHED PASS" "$work/o6"' 'only the passed suite is CACHED PASS'
SOS_TEST_CACHE_MODE=off tc_init
run_suite okay suite_count >"$work/o7"
check '((runs == 1))' 'with the cache off the suite runs'

# ---- how build.sh and the Windows plumbing use it
check 'bash -n "$root/tools/build.sh" && bash -n "$root/tools/_test_cache.sh"' 'both scripts parse'
check 'grep -q "_test_cache.sh" "$root/tools/build.sh" && grep -q "^tc_init" "$root/tools/build.sh" && grep -q "tc_report" "$root/tools/build.sh"' 'build.sh loads, starts and reports the cache'
check '[[ $(grep -c "tc_serve\|tc_store" "$root/tools/build.sh") == 2 ]]' 'run_suite is the single place that serves and stores'
check 'grep -q "SOS_TREE_DIGEST" "$root/tools/_validation_project.ps1" && grep -q "Get-LinuxCacheEnvironment" "$root/tools/_validation_project.ps1"' 'the Windows runner hands the digest, the mode and the session to the Linux step'
check '! grep -qF "rm -rf -- \"\$root" "$root/tools/_test_cache.sh"' 'the cache never deletes under the repository root'

# A test stopped by timeout (SIGTERM) or Ctrl+C removes its own work folder and nothing else beside it.
sig=$work/sig
mkdir -p "$sig/bystander"
printf keep >"$sig/bystander/keep.txt"
setup=$(sed -n -e '/^work_base=/p' -e '/^work=\$(mktemp/p' -e '/^trap .*EXIT$/p' "$root/tests/test_cache_sh_tests.sh")
for signal in TERM INT; do
    rm -f "$sig/path"
    TMPDIR=$sig SIG_PATH=$sig/path bash -c "$setup"'
echo "$work" >"$SIG_PATH"; sleep 30' &
    child=$!
    for _ in $(seq 1 50); do [[ -s $sig/path ]] && break; sleep 0.1; done
    kill -s "$signal" "$child" 2>/dev/null
    wait "$child" 2>/dev/null
    check '[[ -s $sig/path && ! -e $(cat "$sig/path") ]]' "SIG$signal removes the work folder of the test"
    check '[[ -z $(ls -A "$sig" | grep -v -e bystander -e path) ]]' "SIG$signal leaves nothing else in the temporary base"
    check '[[ $(cat "$sig/bystander/keep.txt") == keep ]]' "SIG$signal leaves a folder of another owner beside it alone"
done

normal_base=$work/normal
mkdir -p "$normal_base"
work_flag=$work/normal_ran TMPDIR=$normal_base bash -c "$setup"'
export TMPDIR=$work
echo ok >"$work_flag"'
check '[[ -f $work/normal_ran && -z $(ls -A "$normal_base") ]]' 'a normal exit, with TMPDIR changed afterwards, removes the work folder of the test'

echo "Linux result cache: $checks checks, $failures failed"
((failures == 0))
