#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "bug_report.h"
#include "session_outcome.h"
#include "game_profile.h"
#include "log_scrubber.h"

extern "C" {
#include "cxx_exception_type.h"
#include "runtime_log.h"
int sos_crash_dump_path(char* out, size_t size, const char* log_path, int attempt);
const char* sos_crash_code_name(uint32_t code);
}

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

namespace fs = std::filesystem;
using namespace sos;

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& label) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", label.c_str());
    }
}

void WriteFile(const fs::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), std::streamsize(content.size()));
}

void WriteMinidump(const fs::path& path, size_t size, const char magic[4] = "MDMP") {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    std::string buf(std::min<size_t>(size, 65536), '\0');
    if (size >= 4) std::memcpy(buf.data(), magic, 4);
    size_t remaining = size;
    bool first = true;
    while (remaining > 0) {
        const size_t chunk = std::min(remaining, buf.size());
        if (!first && chunk >= 4) std::memset(buf.data(), 0, 4);
        out.write(buf.data(), std::streamsize(chunk));
        remaining -= chunk;
        first = false;
    }
}

void SetWriteTimeOffset(const fs::path& path, int seconds_from_now) {
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    fs::last_write_time(path, now + std::chrono::seconds(seconds_from_now), ec);
}

ReportFacts SampleFacts() {
    return {"0.1.0", "CUSA57767 1.01", "1.01", "CUSA57767", "Windows 11 (build 26200)"};
}

void TestDumpNamingAndPath(const fs::path& dir) {
    Check(DumpNameOf("sons_of_sparta_005.log") == "sons_of_sparta_005.dmp", "valid log maps to matching .dmp");
    Check(DumpNameOf("sons_of_sparta_12345.log") == "sons_of_sparta_12345.dmp", "5-digit log maps to .dmp");
    Check(DumpNameOf("sons_of_sparta_05.log").empty(), "2-digit log name rejected");
    Check(DumpNameOf("other_005.log").empty(), "unrelated prefix rejected");
    Check(DumpNameOf("../sons_of_sparta_005.log").empty(), "path traversal rejected");

    char out[260] = {};
    Check(sos_crash_dump_path(out, sizeof(out), "C:\\logs\\sons_of_sparta_007.log", 1) == 1 &&
              std::string(out) == "C:\\logs\\sons_of_sparta_007.dmp",
          "crash_guard attempt 1 dump path matches log stem");
    Check(sos_crash_dump_path(out, sizeof(out), "C:\\logs\\sons_of_sparta_007.log", 2) == 1 &&
              std::string(out) == "C:\\logs\\sons_of_sparta_007_2.dmp",
          "crash_guard attempt 2 dump path appends _2");

    // Verify runtime_log_create reserves numbers held by existing .dmp and _2.dmp files independently.
    const fs::path reserve_dir = dir / "reserve_dmp";
    fs::create_directories(reserve_dir);
    WriteMinidump(reserve_dir / "sons_of_sparta_041.dmp", 64);
    char created_path[4200] = {};
    void* handle = nullptr;
    int ok = runtime_log_create(reserve_dir.string().c_str(), nullptr, created_path, sizeof(created_path), &handle);
    Check(ok == 1, "runtime_log_create succeeds with existing .dmp");
#ifdef _WIN32
    if (ok && handle) CloseHandle(static_cast<HANDLE>(handle));
#endif
    Check(std::string(created_path).find("sons_of_sparta_042.log") != std::string::npos,
          "new log skips number reserved by sons_of_sparta_041.dmp -> 042.log");

    const fs::path reserve_dir2 = dir / "reserve_dmp2";
    fs::create_directories(reserve_dir2);
    WriteMinidump(reserve_dir2 / "sons_of_sparta_050_2.dmp", 64);
    handle = nullptr;
    ok = runtime_log_create(reserve_dir2.string().c_str(), nullptr, created_path, sizeof(created_path), &handle);
    Check(ok == 1, "runtime_log_create succeeds with existing _2.dmp");
#ifdef _WIN32
    if (ok && handle) CloseHandle(static_cast<HANDLE>(handle));
#endif
    Check(std::string(created_path).find("sons_of_sparta_051.log") != std::string::npos,
          "new log skips number reserved by sons_of_sparta_050_2.dmp -> 051.log");
}

void TestDumpValidationRules(const fs::path& dir) {
    const fs::path logs = dir / "validation";
    fs::create_directories(logs);
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    const fs::path log_path = logs / "sons_of_sparta_005.log";
    WriteFile(log_path, "[run] God of War: Sons of Sparta PC\nRuntime: Unity bootstrap entered\nCRASH: access violation\n");
    SetWriteTimeOffset(log_path, -10);

    GameLog log;
    log.path = log_path;
    log.name = "sons_of_sparta_005.log";
    log.written = now - 10;
    log.bytes = 120;

    // Missing dump
    const fs::path dump_path = logs / "sons_of_sparta_005.dmp";
    Check(CheckCrashDump(log, dump_path, now) == DumpProblem::kMissing, "missing dump reported as kMissing");

    // Valid same-run MDMP dump
    WriteMinidump(dump_path, 4096);
    SetWriteTimeOffset(dump_path, -12);
    Check(CheckCrashDump(log, dump_path, now) == DumpProblem::kNone, "valid same-run MDMP dump accepted");

    // Different-run dump name rejected
    const fs::path other_dump = logs / "sons_of_sparta_004.dmp";
    WriteMinidump(other_dump, 4096);
    SetWriteTimeOffset(other_dump, -12);
    Check(CheckCrashDump(log, other_dump, now) == DumpProblem::kNotThisLog, "different-run dump name rejected");

    // Dump in another directory rejected
    const fs::path sub = logs / "sub";
    fs::create_directories(sub);
    const fs::path sub_dump = sub / "sons_of_sparta_005.dmp";
    WriteMinidump(sub_dump, 4096);
    SetWriteTimeOffset(sub_dump, -12);
    Check(CheckCrashDump(log, sub_dump, now) == DumpProblem::kNotThisLog, "dump outside log directory rejected");

    // Old dump (> 120 s away from log) rejected
    SetWriteTimeOffset(dump_path, -500);
    Check(CheckCrashDump(log, dump_path, now) == DumpProblem::kNotThisLog, "old dump (>120s) rejected");

    // Future / unreasonable timestamp dump rejected
    SetWriteTimeOffset(dump_path, 600);
    GameLog future_log = log;
    future_log.written = now + 590;
    Check(CheckCrashDump(future_log, dump_path, now) == DumpProblem::kNotThisLog, "future timestamp dump rejected");

    // Zero-size dump rejected
    WriteFile(dump_path, "");
    SetWriteTimeOffset(dump_path, -10);
    Check(CheckCrashDump(log, dump_path, now) == DumpProblem::kEmpty, "zero-size dump rejected");

    // Too small (< 32 bytes) rejected
    WriteMinidump(dump_path, 16);
    SetWriteTimeOffset(dump_path, -10);
    Check(CheckCrashDump(log, dump_path, now) == DumpProblem::kNotADump, "dump below 32 bytes rejected");

    // Renamed .dmp without MDMP magic rejected
    WriteMinidump(dump_path, 256, "TEXT");
    SetWriteTimeOffset(dump_path, -10);
    Check(CheckCrashDump(log, dump_path, now) == DumpProblem::kNotADump, "renamed .dmp without MDMP magic rejected");

    // Oversize dump (> 8 MiB) rejected
    WriteMinidump(dump_path, kMostDumpBytes + 1);
    SetWriteTimeOffset(dump_path, -10);
    Check(CheckCrashDump(log, dump_path, now) == DumpProblem::kTooLarge, "oversize dump (>8 MiB) rejected");

    // Directory masquerading as .dmp rejected
    fs::remove(dump_path);
    fs::create_directory(dump_path);
    Check(CheckCrashDump(log, dump_path, now) == DumpProblem::kNotAFile, "directory named .dmp rejected");
    fs::remove(dump_path);
}

