#include "pit_history.h"

#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

namespace sos::pit_history {
namespace {

constexpr char kHeader[] = "SOSPH 1";
constexpr char kQueueFile[] = "pit_telemetry.dat";
constexpr char kQueueHeader[] = "SOSPT 1 ";

// The game thread appends and the delivery thread marks: one read-modify-write at a time.
std::mutex g_write;

std::string ReadText(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

bool WriteAtomic(const std::filesystem::path& path, const std::string& text) {
    static std::atomic<uint64_t> counter{0};
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path temporary = path;
    temporary += ".tmp" + std::to_string(uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) ^ counter++);
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) {
            out.close();
            std::filesystem::remove(temporary, ec);
            return false;
        }
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec) std::filesystem::remove(temporary, ec);
    return !ec;
}

} // namespace

std::vector<net::Json> Read(const std::filesystem::path& user_dir) {
    std::vector<net::Json> runs;
    std::istringstream in(ReadText(user_dir / kFile));
    std::string line;
    if (!std::getline(in, line) || line != kHeader) return runs;
    while (std::getline(in, line)) {
        std::optional<net::Json> run = net::Json::parse(line);
        if (run && run->is_object() && (*run)["run"].as_string().size() == 32) runs.push_back(std::move(*run));
    }
    return runs;
}

bool Append(const std::filesystem::path& user_dir, const net::Json& run) {
    std::lock_guard<std::mutex> lock(g_write);
    std::vector<net::Json> runs = Read(user_dir);
    const std::string& id = run["run"].as_string();
    for (const net::Json& kept : runs) {
        if (kept["run"].as_string() == id) return true;
    }
    runs.push_back(run);
    const size_t first = runs.size() > kMax ? runs.size() - kMax : 0;
    std::string text = std::string(kHeader) + "\n";
    for (size_t i = first; i < runs.size(); ++i) text += runs[i].dump() + "\n";
    return WriteAtomic(user_dir / kFile, text);
}

bool MarkDelivery(const std::filesystem::path& user_dir, const std::string& run, const std::string& status, const std::string& reason) {
    std::lock_guard<std::mutex> lock(g_write);
    std::vector<net::Json> runs = Read(user_dir);
    bool found = false;
    for (net::Json& kept : runs) {
        if (kept["run"].as_string() != run) continue;
        kept.set("delivery", status);
        kept.set("delivery_reason", reason);
        found = true;
    }
    if (!found) return false;
    std::string text = std::string(kHeader) + "\n";
    for (const net::Json& kept : runs) text += kept.dump() + "\n";
    return WriteAtomic(user_dir / kFile, text);
}

std::optional<QueueView> ReadQueue(const std::filesystem::path& user_dir) {
    std::error_code ec;
    if (!std::filesystem::exists(user_dir / kQueueFile, ec)) return QueueView{};
    std::istringstream in(ReadText(user_dir / kQueueFile));
    std::string line;
    if (!std::getline(in, line) || line.compare(0, sizeof(kQueueHeader) - 1, kQueueHeader) != 0) return std::nullopt;
    QueueView view;
    view.account = line.substr(sizeof(kQueueHeader) - 1);
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        char state = 0;
        uint64_t recorded = 0;
        std::string json;
        fields >> state >> recorded;
        std::getline(fields >> std::ws, json);
        const std::optional<net::Json> event = net::Json::parse(json);
        if (state != 'f' || !event || !event->is_object() || (*event)["kind"].as_string() != "run" || !(*event)["publish"].as_bool()) continue;
        view.runs.push_back({(*event)["run"].as_string(), (*event)["eligible"].as_bool()});
    }
    return view;
}

bool SaveOpen(const std::filesystem::path& user_dir, const net::Json& run) { return WriteAtomic(user_dir / kOpenFile, run.dump()); }

void ClearOpen(const std::filesystem::path& user_dir) {
    std::error_code ec;
    std::filesystem::remove(user_dir / kOpenFile, ec);
}

std::optional<net::Json> RecoverOpen(const std::filesystem::path& user_dir) {
    std::error_code ec;
    if (!std::filesystem::exists(user_dir / kOpenFile, ec)) return std::nullopt;
    std::optional<net::Json> run = net::Json::parse(ReadText(user_dir / kOpenFile));
    if (!run || !run->is_object() || (*run)["run"].as_string().size() != 32) {
        ClearOpen(user_dir);
        return std::nullopt;
    }
    run->set("outcome", "interrupted");
    if (!Append(user_dir, *run)) return std::nullopt;
    ClearOpen(user_dir);
    return run;
}

} // namespace sos::pit_history
