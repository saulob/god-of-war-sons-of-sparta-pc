// The "Performance:" lines (src/runtime_performance.c), the frame time figures they print (gpu/shim/dcp_performance.h),
// the list of guest blocks kept between sessions (src/guest_block_list.h) and where the port uses the three.
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "dcp_performance.h"
#include "guest_block_list.h"
#include "startup_phase.h"
#include "startup_profile.h"

// Before printf is redirected below.
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace {

std::string g_log;

int CapturePrintf(const char* format, ...) {
    char text[2048];
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    g_log += text;
    return length;
}

} // namespace

#define printf CapturePrintf
#include "runtime_performance.c"
#undef printf

#define SOS_STRING_(x) #x
#define SOS_STRING(x) SOS_STRING_(x)

#ifdef _WIN32
extern "C" FILE* sos_stderr_stream(void) { return stdout; }
#endif

namespace {

DcpGpuPerformance g_gpu{};
std::string g_timeline;
int g_device_samples = 0;

} // namespace

extern "C" {
void sos_cost_snapshot(SosCostSnapshot* out) {
    std::memset(out, 0, sizeof(*out));
    out->wall_ns = 1;
}
void guest_cpu_stats(GuestCpuStats* out) { *out = {}; }
void dcpgpu_performance(DcpGpuPerformance* out) { *out = g_gpu; }
size_t sos_startup_timeline(char* out, size_t size) {
    std::snprintf(out, size, "%s", g_timeline.c_str());
    return g_timeline.size();
}
}

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* label) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", label);
    }
}

std::string Source(const char* relative) {
    std::ifstream in(std::filesystem::path(SOS_STRING(SOS_SOURCE_DIR)) / relative, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    std::string text = out.str();
    std::erase(text, '\r');
    return text;
}

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
    size_t at = 0;
    for (const char* part : parts) {
        at = text.find(part, at);
        if (at == std::string::npos) return false;
        at += std::strlen(part);
    }
    return true;
}

bool Near(double value, double expected) { return value > expected - 0.01 && value < expected + 0.01; }