void TestSameExecutionAndOptionalAttachment(const fs::path& dir) {
    const fs::path logs = dir / "same_exec";
    fs::create_directories(logs);
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    // Run A crashed and produced log 001 + dump 001
    const fs::path log_a = logs / "sons_of_sparta_001.log";
    const fs::path dump_a = logs / "sons_of_sparta_001.dmp";
    WriteFile(log_a, "[run] God of War: Sons of Sparta PC\nRuntime: Unity bootstrap entered\n"
                     "CRASH: access violation (0xc0000005)\n  phase=guest entry, render 1920x1080 (native) 16:9\n"
                     "  minidump: sons_of_sparta_001.dmp (next to this log)\n");
    WriteMinidump(dump_a, 512);
    SetWriteTimeOffset(log_a, -40);
    SetWriteTimeOffset(dump_a, -41);

    // Run B started later without crashing (log 002, no dump)
    const fs::path log_b = logs / "sons_of_sparta_002.log";
    WriteFile(log_b, "[run] God of War: Sons of Sparta PC\nRuntime: Unity bootstrap entered\n"
                     "Startup: first present +1200 ms\n");
    SetWriteTimeOffset(log_b, -5);

    const std::vector<GameLog> found = FindGameLogs(logs, {}, kMostGameLogs, now);
    Check(found.size() == 2, "both runs discovered");
    if (found.size() != 2) return;

    const GameLog& run_b = found[0];
    const GameLog& run_a = found[1];
    Check(run_b.name == "sons_of_sparta_002.log", "newest run B is first");
    Check(!run_b.Crashed(), "healthy run B does not show Crash detected");
    Check(!run_b.crash.has_value() && !run_b.CanAttachCrash(), "run A dump is never attached to run B");

    Check(run_a.name == "sons_of_sparta_001.log", "crashed run A is second");
    Check(run_a.Crashed(), "crashed run A shows Crash detected");
    Check(run_a.CanAttachCrash(), "crashed run A can attach its matching dump");
    Check(DefaultAttachCrashReport(run_a), "crash attachment defaults on for valid crash dump");
    Check(!DefaultAttachCrashReport(run_b), "crash attachment defaults off when no dump");

    const PrivateFacts priv{};
    const ReportFacts facts = SampleFacts();

    // Optional attachment disabled: report builds cleanly without dump
    const auto pkg_no_dump = BuildBugReportPackage("Crashed during combat encounter.", run_a, facts, priv, false, now);
    Check(pkg_no_dump.has_value(), "report without dump attachment builds");
    if (pkg_no_dump) {
        Check(!pkg_no_dump->crash_dump.has_value(), "disabled attachment omits crash_dump");
        Check(pkg_no_dump->Value("dump_available") == "yes", "metadata still notes dump_available=yes");
        Check(pkg_no_dump->Value("dump_included") == "no", "metadata records dump_included=no");
        const std::string json = BugReportRequestJson(*pkg_no_dump);
        Check(json.find("\"dump_file\"") == std::string::npos, "JSON omits dump_file when disabled");
    }

    // Optional attachment enabled: includes dump metadata
    const auto pkg_with_dump = BuildBugReportPackage("Crashed during combat encounter.", run_a, facts, priv, true, now);
    Check(pkg_with_dump.has_value(), "report with dump attachment builds");
    if (pkg_with_dump) {
        Check(pkg_with_dump->crash_dump.has_value(), "enabled attachment populates crash_dump");
        Check(pkg_with_dump->Value("dump_included") == "yes", "metadata records dump_included=yes");
        Check(pkg_with_dump->Value("crash_detected") == "yes", "metadata records crash_detected=yes");
        Check(pkg_with_dump->Value("crash_kind") == "generic_crash", "generic crash is not mislabeled as device lost");
        Check(pkg_with_dump->Value("device_lost") == "no", "generic crash has device_lost=no");
        Check(pkg_with_dump->Value("device_lost_reason").empty(), "generic crash has empty device_lost_reason");
        Check(pkg_with_dump->Value("last_startup_stage") == "guest entry", "last startup stage extracted from crash context");
        const std::string json = BugReportRequestJson(*pkg_with_dump);
        Check(json.find("\"dump_file\":\"sons_of_sparta_001.dmp\"") != std::string::npos, "JSON carries dump_file");
        Check(json.find("\"dump_bytes\":512") != std::string::npos, "JSON carries dump_bytes");
    }

    // Normal report without any dump works cleanly
    const auto pkg_normal = BuildBugReportPackage("Minor visual glitch in main menu.", run_b, facts, priv, true, now);
    Check(pkg_normal.has_value(), "normal non-crash report without dump succeeds");
    if (pkg_normal) {
        Check(!pkg_normal->crash_dump.has_value(), "normal report has no dump");
        Check(pkg_normal->Value("crash_detected") == "no", "normal report has crash_detected=no");
        Check(pkg_normal->Value("dump_available") == "no", "normal report has dump_available=no");
    }

    // Deleted / unreadable dump right before build does NOT break report creation
    fs::remove(dump_a);
    const auto pkg_after_remove = BuildBugReportPackage("Dump disappeared before sending.", run_a, facts, priv, true, now);
    Check(pkg_after_remove.has_value(), "missing dump at build time does not break report creation");
    if (pkg_after_remove) {
        Check(!pkg_after_remove->crash_dump.has_value(), "disappeared dump is safely ignored");
        Check(pkg_after_remove->Value("dump_included") == "no", "disappeared dump marks dump_included=no");
    }
}

