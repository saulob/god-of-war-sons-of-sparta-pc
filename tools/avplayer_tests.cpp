// libSceAvPlayer through its import table, as the game calls it: handles, callbacks, the /app0 path mapping, worker
// shutdown and, when AVPLAYER_TEST_MEDIA names a small generated clip, demux, decode, seek and end of file.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#include <windows.h>
#include <tlhelp32.h>
#define SEPARATOR "\\"
#else
#include <filesystem>
#include <fstream>
#define SEPARATOR "/"
#endif

#include "core/libraries/avplayer/avplayer.h"
#include "core/libraries/avplayer/avplayer_error.h"
#include "core/libraries/avplayer/avplayer_file_streamer.h"
#include "core/libraries/avplayer/avplayer_stats.h"
#include "core/libraries/avplayer/avplayer_tuning.h"
#include "core/libraries/videodec/video_utils.h"
#include "core/libraries/libs.h"
#include "core/memory.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libswscale/swscale.h>
}

using namespace Libraries::AvPlayer;
using namespace std::chrono_literals;

static std::map<std::string, u64> g_symbols;
static int g_symbol_count;
static std::atomic<int> g_attached_workers, g_detached_workers;
static std::string g_media_dir;
static std::mutex g_paths_mutex;
static std::vector<std::string> g_translated;

namespace Core::Loader {
void SymbolsResolver::AddSymbol(const char* nid, const char*, const char*, SymbolType, u64 address) {
    g_symbols[nid] = address;
    ++g_symbol_count;
}
} // namespace Core::Loader

// PrepareVideoFrame calls this on the video decoder thread once a frame is in its guest buffer, before it is queued:
// the decode-ahead tests count decoded frames here and can hold the decoder back from a given frame on.
static std::atomic<int> g_decoded{0};
static std::mutex g_gate_mutex;
static std::condition_variable g_gate_cv;
static int g_gate_from = INT32_MAX;
static std::atomic<int> g_gate_blocked{0};
static std::atomic<VAddr> g_held_buffer{0};
static std::atomic<int> g_held_buffer_writes{0};

void Core::MemoryManager::InvalidateMemory(VAddr address, u64) {
    const int decoded = ++g_decoded;
    if (address == g_held_buffer) {
        ++g_held_buffer_writes;
    }
    std::unique_lock lock(g_gate_mutex);
    if (decoded >= g_gate_from) {
        ++g_gate_blocked;
        g_gate_cv.wait(lock, [decoded] { return decoded < g_gate_from; });
        --g_gate_blocked;
    }
}

static void gate_from(int decoded) {
    {
        std::lock_guard lock(g_gate_mutex);
        g_gate_from = decoded;
    }
    g_gate_cv.notify_all();
}

extern "C" FILE* sos_stderr_stream(void) {
#ifdef _WIN32
    return __acrt_iob_func(2);
#else
    return stderr;
#endif
}

static thread_local bool t_attached;

extern "C" void runtime_thread_attach_host(const char* name) {
    t_attached = true;
    if (name && std::strcmp(name, "AvPlayer") == 0) {
        ++g_attached_workers;
    }
}

extern "C" void runtime_thread_detach_host(void) {
    t_attached = false;
    ++g_detached_workers;
}

extern "C" void runtime_thread_host_counts(size_t* live, size_t* released, size_t* records) {
    *live = size_t(g_attached_workers.load() - g_detached_workers.load());
    *released = size_t(g_detached_workers.load());
    *records = 0;
}

extern "C" void guest_cpu_stats(GuestCpuStats* out) {
    *out = GuestCpuStats{7, 5, 0, 1, 0, 0, 0};
}

extern "C" void sos_thread_label_set(const char*) {}

static std::atomic<const void*> g_startup_source{nullptr}, g_startup_frame_source{nullptr};
static std::atomic<bool> g_startup_requested{false};
extern "C" void dcpgpu_startup_video_requested() { g_startup_requested = true; }
extern "C" void dcpgpu_startup_video_source(const void* source) {
    const void* none = nullptr;
    g_startup_source.compare_exchange_strong(none, source);
}
extern "C" void dcpgpu_startup_video_frame(const void* source) {
    const void* none = nullptr;
    g_startup_frame_source.compare_exchange_strong(none, source);
}
static std::atomic<int> g_videos_ended{0};
extern "C" void dcpgpu_startup_video_ended(const void*) { ++g_videos_ended; }

// Each call stands for one more guest frame the GPU thread prepared, unless a test freezes the count.
static std::atomic<bool> g_frames_frozen{false};
static std::atomic<std::uint64_t> g_frames_prepared{0};
extern "C" std::uint64_t dcpgpu_frames_prepared() {
    return g_frames_frozen ? g_frames_prepared.load() : ++g_frames_prepared;
}

extern "C" int runtime_file_translate(const char* guest, char* out, size_t size) {
    {
        std::lock_guard lock(g_paths_mutex);
        g_translated.emplace_back(guest);
    }
    static const char prefix[] = "/app0/";
    if (std::strncmp(guest, prefix, sizeof(prefix) - 1) != 0 || g_media_dir.empty()) {
        return -1;
    }
    std::snprintf(out, size, "%s" SEPARATOR "%s", g_media_dir.c_str(), guest + sizeof(prefix) - 1);
    return 0;
}

static int failures;
static void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? "ok  " : "fail", what);
    if (!ok) {
        ++failures;
    }
}

template <class... Args>
static void checkf(bool ok, const char* format, Args... args) {
    char what[256];
    std::snprintf(what, sizeof(what), format, args...);
    check(ok, what);
}

// Built with SOS_GUEST_TEST_TRANSLATED, the player must reach every game callback the way ARM64 hosts do, through
// guest_call_full (defined below): a callback entered any other way was called directly as host code.
#ifdef SOS_GUEST_TEST_TRANSLATED
static thread_local int t_guest_depth;
static thread_local int t_thread_guest_entries;
static std::atomic<int> g_guest_calls{0}, g_worker_guest_calls{0}, g_bad_guest_calls{0}, g_max_thread_guest_entries{0};
static const std::thread::id g_main_thread = std::this_thread::get_id();
static constexpr int kDirectGameCallExit = 3;
[[noreturn]] static void direct_game_call() {
    std::puts("  [fail] DIRECT GAME CALL: a game callback ran as host code, not through guest_call_full");
    std::fflush(stdout);
    std::_Exit(kDirectGameCallExit);
}
#define GAME_CALLBACK() (t_guest_depth > 0 ? void() : direct_game_call())
#else
#define GAME_CALLBACK() void()
#endif

// AvPlayer's workers name themselves "shadPS4:Av*"; the OS adds unrelated pool threads of its own.
static int thread_count() {
#ifndef _WIN32
    int count = 0;
    std::error_code ignored;
    for (const auto& task : std::filesystem::directory_iterator("/proc/self/task", ignored)) {
        std::string name;
        std::getline(std::ifstream(task.path() / "comm"), name);
        count += name.starts_with("shadPS4:Av");
    }
    return count;
#else
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{sizeof(entry)};
    int count = 0;
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != GetCurrentProcessId()) {
                continue;
            }
            const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID);
            PWSTR name = nullptr;
            if (thread && SUCCEEDED(GetThreadDescription(thread, &name)) && name && std::wcsncmp(name, L"shadPS4:Av", 10) == 0) {
                ++count;
            }
            if (name) {
                LocalFree(name);
            }
            if (thread) {
                CloseHandle(thread);
            }
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return count;
#endif
}

static bool wait_until(const std::function<bool()>& condition, std::chrono::milliseconds limit = 10s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > end) {
            return false;
        }
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

static bool threads_settle(int baseline) {
    const bool settled = wait_until([&] { return thread_count() <= baseline; }, 5s);
    if (!settled) {
        std::printf("    threads: %d, baseline %d\n", thread_count(), baseline);
    }
    return settled;
}

// Entry points, resolved by NID like the loader does.
template <class F>
static F api(const char* nid) {
    const auto it = g_symbols.find(nid);
    return it == g_symbols.end() ? nullptr : reinterpret_cast<F>(it->second);
}

using InitFn = AvPlayerHandle PS4_SYSV_ABI (*)(AvPlayerInitData*);
using InitExFn = s32 PS4_SYSV_ABI (*)(const AvPlayerInitDataEx*, AvPlayerHandle*);
using HandleFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle);
using HandleBoolFn = bool PS4_SYSV_ABI (*)(AvPlayerHandle);
using TimeFn = u64 PS4_SYSV_ABI (*)(AvPlayerHandle);
using SourceFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle, const char*);
using SourceExFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle, AvPlayerUriType, AvPlayerSourceDetails*);
using StreamFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle, u32);
using StreamInfoFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle, u32, AvPlayerStreamInfo*);
using VideoFn = bool PS4_SYSV_ABI (*)(AvPlayerHandle, AvPlayerFrameInfo*);
using VideoExFn = bool PS4_SYSV_ABI (*)(AvPlayerHandle, AvPlayerFrameInfoEx*);
using LoopFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle, bool);
using JumpFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle, u64);
using PostInitFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle, AvPlayerPostInitData*);
using SyncFn = s32 PS4_SYSV_ABI (*)(AvPlayerHandle, AvPlayerAvSyncMode);
using LogFn = s32 PS4_SYSV_ABI (*)(AvPlayerLogCallback, void*);

struct Api {
    InitFn init = api<InitFn>("aS66RI0gGgo");
    InitExFn init_ex = api<InitExFn>("o9eWRkSL+M4");
    PostInitFn post_init = api<PostInitFn>("HD1YKVU26-M");
    HandleFn close = api<HandleFn>("NkJwDzKmIlw");
    LogFn set_log = api<LogFn>("eBTreZ84JFY");
    SourceFn add_source = api<SourceFn>("KMcEa+rHsIo");
    SourceExFn add_source_ex = api<SourceExFn>("x8uvuFOPZhU");
    HandleFn start = api<HandleFn>("ET4Gr-Uu07s");
    HandleFn stop = api<HandleFn>("ZC17w3vB5Lo");
    HandleFn pause = api<HandleFn>("9y5v+fGN4Wk");
    HandleFn resume = api<HandleFn>("w5moABNwnRY");
    HandleBoolFn is_active = api<HandleBoolFn>("UbQoYawOsfY");
    TimeFn current_time = api<TimeFn>("wwM99gjFf1Y");
    HandleFn stream_count = api<HandleFn>("hdTyRzCXQeQ");
    StreamInfoFn stream_info = api<StreamInfoFn>("d8FcbzfAdQw");
    StreamFn enable_stream = api<StreamFn>("ODJK2sn9w4A");
    VideoFn video = api<VideoFn>("o3+RWnHViSg");
    VideoExFn video_ex = api<VideoExFn>("JdksQu8pNdQ");
    VideoFn audio = api<VideoFn>("Wnp1OVcrZgk");
    JumpFn jump = api<JumpFn>("XC9wM+xULz8");
    LoopFn looping = api<LoopFn>("OVths0xGfho");
    SyncFn sync_mode = api<SyncFn>("k-q+xOxdc3E");
};

// The game's allocator and file callbacks run guest code; here they are plain host functions.
static std::atomic<int> g_allocations;
static void* PS4_SYSV_ABI Alloc(void*, u32 align, u32 size) {
    GAME_CALLBACK();
    ++g_allocations;
#ifdef _WIN32
    return _aligned_malloc(size, align);
#else
    void* memory = nullptr;
    return posix_memalign(&memory, std::max<size_t>(align, sizeof(void*)), size) ? nullptr : memory;
#endif
}
static void PS4_SYSV_ABI Free(void*, void* memory) {
    GAME_CALLBACK();
#ifdef _WIN32
    _aligned_free(memory);
#else
    std::free(memory);
#endif
}
static std::atomic<int> g_textures, g_live_textures;
static void* PS4_SYSV_ABI AllocTexture(void* opaque, u32 align, u32 size) {
    GAME_CALLBACK();
    ++g_textures;
    ++g_live_textures;
    return Alloc(opaque, align, size);
}
static void PS4_SYSV_ABI FreeTexture(void* opaque, void* memory) {
    GAME_CALLBACK();
    --g_live_textures;
    Free(opaque, memory);
}

