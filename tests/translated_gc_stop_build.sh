#!/bin/sh
# Builds tests/translated_gc_stop_tests.cpp on Linux x86-64 from the production sources: translated_gc_stop_build.sh ROOT OUT
# [MUTATED BASE]. A file MUTATED holds under its repository path replaces the one of ROOT; the objects it does not change are
# those of BASE, an earlier OUT. Exit 97: it did not compile.
set -u
root=$1
out=$2
mutated=${3:-}
base=${4:-}
cc=${CC:-$(command -v gcc || command -v gcc-13 || command -v clang)}
cxx=${CXX:-$(command -v g++ || command -v g++-13 || command -v clang++)}
mkdir -p "$out" || exit 98
objects=''

pick() {
    if [ -n "$mutated" ] && [ -f "$mutated/$1" ]; then echo "$mutated/$1"; else echo "$root/$1"; fi
}
# unchanged NAME FILE...: takes the object NAME of BASE when no FILE is mutated.
unchanged() {
    object=$base/$1.o
    [ -n "$base" ] && [ -f "$object" ] || return 1
    shift
    for file in "$@"; do [ -f "$mutated/$file" ] && return 1; done
    objects="$objects $object"
}
compile_c() {
    timeout 120 "$cc" -std=gnu11 -Wall -Wextra -O1 -g -pthread -DSOS_GUEST_TEST_TRANSLATED "-I$root/src" "-I$root/launcher" \
        "-I$root/gpu/shim" -c "$1" -o "$out/$2.o" || exit 97
    objects="$objects $out/$2.o"
}

if ! unchanged host_loops src/runtime.c src/runtime_kernel.c; then
    {
        echo '#define _GNU_SOURCE'
        echo '#include "runtime.h"'
        echo '#include "guest_cpu.h"'
        echo '#include <sched.h>'
        echo '#include <stdatomic.h>'
        echo '#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))'
        echo 'static _Atomic size_t guards_acquired, guards_released;'
        sed -n '/^static _Atomic uint32_t next_guard_owner/,/^static ABI void guard_abort/p' "$(pick src/runtime.c)" | sed '$d'
        sed -n '/^static ABI int32_t thread_once(/,/^static ABI int32_t posix_once/p' "$(pick src/runtime_kernel.c)" | sed '$d'
        echo 'int test_guard_acquire(uint64_t *guard) { return guard_acquire(guard); }'
        echo 'void test_guard_release(uint64_t *guard) { guard_release(guard); }'
        echo 'int32_t test_once(int32_t *once, void (*routine)(void)) { return thread_once(once, routine); }'
    } > "$out/host_loops.c"
    compile_c "$out/host_loops.c" host_loops
fi
for name in runtime_thread runtime_signal runtime_sema runtime_eventflag runtime_mutex runtime_rwlock runtime_umtx guest_entry; do
    unchanged "$name" "src/$name.c" || compile_c "$(pick "src/$name.c")" "$name"
done
if ! unchanged harness src/guest_interrupt.h src/guest_host_return.h; then
    timeout 120 "$cxx" -std=gnu++20 -Wall -Wextra -O1 -g -pthread -DSOS_GUEST_TEST_TRANSLATED ${mutated:+"-I$mutated/src"} "-I$root/src" \
        "-I$root/gpu/shim" -c "$root/tests/translated_gc_stop_tests.cpp" -o "$out/harness.o" || exit 97
    objects="$objects $out/harness.o"
fi
timeout 120 "$cxx" -pthread $objects -o "$out/translated_gc_stop_tests" || exit 97