void TestDeviceLostDiagnostics() {
    // 1. Generic crash mentioning Vulkan must NOT be labeled device lost.
    const std::string generic_log =
        "[run] God of War: Sons of Sparta PC\n"
        "Renderer: selected Vulkan, active Vulkan\n"
        "GPU: selected NVIDIA GeForce RTX 4070\n"
        "CRASH: access violation (0xc0000005)\n"
        "  phase=guest entry, render 1920x1080 (native) 16:9\n";
    const LogDiagnostics g = AnalyzeLogDiagnostics(generic_log);
    Check(g.crash_detected, "generic crash sets crash_detected");
    Check(g.crash_kind == CrashKind::kGenericCrash, "generic Vulkan-mentioning crash stays generic_crash");
    Check(!g.device_lost, "generic crash does not set device_lost");
    Check(g.device_lost_reason.empty(), "generic crash has no fabricated device_lost_reason");
    Check(!g.device_fault_available, "generic crash has no fault data");

    // 2. Authoritative root device-lost wins over later device-lost / secondary lines; fault data captured & bounded.
    std::string huge_desc(600, 'A');
    const std::string dl_log =
        "[run] God of War: Sons of Sparta PC\n"
        "GPU: selected AMD Radeon RX 7800 XT\n"
        "GPU device lost: first detected in vkQueueSubmit (site flush), VkResult VK_ERROR_DEVICE_LOST (-4), thread 42, draw tick 120, last submitted draw tick 121\n"
        "GPU timelines: draw submitted 121 completed 118; present submitted 50 completed 50\n"
        "Device fault: " + huge_desc + "\n"
        "Device fault: invalid read at 0xdeadbeef (precision 0x1000)\n"
        "Device fault: 2 vendor records, first 0x1234 data 0x5678: shader page fault\n"
        "GPU device lost: vkAcquireNextImageKHR on thread 77 stopped, a consequence of the first report\n"
        "GPU device lost: first detected in vkQueuePresentKHR (site present), VkResult VK_ERROR_DEVICE_LOST (-4), thread 99\n"
        "Runtime: GPU device lost: first detected in vkQueueSubmit; the process ends with status 25\n"
        "Startup phase: first present\n";
    const LogDiagnostics dl = AnalyzeLogDiagnostics(dl_log);
    Check(dl.crash_detected, "device-lost exit sets crash_detected");
    Check(dl.crash_kind == CrashKind::kDeviceLost, "device-lost exit classified as device_lost");
    Check(dl.device_lost, "device_lost is true");
    Check(dl.device_lost_reason.find("vkQueueSubmit (site flush)") != std::string::npos,
          "authoritative first root cause preserved");
    Check(dl.device_lost_reason.find("vkQueuePresentKHR") == std::string::npos,
          "later device-lost line never replaces authoritative root cause");
    Check(dl.device_lost_reason.find("draw submitted 121 completed 118") != std::string::npos,
          "timeline ticks included in device-lost reason");
    Check(dl.device_fault_available, "VK_EXT_device_fault marked available");
    Check(dl.device_fault_summary.size() <= 512, "large fault data is bounded");
    Check(dl.device_fault_summary.find("invalid read at 0xdeadbeef") != std::string::npos, "fault address included");
    Check(dl.last_startup_stage == "first present", "last startup stage captured");

    // 3. Absence of VK_EXT_device_fault remains valid.
    const std::string no_fault_log =
        "GPU device lost: first detected in vkWaitForFences (site acquire), VkResult VK_ERROR_DEVICE_LOST (-4), thread 12\n"
        "GPU timelines: draw submitted 10 completed 9\n"
        "Device fault: unavailable (no VK_EXT_device_fault)\n"
        "Runtime: GPU device lost: first detected in vkWaitForFences; the process ends with status 25\n";
    const LogDiagnostics nf = AnalyzeLogDiagnostics(no_fault_log);
    Check(nf.device_lost && nf.crash_kind == CrashKind::kDeviceLost, "device lost valid without VK_EXT_device_fault");
    Check(!nf.device_fault_available, "unavailable VK_EXT_device_fault marks device_fault_available=false");
    Check(nf.device_fault_status == "unavailable", "unavailable fault status recorded");

    // 4. Device lost followed by crash exception.
    const std::string dl_crash =
        "GPU device lost: first detected in vkQueueSubmit (site submit), VkResult VK_ERROR_DEVICE_LOST (-4), thread 5\n"
        "CRASH: access violation (0xc0000005)\n";
    const LogDiagnostics dlc = AnalyzeLogDiagnostics(dl_crash);
    Check(dlc.crash_kind == CrashKind::kDeviceLostCrash, "device lost + CRASH classified as device_lost_crash");

    // 5. Manual report with prior device-lost line (no fatal exit / crash line).
    const std::string prior_dl =
        "GPU device lost: first detected in vkQueueSubmit (site submit), VkResult VK_ERROR_DEVICE_LOST (-4), thread 5\n";
    const LogDiagnostics pdl = AnalyzeLogDiagnostics(prior_dl);
    Check(pdl.crash_kind == CrashKind::kManualWithPriorDeviceLost, "prior device lost classified distinctly");
    Check(!pdl.crash_detected, "manual report without fatal exit does not fabricate crash_detected");
}

// The GPU trace (gpu/shim/common/gpu_trace.cpp) prints one "GPU trace: summary: " line per process. The report keeps it
// bounded, carries it after a device loss in device_fault_summary (no new field: the deployed service refuses unknown
// ones), never lets it replace the root cause and never calls an assertion's trace a device loss.
void TestGpuTraceSummary(const fs::path& dir) {
    const std::string summary =
        "Vulkan device lost; last event: draw submit tick 812, 1 waits (first 299), result -4; unfinished draw tick 810 "
        "(2 unfinished), 3 pipelines: cs 0x7d39f28a, vs 0xba848b76 ps 0xb1b00b34";
    std::string trace = "GPU trace: Vulkan device lost, detected on thread 4242 (GpuCommandProcessor)\n"
                        "GPU trace: summary: " + summary + "\n";
    for (int i = 0; i < 900; ++i) {
        trace += "GPU trace:   #" + std::to_string(i) + " tid 4242 blocking wait for draw tick 810 (completed 809)\n";
    }
    trace += "GPU trace: summary: a later summary is never the failure's\nGPU trace: end (903 lines)\n";
    const std::string root =
        "GPU device lost: first detected in vkQueueSubmit (site submit), VkResult VK_ERROR_DEVICE_LOST (-4), thread 4242, "
        "draw tick 812, last submitted draw tick 811\nGPU timelines: draw submitted 811 completed 809\n";
    const std::string end = "Runtime: GPU device lost: first detected in vkQueueSubmit; the process ends with status 25\n";

    const LogDiagnostics plain = AnalyzeLogDiagnostics(root + trace + "Device fault: unavailable (no VK_EXT_device_fault)\n" + end);
    Check(plain.device_lost && plain.crash_kind == CrashKind::kDeviceLost, "a long GPU trace keeps the device-lost exit");
    Check(plain.gpu_trace_summary == summary, "the first GPU trace summary line is extracted");
    Check(plain.device_fault_summary == "GPU trace: " + summary, "without driver fault data the trace summary is the fault detail");
    Check(plain.device_lost_reason.starts_with("GPU device lost: first detected in vkQueueSubmit (site submit)") &&
              plain.device_lost_reason.find("GPU trace") == std::string::npos,
          "the trace never replaces the device-lost root cause");

    const LogDiagnostics faulted = AnalyzeLogDiagnostics(root + trace + "Device fault: " + std::string(600, 'B') +
                                                         "\nDevice fault: invalid read at 0xdeadbeef (precision 0x1000)\n" + end);
    Check(faulted.device_fault_available && faulted.device_fault_summary.size() <= 512, "fault and trace stay within 512");
    Check(faulted.device_fault_summary.starts_with("BBBB") &&
              faulted.device_fault_summary.find("; GPU trace: " + summary) != std::string::npos,
          "the driver's fault comes first and the trace summary keeps its room");

    const std::string long_summary(400, 'L');
    const LogDiagnostics bounded = AnalyzeLogDiagnostics(root + "GPU trace: summary: " + long_summary + "\n" + end);
    Check(bounded.gpu_trace_summary.size() == 200, "the trace summary is bounded to 200 characters");

    const LogDiagnostics assertion = AnalyzeLogDiagnostics(
        "GPU trace: summary: GPU assertion failed; last event: heap 1 went over its budget\n"
        "STOP: GPU library assertion failed (see GPU log above)\n");
    Check(assertion.gpu_trace_summary.starts_with("GPU assertion failed") && !assertion.device_lost &&
              assertion.device_fault_summary.empty(),
          "an assertion's trace summary is read without calling it a device loss");

    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    const fs::path logs = dir / "trace_logs";
    fs::create_directories(logs);
    WriteFile(logs / "sons_of_sparta_007.log", "[run] God of War: Sons of Sparta PC\nRuntime: Unity bootstrap entered\n" +
                                                   root + trace + "Device fault: unavailable (no VK_EXT_device_fault)\n" + end);
    const std::vector<GameLog> found = FindGameLogs(logs, {}, kMostGameLogs, now);
    Check(found.size() == 1, "the traced log is found");
    if (found.size() != 1) return;
    const auto package = BuildBugReportPackage("The game stopped in combat.", found[0], SampleFacts(), PrivateFacts{}, false, now);
    Check(package.has_value(), "a report of the traced log builds");
    if (!package) return;
    Check(package->Value("device_lost") == "yes" && package->Value("device_fault_available") == "no" &&
              package->Value("device_fault_summary") == "GPU trace: " + summary,
          "the report carries the trace summary in device_fault_summary without driver fault data");
    const std::string json = BugReportRequestJson(*package);
    Check(json.find("gpu_trace") == std::string::npos, "the request carries no new field for the trace");
}

