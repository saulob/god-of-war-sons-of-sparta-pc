// SOS-8RNBA6 map photo freeze: the production GPU command watch (gpu/shim/common/fault_watch.h) on live threads, the
// write-fault path the product really uses (signals on the faulting thread, GPU-side threads served inline), and the
// photo readback path, checked in the renderer sources. No window, GPU or game.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/fault_watch.h"

#define SOS_STRING_(x) #x
#define SOS_STRING(x) SOS_STRING_(x)

namespace fs = std::filesystem;
using namespace DcpFaultWatch;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& name) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", name.c_str());
    }
}

std::string Describe(const State& state, std::int64_t now) {
    char text[512];
    DcpFaultWatch::Describe(state, now, text, sizeof(text));
    return text;
}

bool Has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string Source(const char* path) {
    std::ifstream in(fs::path(SOS_STRING(SOS_SOURCE_DIR)) / path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    text.erase(std::remove(text.begin(), text.end(), char(13)), text.end());
    return text;
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
    const auto begin = text.find(from);
    if (begin == std::string::npos) return {};
    const auto end = text.find(to, begin + from.size());
    return text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
}

bool Before(const std::string& text, const std::string& first, const std::string& second) {
    const auto a = text.find(first);
    const auto b = text.find(second);
    return a != std::string::npos && b != std::string::npos && a < b;
}

void Waits() {
    State state;
    const auto idle = Describe(state, 5000);
    Check(Has(idle, "GPU commands: 0 waiting -1 ms, last taken -1 ms ago, 0 run; draw pipe drain -1 ms") &&
              !Has(idle, "NOT TAKEN"),
          "an idle watch reports nothing pending");

    state.command_waiters = 1;
    state.command_wait_since = 1000;
    Check(!Has(Describe(state, 2500), "NOT TAKEN"), "a wait shorter than 2 s is not flagged");
    Check(Has(Describe(state, 3500), "1 waiting 2500 ms, last taken -1 ms ago") && Has(Describe(state, 3500), "NOT TAKEN"),
          "a 2.5 s wait with no command ever taken is flagged");
    state.command_taken = 900;
    Check(Has(Describe(state, 3500), "; GPU COMMANDS NOT TAKEN"), "no command taken since the wait began is flagged");
    state.command_taken = 3000;
    Check(!Has(Describe(state, 3500), "NOT TAKEN"),
          "a GPU thread that took a command during the wait is not flagged (a slow command is not a stuck queue)");
    state.drain_since = 1200;
    Check(Has(Describe(state, 3500), "draw pipe drain 2300 ms"), "a draw pipe drain in progress is reported");
}

void SmallBuffer() {
    State state;
    char text[24];
    DcpFaultWatch::Describe(state, 99999, text, sizeof(text));
    Check(std::string(text).size() < sizeof(text), "a small buffer is never overrun");
    DcpFaultWatch::Describe(state, 1, nullptr, 0);
}

// Guest threads wait on GPU commands that a GPU thread on another thread does not take, then takes: the watch, read
// meanwhile, must flag only the first phase, and every scope must clear afterwards.
void LiveQueue() {
    State state;
    std::mutex mutex;
    std::condition_variable cv;
    int phase = 0;
    std::atomic<int> waiting{0};
    std::vector<std::thread> waiters;
    for (int i = 0; i < 3; ++i) {
        waiters.emplace_back([&] {
            CommandWaitScope wait{state};
            waiting.fetch_add(1);
            std::unique_lock lock{mutex};
            cv.wait_for(lock, std::chrono::seconds(10), [&] { return phase == 2; });
        });
    }
    std::thread gpu([&] {
        std::unique_lock lock{mutex};
        cv.wait_for(lock, std::chrono::seconds(10), [&] { return phase >= 1; });
        NoteCommandTaken(state);
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (waiting.load() < 3 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Check(waiting.load() == 3, "the waiting threads entered their scopes");
    const auto stuck = Describe(state, NowMs() + 2500);
    Check(Has(stuck, "3 waiting") && Has(stuck, "0 run") && Has(stuck, "NOT TAKEN"),
          "waiters on a GPU thread that takes nothing are flagged");
    {
        std::lock_guard lock{mutex};
        phase = 1;
    }
    cv.notify_all();
    gpu.join();
    Check(!Has(Describe(state, NowMs() + 2500), "NOT TAKEN"), "the flag ends once the GPU thread takes a command");
    {
        std::lock_guard lock{mutex};
        phase = 2;
    }
    cv.notify_all();
    for (auto& thread : waiters) thread.join();
    const auto after = Describe(state, NowMs() + 2500);
    Check(Has(after, "GPU commands: 0 waiting -1 ms") && Has(after, "1 run") && !Has(after, "NOT TAKEN"),
          "every wait clears when the threads move on");
}

void ConcurrentWaiters() {
    State state;
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 20000; ++i) {
                CommandWaitScope wait{state};
                if (state.command_waiters.load() < 1 || state.command_wait_since.load() == 0) bad.fetch_add(1);
            }
        });
    }
    for (auto& thread : threads) thread.join();
    Check(bad.load() == 0, "a waiter always sees itself counted with a start time");
    Check(state.command_waiters.load() == 0 && state.command_wait_since.load() == 0,
          "concurrent command waits balance to none");
}

