// The Bug Report of the Android app with the launcher's production code: the log folder, the clipped and filtered log, and,
// with a service address (tools/test_android_bug_report.ps1), the report's way through My Reports. Headless, loopback only.
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "bug_report.h"
#include "bug_report_link.h"
#include "net/json.h"
#include "report_history.h"
#include "session_outcome.h"
#include "session_outcome_cases.h"

namespace {

namespace fs = std::filesystem;
using namespace sos;

constexpr char kLogName[] = "sos_android_014.log";
constexpr char kFreeze[] = "\n== latest freeze ==\n";
constexpr char kEnd[] = "\n== end of the log ==\n";

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& label) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", label.c_str());
    }
}

bool Has(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

std::string ReadFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void WriteFile(const fs::path& path, std::string_view content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), std::streamsize(content.size()));
}

// "@@N text" stands for N lines, {n} for their number.
std::string ExpandLog(const std::string& text) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string line = text.substr(at, end - at);
        at = end + 1;
        size_t count = 1;
        if (line.starts_with("@@")) {
            const size_t space = line.find(' ');
            count = size_t(std::stoul(line.substr(2, space - 2)));
            line.erase(0, space + 1);
        }
        for (size_t i = 1; i <= count; ++i) {
            std::string copy = line;
            for (size_t n; (n = copy.find("{n}")) != std::string::npos;) copy.replace(n, 3, std::to_string(i));
            out += copy + "\n";
        }
    }
    return out;
}

bool IsValidUtf8(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        const size_t length = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
        if (!length || i + length > text.size()) return false;
        for (size_t k = 1; k < length; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xc0) != 0x80) return false;
        }
        i += length;
    }
    return true;
}

ReportFacts Facts() { return {SOS_PORT_VERSION, "CUSA57767 1.01", "1.01", "CUSA57767", "Android 13 (API 33)"}; }

// The package of one log, as the Bug Report page builds it from the app's log folder.
std::optional<BugReportPackage> PackageOf(const fs::path& logs, std::string_view content, const PrivateFacts& private_facts = {}) {
    fs::create_directories(logs);
    WriteFile(logs / kLogName, content);
    const std::vector<GameLog> found = FindGameLogs(logs, {}, 10);
    if (found.size() != 1 || found[0].name != kLogName) return std::nullopt;
    return BuildBugReportPackage("It freezes after the first fights in the tutorial.", found[0], Facts(), private_facts,
                                 DefaultAttachCrashReport(found[0]));
}

void TestNames() {
    for (const char* name : {"sos_android_001.log", "sos_android_014.log", "sos_android_999.log", "sos_android_1000.log",
                             "sos_android_1234567890.log", "sons_of_sparta_014.log", "sons_of_sparta_1234567890.log"}) {
        Check(IsGameLogName(name), std::string("a session log: ") + name);
    }
    for (const char* name : {"sos_android_14.log", "sos_android_12345678901.log", "sos_android_01a.log", "sos_android_014.dmp",
                             "../sos_android_014.log", "sos_android_014.log ", "logcat.log", ""}) {
        Check(!IsGameLogName(name), std::string("not a session log: '") + name + "'");
    }
    Check(DumpNameOf("sons_of_sparta_014.log") == "sons_of_sparta_014.dmp" && DumpNameOf(kLogName).empty(),
          "only a desktop log is paired with a minidump");
}