void TestScrubberPrivacy() {
    PrivateFacts facts;
    facts.user_names = {"SauloSecretUser"};
    facts.machine_names = {"SPARTA-DEV-PC"};
    facts.profile_folders = {"C:\\Users\\SauloSecretUser"};
    facts.install_folders = {"S:\\VisualStudio\\repos\\god-of-war-sons-of-sparta-pc"};
    const std::string raw =
        "Log: C:\\Users\\SauloSecretUser\\Documents\\save.bin\n"
        "Install: S:\\VisualStudio\\repos\\god-of-war-sons-of-sparta-pc\\boot.bin\n"
        "User SauloSecretUser on SPARTA-DEV-PC token=abc12345 ip=192.168.1.42 Vulkan 1.3.280\n";
    const std::string scrubbed = ScrubText(raw, facts);
    Check(scrubbed.find("SauloSecretUser") == std::string::npos, "username scrubbed");
    Check(scrubbed.find("SPARTA-DEV-PC") == std::string::npos, "machine name scrubbed");
    Check(scrubbed.find("abc12345") == std::string::npos, "secret token scrubbed");
    Check(scrubbed.find("192.168.1.42") == std::string::npos, "IPv4 scrubbed");
    Check(scrubbed.find("Vulkan 1.3.280") != std::string::npos, "Vulkan version preserved");
}

// The Android log copies and the Bug Report hide the online identity token wherever a log line holds it.
void TestScrubberIdentitySecret(const fs::path& dir) {
    const fs::path user = dir / "identity-user";
    fs::create_directories(user);
    const std::string token(64, 'a');
    Check(GatherPrivateFacts({}, user).secrets.empty() && !fs::exists(user / "sos_online_identity.ini"),
          "no identity file: no secret, and none is created");
    WriteFile(user / "sos_online_identity.ini", "; private\r\ntoken=" + token + "\r\n");
    const PrivateFacts facts = GatherPrivateFacts({}, user);
    Check(facts.secrets.size() == 1 && facts.secrets[0] == token, "the identity token is a secret");
    const std::string scrubbed = ScrubText("[native] lobby hello " + token + " ok\n", facts);
    Check(scrubbed.find(token) == std::string::npos && scrubbed.find("<secret>") != std::string::npos,
          "the identity token is replaced in a log line");
    WriteFile(user / "sos_online_identity.ini", "token=NOT-A-TOKEN\n");
    Check(GatherPrivateFacts({}, user).secrets.empty(), "a damaged identity file adds no secret");
}

} // namespace

unsigned char g_fake_memory[512];
int ReadFakeMemory(uintptr_t address, void* out, size_t size) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(g_fake_memory);
    if (address < base || address - base > sizeof(g_fake_memory) || size > sizeof(g_fake_memory) - (address - base)) return 0;
    std::memcpy(out, reinterpret_cast<const void*>(address), size);
    return 1;
}

// An uncaught C++ exception is reported with its type, and anything that is not libc++abi's layout is not.
void TestCxxExceptionType() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(g_fake_memory), unwind = base + 0x100, type = base + 0x40, name = base + 0x80;
    uint64_t exception_class = SOS_CXX_PRIMARY_CLASS;
    const uintptr_t no_type = 0;
    char text[16];
    std::memset(g_fake_memory, 0, sizeof(g_fake_memory));
    std::memcpy(g_fake_memory + 0x100, &exception_class, sizeof(exception_class));
    std::memcpy(g_fake_memory + 0x100 - SOS_CXX_TYPE_BEFORE_UNWIND, &type, sizeof(type));
    std::memcpy(g_fake_memory + 0x40 + sizeof(uintptr_t), &name, sizeof(name));
    std::memcpy(g_fake_memory + 0x80, "St9bad_alloc", 13);
    Check(sos_cxx_exception_type(unwind, ReadFakeMemory, text, sizeof(text)) && std::strcmp(text, "St9bad_alloc") == 0,
          "C++ exception: std::bad_alloc is named");
    Check(sos_cxx_exception_type(unwind, ReadFakeMemory, text, 8) && std::strcmp(text, "St9bad_") == 0,
          "C++ exception: the name is cut to the buffer");
    Check(!sos_cxx_exception_type(base + sizeof(g_fake_memory), ReadFakeMemory, text, sizeof(text)) && !text[0],
          "C++ exception: unreadable memory names nothing");
    g_fake_memory[0x83] = 0x01;
    Check(!sos_cxx_exception_type(unwind, ReadFakeMemory, text, sizeof(text)) && !text[0], "C++ exception: a binary name is refused");
    g_fake_memory[0x83] = 'b';
    std::memcpy(g_fake_memory + 0x100 - SOS_CXX_TYPE_BEFORE_UNWIND, &no_type, sizeof(no_type));
    Check(!sos_cxx_exception_type(unwind, ReadFakeMemory, text, sizeof(text)), "C++ exception: no type_info names nothing");
    std::memcpy(g_fake_memory + 0x100 - SOS_CXX_TYPE_BEFORE_UNWIND, &type, sizeof(type));
    exception_class |= 1; // a dependent exception (std::rethrow_exception) has another header
    std::memcpy(g_fake_memory + 0x100, &exception_class, sizeof(exception_class));
    Check(!sos_cxx_exception_type(unwind, ReadFakeMemory, text, sizeof(text)), "C++ exception: a dependent exception is not read");
    Check(std::strcmp(sos_crash_code_name(SOS_CXX_EXCEPTION_CODE), "uncaught C++ exception") == 0,
          "C++ exception: the crash line names the code");
}

std::string AndroidSession(const std::string& name, const std::string& body, const std::string& failed,
                           const std::string& result) {
    std::string log = "20:37:42.580 [session] game session " + name +
                      ", build 20261215-231912-e211a28c+local, launcher log sos_android_004.log, started at 1797377862\n"
                      "20:37:42.581 [device] Android 14 (API 34), security patch 2025-05-01\n"
                      "20:37:42.700 [native] Runtime: Unity bootstrap entered\n" + body;
    if (!failed.empty()) {
        log += "20:38:16.067 [outcome] session: " + name + ", pid 32059, 33 s\n"
               "20:38:16.067 [outcome] failed: " + failed + "\n"
               "20:38:16.067 [outcome] result: " + result + "\n";
    }
    return log;
}

