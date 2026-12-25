#!/usr/bin/env bash
# Result cache of the Linux headless gate (tools/build.sh), the counterpart of tools/_test_cache.ps1.
# A suite that passed with the same working tree, toolchain, hardware and settings is not run again: it is reported as
# CACHED PASS naming the run that produced it. Failures, skips and timing-sensitive suites are never served from it.
# Sourced by build.sh (needs $root, $CC, $CXX, $config, $build_dir, $ff_prefix); a source that cannot be proven current disables it.

tc_schema=1
tc_enabled=0 tc_mode=use tc_why='' tc_root='' tc_session='' tc_tree='' tc_state=''
tc_hits_cached=0 tc_hits_session=0 tc_stored=0
tc_names_cached=()
tc_run_note=''

# Suites whose verdict follows the timing or the load of the machine: run every time, reused only inside one validation run.
tc_timing_suites=' frame-pacing frame-stall map-screenshots umtx runtime-hot-path stream android-tutorial-freeze '

tc_sha() { sha256sum | cut -d' ' -f1; }
tc_text_sha() { printf '%s' "$1" | tc_sha; }

tc_init() {
    tc_mode=$(printf '%s' "${SOS_TEST_CACHE_MODE:-use}" | tr 'A-Z' 'a-z' | tr -d '[:space:]')
    [[ $tc_mode == rerun || $tc_mode == off ]] || tc_mode=use
    tc_session=${SOS_TEST_SESSION:-}
    [[ -n $tc_session ]] || tc_session="linux-$(date +%s)-$$"
    if [[ $tc_mode == off ]]; then tc_enabled=0 tc_why='SOS_TEST_CACHE_MODE=off'; return 0; fi
    local base=${SOS_TEST_CACHE:-$root/build/test-cache}
    case $base in /*) ;; *) tc_enabled=0 tc_why='the cache folder is not an absolute path'; return 0 ;; esac
    tc_root=${base%/}/linux
    if ! mkdir -p -- "$tc_root/records" 2>/dev/null || [[ ! -w $tc_root ]]; then tc_enabled=0 tc_why='the cache folder is not writable'; return 0; fi
    if ! tc_tree=$(tc_tree_digest) || [[ -z $tc_tree ]]; then tc_enabled=0 tc_why='the working tree could not be read'; return 0; fi
    tc_state=$(tc_state_digest)
    tc_enabled=1
}

# The working tree by content. The Windows runner hands over its own digest (SOS_TREE_DIGEST), so the checkout is not read twice
# over the Windows file system; without it the tree is read here: the index blob of every unchanged tracked file and the
# SHA-256 of every changed or new one, deleted files left out.
tc_tree_digest() {
    local given=${SOS_TREE_DIGEST:-}
    if [[ $given =~ ^[0-9a-f]{64}$ ]]; then printf 'host:%s' "$given"; return 0; fi
    command -v git >/dev/null || return 1
    local work path status=0
    work=$(mktemp -d "${TMPDIR:-/tmp}/sos-tc-XXXXXX") || return 1
    {
        git -C "$root" -c core.quotepath=off ls-files -s | awk -F'\t' '{ split($1, a, " "); print $2 "\tg:" a[2] }' >"$work/tracked" &&
        git -C "$root" -c core.quotepath=off ls-files -d | LC_ALL=C sort >"$work/deleted" &&
        git -C "$root" -c core.quotepath=off ls-files -m -o --exclude-standard | LC_ALL=C sort -u >"$work/changed"
    } 2>/dev/null || status=1
    if ((!status)); then
        : >"$work/content"
        while IFS= read -r path; do
            [[ -f $root/$path ]] && printf '%s\ts:%s\n' "$path" "$(tc_sha <"$root/$path")" >>"$work/content"
        done <"$work/changed"
        cat "$work/changed" "$work/deleted" >"$work/skip"
        awk -F'\t' 'NR == FNR { skip[$0] = 1; next } !($1 in skip)' "$work/skip" "$work/tracked" >"$work/kept"
        cat "$work/kept" "$work/content" | LC_ALL=C sort | tc_sha >"$work/digest"
        printf 'local:%s' "$(cat "$work/digest")"
    fi
    case $work in "${TMPDIR:-/tmp}"/sos-tc-?*) rm -rf -- "$work" ;; esac
    return "$status"
}

# What a result depends on besides the tree: toolchain, libraries, the processor, fetched dependencies, the FFmpeg and product
# builds the suites link, the build configuration and the SOS_* settings (runner controls left out).
tc_state_digest() {
    local tool dir listing=''
    (
        set +e +o pipefail
        echo "config=${config:-}"
        uname -srm
        for tool in "$CC" "$CXX" cmake ninja python3 pwsh javac git; do
            command -v "$tool" >/dev/null && echo "$tool=$("$tool" --version 2>&1 | head -n 1)" || echo "$tool=absent"
        done
        echo "report_node=${report_node:-absent}"
        ldd --version 2>&1 | head -n 1
        pkg-config --modversion sdl3 openssl zlib 2>&1 | tr '\n' ' '
        echo
        grep -m1 '^model name' /proc/cpuinfo 2>/dev/null
        grep -m1 '^flags' /proc/cpuinfo 2>/dev/null | tc_sha
        for dir in third_party/trg-launcher third_party/LibAtrac9 gpu/third_party/imgui gpu/third_party/magic_enum gpu/third_party/miniz gpu/third_party/xbyak; do
            if [[ -d $root/$dir ]]; then
                listing=$(cd "$root/$dir" && find . -type f -printf '%s\n' | awk '{ n++; s += $1 } END { print n + 0, s + 0 }')
                echo "$dir|$listing|$(cat "$root/$dir/.sos_commit" 2>/dev/null | tc_sha)"
            else echo "$dir|absent"; fi
        done
        [[ -z ${ff_prefix:-} || ! -d $ff_prefix/lib ]] || (cd "$ff_prefix/lib" && find . -maxdepth 1 -name 'lib*' -printf '%f %s %T@\n' | LC_ALL=C sort)
        if [[ -n ${build_dir:-} && -d $build_dir ]]; then
            find "$build_dir/bin" "$build_dir/launcher" -maxdepth 1 \( -name 'sons_of_sparta' -o -name '*.a' \) -printf '%f %s %T@\n' 2>/dev/null | LC_ALL=C sort
        fi
        echo "android=${ANDROID_HOME:-}|${ANDROID_SDK_ROOT:-}|${ANDROID_NDK_HOME:-}|${JAVA_HOME:-}|${ANDROID_SERIAL:-}"
        env | grep -E '^SOS_' | grep -vE '^SOS_(TEST_(SESSION|CACHE|CACHE_MODE|CACHE_MAX_MB|HISTORY|JOBS|PROGRESS)|RUN_OWNER|VALIDATION_[A-Z_]*|PROGRESS|COMPILE_SLOTS|GPU_PRODUCTION_CURRENT|TREE_DIGEST)=' | LC_ALL=C sort
        true
    ) 2>/dev/null | tc_sha
}

tc_key() { tc_text_sha "$tc_schema|$1|$tc_tree|$tc_state"; }

tc_record_path() { printf '%s/records/%s/%s.rec' "$tc_root" "$1" "${2:0:24}"; }

tc_body_field() { printf '%s\n' "$1" | sed -n "s/^$2=//p" | head -n 1; }

# A record is key=value lines closed by a check line over all of them; a damaged one is a miss and is removed.
tc_read_record() {
    local file=$1 body check
    tc_rec_key='' tc_rec_session='' tc_rec_created='' tc_rec_text='' tc_rec_ms=0
    [[ -f $file ]] || return 1
    body=$(grep -av '^check=' "$file" 2>/dev/null) || true
    check=$(sed -n 's/^check=//p' "$file" 2>/dev/null | head -n 1)
    if [[ -z $check || $check != "$(tc_text_sha "$body")" ]]; then rm -f -- "$file"; return 1; fi
    if [[ $(tc_body_field "$body" schema) != "$tc_schema" || (-n ${2:-} && $(tc_body_field "$body" suite) != "$2") ]]; then rm -f -- "$file"; return 1; fi
    tc_rec_key=$(printf '%s\n' "$body" | sed -n 's/^key=//p' | head -n 1)
    tc_rec_session=$(printf '%s\n' "$body" | sed -n 's/^session=//p' | head -n 1)
    tc_rec_created=$(printf '%s\n' "$body" | sed -n 's/^created=//p' | head -n 1)
    tc_rec_text=$(printf '%s\n' "$body" | sed -n 's/^createdText=//p' | head -n 1)
    tc_rec_ms=$(printf '%s\n' "$body" | sed -n 's/^ms=//p' | head -n 1)
    [[ $tc_rec_ms =~ ^[0-9]+$ ]] || tc_rec_ms=0
    return 0
}

# Written beside the record and renamed over it: a reader never sees half a record, and two writers leave one whole record.
tc_write_record() {
    local name=$1 key=$2 ms=$3 file dir body temp
    file=$(tc_record_path "$name" "$key")
    dir=${file%/*}
    mkdir -p -- "$dir" 2>/dev/null || return 1
    body=$(printf 'schema=%s\nsuite=%s\nkey=%s\nsession=%s\ncreated=%s\ncreatedText=%s\nms=%s' \
        "$tc_schema" "$name" "$key" "$tc_session" "$(date +%s)" "$(date -u '+%Y-%m-%d %H:%M UTC')" "$ms")
    temp=$(mktemp "$dir/.tmp-XXXXXX") || return 1
    printf '%s\ncheck=%s\n' "$body" "$(tc_text_sha "$body")" >"$temp" && mv -f -- "$temp" "$file" || { rm -f -- "$temp"; return 1; }
    tc_prune "$dir"
}

# The newest few records of a suite stay, so alternating checkouts do not erase each other; one pruner at a time per folder.
tc_prune() {
    local dir=$1 lock=$1/.prune.lock count=0 file
    mkdir -- "$lock" 2>/dev/null || { [[ -z $(find "$lock" -maxdepth 0 -mmin +2 2>/dev/null) ]] || rmdir -- "$lock" 2>/dev/null; return 0; }
    while IFS= read -r file; do
        count=$((count + 1))
        ((count <= 4)) || rm -f -- "$file"
    done < <(ls -1t "$dir"/*.rec 2>/dev/null)
    rmdir -- "$lock" 2>/dev/null || true
}

# Why a suite is run instead of reused ('' when it may be reused), for the line that explains it.
tc_policy_why() {
    ((tc_enabled)) || { echo "$tc_why"; return 0; }
    if [[ $tc_timing_suites == *" $1 "* ]]; then echo 'timing-sensitive'; return 0; fi
}

# Serves a suite from the cache when allowed: prints its line, counts it and returns 0. A result of this validation run passes
# as run now; an earlier one is CACHED PASS naming when it was made.
tc_serve() {
    local name=$1 key file kind='' why
    tc_run_note=''
    ((tc_enabled)) || return 1
    key=$(tc_key "$name")
    file=$(tc_record_path "$name" "$key")
    tc_read_record "$file" "$name" || return 1
    [[ $tc_rec_key == "$key" && $tc_rec_session == *[![:space:]]* && $tc_rec_created =~ ^[0-9]+$ ]] || return 1
    if [[ $tc_rec_session == "$tc_session" ]]; then
        kind=session
    else
        [[ $tc_mode == use ]] || { tc_run_note=' (-Fresh: earlier results are ignored)'; return 1; }
        why=$(tc_policy_why "$name")
        if [[ -n $why ]]; then tc_run_note=" ($why: runs again)"; return 1; fi
        kind=cached
    fi
    if [[ $kind == session ]]; then
        tc_hits_session=$((tc_hits_session + 1))
        echo "  [pass] $name (already passed in this validation run)"
        printf 'LINUX-STEP|%s|ms=%s|reused=run\n' "$name" "$tc_rec_ms"
    else
        tc_hits_cached=$((tc_hits_cached + 1))
        tc_names_cached+=("$name")
        echo "  [cached] $name: CACHED PASS (passed in run $tc_rec_session at $tc_rec_text, ${tc_rec_ms} ms; the tree, toolchain and settings are unchanged)"
        printf 'LINUX-STEP|%s|ms=%s|cached=%s|ran=%s\n' "$name" 0 "${tc_rec_text// /_}" "$tc_rec_ms"
    fi
    return 0
}

# Keeps a suite that passed in full: not one that printed a [skip] or [data] line (a part that did not run is not evidence).
tc_store() {
    local name=$1 ms=$2 output=$3
    ((tc_enabled)) || return 0
    if [[ -f $output ]] && grep -aqE '^[[:space:]]*\[(skip|data)\]|: SKIPPED \(' "$output"; then return 0; fi
    tc_write_record "$name" "$(tc_key "$name")" "$ms" && tc_stored=$((tc_stored + 1)) || true
}

tc_report() {
    if ((tc_enabled)); then
        echo "==> Linux result cache ($tc_mode): $tc_hits_cached CACHED PASS (earlier evidence), $tc_hits_session reused from this run, $tc_stored stored now"
        local name
        for name in ${tc_names_cached[@]+"${tc_names_cached[@]}"}; do echo "  [cached] $name"; done
    else
        echo "==> Linux result cache: off (${tc_why:-disabled}); every selected suite ran"
    fi
}
