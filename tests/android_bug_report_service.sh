#!/usr/bin/env bash
# The compiled launcher test (tests/android_bug_report_tests.cpp) files its report over a local WebSocket service, is started
# again and answers the developer: android_bug_report_service.sh ROOT NODE TEST DIR. NODE is a Linux Node.js, or the node.exe of
# the Windows this WSL runs on, whose loopback the crossplay tunnel brings here.
set -u
root=$1 node=$2 test=$3 dir=$4
script=$root/tests/android_bug_report_service.mjs distro=-
if [[ $node == *.exe ]]; then script=$(wslpath -w "$script") && distro=${WSL_DISTRO_NAME:-UbuntuBuild} || exit 1; fi
mkdir -p -- "$dir" && mkfifo -- "$dir/to" "$dir/from" || exit 1
failures=0
report() {
    if (($2 == 0)); then echo "  [ok]   $1"; else echo "  [fail] $1"; failures=$((failures + 1)); fi
}

timeout -k 5 90 "$node" "$script" "$distro" "$root" <"$dir/to" >"$dir/from" &
service=$!
exec {to}>"$dir/to" {from}<"$dir/from"
trap 'exec {to}>&-; kill "$service" 2>/dev/null' EXIT
trap '' PIPE
said=
# Prints what the service reports until it says "SERVICE <word>".
hear() {
    local line
    while IFS= read -r -t 30 line <&"$from"; do
        line=${line%$'\r'}
        if [[ $line == "SERVICE $1"* ]]; then said=${line#SERVICE }; return 0; fi
        printf '%s\n' "$line"
    done
    report "the local report service says '$1'" 1
    return 1
}

if hear ws://; then
    timeout -k 5 60 "$test" "$root/tests/fixtures" "$dir" file "$said"
    report 'the report is filed, read back and kept in My Reports' $?
    echo filed >&"$to"
    address=$said
    if hear filed; then
        timeout -k 5 60 "$test" "$root/tests/fixtures" "$dir" answer "$address"
        report 'My Reports shows the request after a restart and sends the answer' $?
        echo answered >&"$to"
        hear answered
    fi
fi
exec {to}>&-
while IFS= read -r -t 15 line <&"$from"; do printf '%s\n' "${line%$'\r'}"; done
wait "$service"
report 'the local report service ends without a failure' $?
trap - EXIT
exit $((failures ? 1 : 0))