// Android game sessions (SessionOutcome.java's "[outcome]" lines) reach the Bug Report page.
void TestAndroidSessions(const fs::path& dir) {
    const fs::path logs = dir / "android_logs";
    fs::create_directories(logs);
    const std::time_t now = std::time(nullptr);
    const std::string video_crash = "20:38:13.499 [native] [mov,mp4 @ 0x1] Found duplicated MOOV Atom. Skipped it\n"
                                    "\nFATAL signal 0xb address 0x64de353000 pc 0x78aea13024\n"
                                    "FEX guest fault: rip 0x801493bf4 (guest image+0x148bbf4, eboot.bin+0x148bbf4)\n";
    WriteFile(logs / "sos_android_001.log", AndroidSession("sos_android_001.log", "", "no", "ended normally"));
    WriteFile(logs / "sos_android_002.log",
              AndroidSession("sos_android_002.log", "\nFATAL signal 0x4 address 0x8014 pc 0x8014\n", "yes",
                             "native crash (SIGILL)"));
    WriteFile(logs / "sos_android_003.log", AndroidSession("sos_android_003.log", "", "yes",
                                                           "unknown (the launcher was not running when the game ended)"));
    WriteFile(logs / "sos_android_004.log", "20:37:40.000 [session] launcher session sos_android_004.log\n");
    WriteFile(logs / "sos_android_005.log", AndroidSession("sos_android_005.log", video_crash, "yes", "native crash (SIGSEGV)") +
                                                "20:38:16.067 [outcome] crash thread: shadPS4:AvContr (tid 32192)\n");
    WriteFile(logs / "sos_android_006.log", AndroidSession("sos_android_006.log", "", "no",
                                                           "closed by the user (force stop or recent apps)"));
    WriteFile(logs / "sos_android_007.log", AndroidSession("sos_android_007.log", "20:39:00.000 [native] still running\n", "", ""));
    WriteFile(logs / "sos_android_008.log", AndroidSession("sos_android_008.log", "", "yes", "not responding (ANR)"));
    WriteFile(logs / "sos_android_009.log", AndroidSession("sos_android_009.log", "", "yes", "ended by the system for low memory"));
    WriteFile(logs / "notes.log", "not a session\n");
    for (int i = 1; i <= 9; ++i) {
        char name[32];
        std::snprintf(name, sizeof(name), "sos_android_%03d.log", i);
        SetWriteTimeOffset(logs / name, -600 + i * 10);
    }
    SetWriteTimeOffset(logs / "sos_android_005.log", -5);

    Check(IsGameLogName("sos_android_005.log") && IsGameLogName("sons_of_sparta_005.log") &&
              !IsGameLogName("sos_android_5.log") && !IsGameLogName("notes.log"),
          "Android session logs are Bug Report logs");
    Check(DumpNameOf("sos_android_005.log").empty(), "an Android log never pairs with a desktop dump");

    const std::vector<GameLog> found = FindGameLogs(logs, logs / "sos_android_004.log", 10, now);
    const auto find = [&](const std::string& name) -> const GameLog* {
        for (const GameLog& log : found) if (log.name == name) return &log;
        return nullptr;
    };
    Check(found.size() == 9, "every Android session is listed, the running launcher log too (" + std::to_string(found.size()) + ")");
    const GameLog* segv = find("sos_android_005.log");
    const GameLog* sigill = find("sos_android_002.log");
    const GameLog* lost = find("sos_android_003.log");
    const GameLog* normal = find("sos_android_001.log");
    const GameLog* user = find("sos_android_006.log");
    const GameLog* partial = find("sos_android_007.log");
    const GameLog* anr = find("sos_android_008.log");
    const GameLog* low_memory = find("sos_android_009.log");
    Check(segv && segv->failed && segv->outcome == "native crash (SIGSEGV)" && segv->Crashed(),
          "a SIGSEGV during a video is a crash with its outcome");
    Check(sigill && sigill->failed && sigill->outcome == "native crash (SIGILL)" && sigill->Crashed(),
          "a SIGILL before the first frame is a crash");
    Check(lost && lost->failed && !lost->Crashed(), "a death with no result recovered after a launcher restart is failed");
    Check(normal && !normal->failed && !normal->Crashed(), "a normal exit asks for no report");
    Check(user && !user->failed && user->outcome.starts_with("closed by the user"), "closing the game is not a failure");
    Check(partial && !partial->failed && partial->outcome.empty(), "a session without its end yet is not flagged");
    Check(anr && anr->failed && !anr->Crashed() && low_memory && low_memory->failed && !low_memory->Crashed(),
          "an ANR and a system kill are failures, told apart from crashes");
    const size_t chosen = DefaultGameLog(found);
    Check(chosen < found.size() && found[chosen].name == "sos_android_005.log",
          "the newest failed session is the report's default log");

    const SessionEnd none = ReadSessionEnd("20:00:00.000 [native] no end\n");
    const SessionEnd twice = ReadSessionEnd(" [outcome] failed: no\n [outcome] result: ended normally\n"
                                            " [outcome] failed: yes\r\n [outcome] result: native crash (SIGSEGV)\r\n");
    Check(!none.recorded && twice.recorded && twice.failed && twice.result == "native crash (SIGSEGV)",
          "the last outcome block decides, CRLF too");

    if (segv) {
        const auto package = BuildBugReportPackage("The game closed while the intro video played.", *segv, SampleFacts(),
                                                   PrivateFacts{}, true, now);
        Check(package.has_value(), "a report builds from the Android crash session");
        if (package) {
            const std::string& text = package->Value("log_text");
            Check(package->Value("crash_detected") == "yes", "the Android report says a crash was detected");
            Check(text.find("eboot.bin+0x148bbf4") != std::string::npos && text.find("shadPS4:AvContr") != std::string::npos &&
                      text.find("[outcome] result: native crash (SIGSEGV)") != std::string::npos,
                  "the report keeps the signal, thread, module and RVA");
            Check(!package->crash_dump.has_value(), "no desktop dump is attached to an Android report");
        }
    }

    std::string big = "20:37:42.580 [session] game session sos_android_010.log, build x\n"
                      "20:37:42.581 [device] device: motorola motorola edge 30\n"
                      "20:37:43.000 [native] performance hints: automatic, enabled=1 available=1 android_api=34 preferred_rate_ns=-1\n";
    while (big.size() < 120 * 1024) big += "20:37:50.000 [native] filler line for a long session\n";
    big += "AvPlayer stats: h264 software 1920x1080 30.00 fps | 5.0 s: decoded 29.8/s, shown 29.6/s\n";
    big += "20:37:54.000 [native] android_performance_hints: enabled=1 available=1 support=no active=0 errors=0\n";
    big += "Performance timeline: GPU ready 1.1; video 1 started 16.8\n";
    for (int window = 1; window <= 9; ++window) big += "Performance: last 30 s: window " + std::to_string(window) + "\n";
    while (big.size() < 300 * 1024) big += "20:37:55.000 [native] filler line for a long session\n";
    big += "\nFATAL signal 0xb address 0x1 pc 0x2\n20:38:16.067 [outcome] failed: yes\n20:38:16.067 [outcome] result: native crash (SIGSEGV)\n";
    WriteFile(logs / "sos_android_010.log", big);
    for (const GameLog& log : FindGameLogs(logs, {}, 10, now)) {
        if (log.name != "sos_android_010.log") continue;
        const auto package = BuildBugReportPackage("Long session crashed at the end.", log, SampleFacts(), PrivateFacts{}, false, now);
        Check(package && package->Value("log_text").find("[device] device: motorola") != std::string::npos &&
                  package->Value("log_text").find("[outcome] result: native crash") != std::string::npos &&
                  package->Value("log_text").find("AvPlayer stats: h264 software 1920x1080") != std::string::npos &&
                  package->Value("log_text").find("performance hints: automatic, enabled=1") != std::string::npos &&
                  package->Value("log_text").find("android_performance_hints: enabled=1 available=1 support=no") != std::string::npos &&
                  package->Value("log_text").size() <= kMostLogBytes,
              "a clipped Android log keeps its session facts, its latest video and performance hint lines and its end");
        const std::string text = package ? package->Value("log_text") : "";
        const size_t fourth = text.find("Performance: last 30 s: window 4\n"), ninth = text.find("Performance: last 30 s: window 9\n");
        Check(fourth != std::string::npos && ninth != std::string::npos && fourth < ninth &&
                  text.find("Performance: last 30 s: window 3\n") == std::string::npos &&
                  text.find("Performance timeline: GPU ready 1.1; video 1 started 16.8\n") != std::string::npos,
              "it also keeps the startup times and the newest six performance windows, oldest first");
    }
}

