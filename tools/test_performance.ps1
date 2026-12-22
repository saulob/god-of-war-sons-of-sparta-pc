# The performance lines of a session (tests/performance_tests.cpp): frame time figures, the 30 s windows, the list of
# guest blocks kept between sessions and where the port uses them, plus mutated copies that must fail. No window, GPU,
# launcher or game.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_host_test.ps1')

$frames = 'gpu/shim/dcp_performance.h'
$performance = 'src/runtime_performance.c'
$stall = 'src/runtime_stall.c'
$blocks = 'src/guest_block_list.h'
$fex = 'src/guest_cpu_fex.cpp'
$loader = 'src/loader.c'
$boot = 'android/native/game_boot.c'
$androidLog = 'android/native/dcp_android_log.c'
$driver = 'gpu/shadps4/core/libraries/videoout/driver.cpp'
$source = 'gpu/shadps4/core/libraries/avplayer/avplayer_source.cpp'
$launcherJava = 'android/app/src/main/java/io/github/sonsofspartapc/LauncherActivity.java'
$gameJava = 'android/app/src/main/java/io/github/sonsofspartapc/GameActivity.java'

$mutations = @(
    @{ Name = 'a reading keeps the frames of earlier windows'; File = $frames; Old = 'counts[i] = buckets[i].exchange(0, std::memory_order_relaxed);'; New = 'counts[i] = buckets[i].load(std::memory_order_relaxed);' },
    @{ Name = 'a percentile read one frame too late'; File = $frames; Old = 'std::ceil(part * static_cast<double>(out.frames))'; New = 'std::ceil(part * static_cast<double>(out.frames)) + 1' },
    @{ Name = 'the steps of long frames do not reach a second'; File = $frames; Old = '(ns - 100''000''000) / 10''000''000)'; New = '(ns - 100''000''000) / 20''000''000)' },
    @{ Name = 'the first present counts as a frame'; File = $frames; Old = 'if (previous != 0 && now > previous && now - previous < kAwayNs) {'; New = 'if (now > previous) {' },
    @{ Name = 'frames counted for one refresh too many'; File = $frames; Old = '1l, 5l) - 1)] += counts[i];'; New = '1l, 5l) % 5)] += counts[i];' },
    @{ Name = 'the time the game was hidden is a frame'; File = $frames; Old = '    g_last_present.store(0, std::memory_order_relaxed);'; New = '' },
    @{ Name = 'an unknown CPU time printed as zero'; File = $performance; Old = 'if (from < 0 || to <= 0 || to < from) add(line, "%s unavailable", name);'; New = 'if (from < 0 || to <= 0 || to < from) add(line, "%s 0.0", name);' },
    @{ Name = 'totals printed instead of per-frame figures'; File = $performance; Old = '(double)(b->draws - a->draws) / frames'; New = '(double)(b->draws - a->draws)' },
    @{ Name = 'the line written past a short buffer'; File = $performance; Old = '    if (line->used + 1 >= line->size) return;'; New = "    if (line->used + 1 >= 48) return;`n    line->size = 48;" },
    @{ Name = 'a line for a window without frames'; File = $performance; Old = 'if (now.gpu.frames) {'; New = 'if (1) {' },
    @{ Name = 'a hidden game keeps its window'; File = $performance; Old = 'if (length_ms < SOS_PERFORMANCE_WINDOW_MS && !paused) return;'; New = 'if (length_ms < SOS_PERFORMANCE_WINDOW_MS) return;' },
    @{ Name = 'a window starts while the game is hidden'; File = $performance; Old = '        if (paused) return;'; New = '' },
    @{ Name = 'a few seconds between two pauses logged'; File = $performance; Old = 'if (length_ms < SOS_PERFORMANCE_SHORT_WINDOW_MS) return;'; New = '' },
    @{ Name = 'the clocks sampled at every poll'; File = $performance; Old = 'if (now_ms - sampled_ms >= SOS_PERFORMANCE_SAMPLE_MS) {'; New = 'if (1) {' },
    @{ Name = 'GPU time given without a measured frame'; File = $performance; Old = 'if (measured)'; New = 'if (1)' },
    @{ Name = 'a stall reported while the game is hidden'; File = $stall; Old = 'sos_stall_update(&frames, now, flips, paused)'; New = 'sos_stall_update(&frames, now, flips, 0)' },
    @{ Name = 'the startup times logged once only'; File = $performance; Old = ' || lines % TIMELINE_EVERY_LINES == 0'; New = '' },
    @{ Name = 'the list of another build accepted'; File = $blocks; Old = ' || header.identity != identity) return std::nullopt;'; New = ') return std::nullopt;' },
    @{ Name = 'a damaged list accepted'; File = $blocks; Old = 'if (Checksum(blocks) != header.checksum) return std::nullopt;'; New = '' },
    @{ Name = 'addresses outside the code accepted'; File = $blocks; Old = 'return block >= code_size;'; New = 'return block > 0xfffffffeu;' },
    @{ Name = 'an overlong list accepted'; File = $blocks; Old = 'header.count > kMaxBlocks || '; New = '' },
    @{ Name = 'a block kept twice'; File = $blocks; Old = 'if (seen.insert(block).second) out.push_back(block);'; New = 'out.push_back(block);' },
    @{ Name = 'every guest to host call takes the table lock again'; File = $fex; Old = '    const HostFunction* const f = FindFunction(id);'; New = "    std::scoped_lock lock {g_functions_mutex};`n    const HostFunction* const f = FindFunction(id);" },
    @{ Name = 'a host function published before it is complete'; File = $fex; Old = "  chunk.load(std::memory_order_relaxed)[id % kFunctionChunk] = {fn, name, veneer};`n  g_function_count.store(id + 1, std::memory_order_release);"; New = "  g_function_count.store(id + 1, std::memory_order_release);`n  chunk.load(std::memory_order_relaxed)[id % kFunctionChunk] = {fn, name, veneer};" },
    @{ Name = 'translation ahead of use outlives the game'; File = $fex; Old = '    if (g_halted.load(std::memory_order_acquire)) break;'; New = '' },
    @{ Name = 'translation ahead of use not started'; File = $loader; Old = '    guest_cpu_translate_ahead(blocks_file,'; New = '    (void)(blocks_file,' },
    @{ Name = 'the process memory walked every 30 seconds again'; File = $boot; Old = 'log_process_memory(beats == 6 || beats % 60 == 0);'; New = 'log_process_memory(1);' },
    @{ Name = 'the translated blocks of a finished session lost'; File = $boot; Old = '    guest_cpu_keep_translated(1);'; New = '' },
    @{ Name = 'the Android log cuts long lines'; File = $androidLog; Old = 'char text[sizeof(g_pending) + 64];'; New = 'char text[1200];' },
    @{ Name = 'presented frames not counted'; File = $driver; Old = '        DcpPerformance::OnPresent();'; New = '' },
    @{ Name = 'the end of a video not logged'; File = $source; Old = '    dcpgpu_startup_video_ended(this);'; New = '' },
    @{ Name = 'PLAY does not reach the game screen'; File = $launcherJava; Old = '.putExtra(GameActivity.EXTRA_PLAYED_AT, playedAt)'; New = '' }
)
$code = Invoke-HostMutationTest -Name 'performance' -Root $root -Test 'tests/performance_tests.cpp' -IncludeDirs @('src') `
    -Copy @($frames, $performance, 'src/runtime_performance.h', $blocks, 'src/guest_cpu.h', 'src/dcpgpu.h', 'src/startup_phase.h',
        'src/startup_phase.c', 'src/startup_profile.h', $fex, $loader, $stall, $boot, $androidLog, $driver, $source, $launcherJava, $gameJava,
        'CMakeLists.txt', 'gpu/CMakeLists.txt', 'android/native/CMakeLists.txt', 'android/native/gpu.cmake') -Mutations $mutations
exit $code