// The game's request wait: an expected event or warning code, a counter and a semaphore. The callback signals a
// matching code; a signal that arrives before the wait is kept in the counter.
struct GameWait {
    std::atomic<s32> expected{0};
    std::atomic<s32> counter{0};
    std::mutex mutex;
    std::condition_variable cv;
    int semaphore = 0;

    void arm(s32 code) {
        expected = code;
    }
    void signal(s32 code) {
        if (expected != code) {
            return;
        }
        expected = -1;
        if (counter.fetch_add(1) < 0) {
            std::lock_guard lock(mutex);
            ++semaphore;
            cv.notify_one();
        }
    }
    bool wait(std::chrono::milliseconds limit) {
        if (counter.fetch_sub(1) <= 0) {
            std::unique_lock lock(mutex);
            if (!cv.wait_for(lock, limit, [this] { return semaphore > 0; })) {
                counter.fetch_add(1);
                return false;
            }
            --semaphore;
        }
        expected = 0;
        return true;
    }
};

struct Player {
    Api* api = nullptr;
    AvPlayerHandle handle = nullptr;
    std::atomic<int> ready{0}, play{0}, stop{0}, pause{0}, warnings{0}, loop_warnings{0}, events{0};
    std::atomic<int> reentrant_errors{0};
    std::atomic<int> buffering{0};
    std::atomic<s32> last_state{0};
    // One-shot calls made from inside the next matching event, as a game handler would.
    std::atomic<bool> pause_resume_in_buffering{false}, stop_in_pause{false}, pause_in_stop{false};
    std::atomic<s32> nested_pause{1}, nested_resume{1}, nested_stop{1};
    std::atomic<bool> close_in_ready{false}, close_in_stop{false}, start_in_ready{true}, touch_every_event{false};
    std::atomic<s32> close_result{-1};
    std::atomic<s32> jump_warning{0};
    std::atomic<int> jump_count{0};
    GameWait wait;
    std::atomic<int> streams{-1};
    std::vector<AvPlayerStreamInfo> infos;
    std::mutex mutex;
};

static void PS4_SYSV_ABI OnEvent(void* opaque, AvPlayerEvents event, s32, void* data) {
    GAME_CALLBACK();
    auto* p = static_cast<Player*>(opaque);
    ++p->events;
    p->wait.signal(event == AvPlayerEvents::WarningId && data ? *static_cast<s32*>(data) : s32(event));
    if (p->touch_every_event) {
        AvPlayerStreamInfo info{};
        if (p->api->stream_info(p->handle, 0, &info) != ORBIS_OK) {
            ++p->reentrant_errors;
        }
    }
    if (event != AvPlayerEvents::WarningId) {
        p->last_state = s32(event);
    }
    switch (event) {
    case AvPlayerEvents::StateReady: {
        if (p->close_in_ready) {
            p->close_result = p->api->close(p->handle);
            ++p->ready;
            return;
        }
        const s32 count = p->api->stream_count(p->handle);
        std::lock_guard lock(p->mutex);
        p->infos.clear();
        for (s32 i = 0; i < count; ++i) {
            AvPlayerStreamInfo info{};
            if (p->api->stream_info(p->handle, u32(i), &info) == ORBIS_OK) {
                p->infos.push_back(info);
                p->api->enable_stream(p->handle, u32(i));
            }
        }
        p->streams = count;
        if (p->start_in_ready) {
            p->api->start(p->handle);
        }
        ++p->ready;
        break;
    }
    case AvPlayerEvents::StatePlay:
        ++p->play;
        break;
    case AvPlayerEvents::StateStop:
        if (p->close_in_stop) {
            p->close_result = p->api->close(p->handle);
        }
        if (p->pause_in_stop.exchange(false)) {
            p->nested_pause = p->api->pause(p->handle);
        }
        ++p->stop;
        break;
    case AvPlayerEvents::StatePause:
        ++p->pause;
        if (p->stop_in_pause.exchange(false)) {
            p->nested_stop = p->api->stop(p->handle);
        }
        break;
    case AvPlayerEvents::StateBuffering:
        ++p->buffering;
        if (p->pause_resume_in_buffering.exchange(false)) {
            p->nested_pause = p->api->pause(p->handle);
            p->nested_resume = p->api->resume(p->handle);
        }
        break;
    case AvPlayerEvents::WarningId:
        ++p->warnings;
        if (data && *static_cast<s32*>(data) == ORBIS_AVPLAYER_ERROR_WAR_LOOPING_BACK) {
            ++p->loop_warnings;
        }
        if (data && *static_cast<s32*>(data) == ORBIS_AVPLAYER_ERROR_WAR_JUMP_COMPLETE) {
            p->jump_warning = ORBIS_AVPLAYER_ERROR_WAR_JUMP_COMPLETE;
            ++p->jump_count;
        }
        break;
    default:
        break;
    }
}

static AvPlayerInitDataEx make_init(Player* p, bool event_callback = true) {
    AvPlayerInitDataEx data{};
    data.this_size = sizeof(data);
    data.memory_replacement = {p, &Alloc, &Free, &AllocTexture, &FreeTexture};
    data.event_replacement = {p, event_callback ? &OnEvent : nullptr};
    data.num_output_video_framebuffers = 6;
    data.auto_start = false;
    return data;
}

static AvPlayerHandle open_player(Api& a, Player& p) {
    p.api = &a;
    auto init = make_init(&p);
    AvPlayerHandle handle = nullptr;
    if (a.init_ex(&init, &handle) != ORBIS_OK) {
        return nullptr;
    }
    p.handle = handle;
    return handle;
}

static bool add_clip(Api& a, Player& p, const char* path = "/app0/tiny.mp4") {
    AvPlayerSourceDetails details{};
    details.uri = {path, u32(std::strlen(path))};
    details.source_type = AvPlayerSourceType::FileMp4;
    return a.add_source_ex(p.handle, AvPlayerUriType::Source, &details) == ORBIS_OK;
}

static void test_abi() {
    std::puts("structure layouts the game fills");
    check(sizeof(AvPlayerSourceDetails) == 0x80 && offsetof(AvPlayerSourceDetails, source_type) == 0x50,
          "source details: uri at 0, source type at 0x50");
    check(offsetof(AvPlayerInitDataEx, event_replacement) == 0x58 && offsetof(AvPlayerInitDataEx, default_language) == 0x68 &&
              offsetof(AvPlayerInitDataEx, debug_level) == 0x70 && offsetof(AvPlayerInitDataEx, num_output_video_framebuffers) == 0xa4 &&
              offsetof(AvPlayerInitDataEx, auto_start) == 0xa8,
          "init data: callbacks, language, debug level, buffer count and auto start offsets");
    check(offsetof(AvPlayerInitDataEx, file_replacement) == 0x30 && offsetof(AvPlayerInitDataEx, memory_replacement) == 0x08,
          "init data: allocator at 8, file replacement at 0x30");
    check(sizeof(AvPlayerStreamInfo) == 40 && offsetof(AvPlayerStreamInfo, duration) == 24 && offsetof(AvPlayerStreamInfo, start_time) == 32,
          "stream info is 40 bytes");
    check(sizeof(AvPlayerFrameInfoEx) == 104 && offsetof(AvPlayerFrameInfoEx, timestamp) == 16 && offsetof(AvPlayerFrameInfoEx, details) == 24,
          "extended frame info is 104 bytes");
    check(sizeof(AvPlayerFrameInfo) == 40 && offsetof(AvPlayerFrameInfo, details) == 24, "frame info is 40 bytes");
    check(offsetof(AvPlayerVideoEx, pitch) == 36 && offsetof(AvPlayerVideoEx, crop_bottom_offset) == 32,
          "extended video details: crop and pitch");
}

static void test_registry() {
    std::puts("import table");
    static const char* const imports[] = {"KMcEa+rHsIo", "x8uvuFOPZhU", "buMCiJftcfw", "NkJwDzKmIlw", "wwM99gjFf1Y", "ODJK2sn9w4A",
                                          "Wnp1OVcrZgk", "d8FcbzfAdQw", "JdksQu8pNdQ", "aS66RI0gGgo", "o9eWRkSL+M4", "UbQoYawOsfY",
                                          "XC9wM+xULz8", "9y5v+fGN4Wk", "HD1YKVU26-M", "w5moABNwnRY", "k-q+xOxdc3E", "eBTreZ84JFY",
                                          "OVths0xGfho", "av8Z++94rs0", "ET4Gr-Uu07s", "ZC17w3vB5Lo", "hdTyRzCXQeQ"};
    bool all = true;
    for (const char* nid : imports) {
        all = all && g_symbols.contains(nid) && g_symbols[nid] != 0;
    }
    check(all, "the 23 imports of the game are registered");
    check(size_t(g_symbol_count) == g_symbols.size(), "no NID is registered twice");
}

static void test_invalid_handles(Api& a) {
    std::puts("invalid handles");
    AvPlayerHandle bogus = reinterpret_cast<AvPlayerHandle>(uintptr_t(0x1234560));
    AvPlayerHandle none = nullptr;
    int wrong = 0;
    auto expect = [&](s32 result) { wrong += result != ORBIS_AVPLAYER_ERROR_INVALID_PARAMS; };
    AvPlayerStreamInfo info{};
    AvPlayerFrameInfo frame{};
    AvPlayerFrameInfoEx frame_ex{};
    AvPlayerPostInitData post{};
    for (AvPlayerHandle h : {none, bogus}) {
        expect(a.close(h));
        expect(a.add_source(h, "/app0/x.mp4"));
        expect(s32(a.current_time(h)));
        expect(a.start(h));
        expect(a.stop(h));
        expect(a.pause(h));
        expect(a.resume(h));
        expect(a.stream_count(h));
        expect(a.stream_info(h, 0, &info));
        expect(a.enable_stream(h, 0));
        expect(a.looping(h, true));
        expect(a.post_init(h, &post));
        expect(a.sync_mode(h, AvPlayerAvSyncMode::Default));
        wrong += a.is_active(h) || a.video(h, &frame) || a.video_ex(h, &frame_ex) || a.audio(h, &frame);
    }
    check(wrong == 0, "every call refuses a null or unknown handle");
    check(a.jump(none, 0) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS, "JumpToTime refuses a null handle");
    check(a.jump(bogus, 500) == ORBIS_OK, "JumpToTime accepts anything else, as the other ports do");

    Player p;
    AvPlayerHandle handle = open_player(a, p);
    check(handle != nullptr, "InitEx returns a handle");
    check(a.close(handle) == ORBIS_OK, "the first Close succeeds");
    check(a.close(handle) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS, "a second Close is an error");
    check(a.start(handle) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS && a.stream_count(handle) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS,
          "a closed handle is refused");
}