bool Has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

// The report of a long desktop session kept only its end, without the GPU, driver and Vulkan profile it ran on.
void TestDesktopSessionFacts(const fs::path& dir) {
    const fs::path logs = dir / "desktop_facts";
    fs::create_directories(logs);
    const std::time_t now = std::time(nullptr);
    const std::string build = "[build]\nProject: sons_of_sparta\nBuild: not a fact of the game session\n";
    const std::string run =
        "\n[run] 2026-12-10T10:37:28\nBuild: God of War: Sons of Sparta (USA) 1.01\n"
        "Settings: God of War: Sons of Sparta PC v" SOS_PORT_VERSION ", Windows x64, game build CUSA57767 1.01 USA\n"
        "Settings: Online play on, online name SomePlayer, lobby listing on\nCPU: Example 8-Core Processor\n"
        "Display: render resolution 2560x1440 (1440p), aspect ratio 16:9 Original\nRenderer: selected vulkan, active Vulkan\n"
        "Stage: module registration started +11408 ms\nGPU: selected Example GPU 8GB\n"
        "GPU: Vulkan device Example GPU 8GB (Example 1.2.3, Vulkan 1.3.280)\n"
        "GPU: Vulkan compatibility: profile=vulkan13 requested=auto\n"
        "GPU: vertex input static (Qualcomm Adreno X2-45 Windows driver), device 0x5143:0x1, driver id 8 version 0x1\n"
        "GPU compatibility: Classic Render Pass enabled (legacy Intel Vulkan driver, driver family 101)\n"
        "GPU: rendering=classic_render_pass device=0x191b driver=101.2115 sparseBuffers=true\n"
        "GPU: buffer arenas of 2048 MiB, sparse block 64 KiB\n"
        "GPU: packed vertex input B10G11R11UfloatPack32 uses R32Uint and shader decode\n"
        "GPU: formats without full support: R8Srgb, B10G11R11UfloatPack32\n"
        "Skip Dialogue: enabled (CUSA57767-1.01, 16 hooks)\nCutscene Fast Forward: enabled (6 hooks)\n"
        "Skip Dialogue: spoken line skipped (waitForContinue=1)\nCutscene Fast Forward: queued continue (pending=2)\n"
        "Issue84 diag: active vendor=0x5143 device=0x1 vertex_input=static\n"
        "Issue84 diag [tess-rect-quad] f=200 d=3 topo=QuadList\n"
        "Issue84 summary f=300 draws=9000 fixed_vertex_input_draws=8990\nIssue84 summary f=1200 draws=36000\n"
        "Pipeline creation: failure 1 (game, retried with the warm-up paused): pipeline 0x1: ErrorUnknown\n"
        "GPU [Render.Vulkan] <Warning> vk_instance.cpp:480 operator(): Extension VK_AMD_gcn_shader unavailable.\n"
        "GPU: Vulkan device extensions: VK_KHR_swapchain, VK_KHR_push_descriptor\n"
        "Window: display 1 of 1 (Example), size 1920x1017, VSync on, frame rate in title off, resolution in title off\n"
        "Swapchain: surface present modes Immediate, Mailbox, Fifo\nSwapchain: VSync on (Fifo)\n"
        "Swapchain: images requested 3, got 3 (surface min 2, max 8), Fifo, default count, extent 1920x1080\n"
        "VideoOut: vblank 60 Hz, frame rate 60, new frames up to 60 a second, VSync on\n";
    // Written mid-session: far from the head the facts are read from and from the tail the log text is.
    const std::string changes =
        "GPU: game image 1280x720, window 1808x1017, SMAA pass off, FSR 1 pass off, RCAS off\nWindow: Windowed\n"
        "Swapchain: recreated (size changed), 1x1, VSync on, Fifo\nSwapchain: recreated (size changed), 2x2, VSync on, Fifo\n"
        "Swapchain: recreated (size changed), 3x3, VSync on, Fifo\nSwapchain: VSync off (Mailbox)\n"
        "Swapchain: recreated (VSync changed), 1920x1017, VSync off, Mailbox\nWindow: Borderless Fullscreen\n"
        "Window: surface changed, pixels 1920x1080, logical 1920x1080, density 1.00\n"
        "Swapchain: recreated (size changed), 1920x1080, VSync off, Mailbox\n"
        "GPU: game image 1280x720, window 1920x1080, SMAA pass off, FSR 1 pass off, RCAS off\n"
        "Swapchain: VSync on (Fifo)\nVideoOut: VSync changed, guest vblank 480 -> 60 Hz\n"
        "Exit Game: language English\nExit Game: language German\n"
        "Shader: interpolated integer fix, 1 truncations in 51c3d9afe0330ce0 (shader 1)\n"
        "Shader: interpolated integer fix, 1 truncations in dc35fc645817d45b (shader 2)\n"
        "Cutscene Fast Forward: started speed=10x (original=1x)\nCutscene Fast Forward: started speed=10x (original=0.5x)\n";
    const std::string end = "GPU device lost: first submission\nSTOP: GPU library assertion failed (see GPU log above)\n";

    const std::string facts = SessionFacts(run);
    Check(Has(facts, "Build: God of War") && Has(facts, "PC v" SOS_PORT_VERSION ", Windows x64") && Has(facts, "CPU: Example") &&
              Has(facts, "Renderer: selected vulkan") && Has(facts, "Display: render resolution 2560x1440") &&
              Has(facts, "GPU: Vulkan device Example GPU 8GB (Example 1.2.3") && Has(facts, "profile=vulkan13") &&
              Has(facts, "Swapchain: images requested 3"),
          "a desktop session's facts name its build, hardware, driver and display");
    Check(Has(facts, "size 1920x1017, VSync on") && Has(facts, "present modes Immediate, Mailbox, Fifo") &&
              Has(facts, "VideoOut: vblank 60 Hz"),
          "the configured VSync, the surface's present modes and the vblank are facts");
    Check(Has(facts, "GPU: vertex input static (Qualcomm") && Has(facts, "Issue84 diag: active vendor=0x5143") &&
              Has(facts, "fixed_vertex_input_draws=8990") && Has(facts, "Pipeline creation: failure 1 "),
          "the vertex input route, its first counters and a pipeline failure are facts");
    Check(Has(facts, "Classic Render Pass enabled") && Has(facts, "GPU: rendering=classic_render_pass") &&
              Has(facts, "GPU: buffer arenas of 2048 MiB, sparse") && Has(facts, "GPU: packed vertex input B10G11R11") &&
              Has(facts, "GPU: formats without full support: R8Srgb"),
          "the compatibility routes and the formats the GPU lacks are facts");
    Check(Has(facts, "Skip Dialogue: enabled") && Has(facts, "Cutscene Fast Forward: enabled") &&
              !Has(facts, "spoken line skipped") && !Has(facts, "queued continue"),
          "the dialogue options are facts, their events are not");
    Check(!Has(facts, "device extensions") && !Has(facts, "<Warning>") && !Has(facts, "[tess-rect-quad]") &&
              !Has(facts, "f=1200") && !Has(facts, "SomePlayer") && !Has(facts, "Stage: "),
          "events, extension lists and the online name are not");

    std::string text = build + run;
    for (int i = 0; text.size() < 600 * 1024; ++i) {
        if (text.size() > 200 * 1024 && !Has(text, changes)) text += changes;
        text += "Runtime: filler line " + std::to_string(i) + " " + std::string(200, '.') + "\n";
    }
    WriteFile(logs / "sons_of_sparta_078.log", text + end);
    WriteFile(logs / "sons_of_sparta_079.log", build + run + end);
    const std::vector<GameLog> found = FindGameLogs(logs, {}, 10, now);
    Check(found.size() == 2, "both desktop logs are listed");
    for (const GameLog& log : found) {
        const auto package = BuildBugReportPackage("The game closed during play.", log, SampleFacts(), PrivateFacts{}, false, now);
        Check(package.has_value(), "a report builds from " + log.name);
        if (!package) continue;
        const std::string& sent = package->Value("log_text");
        if (log.name == "sons_of_sparta_078.log") {
            Check(sent.size() <= kMostLogBytes && sent.starts_with("== session facts from the start of the log ==\nBuild: God of War") &&
                      Has(sent, "GPU: Vulkan device Example GPU 8GB") && Has(sent, "== end of the log ==\n") &&
                      Has(sent, "STOP: GPU library assertion failed"),
                  "a clipped desktop log keeps its session facts and its end");
            Check(Has(sent, "== latest display lines ==\n"
                            "Window: Windowed\n"
                            "Swapchain: recreated (size changed), 2x2, VSync on, Fifo\n"
                            "Swapchain: recreated (size changed), 3x3, VSync on, Fifo\n") &&
                      !Has(sent, "1x1"),
                  "the display section starts with the oldest line it keeps");
            const size_t vsync_off = sent.find("Swapchain: recreated (VSync changed), 1920x1017, VSync off, Mailbox\n");
            const size_t borderless = sent.find("Window: Borderless Fullscreen\nWindow: surface changed, pixels 1920x1080");
            const size_t image = sent.find("GPU: game image 1280x720, window 1920x1080,");
            const size_t vsync_on = sent.find("Swapchain: VSync on (Fifo)\nVideoOut: VSync changed, guest vblank 480 -> 60 Hz\n");
            Check(vsync_off < borderless && borderless < image && image < vsync_on && vsync_on != std::string::npos,
                  "a VSync, window mode and size change in the middle of the session is kept, in order");
            Check(Has(sent, "Exit Game: language German\n") && !Has(sent, "language English") &&
                      Has(sent, "in 51c3d9afe0330ce0 (shader 1)") && Has(sent, "in dc35fc645817d45b (shader 2)") &&
                      Has(sent, "speed=10x (original=0.5x)") && !Has(sent, "speed=10x (original=1x)"),
                  "the current language, the shaders with the integer fix and the last fast forward are kept");
            Check(!Has(sent, "1808x1017") && !Has(sent, "Swapchain: VSync off (Mailbox)"), "only the newest of each kind is");
        } else {
            Check(!Has(sent, "== session facts") && !Has(sent, "== latest display lines") && Has(sent, "GPU: Vulkan device extensions: "),
                  "a log that fits is sent whole, without a facts block");
        }
    }
}

