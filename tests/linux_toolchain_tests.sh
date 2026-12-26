#!/bin/sh
# tools/_linux_toolchain.sh against stand-in compilers on a PATH of its own, then against the real UbuntuBuild.
# Everything lives in a fresh mktemp directory; no global compiler, link or package is changed.
set -u
root=${1:?repository root}
toolchain=$root/tools/_linux_toolchain.sh
work=$(mktemp -d "${TMPDIR:-/tmp}/sos_toolchain_test_XXXXXX") || exit 98
trap 'case $work in */sos_toolchain_test_??????) rm -rf -- "$work" ;; esac' EXIT

checks=0
failures=0
check() { # description, command...
    what=$1
    shift
    checks=$((checks + 1))
    "$@" || { failures=$((failures + 1)); echo "FAIL $what"; [ -f "$work/out" ] && sed 's/^/    /' "$work/out"; }
}
said() { grep -q -- "$1" "$work/out"; }

mkdir "$work/tools"
for tool in head cut grep mktemp rm uname readlink getconf sh cat; do ln -s "$(command -v $tool)" "$work/tools/$tool"; done

# A stand-in: directory, name, first line of --version, version, language standards it refuses.
fake() {
    mkdir -p "$1"
    cat >"$1/$2" <<EOF
#!/bin/sh
case \$1 in
    --version) echo '$3' ;;
    -dumpversion) echo $4 ;;
    -v) ;;
    *)
        for argument; do
            case \$argument in $5) echo "$2: error: unrecognized command line option '\$argument'" >&2; exit 1 ;; esac
        done
        while [ \$# -gt 0 ]; do [ \$1 = -o ] && : >"\$2"; shift; done ;;
esac
EOF
    chmod +x "$1/$2"
}
old_gcc='-std=c++20|-std=gnu++20|-std=c++23|-std=gnu++23'
new='-std=none'
gcc_pair() { fake "$1" g++ 'g++ (Ubuntu 9.4.0) 9.4.0' 9.4.0 "$old_gcc"; fake "$1" gcc 'gcc (Ubuntu 9.4.0) 9.4.0' 9.4.0 "$old_gcc"; }
clang_pair() { # directory, suffix, major, refused
    fake "$1" "clang$2" "Ubuntu clang version $3.0.0" "$3.0.0" "$4"
    fake "$1" "clang++$2" "Ubuntu clang version $3.0.0" "$3.0.0" "$4"
}

# In a shell of its own: PATH, then the command of the toolchain file, with the caller's CC and CXX as given.
run() { # path, function, [assignments...]
    path=$1 function=$2
    shift 2
    env -i PATH="$path:$work/tools" TMPDIR="$work" WSL_DISTRO_NAME=UbuntuBuild "$@" sh -c ". '$toolchain'; $function" >"$work/out" 2>&1
}
selected='sos_select_linux_toolchain && echo selected=$CC,$CXX && sh -c '\''echo child=$CC,$CXX'\'''

gcc_pair "$work/a"
clang_pair "$work/a" '' 20 "$new"
former=$(PATH="$work/a:$work/tools" sh -c 'command -v g++ || command -v clang++')
check 'counterproof: the former selection takes the distribution g++' [ "$former" = "$work/a/g++" ]
former_build() { "$former" -std=gnu++20 "$work/none.cpp" >"$work/out" 2>&1; [ $? -ne 0 ] && said unrecognized; }
check 'counterproof: that g++ cannot build C++20' former_build
run "$work/a" "$selected"
check 'an old default g++ beside Clang 20 is not selected' said '^selected=clang,clang++$'
check 'child processes get the selected compiler' said '^child=clang,clang++$'
run "$work/a" sos_check_linux_toolchain
check 'the port compiler passes every standard' [ $? -eq 0 ]
for standard in gnu11 c++20 gnu++20 c++23 gnu++23; do
    check "$standard is compiled" said "^standard=$standard ok\$"
done

clang_pair "$work/b" '' 10 '-std=c++23|-std=gnu++23'
clang_pair "$work/b" -20 20 "$new"
run "$work/b" "$selected"
check 'a plain clang of another major gives way to clang-20' said '^selected=clang-20,clang++-20$'
for order in "$work/b:$work/a" "$work/a:$work/b"; do
    run "$order" "$selected"
    check "every PATH order ends on a Clang 20 ($order)" grep -qE '^selected=clang(-20)?,clang\+\+(-20)?$' "$work/out"
    check "no PATH order selects g++ ($order)" test -z "$(grep g++ "$work/out" | grep -v clang)"
done

mkdir "$work/c"
run "$work/c" "$selected"
check 'no compiler at all is a failure' [ $? -ne 0 ]
check 'and it names the missing compiler' said 'toolchain: clang was not found'

clang_pair "$work/d" '' 10 '-std=c++23|-std=gnu++23'
run "$work/d" sos_check_linux_toolchain
check 'a Clang that cannot build C++23 fails' [ $? -ne 0 ]
check 'and the standard it refused is named' said '^standard=c++23 failed: .*unrecognized'

run "$work/a" "$selected" CC=clang
check 'CC without CXX is refused' said 'set both CC and CXX or neither'
run "$work/a" "$selected" CXX=g++
check 'CXX without CC is refused' said 'set both CC and CXX or neither'
run "$work/a" "$selected" CC=clang CXX=g++
check 'CC and CXX of different families are refused' said 'not the same compiler family'
run "$work/b" "$selected" CC=clang CXX=clang++-20
check 'CC and CXX of different versions are refused' said 'not the same compiler family and version'
run "$work/a" "$selected" CC=gcc CXX=g++
check 'a consistent pair the caller chose is kept' said '^selected=gcc,g++$'

# The real distribution: the same compiler from a plain, a bash and a login shell.
real=". '$toolchain'; sos_select_linux_toolchain && echo \"\$(command -v \$CC) \$(command -v \$CXX)\""
plain=$(env -u CC -u CXX sh -c "$real" 2>&1)
check 'bash selects the compiler sh selects' [ "$(env -u CC -u CXX bash -c "$real" 2>&1)" = "$plain" ]
check 'a login shell selects it too' [ "$(env -u CC -u CXX bash -lc "$real" 2>&1 | tail -n 1)" = "$plain" ]
env -u CC -u CXX sh -c ". '$toolchain'; sos_check_linux_toolchain" >"$work/out" 2>&1
check 'UbuntuBuild compiles every standard the port uses' [ $? -eq 0 ]
check 'with Clang' said '^family=clang$'

echo "linux toolchain shell tests: $checks checks, $failures failed"
[ $failures -eq 0 ]