void TestFrozenSession(const fs::path& dir, const std::string& session) {
    const fs::path logs = dir / "f";
    fs::create_directories(logs);
    WriteFile(logs / "sos_android_013.log", "09:00:00.000 [session] launcher session sos_android_013.log, build x\n");
    WriteFile(logs / kLogName, session);
    for (const char* dump : {"sos_android_014.dmp", "sons_of_sparta_014.dmp"}) WriteFile(logs / dump, "MDMP" + std::string(4092, '\1'));

    const std::vector<GameLog> found = FindGameLogs(logs, logs / "sos_android_013.log", 10);
    Check(found.size() == 2, "the launcher's and the game's logs are listed");
    const size_t chosen = DefaultGameLog(found);
    if (chosen >= found.size() || found[chosen].name != kLogName) return Check(false, "the frozen game session is offered first");
    const GameLog& log = found[chosen];
    Check(log.failed && log.outcome == "ended by SIGKILL" && !log.Crashed() && !log.CanAttachCrash(),
          "a freeze is a failed session, not a crash, and a minidump beside it is not its own");

    const auto package = BuildBugReportPackage("It freezes after the first fights in the tutorial.", log, Facts(), {}, true);
    if (!package) return Check(false, "the large Android log builds a report");
    const std::string& text = package->Value("log_text");
    Check(package->Value("log_file") == kLogName && package->Value("log_clipped") == "yes", "the report names its log and says it is clipped");
    Check(package->Value("operating_system") == "Android 13 (API 33)" && package->Value("cusa") == "CUSA57767", "the report names its system and game");
    Check(text.size() <= kMostLogBytes && text.size() > kMostLogBytes * 9 / 10, "the clipped log uses the limit: " + std::to_string(text.size()));
    Check(package->Value("last_startup_stage") == "game running", "the last stage: " + package->Value("last_startup_stage"));
    Check(package->Value("crash_detected") == "no" && package->Value("crash_kind") == "none" && package->Value("device_lost") == "no",
          "a freeze is reported as neither a crash nor a lost device");
    Check(package->Value("dump_available") == "no" && !package->crash_dump && !BugReportRequestBody(*package).has("dump_file"),
          "an Android report never announces a minidump");
    for (const char* fact : {"[device] device: Example Handheld", "[device] Android 13 (API 33)", "[device] APK: 0.3.0 (300)",
                             "GPU: driver MesaTurnip (turnip Mesa driver)", "Frame stall: no guest flip for 20.0 s",
                             "'main' (host) in semaphore wait (0x1) for 20202 ms", "semaphore 1: count 10/256, 1 waiting, first needs 11",
                             "'Job.Worker 0' running or in an untracked call", "Exit Game chosen", "guest threads still running: 1",
                             "[outcome] result: ended by SIGKILL", "[outcome] system exit record: signaled, status 9"}) {
        Check(Has(text, fact), std::string("the clipped log keeps: ") + fact);
    }
    const SessionOutcome outcome = AnalyzeSessionOutcome(text);
    Check(outcome.key == "frozen" && Has(outcome.detail, "no new frame for 37.3 s"), "the clipped log is a freeze: " + outcome.key + ", " + outcome.detail);
    Check(Has(BugReportPreviewText(*package), "Session outcome: Game not responding"), "the preview shows the player what the log says");
}

std::string LongWait() {
    std::string wait;
    while (wait.size() < 60 * 1024) wait += "09:04:51.000 [native] Forcing submitDone to avoid TRC R4089 breach\n";
    return wait;
}

void TestLongFreeze(const fs::path& dir, const std::string& session) {
    std::string held = session;
    held.insert(held.find("09:04:54.290 [native] Exit Game: host exit scheduled"), LongWait());
    const auto package = PackageOf(dir / "h", held);
    if (!package) return Check(false, "a long freeze builds a report");
    const std::string& text = package->Value("log_text");
    const size_t start = text.find(kFreeze), end = text.find(kEnd);
    if (start == std::string::npos || end == std::string::npos || start > end) return Check(false, "a freeze report behind the end is kept in a section of its own");
    const std::string section = text.substr(start, end - start);
    Check(Has(section, "no guest flip for 20.0 s") && !Has(section, "no guest flip for 3.0 s"), "the newest freeze report is kept");
    for (const char* fact : {"'main' (host) in semaphore wait (0x1) for 20202 ms", "semaphore 1: count 10/256, 1 waiting, first needs 11",
                             "Frame stall: 'Sony Np' in event flag wait", "Frame stall so far: the main thread waiting"}) {
        Check(Has(section, fact), std::string("the freeze section keeps: ") + fact);
    }
    Check(text.size() <= kMostLogBytes && Has(text, "[device] device: Example Handheld") && Has(text, "[outcome] result: "),
          "the section replaces neither the device nor the outcome, within the limit");
    Check(AnalyzeSessionOutcome(text).key == "frozen", "and the report is still a freeze");
}