// SOS-L2MHVS: a slow start closed before its first picture; the 0.1.2 report kept only the last 64 KiB of it.
void TestSlowStartReport(const fs::path& dir) {
    const fs::path logs = dir / "slow_start";
    fs::create_directories(logs);
    const std::time_t now = std::time(nullptr);
    const auto filler = [](std::string& text, size_t bytes) {
        for (const size_t end = text.size() + bytes; text.size() < end;)
            text += "Runtime: mapped direct memory 0000001089A00000, size=16384, prot=0x32\n";
    };
    const std::string stall = "Frame stall cause: file access; main thread in 32100 ms: 900 ms of CPU (3%), files 30200 ms (412 reads, 260.0 MiB)";
    for (const bool android : {false, true}) {
        const std::string mark = android ? "20:37:42.580 [native] " : "";
        std::string text = android ? "20:37:42.580 [session] game session sos_android_031.log, build x\n"
                                   : "Build: God of War: Sons of Sparta (USA) 1.01\nCPU: Example 4-Core Processor\n"
                                     "GPU: selected Example GPU\n";
        text += mark + "System: memory total 7.9 GiB, available 1.2 GiB, swap 0.0 GiB\n" + mark + "Startup: GPU ready +4100 ms (process +50100 ms)\n";
        filler(text, 90 * 1024);
        text += mark + "Runtime: first present\n" + mark + "Startup: first game frame presented +14825 ms (process +60825 ms)\n" +
                mark + "Stage: game running started +60825 ms (after guest entry, 700 ms)\n" +
                mark + "Runtime: first graphics pipeline creation finished: Success (result 0)\n" +
                mark + "Runtime: first guest draw: recorded, vs 0x1 ps 0x2, 3 vertices, 1 instances\n";
        filler(text, 90 * 1024);
        text += mark + stall + "\n" + mark + "Startup: first FMOD bank load +70261 ms (process +116261 ms)\n";
        filler(text, 200 * 1024);
        text += mark + "Stage event: closed while the game was still loading (Loading game...) +121226 ms\nSession: normal exit\n";
        const std::string name = android ? "sos_android_031.log" : "sons_of_sparta_031.log";
        WriteFile(logs / name, text);
        for (const GameLog& log : FindGameLogs(logs, {}, 10, now)) {
            if (log.name != name) continue;
            const auto package = BuildBugReportPackage("Black screen at the start.", log, SampleFacts(), PrivateFacts{}, false, now);
            Check(package.has_value(), "a report builds from " + name);
            if (!package) continue;
            const std::string& sent = package->Value("log_text");
            const size_t startup = sent.find("== startup ==\n"), end = sent.find("== end of the log ==\n");
            Check(sent.size() <= kMostLogBytes && startup < end && end != std::string::npos, "a clipped log has a startup section: " + name);
            const std::string section = startup < end ? sent.substr(startup, end - startup) : "";
            const char* const order[] = {"System: memory total 7.9 GiB", "Startup: GPU ready +4100 ms", "Runtime: first present\n",
                                         "Startup: first game frame presented +14825 ms", "Stage: game running started",
                                         "Runtime: first graphics pipeline creation finished: Success", "Runtime: first guest draw: recorded",
                                         "Frame stall cause: file access;", "Startup: first FMOD bank load +70261 ms"};
            size_t at = 0;
            for (const char* part : order) {
                at = section.find(part, at);
                Check(at != std::string::npos, std::string("the startup section keeps, in order: ") + part);
                if (at == std::string::npos) at = 0;
            }
            Check(!Has(section, "mapped direct memory"), "the startup section holds no filler");
            Check(Has(sent.substr(end == std::string::npos ? 0 : end), "closed while the game was still loading") &&
                      Has(sent, "Session: normal exit"),
                  "the final state follows");
            Check(android || sos::AnalyzeSessionOutcome(sent).detail.find("closed while the game was still loading") != std::string::npos,
                  "the outcome of the sent log names the unfinished start");
        }
    }

    std::string crowded = "Build: God of War: Sons of Sparta (USA) 1.01\n";
    for (int i = 0; i < 400; ++i) crowded += "GPU compatibility: " + std::string(100, 'f') + "\n";
    for (int i = 0; i < 400; ++i) crowded += "Startup: step " + std::to_string(i) + " " + std::string(100, 's') + "\n";
    filler(crowded, 100 * 1024);
    for (int i = 0; i < 20; ++i) crowded += "Performance: " + std::string(2000, 'p') + "\n";
    crowded += "Session: normal exit\n";
    WriteFile(logs / "sons_of_sparta_032.log", crowded);
    for (const GameLog& log : FindGameLogs(logs, {}, 10, now)) {
        if (log.name != "sons_of_sparta_032.log") continue;
        const auto package = BuildBugReportPackage("Black screen at the start.", log, SampleFacts(), PrivateFacts{}, false, now);
        const std::string sent = package ? package->Value("log_text") : "";
        const size_t end = sent.find("\n== end of the log ==\n");
        Check(sent.size() <= kMostLogBytes && end != std::string::npos && end <= kMostLogBytes * 3 / 8 + 1 &&
                  Has(sent, "Startup: step 0 ") && !Has(sent, "Startup: step 399 ") && sent.ends_with("Session: normal exit\n"),
              "crowded sections stay bounded, end on a whole line and leave the end of the log its share");
    }
}