static void test_init(Api& a) {
    std::puts("Init and InitEx");
    check(a.init(nullptr) == nullptr, "Init without data returns no handle");
    AvPlayerInitData data{};
    check(a.init(&data) == nullptr, "Init without allocators returns no handle");
    Player p;
    data.memory_replacement = {&p, &Alloc, &Free, &Alloc, &Free};
    data.num_output_video_framebuffers = 4;
    AvPlayerHandle handle = a.init(&data);
    check(handle != nullptr, "Init returns a handle");
    check(a.close(handle) == ORBIS_OK, "the handle closes");
    AvPlayerHandle out = nullptr;
    check(a.init_ex(nullptr, &out) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS, "InitEx without data is refused");
    auto ex = make_init(&p);
    check(a.init_ex(&ex, nullptr) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS, "InitEx without a handle pointer is refused");
    ex.memory_replacement.allocate = nullptr;
    check(a.init_ex(&ex, &out) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS && out == nullptr, "InitEx without allocators is refused");
    p.api = &a;
    handle = open_player(a, p);
    AvPlayerPostInitData post{};
    check(a.post_init(handle, &post) == ORBIS_OK, "PostInit applies");
    check(a.sync_mode(handle, AvPlayerAvSyncMode::None) == ORBIS_OK, "SetAvSyncMode applies");
    check(a.start(handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "Start without a source fails");
    check(a.stop(handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "Stop before Start fails");
    check(a.stream_count(handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "no streams without a source");
    check(!a.is_active(handle) && a.current_time(handle) == 0, "an empty player is idle");
    check(a.close(handle) == ORBIS_OK, "an unused player closes");
}

static void test_log_callback(Api& a) {
    std::puts("SetLogCallback");
    AvPlayerLogCallback callback = nullptr;
    void* user = nullptr;
    GetLogCallback(callback, user);
    check(callback == nullptr && user == nullptr, "no callback before the first call");
    auto* fake = reinterpret_cast<AvPlayerLogCallback>(uintptr_t(0x1000));
    check(a.set_log(fake, reinterpret_cast<void*>(uintptr_t(0x2000))) == ORBIS_OK, "SetLogCallback succeeds");
    GetLogCallback(callback, user);
    check(callback == fake && user == reinterpret_cast<void*>(uintptr_t(0x2000)), "the callback and its user data are kept");
    check(a.set_log(nullptr, nullptr) == ORBIS_OK, "a null callback is accepted");
    GetLogCallback(callback, user);
    check(callback == nullptr && user == nullptr, "a null callback clears it");
}

static bool wait_ready(Player& p) {
    return wait_until([&] { return p.ready > 0; });
}

// Drains video and audio the way the game's player loop does until `frames` video frames arrived.
static int pump(Api& a, Player& p, int frames, u64* first_timestamp = nullptr, std::chrono::milliseconds limit = 15s) {
    int got = 0;
    const auto end = std::chrono::steady_clock::now() + limit;
    while (got < frames && std::chrono::steady_clock::now() < end) {
        AvPlayerFrameInfo audio{};
        a.audio(p.handle, &audio);
        AvPlayerFrameInfoEx frame{};
        if (a.video_ex(p.handle, &frame)) {
            if (got == 0 && first_timestamp) {
                *first_timestamp = frame.timestamp;
            }
            ++got;
        } else {
            std::this_thread::sleep_for(2ms);
        }
    }
    return got;
}

static void test_media(Api& a, int baseline) {
    std::puts("media: open through /app0, demux, decode");
    {
        Player p;
        open_player(a, p);
        check(!add_clip(a, p, "/elsewhere/tiny.mp4"), "a path outside /app0 does not open");
        check(a.close(p.handle) == ORBIS_OK, "the failed player closes");
    }
    {
        std::lock_guard lock(g_paths_mutex);
        check(!g_translated.empty() && g_translated.back() == "/elsewhere/tiny.mp4",
              "the guest path reaches the runtime mapper unchanged");
    }

    Player p;
    open_player(a, p);
    check(add_clip(a, p), "AddSourceEx opens /app0/tiny.mp4");
    check(!add_clip(a, p), "a second source is refused");
    {
        std::lock_guard lock(g_paths_mutex);
        check(g_translated.back() == "/app0/tiny.mp4", "the /app0 path is mapped by the runtime");
    }
    check(wait_ready(p), "the Ready event arrives");
    check(p.streams == 2, "two streams are found");
    {
        std::lock_guard lock(p.mutex);
        bool video = false, audio = false;
        for (const auto& info : p.infos) {
            if (info.type == AvPlayerStreamType::Video) {
                video = info.details.video.width == 128 && info.details.video.height == 96 && info.duration > 1000;
            } else if (info.type == AvPlayerStreamType::Audio) {
                audio = info.details.audio.sample_rate == 48000 && info.details.audio.channel_count >= 1;
            }
        }
        check(video, "the video stream reports 128x96 and its duration");
        check(audio, "the audio stream reports 48000 Hz");
    }
    check(wait_until([&] { return p.play > 0; }), "Start from the Ready callback reaches Play");
    check(g_attached_workers > 0, "the worker threads attached a guest thread record");
    check(a.is_active(p.handle), "the player is active");

    AvPlayerFrameInfoEx frame{};
    bool got = false;
    for (int i = 0; i < 6000 && !got; ++i) {
        AvPlayerFrameInfo audio{};
        a.audio(p.handle, &audio);
        got = a.video_ex(p.handle, &frame);
        if (!got) {
            std::this_thread::sleep_for(2ms);
        }
    }
    check(got, "GetVideoDataEx delivers a frame");
    check(g_startup_requested.load() && g_startup_source.load() != nullptr &&
              g_startup_frame_source.load() == g_startup_source.load(),
          "the startup milestones see the first source and its first frame");
    check(frame.p_data != nullptr && frame.details.video.width == 128 && frame.details.video.height == 96 &&
              frame.details.video.pitch == 128 && frame.details.video.luma_bit_depth == 8,
          "the frame is 128x96 NV12 with its pitch and bit depth");
    check(frame.timestamp < 500, "the first frame is at the start of the clip");
    {
        const auto* luma = static_cast<const u8*>(frame.p_data);
        const auto* chroma = luma + 128 * 96;
        bool luma_varies = false, chroma_varies = false;
        for (int i = 1; i < 128 * 96; ++i) {
            luma_varies |= luma[i] != luma[0];
        }
        for (int i = 1; i < 128 * 48; ++i) {
            chroma_varies |= chroma[i] != chroma[0];
        }
        check(luma_varies && chroma_varies, "the returned NV12 buffer holds picture data, not a flat black frame");
    }
    u64 first = 0;
    check(pump(a, p, 5, &first) == 5, "more frames follow");
    AvPlayerFrameInfo legacy{};
    bool legacy_ok = false;
    for (int i = 0; i < 3000 && !legacy_ok; ++i) {
        AvPlayerFrameInfo audio{};
        a.audio(p.handle, &audio);
        legacy_ok = a.video(p.handle, &legacy);
        std::this_thread::sleep_for(2ms);
    }
    check(legacy_ok && legacy.p_data != nullptr && legacy.details.video.width == 128, "GetVideoData delivers a frame");

    AvPlayerFrameInfo audio{};
    bool audio_ok = false;
    for (int i = 0; i < 3000 && !audio_ok; ++i) {
        audio_ok = a.audio(p.handle, &audio);
        std::this_thread::sleep_for(2ms);
    }
    check(audio_ok && audio.p_data != nullptr && audio.details.audio.sample_rate == 48000 && audio.details.audio.size > 0,
          "GetAudioData delivers PCM");

    const u64 before = a.current_time(p.handle);
    pump(a, p, 4);
    check(a.current_time(p.handle) > before, "CurrentTime follows the media timeline");

    std::puts("media: pause, resume, jump, stop, restart");
    check(a.pause(p.handle) == ORBIS_OK, "Pause succeeds");
    check(wait_until([&] { return p.pause > 0; }, 3s), "the Pause event arrives");
    const u64 paused_at = a.current_time(p.handle);
    std::this_thread::sleep_for(150ms);
    AvPlayerFrameInfoEx none{};
    check(!a.video_ex(p.handle, &none) && a.current_time(p.handle) == paused_at, "no frames and no time while paused");
    check(a.resume(p.handle) == ORBIS_OK, "Resume succeeds");
    check(pump(a, p, 2) == 2, "frames follow a Resume");

    {
        const int events = p.events, allocations = g_allocations;
        const u64 time_before = a.current_time(p.handle);
        check(a.jump(p.handle, 0) == ORBIS_OK && a.jump(p.handle, 1000) == ORBIS_OK, "JumpToTime while playing succeeds");
        std::this_thread::sleep_for(150ms);
        check(wait_until([&] { return p.jump_count == 2; }, 3s), "each JumpToTime sends one jump-complete warning");
        std::this_thread::sleep_for(100ms);
        check(p.events == events + 2 && p.jump_count == 2, "the jump-complete warnings are the only events JumpToTime causes");
        check(g_allocations == allocations, "JumpToTime allocates no buffers");
        check(a.current_time(p.handle) >= time_before && a.is_active(p.handle), "JumpToTime leaves the playback running");
        check(pump(a, p, 2) == 2, "frames follow JumpToTime");

        check(a.pause(p.handle) == ORBIS_OK, "Pause succeeds before a jump");
        const int paused_events = p.events;
        const int plays = p.play;
        check(a.jump(p.handle, 500) == ORBIS_OK, "JumpToTime while paused succeeds");
        check(p.jump_count == 3 && p.events == paused_events + 2 && p.play == plays + 1,
              "JumpToTime while paused sends one warning and resumes the player");
        check(g_allocations == allocations, "JumpToTime while paused allocates nothing");
        check(pump(a, p, 2) == 2, "frames follow JumpToTime while paused");
        check(a.resume(p.handle) == ORBIS_OK, "the game's Resume after the jump succeeds");
        check(a.resume(p.handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "a further Resume on a playing player is still refused");
        check(a.pause(p.handle) == ORBIS_OK && a.resume(p.handle) == ORBIS_OK && pump(a, p, 2) == 2,
              "an ordinary Pause and Resume still work");
    }

    check(a.stop(p.handle) == ORBIS_OK, "Stop succeeds");
    check(a.stop(p.handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "a second Stop fails");
    check(a.start(p.handle) == ORBIS_OK, "Start after Stop restarts the pipeline");
    check(pump(a, p, 3, &first) == 3 && first < 500, "the restarted player begins at the start of the clip");

    std::puts("media: end of file");
    const int stops = p.stop;
    int delivered = 3;
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (a.is_active(p.handle) && std::chrono::steady_clock::now() < end) {
        AvPlayerFrameInfo drained{};
        AvPlayerFrameInfoEx drained_video{};
        a.audio(p.handle, &drained);
        delivered += a.video_ex(p.handle, &drained_video);
        std::this_thread::sleep_for(2ms);
    }
    check(!a.is_active(p.handle), "the player goes inactive at the end of the clip");
    check(delivered == 30, "all 30 frames of the clip are delivered, including the ones the decoder holds back");
    check(wait_until([&] { return p.stop > stops; }, 5s), "the Stop event arrives after the last frame");
    check(a.pause(p.handle) == ORBIS_OK, "Pause at the end of the file succeeds");
    check(a.resume(p.handle) == ORBIS_OK, "Resume at the end of the file succeeds");
    check(a.stop(p.handle) == ORBIS_OK, "Stop at the end of the file succeeds");
    std::this_thread::sleep_for(100ms);
    check(p.stop == stops + 1, "Stop after the end of the file sends no second Stop event");
    check(a.stop(p.handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "a repeated Stop fails without side effects");
    check(a.start(p.handle) == ORBIS_OK, "Start after the end of the file restarts the pipeline");
    check(pump(a, p, 3, &first) == 3 && first < 500, "the player plays again from the start after the end of the file");
    check(a.close(p.handle) == ORBIS_OK, "Close after the end of the file succeeds");
    check(threads_settle(baseline), "no worker thread survives Close");
}

// Frames stay available after the end of the file is reached, and nothing stops the player until they are consumed.
static void test_eof_lifecycle(Api& a, int baseline) {
    std::puts("media: end of file with queued frames");
    Player p;
    open_player(a, p);
    check(add_clip(a, p), "AddSourceEx opens the clip");
    check(wait_until([&] { return p.play > 0; }), "the player reaches Play");
    std::this_thread::sleep_for(3s);
    check(a.is_active(p.handle), "the player stays active while frames wait to be consumed");
    check(p.stop == 0, "no Stop event arrives before the frames are consumed");
    check(a.pause(p.handle) == ORBIS_OK, "Pause with frames queued succeeds");
    check(a.resume(p.handle) == ORBIS_OK, "Resume succeeds");
    int delivered = 0;
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (a.is_active(p.handle) && std::chrono::steady_clock::now() < end) {
        AvPlayerFrameInfo audio{};
        AvPlayerFrameInfoEx video{};
        a.audio(p.handle, &audio);
        delivered += a.video_ex(p.handle, &video);
        std::this_thread::sleep_for(2ms);
    }
    check(delivered == 30, "all 30 frames are delivered once consumption starts");
    check(wait_until([&] { return p.stop == 1; }, 5s), "exactly one Stop event follows the last frame");
    int pauses_failed = 0;
    for (int i = 0; i < 50; ++i) {
        pauses_failed += a.pause(p.handle) != ORBIS_OK;
    }
    check(pauses_failed == 0, "Pause repeated at the end of the file never fails");
    check(a.close(p.handle) == ORBIS_OK, "Close succeeds");
    check(threads_settle(baseline), "no worker thread survives the end-of-file test");

    int refused = 0;
    for (int round = 0; round < 4; ++round) {
        Player q;
        open_player(a, q);
        add_clip(a, q);
        wait_until([&] { return q.play > 0; });
        const auto limit = std::chrono::steady_clock::now() + 20s;
        while (a.is_active(q.handle) && std::chrono::steady_clock::now() < limit) {
            refused += a.pause(q.handle) != ORBIS_OK;
            refused += a.resume(q.handle) != ORBIS_OK;
            AvPlayerFrameInfo audio{};
            AvPlayerFrameInfoEx video{};
            a.audio(q.handle, &audio);
            a.video_ex(q.handle, &video);
            std::this_thread::sleep_for(1ms);
        }
        a.close(q.handle);
    }
    check(refused == 0, "Pause and Resume racing the end of the file are never refused");
    check(threads_settle(baseline), "no worker thread survives the Pause race");
}

// The game's own sequence: Pause, wait for the Pause event, JumpToTime, wait for the jump-complete warning, then Resume.
static void test_jump_complete(Api& a, int baseline) {
    std::puts("media: Pause, JumpToTime, jump-complete, Resume");
    Player p;
    open_player(a, p);
    add_clip(a, p);
    check(wait_until([&] { return p.play > 0; }), "the player reaches Play");
    check(pump(a, p, 3) == 3, "frames are delivered");
    p.wait.arm(s32(AvPlayerEvents::StatePause));
    check(a.pause(p.handle) == ORBIS_OK, "Pause succeeds");
    check(p.wait.wait(3s), "the Pause event completes the game's wait");

    const int allocations = g_allocations;
    const int threads = thread_count();
    const int plays = p.play;
    p.wait.arm(ORBIS_AVPLAYER_ERROR_WAR_JUMP_COMPLETE);
    check(a.jump(p.handle, 0) == ORBIS_OK, "JumpToTime succeeds");
    check(p.jump_count == 1, "the warning is delivered before JumpToTime returns");
    check(p.wait.wait(3s), "completion before the wait: the wait does not block");
    check(p.play == plays + 1, "the paused player was resumed once");
    check(pump(a, p, 3) == 3, "frames are delivered after the jump");
    check(a.resume(p.handle) == ORBIS_OK, "the game's Resume after the jump succeeds");
    std::this_thread::sleep_for(200ms);
    check(p.jump_count == 1 && p.play == plays + 1, "the warning arrives exactly once and Resume sends no second Play");
    check(g_allocations == allocations && thread_count() == threads, "no buffer is allocated and no worker is restarted");
    check(pump(a, p, 5) == 5, "frames keep arriving after the Resume");

    check(a.pause(p.handle) == ORBIS_OK, "Pause succeeds again");
    p.wait.arm(ORBIS_AVPLAYER_ERROR_WAR_JUMP_COMPLETE);
    std::atomic<bool> waiting{false}, completed{false};
    std::thread waiter([&] {
        waiting = true;
        completed = p.wait.wait(5s);
    });
    wait_until([&] { return waiting.load(); });
    std::this_thread::sleep_for(150ms);
    check(!completed, "the wait blocks until the warning arrives");
    check(a.jump(p.handle, 0) == ORBIS_OK, "JumpToTime succeeds with a waiter already blocked");
    waiter.join();
    check(completed, "wait before completion: the warning wakes the waiter");
    check(p.jump_count == 2, "a second jump sends exactly one more warning");
    check(pump(a, p, 3) == 3 && a.resume(p.handle) == ORBIS_OK, "the second jump also leaves a running player");

    p.wait.arm(ORBIS_AVPLAYER_ERROR_WAR_JUMP_COMPLETE);
    const int plays_before = p.play, pauses_before = p.pause;
    check(a.jump(p.handle, 2000) == ORBIS_OK && p.wait.wait(3s), "JumpToTime while playing completes its wait");
    check(p.jump_count == 3 && p.play == plays_before && p.pause == pauses_before,
          "a jump on a playing player changes no state");
    check(!p.wait.wait(50ms), "a wait without a signal times out");
    check(p.wait.counter == 0, "and leaves the counter intact");
    check(a.jump(nullptr, 0) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS, "a null handle is refused");
    std::this_thread::sleep_for(100ms);
    check(p.jump_count == 3, "a null handle sends no warning");
    a.close(p.handle);
    check(threads_settle(baseline), "no worker thread survives");
}

static void test_stop_is_not_eof(Api& a, int baseline) {
    std::puts("media: stop before the end of the file");
    Player p;
    open_player(a, p);
    add_clip(a, p);
    check(wait_until([&] { return p.play > 0; }), "the player reaches Play");
    check(a.stop(p.handle) == ORBIS_OK, "Stop succeeds before the end of the clip");
    std::this_thread::sleep_for(400ms);
    check(p.stop == 1, "exactly one Stop event is sent");
    check(a.pause(p.handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "the stopped player did not turn into an ended one");
    check(a.start(p.handle) == ORBIS_OK, "Start after Stop plays again");
    check(pump(a, p, 5) == 5, "the restarted player delivers frames");
    a.close(p.handle);
    check(threads_settle(baseline), "no worker thread survives");
}

// The game's own file callbacks (what Unity installs) instead of the runtime mapper.
struct GameFile {
    FILE* file = nullptr;
    std::atomic<int> opens{0}, reads{0}, closes{0};
    std::atomic<int> worker_reads{0}, unattached_reads{0};
    const std::thread::id owner = std::this_thread::get_id();
    std::string name;
};

static s32 PS4_SYSV_ABI GameOpen(void* opaque, const char* name) {
    GAME_CALLBACK();
    auto* f = static_cast<GameFile*>(opaque);
    f->name = name;
    ++f->opens;
    static const char prefix[] = "/app0/";
    const std::string path = g_media_dir + SEPARATOR + (name + sizeof(prefix) - 1);
    f->file = std::fopen(path.c_str(), "rb");
    return f->file ? 1 : -1;
}
static s32 PS4_SYSV_ABI GameClose(void* opaque) {
    GAME_CALLBACK();
    auto* f = static_cast<GameFile*>(opaque);
    ++f->closes;
    if (f->file) {
        std::fclose(f->file);
        f->file = nullptr;
    }
    return 0;
}
static s32 PS4_SYSV_ABI GameRead(void* opaque, u8* buffer, u64 position, u32 length) {
    GAME_CALLBACK();
    auto* f = static_cast<GameFile*>(opaque);
    ++f->reads;
    if (std::this_thread::get_id() != f->owner) {
        ++f->worker_reads;
        if (!t_attached) ++f->unattached_reads;
    }
    std::fseek(f->file, long(position), SEEK_SET);
    return s32(std::fread(buffer, 1, length, f->file));
}
static u64 PS4_SYSV_ABI GameSize(void* opaque) {
    GAME_CALLBACK();
    auto* f = static_cast<GameFile*>(opaque);
    std::fseek(f->file, 0, SEEK_END);
    return u64(std::ftell(f->file));
}

static void test_file_replacement(Api& a, int baseline) {
    std::puts("media: the game's file callbacks");
    Player p;
    GameFile file;
    p.api = &a;
    auto init = make_init(&p);
    init.file_replacement = {&file, &GameOpen, &GameClose, &GameRead, &GameSize};
    check(a.init_ex(&init, &p.handle) == ORBIS_OK, "InitEx with file callbacks");
    size_t translated;
    {
        std::lock_guard lock(g_paths_mutex);
        translated = g_translated.size();
    }
    // long.mp4 does not fit the AVIO buffer, so the workers have to call the read callback too.
    check(add_clip(a, p, "/app0/long.mp4"), "AddSourceEx opens through the game's open callback");
    check(file.opens == 1 && file.name == "/app0/long.mp4", "the callback gets the guest path");
    {
        std::lock_guard lock(g_paths_mutex);
        check(g_translated.size() == translated, "the runtime mapper is not used");
    }
    check(wait_until([&] { return p.play > 0; }), "playback starts");
    u64 first = 0;
    check(pump(a, p, 5, &first) == 5, "frames arrive through the read callback");
    check(wait_until([&] { return file.worker_reads > 0; }), "the clip is read on a worker thread");
    check(file.unattached_reads == 0, "every worker read runs on a thread with a guest thread record");
    check(a.close(p.handle) == ORBIS_OK, "Close succeeds");
    check(file.closes == 1, "the game's close callback runs once");
    check(threads_settle(baseline), "no worker thread survives Close");
}

// The streamer is driven directly here, without the player's guest-call wrappers, so its callbacks are host code.
static s32 PS4_SYSV_ABI HostOpen(void* opaque, const char* name) {
    auto* f = static_cast<GameFile*>(opaque);
    ++f->opens;
    f->file = std::fopen((g_media_dir + SEPARATOR + (name + 6)).c_str(), "rb");
    return f->file ? 1 : -1;
}
static s32 PS4_SYSV_ABI HostClose(void* opaque) {
    auto* f = static_cast<GameFile*>(opaque);
    ++f->closes;
    if (f->file) {
        std::fclose(f->file);
        f->file = nullptr;
    }
    return 0;
}
static s32 PS4_SYSV_ABI HostRead(void* opaque, u8* buffer, u64 position, u32 length) {
    auto* f = static_cast<GameFile*>(opaque);
    ++f->reads;
    std::fseek(f->file, long(position), SEEK_SET);
    return s32(std::fread(buffer, 1, length, f->file));
}
static u64 PS4_SYSV_ABI HostSize(void* opaque) {
    auto* f = static_cast<GameFile*>(opaque);
    std::fseek(f->file, 0, SEEK_END);
    return u64(std::ftell(f->file));
}

// Each AVIO refill is one guest call of the game's read callback: the whole clip must take few callbacks, and the
// bytes read through the buffer, also after a seek, must be the file's bytes.
static void test_avio_reads() {
    std::puts("media: AVIO buffer and the game's read callback");
    GameFile file;
    std::vector<u8> expected;
    {
        FILE* f = std::fopen((g_media_dir + SEPARATOR "long.mp4").c_str(), "rb");
        if (f) {
            std::fseek(f, 0, SEEK_END);
            expected.resize(size_t(std::ftell(f)));
            std::fseek(f, 0, SEEK_SET);
            expected.resize(std::fread(expected.data(), 1, expected.size(), f));
            std::fclose(f);
        }
    }
    check(expected.size() > 2u * 1024 * 1024, "long.mp4 is read for the comparison");
    PlaybackCounters counters;
    AvPlayerFileStreamer streamer({&file, &HostOpen, &HostClose, &HostRead, &HostSize}, &counters);
    check(streamer.Init("/app0/long.mp4") && streamer.GetContext() != nullptr, "the streamer opens the clip");
    AVIOContext* io = streamer.GetContext();
    if (!io || expected.empty()) {
        return;
    }
    std::vector<u8> got(expected.size());
    size_t at = 0;
    while (at < got.size()) {
        const int n = avio_read(io, got.data() + at, int(std::min<size_t>(4096, got.size() - at)));
        if (n <= 0) {
            break;
        }
        at += size_t(n);
    }
    check(at == expected.size() && got == expected, "4 KiB demuxer reads return the file byte for byte");
    const size_t limit = expected.size() / kAvioBufferSize + 3;
    checkf(size_t(file.reads.load()) <= limit, "the whole clip takes %d read callbacks, at most %zu",
           file.reads.load(), limit);
    checkf(counters.read_bytes >= expected.size() && counters.reads == u64(file.reads.load()),
           "the stats count every callback and byte (%llu callbacks)", (unsigned long long)counters.reads);
    const s64 middle = s64(expected.size() / 2 + 12345);
    std::vector<u8> tail(100000);
    const bool seeked = avio_seek(io, middle, SEEK_SET) == middle;
    const int n = seeked ? avio_read(io, tail.data(), int(tail.size())) : -1;
    check(n == int(tail.size()) && std::memcmp(tail.data(), expected.data() + middle, tail.size()) == 0,
          "a read after a seek returns the bytes at the new position");
}

// The player converts straight into the guest buffer; the result must equal the old path, an NV12 picture copied
// with CopyNV12Data, also for a clip whose pitch and height are padded (136x90 -> 192 pitch, 96 rows).
static bool reference_frame(const char* name, u64 timestamp, std::vector<u8>& out, int& width, int& height) {
    AVFormatContext* format = nullptr;
    const std::string path = g_media_dir + SEPARATOR + name;
    if (avformat_open_input(&format, path.c_str(), nullptr, nullptr) < 0) {
        return false;
    }
    bool found = false;
    const AVCodec* codec = nullptr;
    const int index = avformat_find_stream_info(format, nullptr) >= 0
                          ? av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0)
                          : -1;
    AVCodecContext* context = index >= 0 ? avcodec_alloc_context3(codec) : nullptr;
    if (context && avcodec_parameters_to_context(context, format->streams[index]->codecpar) >= 0 &&
        avcodec_open2(context, codec, nullptr) >= 0) {
        const AVRational base = format->streams[index]->time_base;
        AVPacket* packet = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        AVFrame* nv12 = av_frame_alloc();
        bool flushing = false;
        while (!found) {
            if (!flushing) {
                const int r = av_read_frame(format, packet);
                if (r < 0) {
                    flushing = true;
                    avcodec_send_packet(context, nullptr);
                } else {
                    if (packet->stream_index == index) {
                        avcodec_send_packet(context, packet);
                    }
                    av_packet_unref(packet);
                }
            }
            while (!found && avcodec_receive_frame(context, frame) == 0) {
                if (u64(av_rescale_q(frame->best_effort_timestamp, base, AVRational{1, 1000})) == timestamp) {
                    SwsContext* sws = sws_getContext(frame->width, frame->height, AVPixelFormat(frame->format),
                                                     frame->width, frame->height, AV_PIX_FMT_NV12, SWS_FAST_BILINEAR,
                                                     nullptr, nullptr, nullptr);
                    nv12->format = AV_PIX_FMT_NV12;
                    nv12->width = frame->width;
                    nv12->height = frame->height;
                    if (sws && av_frame_get_buffer(nv12, 0) >= 0 &&
                        sws_scale(sws, frame->data, frame->linesize, 0, frame->height, nv12->data, nv12->linesize) >= 0) {
                        width = frame->width;
                        height = frame->height;
                        const u32 pitch = (u32(width) + 63) & ~63u, rows = (u32(height) + 15) & ~15u;
                        out.assign(size_t(pitch) * rows * 3 / 2, 0);
                        Libraries::Videodec::CopyNV12Data(out.data(), out.size(), *nv12);
                        found = true;
                    }
                    sws_freeContext(sws);
                }
                av_frame_unref(frame);
            }
            if (flushing && !found) {
                break;
            }
        }
        av_frame_free(&nv12);
        av_frame_free(&frame);
        av_packet_free(&packet);
    }
    avcodec_free_context(&context);
    avformat_close_input(&format);
    return found;
}

static void test_direct_conversion(Api& a, int baseline) {
    std::puts("media: frames converted into the guest buffer");
    for (const char* name : {"tiny.mp4", "odd.mp4"}) {
        Player p;
        open_player(a, p);
        const std::string path = std::string("/app0/") + name;
        add_clip(a, p, path.c_str());
        check(wait_until([&] { return p.play > 0; }), "playback starts");
        int compared = 0, equal = 0;
        for (int i = 0; i < 6000 && compared < 3; ++i) {
            AvPlayerFrameInfo audio{};
            a.audio(p.handle, &audio);
            AvPlayerFrameInfoEx frame{};
            if (!a.video_ex(p.handle, &frame)) {
                std::this_thread::sleep_for(2ms);
                continue;
            }
            std::vector<u8> reference;
            int width = 0, height = 0;
            if (!reference_frame(name, frame.timestamp, reference, width, height)) {
                continue;
            }
            ++compared;
            const u32 pitch = (u32(width) + 63) & ~63u, rows = (u32(height) + 15) & ~15u;
            const auto* got = static_cast<const u8*>(frame.p_data);
            bool same = frame.details.video.pitch == pitch;
            for (u32 y = 0; same && y < rows * 3 / 2; ++y) {
                same = std::memcmp(got + size_t(y) * pitch, reference.data() + size_t(y) * pitch, size_t(width)) == 0;
            }
            equal += same;
        }
        checkf(compared == 3 && equal == 3, "%s: %d of %d frames equal the NV12 copy, padding rows included", name,
               equal, compared);
        check(a.close(p.handle) == ORBIS_OK, "Close succeeds");
        check(threads_settle(baseline), "no worker thread survives Close");
    }
}

static void test_tuning() {
    std::puts("decoder threads and read buffer");
    check(VideoDecoderThreads(32, true) == 4 && VideoDecoderThreads(8, true) == 4 && VideoDecoderThreads(6, true) == 3 &&
              VideoDecoderThreads(2, true) == 1 && VideoDecoderThreads(1, true) == 1 && VideoDecoderThreads(0, true) == 1,
          "half the cores, one to four threads; an unknown core count decodes on one");
    check(VideoDecoderThreads(32, false) == 1, "a codec without frame or slice threads keeps one");
    check(kAvioBufferSize >= 32 * 1024, "the read buffer is at least FFmpeg's default");
}

static void test_looping(Api& a, int baseline) {
    std::puts("media: looping");
    Player p;
    p.start_in_ready = false;
    open_player(a, p);
    add_clip(a, p);
    check(wait_ready(p), "the Ready event arrives");
    check(a.looping(p.handle, true) == ORBIS_OK, "SetLooping succeeds");
    check(a.start(p.handle) == ORBIS_OK, "Start follows");
    check(pump(a, p, 40, nullptr, 30s) == 40 && a.is_active(p.handle), "a looping clip keeps delivering past its end");
    check(a.close(p.handle) == ORBIS_OK, "Close succeeds");
    check(threads_settle(baseline), "no worker thread survives Close");
}

// long.mp4 is larger than FFmpeg's probe buffer, like the game's videos: its loop must seek through the demuxer's
// index. A seek of the byte stream to 0 made the mp4 demuxer drop that index, so every later read was the end of the
// file and each one sent the game another loop warning; on ARM64 that storm of callbacks overran FEX's call-return stack.
static void test_looping_large_clip(Api& a, int baseline) {
    std::puts("media: looping a clip larger than the demuxer's buffer");
    Player p;
    p.start_in_ready = false;
    p.api = &a;
    auto init = make_init(&p);
    check(a.init_ex(&init, &p.handle) == ORBIS_OK && a.sync_mode(p.handle, AvPlayerAvSyncMode::None) == ORBIS_OK,
          "InitEx and SetAvSyncMode(None)");
    check(add_clip(a, p, "/app0/long.mp4") && wait_ready(p), "the large clip opens");
    check(a.looping(p.handle, true) == ORBIS_OK && a.start(p.handle) == ORBIS_OK, "SetLooping and Start");
    int loops = 0, after_first_loop = 0;
    u64 previous = 0;
    bool first = true;
    const auto end = std::chrono::steady_clock::now() + 25s;
    while (std::chrono::steady_clock::now() < end && (loops < 2 || after_first_loop < 10)) {
        AvPlayerFrameInfo audio{};
        a.audio(p.handle, &audio);
        AvPlayerFrameInfoEx frame{};
        if (!a.video_ex(p.handle, &frame)) {
            std::this_thread::sleep_for(1ms);
            continue;
        }
        if (!first && frame.timestamp < previous) {
            ++loops;
        } else if (loops) {
            ++after_first_loop;
        }
        first = false;
        previous = frame.timestamp;
    }
    char what[160];
    std::snprintf(what, sizeof(what), "the clip loops twice and keeps delivering frames (%d loops, %d frames after the first)", loops,
                  after_first_loop);
    check(loops >= 2 && after_first_loop >= 10, what);
    std::this_thread::sleep_for(300ms);
    const int warnings = p.loop_warnings;
    std::snprintf(what, sizeof(what), "one loop warning per loop, no warning storm (%d warnings, %d loops)", warnings, loops);
    check(warnings >= loops && warnings <= loops + 2, what);
    check(a.close(p.handle) == ORBIS_OK, "Close succeeds");
    check(threads_settle(baseline), "no worker thread survives Close");
}

static void test_close_variants(Api& a, int baseline) {
    std::puts("close while busy");
    {
        Player p;
        open_player(a, p);
        add_clip(a, p);
        wait_until([&] { return p.play > 0; });
        pump(a, p, 2);
        check(a.close(p.handle) == ORBIS_OK, "Close during decode succeeds");
        check(threads_settle(baseline), "no worker thread survives Close during decode");
    }
    {
        Player p;
        p.close_in_ready = true;
        open_player(a, p);
        add_clip(a, p);
        check(wait_until([&] { return p.ready > 0; }), "the Ready callback runs");
        check(p.close_result == ORBIS_OK, "Close from the event callback succeeds");
        check(a.stream_count(p.handle) == ORBIS_AVPLAYER_ERROR_INVALID_PARAMS, "the handle is gone afterwards");
        check(threads_settle(baseline), "the controller thread ends after a Close from its own callback");
    }
    {
        Player p;
        p.start_in_ready = false;
        open_player(a, p);
        add_clip(a, p);
        wait_ready(p);
        check(a.stop(p.handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "Stop before Start fails");
        check(a.close(p.handle) == ORBIS_OK, "Close after a refused Stop succeeds");
        check(threads_settle(baseline), "no worker thread survives");
    }
    {
        Player p;
        p.start_in_ready = false;
        open_player(a, p);
        add_clip(a, p);
        wait_ready(p);
        const int events = p.events, allocations = g_allocations;
        check(a.jump(p.handle, 1000) == ORBIS_OK, "JumpToTime before Start is accepted");
        check(p.jump_count == 1 && g_allocations == allocations,
              "JumpToTime before Start sends one warning and allocates nothing");
        check(a.start(p.handle) == ORBIS_OK, "Start follows");
        u64 first = 0;
        check(pump(a, p, 2, &first) == 2 && first < 500, "playback still begins at the start of the clip");
        a.close(p.handle);
        check(threads_settle(baseline), "no worker thread survives");
    }
    int errors = 0;
    for (int round = 0; round < 25; ++round) {
        Player p;
        p.touch_every_event = true;
        open_player(a, p);
        add_clip(a, p);
        if (round % 2) {
            wait_until([&] { return p.events > 0; }, 1s);
        }
        errors += a.close(p.handle) != ORBIS_OK;
    }
    check(errors == 0, "Close races the callbacks that call back into the player 25 times without a failure");
    check(threads_settle(baseline), "no worker thread survives the races");
}

// The intro's player as the game creates it in 1.00 and 1.01: InitEx with 6 output video buffers, then
// SetAvSyncMode(None), so the game decides itself which frames are late. video.mp4 has exactly 30 frames.
static constexpr s32 GameVideoBuffers = 6;
static constexpr size_t ClipFrames = 30;

static bool open_video(Api& a, Player& p, s32 buffers, const char* path = "/app0/video.mp4") {
    p.api = &a;
    auto init = make_init(&p);
    init.num_output_video_framebuffers = buffers;
    if (a.init_ex(&init, &p.handle) != ORBIS_OK || a.sync_mode(p.handle, AvPlayerAvSyncMode::None) != ORBIS_OK) {
        return false;
    }
    return add_clip(a, p, path) && wait_until([&] { return p.play > 0; });
}

static bool next_frame(Api& a, Player& p, AvPlayerFrameInfoEx& frame) {
    return wait_until([&] { return a.video_ex(p.handle, &frame); }, 5s);
}

// Frames decoded so far, once the decoder has stopped for lack of a free buffer.
static int settle_decoded() {
    using clock = std::chrono::steady_clock;
    int last = g_decoded;
    auto quiet = clock::now();
    const auto end = quiet + 5s;
    while (clock::now() < end && clock::now() - quiet < 300ms) {
        std::this_thread::sleep_for(5ms);
        if (const int now = g_decoded; now != last) {
            last = now;
            quiet = clock::now();
        }
    }
    return last;
}

static void drain_video(Api& a, Player& p, std::vector<u64>& timestamps) {
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (a.is_active(p.handle) && std::chrono::steady_clock::now() < end) {
        AvPlayerFrameInfoEx frame{};
        if (a.video_ex(p.handle, &frame)) {
            timestamps.push_back(frame.timestamp);
        } else {
            std::this_thread::sleep_for(1ms);
        }
    }
}

// Every frame of the clip exactly once, in presentation order.
static bool whole_clip(const std::vector<u64>& timestamps) {
    for (size_t i = 1; i < timestamps.size(); ++i) {
        if (timestamps[i] <= timestamps[i - 1]) {
            return false;
        }
    }
    return timestamps.size() == ClipFrames && timestamps.front() < 100;
}

// 15 fps: consecutive frames are 66-67 ms apart.
static bool follows(const AvPlayerFrameInfoEx& next, u64 previous) {
    return next.timestamp > previous && next.timestamp - previous < 100;
}

static void test_decode_ahead(Api& a, int baseline) {
    std::puts("decode-ahead: output buffers, frames decoded while the game holds one");
    for (const s32 buffers : {2, 3, 4, GameVideoBuffers}) {
        Player p;
        const int textures = g_textures, live = g_live_textures, decoded = g_decoded;
        AvPlayerFrameInfoEx held{};
        const bool got = open_video(a, p, buffers) && next_frame(a, p, held);
        g_held_buffer = reinterpret_cast<VAddr>(held.p_data);
        g_held_buffer_writes = 0;
        const int ahead = settle_decoded() - decoded - 1;
        checkf(got && g_textures - textures == buffers, "%d requested: %d guest video buffers", buffers, buffers);
        checkf(ahead == buffers - 1, "%d requested: %d frames decoded ahead of the held one (got %d)", buffers, buffers - 1, ahead);
        std::this_thread::sleep_for(200ms);
        checkf(g_held_buffer_writes == 0 && a.is_active(p.handle) && p.stop == 0,
               "%d requested: the held buffer is never decoded into, the player stays active", buffers);
        g_held_buffer = 0;
        std::vector<u64> timestamps{held.timestamp};
        drain_video(a, p, timestamps);
        checkf(whole_clip(timestamps) && g_decoded - decoded == int(ClipFrames),
               "%d requested: after the release all 30 frames are decoded and delivered once, in order (got %zu)", buffers,
               timestamps.size());
        checkf(wait_until([&] { return p.stop == 1; }, 5s), "%d requested: one Stop event after the last frame", buffers);
        checkf(a.close(p.handle) == ORBIS_OK && g_live_textures == live, "%d requested: Close returns every video buffer", buffers);
    }
    check(threads_settle(baseline), "no worker thread survives");
}

// The game's render thread and the GPU thread may still read the previous frame from guest memory after the game takes
// the next one: that buffer must not be decoded into before the GPU has prepared two more frames.
static void test_shown_buffer_hold(Api& a, int baseline) {
    std::puts("decode-ahead: the buffer the game moved past waits for two prepared frames before the decoder refills it");
    Player p;
    const int live = g_live_textures;
    AvPlayerFrameInfoEx first{}, second{}, third{};
    const bool got = open_video(a, p, GameVideoBuffers) && next_frame(a, p, first);
    settle_decoded();
    g_frames_frozen = true;
    g_held_buffer = reinterpret_cast<VAddr>(first.p_data);
    g_held_buffer_writes = 0;
    const bool next = got && a.video_ex(p.handle, &second) && follows(second, first.timestamp);
    std::this_thread::sleep_for(200ms);
    checkf(next && g_held_buffer_writes == 0,
           "the previous frame's buffer is not decoded into while no frame is prepared (%d writes)",
           g_held_buffer_writes.load());
    g_frames_prepared += 2;
    const bool more = a.video_ex(p.handle, &third) && follows(third, second.timestamp);
    check(more && wait_until([] { return g_held_buffer_writes.load() >= 1; }, 3s),
          "two prepared frames later the decoder refills it");
    g_held_buffer = 0;
    g_frames_frozen = false;
    std::vector<u64> timestamps{first.timestamp, second.timestamp, third.timestamp};
    drain_video(a, p, timestamps);
    check(whole_clip(timestamps), "all 30 frames delivered once, in order");
    check(a.close(p.handle) == ORBIS_OK && g_live_textures == live, "Close returns every video buffer, held ones included");
    check(threads_settle(baseline), "no worker thread survives");
}

static void test_held_buffers_never_starve(Api& a, int baseline) {
    std::puts("decode-ahead: with no frame prepared, a held buffer goes back once the decoder has nothing else");
    for (const s32 buffers : {2, GameVideoBuffers}) {
        Player p;
        AvPlayerFrameInfoEx first{};
        const bool got = open_video(a, p, buffers) && next_frame(a, p, first);
        g_frames_frozen = true;
        std::vector<u64> timestamps{first.timestamp};
        drain_video(a, p, timestamps);
        g_frames_frozen = false;
        checkf(got && whole_clip(timestamps), "%d requested: with nothing prepared all 30 frames still arrive in order (got %zu)",
               buffers, timestamps.size());
        a.close(p.handle);
    }
    check(threads_settle(baseline), "no worker thread survives");
}

// queue.mp4: 8 s at 60 fps with AAC, as the intro. The game takes audio frames faster than they play and its video one
// frame at a time: the demuxer must stay a bounded distance ahead of the video instead of reading the file to its end.
static constexpr size_t QueueClipFrames = 480;

static void test_demux_queue_bound(Api& a, int baseline) {
    std::puts("demux: audio drained faster than it plays, video held; the demuxer stays about two seconds ahead");
    Player p;
    AvPlayerFrameInfoEx held{};
    const bool got = open_video(a, p, GameVideoBuffers, "/app0/queue.mp4") && next_frame(a, p, held);
    u64 last_audio = 0;
    const auto hold_end = std::chrono::steady_clock::now() + 1500ms;
    while (std::chrono::steady_clock::now() < hold_end) {
        AvPlayerFrameInfo audio{};
        if (a.audio(p.handle, &audio)) {
            last_audio = std::max<u64>(last_audio, audio.timestamp);
        } else {
            std::this_thread::sleep_for(2ms);
        }
    }
    checkf(got && last_audio > 0 && last_audio < 4000,
           "with video held at its first frame audio stops %llu ms in, under 4 s of the 8 s clip",
           static_cast<unsigned long long>(last_audio));
    std::vector<u64> timestamps{held.timestamp};
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (a.is_active(p.handle) && std::chrono::steady_clock::now() < end) {
        AvPlayerFrameInfo audio{};
        a.audio(p.handle, &audio);
        AvPlayerFrameInfoEx frame{};
        if (a.video_ex(p.handle, &frame)) {
            timestamps.push_back(frame.timestamp);
        } else {
            std::this_thread::sleep_for(1ms);
        }
    }
    bool ordered = true;
    for (size_t i = 1; i < timestamps.size(); ++i) {
        ordered = ordered && timestamps[i] > timestamps[i - 1];
    }
    checkf(ordered && timestamps.size() == QueueClipFrames, "then all %zu frames arrive once, in order (got %zu)",
           QueueClipFrames, timestamps.size());
    a.close(p.handle);
    check(threads_settle(baseline), "no worker thread survives");
}

// With the decoder held back, the frames after a dropped late one can only come from what was decoded ahead.
static void test_late_frame_drop(Api& a, int baseline) {
    std::puts("decode-ahead: SyncModeNone, the game drops late frames and takes the next one at once");
    for (const s32 buffers : {3, 4, GameVideoBuffers}) {
        Player p;
        AvPlayerFrameInfoEx held{};
        const bool got = open_video(a, p, buffers) && next_frame(a, p, held);
        settle_decoded();
        gate_from(0);
        std::vector<u64> timestamps{held.timestamp};
        bool immediate = got;
        for (s32 i = 0; i < buffers - 1 && immediate; ++i) {
            AvPlayerFrameInfoEx frame{};
            immediate = a.video_ex(p.handle, &frame) && follows(frame, timestamps.back());
            timestamps.push_back(frame.timestamp);
        }
        checkf(immediate, "%d requested: %d late frames dropped, the next one is ready without waiting for the decoder", buffers,
               buffers - 2);
        gate_from(INT32_MAX);
        drain_video(a, p, timestamps);
        checkf(whole_clip(timestamps), "%d requested: only the dropped frames go unshown, all 30 are delivered once", buffers);
        a.close(p.handle);
    }
    check(threads_settle(baseline), "no worker thread survives");
}

// The clip is demuxed to its end at once; its frames are decoded only as buffers come back.
static void test_eof_with_held_frame(Api& a, int baseline) {
    std::puts("decode-ahead: end of file with a held frame, queued frames and the last frame still in the decoder");
    Player p;
    p.close_in_stop = true;
    const int decoded = g_decoded, live = g_live_textures;
    AvPlayerFrameInfoEx held{};
    check(open_video(a, p, GameVideoBuffers) && next_frame(a, p, held), "the first frame is held");
    check(settle_decoded() - decoded == GameVideoBuffers, "5 more frames are queued behind it");
    std::this_thread::sleep_for(300ms);
    check(a.is_active(p.handle) && p.stop == 0, "a demuxed end of file is not reported while frames are held or queued");

    gate_from(decoded + int(ClipFrames));
    std::vector<u64> timestamps{held.timestamp};
    wait_until([&] {
        AvPlayerFrameInfoEx frame{};
        if (a.video_ex(p.handle, &frame)) {
            timestamps.push_back(frame.timestamp);
            return false;
        }
        return g_gate_blocked == 1;
    });
    check(timestamps.size() == ClipFrames - 1 && g_gate_blocked == 1, "29 frames delivered while the decoder holds the last one");
    check(a.is_active(p.handle) && p.stop == 0, "the player stays active while the decoder still holds a frame");
    gate_from(INT32_MAX);
    drain_video(a, p, timestamps);
    check(whole_clip(timestamps), "the last frame follows: all 30 delivered once, in order");
    check(wait_until([&] { return p.stop == 1; }, 5s) && p.close_result == ORBIS_OK,
          "one Stop event after the last frame, and Close from its callback succeeds");
    check(threads_settle(baseline) && g_live_textures == live, "no worker thread or video buffer survives");
}

static void test_pause_jump_with_queue(Api& a, int baseline) {
    std::puts("decode-ahead: Pause, Resume and JumpToTime with frames queued");
    Player p;
    AvPlayerFrameInfoEx held{};
    open_video(a, p, GameVideoBuffers);
    next_frame(a, p, held);
    const int filled = settle_decoded();
    const int textures = g_textures;
    check(a.pause(p.handle) == ORBIS_OK && wait_until([&] { return p.pause == 1; }, 3s), "Pause with 5 frames queued");
    std::this_thread::sleep_for(300ms);
    AvPlayerFrameInfoEx none{};
    check(!a.video_ex(p.handle, &none) && g_decoded == filled, "while paused nothing is delivered and nothing more decoded");
    check(a.resume(p.handle) == ORBIS_OK, "Resume succeeds");
    AvPlayerFrameInfoEx frame{};
    check(next_frame(a, p, frame) && follows(frame, held.timestamp), "the first frame after Resume is the one after the held frame");
    std::vector<u64> timestamps{held.timestamp, frame.timestamp};

    settle_decoded();
    check(a.jump(p.handle, 0) == ORBIS_OK && p.jump_count == 1, "JumpToTime while playing completes");
    check(next_frame(a, p, frame) && follows(frame, timestamps.back()),
          "the next frame continues the queue: the jump does not seek, no earlier frame comes back");
    timestamps.push_back(frame.timestamp);
    settle_decoded();
    p.wait.arm(s32(AvPlayerEvents::StatePause));
    check(a.pause(p.handle) == ORBIS_OK && p.wait.wait(3s), "the game's sequence: Pause and its event");
    check(a.jump(p.handle, 0) == ORBIS_OK && p.jump_count == 2, "JumpToTime while paused completes and resumes");
    check(next_frame(a, p, frame) && follows(frame, timestamps.back()) && a.resume(p.handle) == ORBIS_OK,
          "the queue continues after the paused jump, the game's Resume succeeds");
    timestamps.push_back(frame.timestamp);
    check(g_textures == textures, "no buffer is allocated by Pause, Resume or JumpToTime");
    drain_video(a, p, timestamps);
    check(whole_clip(timestamps), "all 30 frames delivered once, in order, across Pause, Resume and both jumps");
    a.close(p.handle);
    check(threads_settle(baseline), "no worker thread survives");
}

static void test_stop_close_with_queue(Api& a, int baseline) {
    std::puts("decode-ahead: Stop and Close with frames held and queued, the decoder waiting for a buffer");
    const int live = g_live_textures;
    {
        Player p;
        AvPlayerFrameInfoEx held{};
        open_video(a, p, GameVideoBuffers);
        next_frame(a, p, held);
        settle_decoded();
        check(a.stop(p.handle) == ORBIS_OK && g_live_textures == live, "Stop returns the held and the queued buffers");
        const int decoded = g_decoded;
        AvPlayerFrameInfoEx frame{};
        check(a.start(p.handle) == ORBIS_OK && next_frame(a, p, frame) && frame.timestamp < 100,
              "Start again begins at the first frame, no queued frame survives Stop");
        check(settle_decoded() - decoded == GameVideoBuffers, "and decodes ahead again");
        check(a.close(p.handle) == ORBIS_OK && g_live_textures == live, "Close with frames queued returns every buffer");
    }
    {
        Player p;
        AvPlayerFrameInfoEx held{};
        open_video(a, p, 2);
        next_frame(a, p, held);
        settle_decoded();
        const auto start = std::chrono::steady_clock::now();
        check(a.close(p.handle) == ORBIS_OK && std::chrono::steady_clock::now() - start < 2s && g_live_textures == live,
              "Close while the decoder waits for the held buffer returns at once");
    }
    check(threads_settle(baseline), "no worker thread survives");
}

// The game's read callback with a gate: while it is closed the demuxer waits inside the callback, the decoder drains
// the packets it has and the controller switches Play to Buffering, until the test opens it again.
struct GatedFile : GameFile {
    std::mutex mutex;
    std::condition_variable cv;
    bool closed = false;
    std::atomic<int> blocked{0};

    void close_gate() {
        std::lock_guard lock(mutex);
        closed = true;
    }
    void open_gate() {
        {
            std::lock_guard lock(mutex);
            closed = false;
        }
        cv.notify_all();
    }
};

static s32 PS4_SYSV_ABI GatedRead(void* opaque, u8* buffer, u64 position, u32 length) {
    GAME_CALLBACK();
    auto* f = static_cast<GatedFile*>(static_cast<GameFile*>(opaque));
    {
        std::unique_lock lock(f->mutex);
        if (f->closed) {
            ++f->blocked;
            f->cv.wait_for(lock, 15s, [f] { return !f->closed; });
            --f->blocked;
        }
    }
    std::fseek(f->file, long(position), SEEK_SET);
    return s32(std::fread(buffer, 1, length, f->file));
}

static void take_frames(Api& a, Player& p) {
    AvPlayerFrameInfo audio{};
    AvPlayerFrameInfoEx video{};
    a.audio(p.handle, &audio);
    a.video_ex(p.handle, &video);
}

// The controller moves Play to Buffering on its own; Pause and Resume must hold against it, also from its event.
static void test_pause_against_buffering(Api& a, int baseline) {
    std::puts("state races: Pause and Resume against the controller's Buffering");
    Player p;
    GatedFile file;
    p.api = &a;
    auto init = make_init(&p);
    init.file_replacement = {static_cast<GameFile*>(&file), &GameOpen, &GameClose, &GatedRead, &GameSize};
    check(a.init_ex(&init, &p.handle) == ORBIS_OK && a.sync_mode(p.handle, AvPlayerAvSyncMode::None) == ORBIS_OK &&
              add_clip(a, p, "/app0/long.mp4") && wait_until([&] { return p.play > 0; }),
          "the long clip plays through a read callback the test can hold");
    settle_decoded();
    check(a.pause(p.handle) == ORBIS_OK && a.resume(p.handle) == ORBIS_OK,
          "Pause and Resume with the decoder waiting for a buffer and the demuxer for queue space");
    check(pump(a, p, 3, nullptr, 5s) == 3, "frames follow that Resume");

    file.close_gate();
    check(wait_until([&] {
              take_frames(a, p);
              return file.blocked > 0 && p.last_state == s32(AvPlayerEvents::StateBuffering);
          }),
          "with the demuxer held in the read callback the controller reports Buffering");
    check(a.pause(p.handle) == ORBIS_OK, "Pause while the controller holds Buffering succeeds");
    const int buffering = p.buffering;
    p.pause_resume_in_buffering = true;
    check(a.resume(p.handle) == ORBIS_OK, "Resume after a Pause taken from Buffering succeeds");
    check(wait_until([&] { return p.nested_resume != 1; }, 5s) && p.buffering > buffering,
          "the controller enters Buffering again by itself while the demuxer is still held");
    check(p.nested_pause == ORBIS_OK && p.nested_resume == ORBIS_OK,
          "Pause and Resume from the game's Buffering handler, on the controller thread, both succeed");
    check(wait_until([&] { return p.buffering > buffering + 1; }, 5s), "and Buffering follows that Resume too");

    file.open_gate();
    check(wait_until([&] { return p.last_state == s32(AvPlayerEvents::StatePlay); }, 5s),
          "the controller leaves Buffering once the demuxer reads again: no wakeup is lost");
    check(pump(a, p, 3, nullptr, 5s) == 3, "frames follow");
    check(a.close(p.handle) == ORBIS_OK, "Close succeeds");
    check(threads_settle(baseline), "no worker thread survives");
}

// The decoders end the file while the player is paused: Resume must still let the queued frame out.
static void test_eof_while_paused(Api& a, int baseline) {
    std::puts("state races: the end of the file reached while paused");
    Player p;
    const int decoded = g_decoded;
    AvPlayerFrameInfoEx held{};
    check(open_video(a, p, GameVideoBuffers) && next_frame(a, p, held), "the first frame is delivered");
    gate_from(decoded + int(ClipFrames));
    std::vector<u64> timestamps{held.timestamp};
    wait_until([&] {
        AvPlayerFrameInfoEx frame{};
        if (a.video_ex(p.handle, &frame)) {
            timestamps.push_back(frame.timestamp);
            return false;
        }
        return g_gate_blocked == 1;
    });
    check(timestamps.size() == ClipFrames - 1, "29 frames delivered while the decoder holds the last one");
    check(a.pause(p.handle) == ORBIS_OK, "Pause with the last frame still in the decoder");
    gate_from(INT32_MAX);
    check(wait_until([&] { return thread_count() <= baseline + 1; }, 5s),
          "the decoders and the demuxer end the file while the player is paused");
    check(a.resume(p.handle) == ORBIS_OK, "Resume after the end of the file succeeds");
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (a.is_active(p.handle) && std::chrono::steady_clock::now() < end) {
        AvPlayerFrameInfoEx frame{};
        if (a.video_ex(p.handle, &frame)) {
            timestamps.push_back(frame.timestamp);
        } else {
            std::this_thread::sleep_for(1ms);
        }
    }
    check(whole_clip(timestamps), "the frame queued during the pause is delivered: all 30, once, in order");
    check(wait_until([&] { return p.stop == 1; }, 3s), "one Stop event follows the last frame");
    a.close(p.handle);
    check(threads_settle(baseline), "no worker thread survives");
}

static void test_stop_against_pause(Api& a, int baseline) {
    std::puts("state races: Stop and Pause from each other's handlers, Close while every worker waits");
    {
        Player p;
        AvPlayerFrameInfoEx frame{};
        check(open_video(a, p, GameVideoBuffers) && next_frame(a, p, frame), "the player delivers frames");
        p.stop_in_pause = true;
        check(a.pause(p.handle) == ORBIS_OK && p.nested_stop == ORBIS_OK, "Stop from the game's Pause handler succeeds");
        check(a.resume(p.handle) == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED, "Resume after that Stop is refused");
        check(a.start(p.handle) == ORBIS_OK && next_frame(a, p, frame), "Start plays again: the Stop released the pause");
        p.pause_in_stop = true;
        check(a.stop(p.handle) == ORBIS_OK && p.nested_pause == ORBIS_AVPLAYER_ERROR_OPERATION_FAILED,
              "Pause from the game's Stop handler is refused without blocking");
        check(a.start(p.handle) == ORBIS_OK && next_frame(a, p, frame), "and Start plays again");
        a.close(p.handle);
    }
    {
        Player p;
        open_player(a, p);
        check(add_clip(a, p, "/app0/long.mp4") && wait_until([&] { return p.play > 0; }), "the long clip plays");
        settle_decoded();
        check(a.pause(p.handle) == ORBIS_OK, "Pause with every queue full");
        const auto start = std::chrono::steady_clock::now();
        check(a.close(p.handle) == ORBIS_OK && std::chrono::steady_clock::now() - start < 2s,
              "Close while paused, the demuxer and the decoder waiting on their queues, returns at once");
    }
    check(threads_settle(baseline), "no worker thread survives");
}

struct Drained {
    int frames = 0;
    bool audio_silent = true;
    int audio_frames = 0;
};

static Drained drain(Api& a, Player& p) {
    Drained result;
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (a.is_active(p.handle) && std::chrono::steady_clock::now() < end) {
        AvPlayerFrameInfo audio{};
        AvPlayerFrameInfoEx video{};
        if (a.audio(p.handle, &audio)) {
            ++result.audio_frames;
            const auto* bytes = static_cast<const u8*>(static_cast<const void*>(audio.p_data));
            for (u32 i = 0; i < audio.details.audio.size; ++i) {
                result.audio_silent = result.audio_silent && bytes[i] == 0;
            }
        }
        result.frames += a.video_ex(p.handle, &video);
        std::this_thread::sleep_for(2ms);
    }
    return result;
}

#ifdef SOS_GUEST_TEST_TRANSLATED
// The guest CPU of this test: the "guest" entries are the SysV callbacks above, run with the six integer registers.
extern "C" uint64_t guest_call_full(uintptr_t entry, const uint64_t* args, unsigned count, const uint64_t*,
                                    unsigned xmm_count, uint64_t xmm_out[2]) {
    using Entry = uint64_t PS4_SYSV_ABI (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    ++g_guest_calls;
    if (std::this_thread::get_id() != g_main_thread) {
        ++g_worker_guest_calls;
        const int entries = ++t_thread_guest_entries;
        int max = g_max_thread_guest_entries;
        while (entries > max && !g_max_thread_guest_entries.compare_exchange_weak(max, entries)) {
        }
    }
    if (entry == 0 || count > 6 || xmm_count != 0) {
        ++g_bad_guest_calls;
        return 0;
    }
    uint64_t a[6] = {};
    std::memcpy(a, args, count * sizeof(*args));
    ++t_guest_depth;
    uint64_t rax = reinterpret_cast<Entry>(entry)(a[0], a[1], a[2], a[3], a[4], a[5]);
    --t_guest_depth;
    if (xmm_out) {
        xmm_out[0] = xmm_out[1] = 0;
    }
    // A 32-bit guest result leaves the upper half of rax undefined.
    const auto* fn = reinterpret_cast<const void*>(entry);
    if (fn == reinterpret_cast<const void*>(&GameOpen) || fn == reinterpret_cast<const void*>(&GameClose) ||
        fn == reinterpret_cast<const void*>(&GameRead)) {
        rax = (rax & 0xffffffffull) | 0xdeadbeef00000000ull;
    }
    return rax;
}

static void test_guest_call_adapter() {
    std::puts("game callbacks through the guest CPU adapter (the ARM64 path)");
    check(g_bad_guest_calls == 0, "every guest call has an entry and integer arguments only");
    if (!g_media_dir.empty()) {
        check(g_guest_calls > 0 && g_worker_guest_calls > 0,
              "allocator, file and event callbacks reach guest_call_full, also from the player's worker threads");
        const int settled = g_guest_calls;
        std::this_thread::sleep_for(100ms);
        check(g_guest_calls == settled, "no game callback runs after every player closed");
        // Every entry is a guest call; a storm means a read or poll loop calls the game far more often than needed.
        char what[160];
        std::snprintf(what, sizeof(what), "no player thread calls the game in a storm (busiest thread: %d calls)",
                      g_max_thread_guest_entries.load());
        check(g_max_thread_guest_entries < 20000, what);
    }
}
#endif

// The periodic "AvPlayer stats" line: deltas between lines, peaks per line, rates per second.
static void test_playback_stats() {
    using namespace Libraries::AvPlayer;
    PlaybackCounters counters;
    PlaybackTotals totals;
    counters.decoded = 150;
    counters.decode_ns = 150ull * 10'000'000;
    counters.shown = 148;
    counters.empty_polls = 152;
    counters.reads = 1400;
    counters.read_bytes = 5ull * 1024 * 1024;
    counters.read_ns = 500'000'000;
    RaiseTo(counters.decode_peak_ns, 30'000'000);
    RaiseTo(counters.decode_peak_ns, 12'000'000);
    counters.OnGap(40'000'000, 40'000'000);
    counters.OnGap(70'000'000, 20'000'000);
    counters.OnGap(50'000'000, 50'000'000);
    counters.forced_releases = 3;
    PlaybackSample first = totals.Take(counters);
    const std::atomic<uint64_t> uploads{200}, held_uploads{40}, reused_uploads{0};
    totals.TakeUploads(uploads, held_uploads, reused_uploads, first);
    first.held_buffers = 2;
    first.sync = {true, true, 1984, 7, -31};
    first.video_frames = 5;
    first.guest.host_threads_live = 4;
    first.guest.host_threads_released = 12;
    first.guest.cpu = GuestCpuStats{20, 15, 0, 2, 0, 0, 0};
    const std::string line =
        FormatPlaybackStats({"h264", "software", 1920, 1080, 30.0, 4, "frame", 64}, first, 5.0);
    check(line.find("AvPlayer stats: h264 software 1920x1080 30.00 fps, 4 frame threads, avio 64 KiB |") == 0,
          "stats: codec, decoder, size, nominal rate, decoder threads and read buffer");
    check(line.find("guest host threads 4 live 12 released, contexts 5 live 15 released, call-return unbalanced 0 "
                    "re-centred 2") != std::string::npos,
          "stats: guest attachments and translator contexts");
    check(FormatPlaybackStats({"h264", "software", 1920, 1080, 30.0}, first, 5.0).find("1 single thread, avio 0 KiB") !=
              std::string::npos,
          "stats: a single-threaded decoder");
    check(line.find("decoded 30.0/s, shown 29.6/s, empty polls 30.4/s, longest gap 70 ms (decoder late 20 ms)") != std::string::npos,
          "stats: decoded and shown rates, repeats, and the longest gap with the decoder's part of it");
    check(line.find("decode avg 10.0 ms peak 30.0 ms") != std::string::npos, "stats: decode average and peak");
    check(line.find("reads 280/s 1.00 MiB/s, callback avg 0.36 ms") != std::string::npos &&
              line.find("busy 10%") != std::string::npos,
          "stats: read callbacks, bytes and blocked share");
    check(line.find("a/v drift +7 ms worst -31 ms, game buffers 1984 ms of audio") != std::string::npos &&
              line.find("queues video 5 frames") != std::string::npos,
          "stats: audio/video drift apart from the audio the game buffers, and queue depths");
    PlaybackSample filling;
    filling.sync = {true, false, 640, 0, 0};
    check(FormatPlaybackStats({}, filling, 5.0).find("a/v game filling its audio buffer, 640 ms ahead") != std::string::npos,
          "stats: no drift is claimed while the game fills its audio buffer");
    check(line.find("gpu uploads 200, of held buffers 40, of reused buffers 0, held 2, forced 3") != std::string::npos,
          "stats: GPU uploads of the video buffers by owner, held and forced buffers");
    counters.decoded = 180;
    const PlaybackSample second = totals.Take(counters);
    check(second.decoded == 30 && second.shown == 0 && second.decode_peak_ns == 0 && second.shown_gap_peak_ns == 0 &&
              second.shown_gap_late_ns == 0,
          "stats: the next line counts only what is new and starts its peaks again");
    check(FormatPlaybackStats({}, PlaybackSample{}, 0.0).find("a/v n/a") != std::string::npos,
          "stats: no audio or video clock yet");
}

// A game that shows 30 fps video and takes 1024-sample 48 kHz audio frames until its own 2 s buffer is full, then as they
// play. `video_late_ms` delays every video frame from `late_from_ms` on.
struct SyncRun {
    Libraries::AvPlayer::SyncMeter meter;
    int64_t clip_ms, now_ms = 0, audio_frame = 0, video_frame = 0;

    explicit SyncRun(int64_t clip) : clip_ms(clip) { meter.Reset(clip); }

    void Play(int64_t for_ms, int64_t late_from_ms = -1, int64_t video_late_ms = 0) {
        for (const int64_t end = now_ms + for_ms; now_ms < end; ++now_ms) {
            const int64_t late = late_from_ms >= 0 && now_ms >= late_from_ms ? video_late_ms : 0;
            while (video_frame * 100 / 3 + late <= now_ms) {
                meter.OnVideo(video_frame * 100 / 3 % clip_ms);
                ++video_frame;
            }
            // Six times real time while the buffer fills.
            const int64_t wanted = std::min(now_ms * 6, now_ms + 2000);
            while (audio_frame * 1024 / 48 <= wanted) {
                meter.OnAudio(audio_frame * 1024 / 48 % clip_ms, now_ms);
                ++audio_frame;
            }
        }
    }
};

static void test_sync_meter() {
    using Reading = Libraries::AvPlayer::SyncMeter::Reading;
    {
        SyncRun run(60'000);
        check(!run.meter.Take().known, "sync: nothing is known before the first frames");
        run.Play(300);
        const Reading filling = run.meter.Take();
        check(filling.known && !filling.primed, "sync: a filling audio buffer gives no drift");
        run.Play(4'700);
        const Reading full = run.meter.Take();
        check(full.primed && std::llabs(full.drift_ms) <= 5 && std::llabs(full.worst_ms) <= 60,
              "sync: two seconds of audio the game buffers are no drift");
        check(full.ahead_ms > 1'900 && full.ahead_ms < 2'100, "sync: the game's audio buffer is measured, not assumed");
        run.Play(5'000);
        const Reading steady = run.meter.Take();
        check(steady.primed && std::llabs(steady.drift_ms) <= 5, "sync: steady playback keeps its drift at zero");
        check(!run.meter.Take().known, "sync: a line without new audio claims nothing");
    }
    {
        SyncRun run(60'000);
        run.Play(5'000);
        run.meter.Take();
        run.Play(5'000, 5'000, 250);
        const Reading late = run.meter.Take();
        check(late.primed && late.drift_ms <= -230 && late.drift_ms >= -270 && late.worst_ms <= -250,
              "sync: video that falls 250 ms behind the sound is reported as such");
    }
    {
        SyncRun run(6'000);
        run.Play(5'000);
        run.meter.Take();
        run.Play(5'000);
        const Reading looped = run.meter.Take();
        check(looped.primed && std::llabs(looped.drift_ms) <= 40 && std::llabs(looped.worst_ms) <= 100,
              "sync: a clip that loops, audio two seconds before video, is no drift");
        run.meter.Reset(6'000);
        check(!run.meter.Take().known, "sync: a new playback starts without the previous one's baseline");
    }
}

int main() {
    std::thread([] {
        std::this_thread::sleep_for(180s);
        std::puts("FAIL: the test hangs");
        std::fflush(stdout);
        std::_Exit(1);
    }).detach();

    if (const char* media = std::getenv("AVPLAYER_TEST_MEDIA")) {
        g_media_dir = media;
    }
    Core::Loader::SymbolsResolver resolver;
    RegisterLib(&resolver);
    Api a;

    test_abi();
    test_tuning();
    test_playback_stats();
    test_sync_meter();
    test_registry();
    test_log_callback(a);
    test_invalid_handles(a);
    test_init(a);
    if (!g_media_dir.empty()) {
        std::this_thread::sleep_for(100ms);
        const int baseline = thread_count();
        test_media(a, baseline);
        test_eof_lifecycle(a, baseline);
        test_jump_complete(a, baseline);
        test_stop_is_not_eof(a, baseline);
        test_looping(a, baseline);
        test_looping_large_clip(a, baseline);
        test_file_replacement(a, baseline);
        test_avio_reads();
        test_direct_conversion(a, baseline);
        test_close_variants(a, baseline);
        test_decode_ahead(a, baseline);
        test_late_frame_drop(a, baseline);
        test_shown_buffer_hold(a, baseline);
        test_held_buffers_never_starve(a, baseline);
        test_demux_queue_bound(a, baseline);
        test_eof_with_held_frame(a, baseline);
        test_pause_jump_with_queue(a, baseline);
        test_stop_close_with_queue(a, baseline);
        test_pause_against_buffering(a, baseline);
        test_eof_while_paused(a, baseline);
        test_stop_against_pause(a, baseline);
        check(wait_until([] { return g_detached_workers.load() == g_attached_workers.load(); }),
              "every worker of every closed player released its guest attachment");
    } else {
        std::puts("media tests skipped: AVPLAYER_TEST_MEDIA is not set");
    }
#ifdef SOS_GUEST_TEST_TRANSLATED
    test_guest_call_adapter();
#endif
    std::printf(failures ? "%d failure(s)\n" : "all AvPlayer tests passed\n", failures);
    std::fflush(stdout);
    std::_Exit(failures ? 1 : 0);
}