void TestCrashAndLostDevice(const fs::path& dir, const std::string& session) {
    const auto crash = PackageOf(dir / "c", session.substr(0, session.find("09:04:27.153")) + LongWait() +
                                               "FATAL signal 0xb address 0x64de353000 pc 0x78aea13024\n09:05:00.000 [outcome] failed: yes\n"
                                               "09:05:00.000 [outcome] result: native crash (SIGSEGV)\n");
    Check(crash && crash->Value("crash_detected") == "yes" && crash->Value("crash_kind") == "generic_crash" &&
              AnalyzeSessionOutcome(crash->Value("log_text")).key == "crash" && !crash->crash_dump,
          "a native crash is a crash without a minidump");
    Check(crash && crash->Value("last_startup_stage") == "game running", "the stage is known although its line is far behind the end of the log");

    const auto package = PackageOf(dir / "d", "09:00:00.100 [session] game session sos_android_014.log, build x\n"
                                              "09:00:00.160 [native] Stage: game running started +818 ms (after guest entry, 358 ms)\n"
                                              "09:00:01.000 [native] game boot heartbeat: phase='guest code', guest_started=yes\n"
                                              "09:00:02.000 [native] GPU device lost: first detected in vkQueueSubmit (site flush), VkResult "
                                              "VK_ERROR_DEVICE_LOST (-4), thread 7\n"
                                              "09:00:03.000 [outcome] failed: yes\n09:00:03.000 [outcome] result: the process exited (status 25)\n");
    if (!package) return Check(false, "a lost device builds a report");
    Check(package->Value("log_clipped") == "no" && !Has(package->Value("log_text"), "== "), "a short log is sent whole");
    Check(package->Value("device_lost") == "yes" && Has(package->Value("device_lost_reason"), "vkQueueSubmit"), "a lost device is read behind the log's prefix");
    Check(package->Value("last_startup_stage") == "game running", "the heartbeat does not replace the stage: " + package->Value("last_startup_stage"));
}

// The cut is counted from the end of the log, so what follows a character decides which of its bytes it falls on.
void TestCharacterLimit(const fs::path& dir) {
    for (const std::string head : {"09:00:00.100 [session] game session sos_android_014.log, build x\n", "an unmarked log\n"}) {
        const std::string before = head + std::string(4096, 'a');
        const auto probe = PackageOf(dir / "l", before + std::string(kMostLogBytes, 'z') + "\n");
        if (!probe) return Check(false, "a long log builds a report");
        const std::string& clipped = probe->Value("log_text");
        const size_t marker = clipped.find(kEnd);
        const std::string prefix = marker == std::string::npos ? "" : clipped.substr(0, marker + std::string_view(kEnd).size());
        Check(prefix.empty() == !Has(head, "[session]"), "only a session log has facts ahead of its end");
        const size_t window = kMostLogBytes - prefix.size();

        for (const std::string character : {"b", "\xc3\xa9", "\xe2\x82\xac", "\xf0\x9f\x8e\xae"}) {
            // The window starts `inside - 1` bytes before the text after the character.
            for (size_t inside = 0; inside <= character.size() + 2; ++inside) {
                const std::string after = std::string(window - inside, 'z') + "\n";
                const auto package = PackageOf(dir / "l", before + character + after);
                const std::string kept = inside > character.size()
                                             ? std::string(inside - 1 - character.size(), 'a') + character + after
                                             : after.substr(after.size() > window ? after.size() - window : 0);
                const std::string text = package ? package->Value("log_text") : "";
                Check(text == prefix + kept && text.size() <= kMostLogBytes && IsValidUtf8(text),
                      "a character is never cut: " + std::to_string(character.size()) + " bytes, position " + std::to_string(inside) +
                          ", " + std::to_string(prefix.size()) + " bytes of facts");
            }
        }
    }
}