void TestFrameTimes() {
    using DcpPerformance::FrameTimes;
    Check(FrameTimes::Bucket(0) == 0 && FrameTimes::Bucket(99'999'999) == 399 && FrameTimes::Bucket(100'000'000) == 400 &&
              FrameTimes::Bucket(999'999'999) == 489 && FrameTimes::Bucket(1'000'000'000) == FrameTimes::kBuckets - 1 &&
              FrameTimes::Bucket(~0ull) == FrameTimes::kBuckets - 1,
          "every frame time has a bucket");

    static FrameTimes times;
    for (int i = 0; i < 95; ++i) times.Add(16'600'000);
    for (int i = 0; i < 5; ++i) times.Add(50'000'000);
    const auto window = times.Take();
    Check(window.frames == 100 && Near(window.mean_ms, 18.27) && Near(window.max_ms, 50.0), "the mean and the maximum are exact");
    Check(Near(window.median_ms, 16.625) && Near(window.p95_ms, 16.625) && Near(window.p99_ms, 50.0),
          "the percentiles are within a quarter of a millisecond");
    Check(window.refreshes == std::array<std::uint64_t, 5>{95, 0, 5, 0, 0}, "each frame counts by the refreshes it was shown for");
    const auto empty = times.Take();
    Check(empty.frames == 0 && empty.mean_ms == 0 && empty.max_ms == 0, "a reading starts the next window");
    times.Add(5'000'000'000);
    const auto stall = times.Take();
    Check(Near(stall.median_ms, 5000.0) && Near(stall.p99_ms, 5000.0), "a stall past the last step keeps its own length");
    Check(stall.refreshes == std::array<std::uint64_t, 5>{0, 0, 0, 0, 1}, "and counts with the longest frames");
}

void TestPresentedFrames() {
    DcpPerformance::g_frames.Take();
    for (int i = 0; i < 3; ++i) {
        DcpPerformance::OnPresent();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    const auto frames = DcpPerformance::g_frames.Take();
    Check(frames.frames == 2 && frames.median_ms >= 2.0, "a frame lasts from one present to the next");
    DcpPerformance::OnPause();
    DcpPerformance::OnPresent();
    Check(DcpPerformance::g_frames.Take().frames == 0, "the time the game was hidden is not a frame");
}

SosPerformanceSample Start() {
    SosPerformanceSample from{};
    from.main_cpu_ns = 1'000'000'000;
    from.process_cpu_ns = 2'000'000'000;
    from.cpu.translated_blocks = 100;
    from.gpu.draws = 1000;
    from.gpu.command_cpu_ns = 1'000'000'000;
    return from;
}

SosPerformanceSample End() {
    SosPerformanceSample to = Start();
    to.wall_ns = 30'000'000'000;
    to.main_cpu_ns += 12'000'000'000;
    to.process_cpu_ns += 36'000'000'000;
    to.resident_bytes = 2048ull << 20;
    to.resident_low = 2000ull << 20;
    to.resident_high = 2100ull << 20;
    to.cpu.translated_blocks += 50;
    to.cpu.translation_ns = 5'000'000;
    to.cpu.main_translation_ns = 2'000'000;
    to.gpu.frames = 600;
    to.gpu.mean_ms = 50.0;
    to.gpu.median_ms = 48.1;
    to.gpu.p95_ms = 60.0;
    to.gpu.p99_ms = 80.0;
    to.gpu.max_ms = 120.0;
    to.gpu.refreshes[1] = 60;
    to.gpu.refreshes[2] = 480;
    to.gpu.refreshes[3] = 48;
    to.gpu.refreshes[4] = 12;
    to.gpu.draws += 114000;
    to.gpu.dispatches = 1200;
    to.gpu.submissions = 600;
    to.gpu.passes = 6000;
    to.gpu.pass_ends[0] = 4800;
    to.gpu.pass_ends[6] = 1200;
    to.gpu.passes_reopened = 600;
    to.gpu.draws_joined = 1200;
    to.gpu.gpu_wait_ns = 18'000'000'000;
    to.gpu.frame_wait_ns = 15'000'000'000;
    to.gpu.drain_wait_ns = 12'000'000'000;
    to.gpu.idle_ns = 3'000'000'000;
    to.gpu.gpu_time_ns = 300'000'000;
    to.gpu.smaa_time_ns = 25'000'000;
    to.gpu.gpu_time_frames = 10;
    to.gpu.command_cpu_ns += 6'000'000'000;
    to.gpu.draw_cpu_ns = 9'000'000'000;
    to.gpu.recorder_cpu_ns = 3'000'000'000;
    to.gpu.device_memory = 980ull << 20;
    to.gpu.device_memory_free = 90ull << 20;
    to.gpu.device_memory_limit = 975ull << 20;
    to.gpu.images_evicted = 84;
    to.gpu.images_returned = 6;
    to.gpu.images_recreated = 3;
    return to;
}

void TestLine() {
    const SosPerformanceSample from = Start();
    SosPerformanceSample to = End();
    char line[1536];
    sos_performance_describe(&from, &to, "thermal none", line, sizeof(line));
    Check(std::string(line) ==
              "last 30 s: 20.0 FPS presented (600 frames), frame ms mean 50.0 median 48.1 p95 60.0 p99 80.0 max 120.0"
              ", shown for 1/2/3/4/more refreshes at 60 Hz: 0/10/80/8/2%"
              " | CPU ms per frame: game main thread 20.0, GPU command thread 10.0, draw recording 15.0, Vulkan recorder 5.0, all threads 60.0"
              " | waits ms per frame: GPU command thread 20.0 for draw recording, 5.0 for the game; for the GPU 30.0 (25.0 for the frame before)"
              " | GPU ms per frame: 30.0, SMAA 2.5 of it (10 frames measured)"
              " | per frame: 190.0 draws, 2.0 dispatches, 1.0 submissions, 10.0 render passes, 1.0 of them with the targets of the pass before,"
              " 2.0 draws kept a pass open (passes ended by other targets 8.0, buffer copies 2.0)"
              " | guest code translated: 50 blocks, 5 ms (main thread 2 ms)"
              " | memory: 2048 MiB resident (2000 to 2100), GPU 980 MiB held, 90 of it free, images evicted above 975 in use,"
              " 84 images evicted, 6 needed again, 3 recreated"
              " | thermal none",
          "the line gives what each frame of the window cost");
    if (g_failures) std::printf("    %s\n", line);

    to.main_cpu_ns = to.process_cpu_ns = -1;
    to.gpu.command_cpu_ns = to.gpu.draw_cpu_ns = to.gpu.recorder_cpu_ns = 0;
    to.gpu.gpu_time_frames = 0;
    to.resident_bytes = to.gpu.device_memory = 0;
    to.cpu = {};
    std::memset(to.gpu.pass_ends, 0, sizeof(to.gpu.pass_ends));
    sos_performance_describe(&from, &to, "", line, sizeof(line));
    Check(Has(line, "game main thread unavailable, GPU command thread unavailable, draw recording unavailable,"
                    " Vulkan recorder unavailable, all threads unavailable") &&
              Has(line, "GPU ms per frame: not measured") && Has(line, "resident unavailable") && !Has(line, "975") && !Has(line, "guest code translated") && !Has(line, "ended by"),
          "a figure the platform does not give is named unavailable or left out, never zero");

    SosPerformanceSample most = End();
    most.gpu.gpu_time_frames = 10;
    for (auto& ends : most.gpu.pass_ends) ends = 99'999;
    char longest[2048];
    sos_performance_describe(&from, &most, std::string(200, 'x').c_str(), longest, sizeof(longest));
    Check(std::strlen(longest) < 1900 && Has(longest, "other 166.7)") && std::string(longest).ends_with("xxx") &&
              InOrder(Source("android/native/dcp_android_log.c"), {"static char g_pending[2048];", "char text[sizeof(g_pending) + 64];"}),
          "a line with every figure reaches the log whole, on Android too");

    char cut[48];
    std::memset(cut, 'x', sizeof(cut));
    sos_performance_describe(&from, &to, "thermal none", cut, 40);
    Check(std::strlen(cut) == 39 && cut[40] == 'x', "a short buffer cuts the line and nothing else");
}

void DescribeDevice(char* out, size_t size) {
    if (!out) {
        ++g_device_samples;
        return;
    }
    std::snprintf(out, size, "thermal light");
}

int Lines(const char* mark) {
    int count = 0;
    for (size_t at = g_log.find(mark); at != std::string::npos; at = g_log.find(mark, at + 1)) ++count;
    return count;
}

void TestWindows() {
    runtime_performance_set_device(DescribeDevice);
    g_gpu.frames = 900;
    g_timeline = "GPU ready 1.1";
    runtime_performance_poll(1000, 0);
    for (std::uint64_t at = 1250; at <= 3000; at += 250) runtime_performance_poll(at, 0);
    Check(g_device_samples == 2, "the device's clocks are sampled once a second");
    runtime_performance_poll(1000 + SOS_PERFORMANCE_WINDOW_MS - 1, 0);
    Check(g_log.empty(), "nothing is logged before a window ends");
    std::uint64_t now = 1000 + SOS_PERFORMANCE_WINDOW_MS;
    runtime_performance_poll(now, 0);
    Check(Lines("Performance: last ") == 1 && Has(g_log, "(900 frames)") && Has(g_log, " | thermal light\n") &&
              Lines("Performance timeline: GPU ready 1.1\n") == 1,
          "a window logs one line with the platform's part, and the startup times so far");
    unsigned resident = 0, low = 0, high = 0;
    const size_t memory = g_log.find("memory: ");
    Check(memory != std::string::npos &&
              std::sscanf(g_log.c_str() + memory, "memory: %u MiB resident (%u to %u)", &resident, &low, &high) == 3 &&
              low > 0 && low <= resident && resident <= high,
          "resident memory comes with its lowest and highest reading of the window");
    runtime_performance_poll(now + 250, 0);
    Check(Lines("Performance: last ") == 1, "the next poll belongs to the next window");

    for (int i = 0; i < 9; ++i) runtime_performance_poll(now += SOS_PERFORMANCE_WINDOW_MS, 0);
    Check(Lines("Performance: last ") == 10 && Lines("Performance timeline: ") == 1, "unchanged startup times are not repeated each time");
    runtime_performance_poll(now += SOS_PERFORMANCE_WINDOW_MS, 0);
    Check(Lines("Performance timeline: ") == 2, "but come again, for a log that keeps only its end");
    g_timeline = "GPU ready 1.1; video 1 started 16.8";
    runtime_performance_poll(now += SOS_PERFORMANCE_WINDOW_MS, 0);
    Check(Lines("Performance timeline: ") == 3 && Has(g_log, "video 1 started 16.8\n"), "a new startup time is logged with the next window");

    g_gpu.frames = 0;
    runtime_performance_poll(now += SOS_PERFORMANCE_WINDOW_MS, 0);
    Check(Lines("Performance: last ") == 12, "a window without a presented frame logs nothing");

    g_gpu.frames = 300;
    runtime_performance_poll(now += 10000, 1);
    Check(Lines("Performance: last ") == 13, "a game that is hidden ends its window");
    runtime_performance_poll(now += 1000, 1);
    runtime_performance_poll(now += 2 * SOS_PERFORMANCE_WINDOW_MS, 1);
    runtime_performance_poll(now += 1000, 0);
    Check(Lines("Performance: last ") == 13, "nothing is logged for the time it is hidden");
    runtime_performance_poll(now += SOS_PERFORMANCE_SHORT_WINDOW_MS - 1, 1);
    Check(Lines("Performance: last ") == 13, "a few seconds between two pauses are no window");
    runtime_performance_poll(now += 1000, 0);
    runtime_performance_poll(now += SOS_PERFORMANCE_WINDOW_MS - 1, 0);
    Check(Lines("Performance: last ") == 13, "a window starts when the game is back");
    runtime_performance_poll(now += 1, 0);
    Check(Lines("Performance: last ") == 14, "and ends as any other");
}

void TestBlockList() {
    using namespace guest_blocks;
    constexpr uint64_t kCode = 0x4000000;
    const uint64_t identity = Identity("CUSA57767-1.01", kCode);
    const std::vector<uint32_t> blocks{0x481da70, 0x10, 0x2000, 7};
    std::vector<uint32_t> valid = blocks;
    valid[0] = 0x81da70;
    auto bytes = Encode(identity, valid);
    const auto decoded = Decode(bytes, identity, kCode);
    Check(decoded && *decoded == valid, "a kept list comes back in its order");
    Check(Identity("CUSA57767-1.00", kCode) != identity && Identity("CUSA57767-1.01", kCode + 1) != identity &&
              !Decode(bytes, Identity("CUSA57767-1.00", kCode), kCode),
          "the list of another game build is refused");
    Check(!Decode(Encode(identity, blocks), identity, kCode), "an address outside the game's code is refused");
    auto damaged = bytes;
    damaged.back() ^= 1;
    Check(!Decode(damaged, identity, kCode), "a changed byte is refused");
    damaged = bytes;
    damaged.pop_back();
    Check(!Decode(damaged, identity, kCode), "a cut file is refused");
    damaged = bytes;
    damaged.push_back(0);
    Check(!Decode(damaged, identity, kCode) && !Decode({}, identity, kCode), "a file with more than its list, or empty, is refused");
    damaged = bytes;
    damaged[7] = '0';
    Check(!Decode(damaged, identity, kCode), "another format version is refused");
    const std::vector<uint32_t> many(kMaxBlocks + 1, 1);
    Check(!Decode(Encode(identity, many), identity, kCode), "a list longer than the port writes is refused");
    const auto none = Decode(Encode(identity, {}), identity, kCode);
    Check(none && none->empty(), "an empty list is a list");

    const std::vector<uint32_t> kept{5, 3, 9}, recorded{3, 7, 7, 5, 1};
    Check(Merge(kept, recorded) == std::vector<uint32_t>({5, 3, 9, 7, 1}), "earlier sessions come first and nothing twice");
    std::vector<uint32_t> full(kMaxBlocks);
    for (uint32_t i = 0; i < full.size(); ++i) full[i] = i;
    Check(Merge(full, std::vector<uint32_t>{static_cast<uint32_t>(kMaxBlocks + 5)}).size() == kMaxBlocks, "the list never grows past its limit");
}

std::string Between(const std::string& text, const char* begin, const char* end) {
    const size_t from = text.find(begin);
    return from == std::string::npos ? "" : text.substr(from, text.find(end, from) - from);
}

void TestWiring() {
    const std::string fex = Source("src/guest_cpu_fex.cpp");
    const std::string syscall = Between(fex, "uint64_t HandleSyscall(", "QueryGuestExecutableRange(");
    Check(Has(syscall, "FindFunction(id)") && !Has(syscall, "lock"), "a guest call to a host function takes no lock");
    Check(InOrder(Between(fex, "uintptr_t guest_host_function(", "\n}\n"),
                  {"scoped_lock lock {g_functions_mutex}", "[id % kFunctionChunk] = {fn, name, veneer};",
                   "g_function_count.store(id + 1, std::memory_order_release);"}),
          "a host function is complete before a reader can find it");
    const std::string translate = Between(fex, "void* TranslateKeptBlocks(", "\n}\n");
    Check(InOrder(translate, {"g_halted.load(", "CompileRIP(", "guest_cpu_thread_exit();"}),
          "translation ahead of use ends with the game and gives its thread back");
    Check(InOrder(Between(fex, "bool WriteBlockFile(", "\n}\n"), {"\".tmp\"", "std::fclose(file) == 0", "std::rename("}),
          "the kept list is replaced whole");

    const std::string loader = Source("src/loader.c");
    Check(InOrder(loader, {"fail(\"entry is not executable\");", "guest_cpu_translate_ahead(", "sos_startup_phase(\"guest image mapped\");",
                           "sos_startup_phase(\"guest entry\")"}),
          "translation ahead of use starts on the finished image, before the game runs");

    const std::string boot = Source("android/native/game_boot.c");
    Check(InOrder(boot, {"log_process_memory(beats == 6 || beats % 60 == 0);", "guest_cpu_keep_translated(0);",
                         "runtime_performance_set_device(dcp_device_state_describe);", "run_loader(argc, argv);", "heartbeat_stop(&hb);",
                         "guest_cpu_keep_translated(1);"}),
          "Android walks the process memory rarely, and keeps the translated blocks during the game and at its end");

    Check(InOrder(Source("gpu/shadps4/core/libraries/videoout/driver.cpp"), {"presenter->Present(frame);", "DcpPerformance::OnPresent();"}),
          "a presented game frame is counted");
    Check(InOrder(Source("gpu/shadps4/core/libraries/videoout/driver.cpp"), {"if (DcpBackground::Paused()) {", "DcpPerformance::OnPause();"}),
          "a hidden game's frame time ends");
    Check(InOrder(Source("src/runtime_stall.c"), {"const int paused = dcpgpu_paused();", "sos_stall_update(&frames, now, flips, paused)",
                                                  "runtime_performance_poll(now, paused);"}),
          "the stall watch thread ends the windows, and no stall is reported while the game is hidden");
    Check(Has(Source("gpu/shadps4/core/libraries/avplayer/avplayer_source.cpp"), "dcpgpu_startup_video_ended(this);"),
          "the end of a video is a startup time");

    const std::string launcher = Source("android/app/src/main/java/io/github/sonsofspartapc/LauncherActivity.java");
    const std::string game = Source("android/app/src/main/java/io/github/sonsofspartapc/GameActivity.java");
    Check(Has(launcher, "playedAt = SystemClock.uptimeMillis();") && Has(launcher, ".putExtra(GameActivity.EXTRA_PLAYED_AT, playedAt)") &&
              InOrder(game, {"Os.setenv(\"SOS_STARTUP_PLAY\", Long.toString(playedAt), true);", "nativeGameBoot("}),
          "PLAY in the launcher reaches the game process before it starts");
    Check(InOrder(Between(Source("src/startup_phase.c"), "static double play_at = -1", "static double since_play_ms(void) { return play_at"),
                  {"getenv(PLAY_VARIABLE)", "at <= now_ms()"}),
          "outside Windows PLAY is read as a time of the same clock");

    Check(Has(Source("CMakeLists.txt"), "src/runtime_performance.c") && Has(Source("gpu/CMakeLists.txt"), "shim/dcp_performance.cpp") &&
              Has(Source("android/native/CMakeLists.txt"), "dcp_device_state.c") &&
              Has(Source("android/native/CMakeLists.txt"), "runtime_performance") &&
              Has(Source("android/native/gpu.cmake"), "dcp_performance.cpp"),
          "the desktop and Android builds compile the new sources");
}

} // namespace

int main() {
    TestFrameTimes();
    TestPresentedFrames();
    TestLine();
    TestWindows();
    TestBlockList();
    TestWiring();
    std::printf("performance tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