// The product tracks guest writes with signals on the faulting thread (SignalImpl) on Windows and Linux. The
// userfaultfd variant serves every fault on one thread and would send the GPU command thread's own faults to it
// as a command: it must stay unused until that is resolved.
void FaultPath() {
    const auto pages = Source("gpu/shadps4/video_core/page_manager.cpp");
    const auto ctor = Between(pages, "PageManager::PageManager(Vulkan::Rasterizer* rasterizer_) {", "}");
    Check(Has(ctor, "impl = std::make_unique<SignalImpl>(rasterizer_);") && !Has(pages, "make_unique<UffdImpl>") &&
              !Has(pages, "UffdImpl>("),
          "write faults are served by signals on the faulting thread, never by the userfaultfd thread");
    const auto handler = Between(pages, "static bool GuestFaultSignalHandler(", "template <bool track, bool is_read>");
    Check(Before(handler, "const auto is_gpu_thread = rasterizer->IsGpuSideThread();",
                 "return rasterizer->OnWriteFault(addr, is_gpu_thread);"),
          "a write fault is served with the caches held when the faulting thread owns them");

    const auto raster = Source("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    Check(Has(Between(raster, "bool Rasterizer::IsGpuSideThread() const {", "}"), "return OnStageA() || DrawPipe::OnStageB();"),
          "the GPU command thread and the draw recording thread both count as cache owners");
    const auto fault = Between(raster, "bool Rasterizer::OnWriteFault(VAddr addr, bool assume_locks) {", "bool Rasterizer::ReadMemory(");
    Check(Before(fault, "DrainDrawPipe();", "InvalidateGuestWrite(addr, 8, assume_locks, true)"),
          "the GPU command thread drains the draw recording thread before it serves its own fault");

    const auto buffers = Source("gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp");
    const auto read = Between(buffers, "void BufferCache::ReadMemory(", "void BufferCache::DownloadMemory(");
    Check(Before(read, "if (assume_locks) {\n        flush_request();", "liverpool->SendCommand<true>(std::move(flush_request));"),
          "an owner's fault flushes GPU data inline; only other threads wait for a GPU command");
    const auto invalidate = Source("gpu/shadps4/video_core/buffer_cache/memory_tracker.h");
    const auto region = Between(invalidate, "void InvalidateRegion(", "void ForEachUploadRange(");
    Check(Before(region, "std::scoped_lock lk{manager->lock};", "}();") && Before(region, "}();", "on_flush();"),
          "no tracker lock is held while a fault waits for the GPU thread");

    const auto loader = Source("src/loader.c");
    const auto posix = Between(loader, "static void posix_fault_handler(", "if (sig == SIGILL");
    Check(Before(posix, "runtime_thread_note_fault_begin(", "dcpgpu_handle_fault(uc_void, si->si_addr)") &&
              Before(posix, "dcpgpu_handle_fault(uc_void, si->si_addr)", "runtime_thread_note_fault_end(fault_wait);"),
          "on Linux a guest write fault is served on its thread and shown by the stall report while it waits");
}

void WatchWiring() {
    const auto send = Between(Source("gpu/shadps4/video_core/amdgpu/liverpool.h"), "void SendCommand(auto&& func)", "} else {");
    Check(Before(send, "DcpFaultWatch::CommandWaitScope noted;", "sem.acquire();"),
          "a thread waiting on a GPU command is noted while it waits");
    const auto process = Between(Source("gpu/shadps4/video_core/amdgpu/liverpool.cpp"), "void Liverpool::ProcessCommands()",
                                 "void Liverpool::Process(");
    Check(Before(process, "DcpFaultWatch::NoteCommandTaken();", "callback();"), "the GPU thread notes each command it takes");
    const auto drain = Between(Source("gpu/shadps4/video_core/renderer_vulkan/vk_draw_pipe.h"), "void Drain(", "[[nodiscard]] u64 Head()");
    Check(Before(drain, "== head) {\n            return;", "DcpFaultWatch::DrainScope noted;"),
          "only a drain that has to wait is noted");
    const auto report = Between(Source("src/runtime_stall.c"), "void sos_stall_report(", "static void print_progress(");
    Check(Before(report, "dcpgpu_fault_watch_summary(progress, sizeof(progress));", "runtime_thread_diag_dump();"),
          "the frame stall report prints the watch before the thread dumps");
    Check(Has(Source("gpu/shim/dcp_startup_watch.cpp"),
              "DcpFaultWatch::Describe(DcpFaultWatch::Global(), DcpFaultWatch::NowMs(), out, size);"),
          "the video core describes the global watch");
}

// ReadPixels lands in a linear image the guest CPU reads: the copy is waited for where it is recorded and reaches RAM
// through the backing view, so it neither waits on the guest later nor write-faults.
void PhotoReadbackPath() {
    Check(Has(Source("gpu/shadps4/video_core/texture_cache/texture_cache.h"), "static constexpr bool deferred_readbacks = false;"),
          "image readbacks are synchronous in this build");
    const auto cache = Source("gpu/shadps4/video_core/texture_cache/texture_cache.cpp");
    const auto process = Between(cache, "void TextureCache::ProcessDownloadImages()", "std::optional<TextureCache::PendingDownload>");
    const auto sync = process.substr(std::min(process.size(), process.rfind("std::unique_lock lk{download_images_mutex};")));
    Check(Before(sync, "scheduler.Finish();", "PublishDownload(download);"), "a readback is published after its copy finished");
    const auto publish = Between(cache, "void TextureCache::PublishDownload(", "void TextureCache::MarkDirtyIfEdgesModified(");
    Check(Has(publish, "TryWriteBacking") && !Has(publish, "memcpy"), "readback data reaches guest memory without a fault");
    Check(Has(Source("gpu/shim/core/emulator_settings.h"), "bool IsReadbackLinearImagesEnabled() { return true; }"),
          "linear images are read back");
}

} // namespace

int main() {
    Waits();
    SmallBuffer();
    LiveQueue();
    ConcurrentWaiters();
    FaultPath();
    WatchWiring();
    PhotoReadbackPath();
    std::printf("map screenshots: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