void TestCharacters(const fs::path& dir) {
    const auto package = PackageOf(dir / "u", "09:00:00.100 [session] game session sos_android_014.log\r\n09:00:00.200 [native] bad \xff\x01\x1b[31m end\r\n");
    const std::string text = package ? package->Value("log_text") : "";
    Check(IsValidUtf8(text) && Has(text, "[31m end") && std::none_of(text.begin(), text.end(), [](char c) { return c != '\n' && c != '\t' && (static_cast<unsigned char>(c) < 0x20 || c == 0x7f); }),
          "broken bytes and control characters never reach the service");
}

void TestPrivacy(const fs::path& dir, const std::string& session) {
    PrivateFacts facts;
    facts.user_names = {"kratosfan77"};
    facts.machine_names = {"living-room-odin"};
    facts.install_folders = {"/storage/emulated/0/Android/data/io.github.sonsofspartapc/files/game"};
    facts.secrets = {"0123456789abcdef0123456789abcdef"};
    const std::string secrets[] = {"kratosfan77", "living-room-odin", "/storage/emulated/0/Android/data/io.github.sonsofspartapc/files/game",
                                   "0123456789abcdef0123456789abcdef", "198.51.100.23"};
    std::string line = "text";
    for (const std::string& secret : secrets) line += " " + secret;
    const std::string at = "09:00:00.150 [native] ";
    // One line for each section of a clipped log, then its end.
    std::string log = session;
    log.insert(log.find('\n') + 1, at + "GPU: " + line + "\n" + at + "Startup: " + line + "\n" + at + "Swapchain: VSync " + line + "\n");
    log.insert(log.find("09:04:44.182 [native] BootDiag: 66 threads"), at + "Frame stall: " + line + "\n");
    log.insert(log.find("09:04:54.290 [native] Exit Game: host exit scheduled"), at + "Performance timeline: " + line + "\n" + LongWait() + at + line + "\n");
    const auto package = PackageOf(dir / "p", log, facts);
    if (!package) return Check(false, "a log with private text builds a report");
    const std::string& text = package->Value("log_text");
    const std::string request = BugReportRequestJson(*package);
    for (const std::string& secret : secrets) Check(!Has(request, secret) && !Has(text, secret), "the request leaves out: " + secret);
    Check(Has(text, "] GPU: text") && Has(text, "] Startup: text") && Has(text, "] Performance timeline: text") && Has(text, "] Frame stall: text") &&
              Has(text, "] text"),
          "the lines themselves are kept in every section");
}

void TestOutcomes(const fs::path& fixtures) {
    size_t android = 0;
    for (const SessionOutcomeCase& c : ReadSessionOutcomeCases(fixtures / "session_outcome_cases.txt")) {
        if (!c.name.starts_with("Android: ")) continue;
        ++android;
        const SessionOutcome outcome = AnalyzeSessionOutcome(c.log);
        Check(outcome.key == c.expect, c.name + ": expected " + c.expect + ", got " + outcome.key);
        if (!c.detail.empty()) Check(Has(outcome.detail, c.detail), c.name + ": detail '" + outcome.detail + "'");
    }
    Check(android >= 20, "the Android cases were read (" + std::to_string(android) + ")");
}

BugReportServiceConfig Service(const std::string& url) {
    BugReportServiceConfig config;
    config.endpoint_url = url;
    config.client_id = "a9d101d2a9d101d2a9d101d2a9d101d2";
    config.retry_pause_ms = 10;
    config.timeout_ms = 5000;
    return config;
}