void AppendFile(const fs::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << content;
}

// The Bug Report page left open while sessions end: what it lists after each change of the log folder.
void TestLogWatch(const fs::path& dir) {
    const fs::path logs = dir / "watch_logs";
    fs::create_directories(logs);
    const std::time_t now = std::time(nullptr);
    const fs::path launcher = logs / "sos_android_020.log";
    WriteFile(launcher, "20:37:40.000 [session] launcher session sos_android_020.log\n");
    WriteFile(logs / "sos_android_021.log", AndroidSession("sos_android_021.log", "", "no", "ended normally"));
    SetWriteTimeOffset(logs / "sos_android_021.log", -300);
    const fs::path running = logs / "sos_android_022.log";
    WriteFile(running, AndroidSession("sos_android_022.log", "20:39:00.000 [native] video playing\n", "", ""));
    SetWriteTimeOffset(running, -60);

    const LogFolderStamp opened = StampLogFolder(logs, launcher);
    std::vector<GameLog> shown = FindGameLogs(logs, launcher, 10, now);
    size_t selected = DefaultGameLog(shown);
    Check(opened.size() == 2 && selected < shown.size() && shown[selected].name == "sos_android_022.log",
          "watch: the launcher's own log is not stamped; the newest game session is the default");

    AppendFile(launcher, "20:40:00.000 [launcher] page drawn\n");
    Check(StampLogFolder(logs, launcher) == opened, "watch: the running launcher log changing does not read the logs again");

    // The game dies before its first frame; the launcher appends the outcome after the page is already open.
    AppendFile(running, "\nFATAL signal 0x4 address 0x8014 pc 0x8014\n20:41:00.000 [outcome] failed: yes\n"
                        "20:41:00.000 [outcome] result: native crash (SIGILL)\n");
    SetWriteTimeOffset(running, -30);
    const LogFolderStamp ended = StampLogFolder(logs, launcher);
    Check(ended != opened, "watch: an outcome added to a session log changes the folder stamp");
    std::vector<GameLog> after = FindGameLogs(logs, launcher, 10, now);
    Check(HasNewFailedSession(shown, after), "watch: the session that just failed is new to the page");
    size_t reselected = ReselectGameLog(shown, selected, false, after);
    Check(reselected < after.size() && after[reselected].name == "sos_android_022.log" && after[reselected].failed &&
              after[reselected].outcome == "native crash (SIGILL)",
          "watch: without a choice of the player the failed session is selected, with its outcome");
    Check(!HasNewFailedSession(after, FindGameLogs(logs, launcher, 10, now)), "watch: the same failure is not new twice");

    // The player picked the normal session; a second crash must not take that choice away.
    shown = after;
    selected = 0;
    for (size_t i = 0; i < shown.size(); ++i) if (shown[i].name == "sos_android_021.log") selected = i;
    WriteFile(logs / "sos_android_023.log", AndroidSession("sos_android_023.log", "", "yes", "native crash (SIGSEGV)"));
    SetWriteTimeOffset(logs / "sos_android_023.log", -10);
    Check(StampLogFolder(logs, launcher) != ended, "watch: a new session log changes the folder stamp");
    after = FindGameLogs(logs, launcher, 10, now);
    reselected = ReselectGameLog(shown, selected, true, after);
    Check(HasNewFailedSession(shown, after) && reselected < after.size() && after[reselected].name == "sos_android_021.log",
          "watch: a second crash is noticed and the player's own choice stays selected");
    Check(after[ReselectGameLog(shown, selected, false, after)].name == "sos_android_023.log",
          "watch: consecutive crashes: the newest failed session is the default");
    Check(after.size() == 4, "watch: every session is listed once (" + std::to_string(after.size()) + ")");

    // The chosen log is gone: back to the default.
    shown = after;
    fs::remove(logs / "sos_android_021.log");
    after = FindGameLogs(logs, launcher, 10, now);
    reselected = ReselectGameLog(shown, reselected, true, after);
    Check(reselected < after.size() && after[reselected].name == "sos_android_023.log",
          "watch: a chosen log that disappeared falls back to the default");

    // A normal exit and a close by the user ask for no report.
    shown = after;
    WriteFile(logs / "sos_android_024.log", AndroidSession("sos_android_024.log", "", "no", "ended normally"));
    WriteFile(logs / "sos_android_025.log", AndroidSession("sos_android_025.log", "", "no",
                                                           "closed by the user (force stop or recent apps)"));
    after = FindGameLogs(logs, launcher, 10, now);
    Check(!HasNewFailedSession(shown, after), "watch: a normal exit or a close by the user is not a new failure");

    // A desktop crash: the dump that appears beside the log is noticed too.
    const LogFolderStamp before_dump = StampLogFolder(logs, launcher);
    WriteMinidump(logs / "sons_of_sparta_007.dmp", 4096);
    Check(StampLogFolder(logs, launcher) != before_dump, "watch: a crash dump written after the log changes the stamp");
}

int main() {
    const fs::path temp = fs::temp_directory_path() / ("sos_crash_dump_tests_" + std::to_string(std::time(nullptr)));
    fs::remove_all(temp);
    fs::create_directories(temp);
    TestDumpNamingAndPath(temp);
    TestDumpValidationRules(temp);
    TestSameExecutionAndOptionalAttachment(temp);
    TestDeviceLostDiagnostics();
    TestGpuTraceSummary(temp);
    TestScrubberPrivacy();
    TestScrubberIdentitySecret(temp);
    TestCxxExceptionType();
    TestAndroidSessions(temp);
    TestDesktopSessionFacts(temp);
    TestSlowStartReport(temp);
    TestLogWatch(temp);
    std::error_code ec;
    fs::remove_all(temp, ec);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