// The first start of the launcher: it files the report and keeps its receipt.
void TestFiling(const fs::path& dir, const std::string& session, const std::string& url) {
    const auto package = PackageOf(dir / "s", session);
    if (!package) return Check(false, "the report to send was built");
    const BugReportServiceConfig config = Service(url);
    const BugReportReceipt receipt = FileBugReport(config, *package);
    Check(receipt.outcome == BugReportOutcome::kSent, "the Android report was accepted: outcome " + std::to_string(int(receipt.outcome)));
    Check(receipt.crash == CrashUpload::kNotRequested, "no minidump was asked for: " + std::to_string(int(receipt.crash)));
    Check(receipt.ticket.starts_with("SOS-") && receipt.credential.size() == 64, "with a ticket and a receipt");
    if (receipt.ticket.empty()) return;
    const TrackedReport tracked = TrackedReportOf(*package, receipt);
    const auto stored = FetchSentReport(config, tracked);
    Check(stored.has_value(), "the stored report is read back");
    if (stored) {
        for (const BugReportField& field : package->fields) {
            Check(stored->Value(field.key) == field.value, "the service keeps what the preview showed: " + std::string(field.key));
        }
    }
    TrackedReport stranger = tracked;
    stranger.receipt = std::string(64, '0');
    Check(!FetchSentReport(config, stranger), "another receipt opens nothing");
    ReportHistory history(dir / "u.json");
    Check(history.Add(tracked), "My Reports keeps the report");
}

// A later start, after the developer asked for a test: My Reports shows it and sends the player's answer.
void TestAnswer(const fs::path& dir, const std::string& url) {
    const BugReportServiceConfig config = Service(url);
    ReportHistory history(dir / "u.json");
    history.Load();
    if (history.reports().size() != 1) return Check(false, "My Reports has the report after a restart");
    const TrackedReport saved = history.reports()[0];
    Check(saved.log_file == kLogName && saved.operating_system == "Android 13 (API 33)", "My Reports keeps the log's name and the system");
    const auto statuses = FetchReportStatuses(config, history.reports());
    Check(statuses && history.Apply(*statuses, {saved.ticket}), "the new status is applied");
    const TrackedReport asked = history.reports()[0];
    Check(asked.status == kAwaitingPlayerTest && !asked.player_message.empty() && PlayerTestOf(asked) == PlayerTest::kAwaitingAnswer && history.HasUnseenMessage(),
          "the developer's message and the test request are shown");
    Check(SendTestFeedback(config, asked, kTestNotFixed, Facts()).outcome == FeedbackOutcome::kSaved, "the player's answer is accepted");
    Check(history.RecordTestFeedback(asked.ticket, asked.status_updated_at, kTestNotFixed) &&
              PlayerTestOf(history.reports()[0]) == PlayerTest::kStillHappening,
          "and My Reports shows it");
}

} // namespace

// <fixtures folder> <scratch folder> [file|answer <ws_url>]
int main(int argc, char** argv) {
    if (argc != 3 && argc != 5) {
        std::printf("usage: %s <fixtures> <scratch> [file|answer <ws_url>]\n", argv[0]);
        return 2;
    }
    const fs::path fixtures = argv[1], dir = argv[2];
    const std::string step = argc == 5 ? argv[3] : "";
    const std::string session = ExpandLog(ReadFile(fixtures / "android_freeze_session.txt"));
    Check(session.size() > 270'000 && session.size() < 300'000, "the fixture is as large as the received log: " + std::to_string(session.size()));
    if (step == "answer") {
        TestAnswer(dir, argv[4]);
    } else if (step == "file") {
        TestFiling(dir, session, argv[4]);
    } else {
        TestNames();
        TestFrozenSession(dir, session);
        TestLongFreeze(dir, session);
        TestCrashAndLostDevice(dir, session);
        TestCharacterLimit(dir);
        TestCharacters(dir);
        TestPrivacy(dir, session);
        TestOutcomes(fixtures);
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
