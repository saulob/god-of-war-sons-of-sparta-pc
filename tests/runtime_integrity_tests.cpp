// The game-side integrity watcher (src/runtime_integrity.c) on the real save integrity store and lineage ledger: which
// container a cheat marks, when it is marked, and what a failed record reads as. argv[1] is a fresh scratch directory.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "runtime_cheats.h"
#include "runtime_integrity.h"
#include "save_integrity.h"
#include "utf8.h"

namespace fs = std::filesystem;

namespace {
using Observer = void (*)(const char* title, const char* dir, int event, int existed, const char* path);
enum { kMounted, kWriting };

void (*g_sink)(int);
Observer g_observer;
int g_configured, g_gameplay, g_pit_context = 1;
int checks, failures;

void Check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

int InPit() { return g_pit_context; }

void WriteSave(const fs::path& dir, const std::string& pit) {
    fs::create_directories(dir);
    const std::string json = "{\"version\":1,\"globalSaveDataV1ref\":{\"pitData\":\"" + pit + "\"}}";
    std::vector<uint8_t> bytes = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0};
    for (size_t i = 3; i < json.size(); ++i) {
        bytes.push_back(uint8_t(json[i]));
        bytes.insert(bytes.end(), 3, 0);
    }
    bytes.insert(bytes.end(), 4, 0);
    std::ofstream out(dir / "GoW_SoS999.dat", std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

void WriteSlot(const fs::path& dir, const std::string& progress) {
    fs::create_directories(dir);
    std::ofstream out(dir / "GoW_SoS0.dat", std::ios::binary | std::ios::trunc);
    out << "slot:" << progress;
}

const char* kTitle = "CUSA57767";
const char* kGlobal = "GOWSOSSAVE999";

int Scope(const fs::path& user, const char* dir, const char* scope) {
    return sos_save_integrity_scope(sos::Utf8(user).c_str(), kTitle, dir, scope);
}

void Mount(const fs::path& saves, const char* dir, bool existed) {
    const std::string path = sos::Utf8(saves / dir);
    g_observer(kTitle, dir, kMounted, existed ? 1 : 0, path.c_str());
}

void Write(const fs::path& saves, const char* dir) {
    const std::string path = sos::Utf8(saves / dir);
    g_observer(kTitle, dir, kWriting, 1, path.c_str());
}

} // namespace

#include <cstdarg>

extern "C" {
int runtime_log_printf(const char* format, ...) __attribute__((format(__printf__, 1, 2)));
int runtime_log_printf(const char*, ...) { return 0; }
void runtime_cheats_set_activity_sink(void (*sink)(int)) { g_sink = sink; }
int runtime_cheats_gameplay_active(void) { return g_gameplay; }
int runtime_cheats_configured(void) { return g_configured; }
void runtime_savedata_set_observer(Observer observer) { g_observer = observer; }
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const fs::path root = fs::weakly_canonical(fs::path(argv[1]));
    if (root.empty() || !fs::is_directory(root) || root == root.root_path()) return 2;

    // A Pit run that benefited from a cheat: the global save is marked when the game writes it, and only that one.
    {
        const fs::path user = root / "pit", saves = user / "saves";
        fs::create_directories(saves);
        WriteSave(saves / kGlobal, "ashes-1");
        WriteSlot(saves / "GOWSOSSAVE0", "chapter-1");
        WriteSlot(saves / "GOWSOSSAVE1", "chapter-2");
        runtime_integrity_start(sos::Utf8(user).c_str(), InPit);
        Mount(saves, kGlobal, true);
        Mount(saves, "GOWSOSSAVE0", true);
        int preexisting = 0;
        Check(runtime_integrity_pit(&preexisting) == 0 && preexisting == 1, "existing progress reads clean and preexisting");
        g_gameplay = 1;
        g_sink(SOS_CHEAT_ACTIVITY_ENABLED);
        runtime_integrity_frame();
        g_gameplay = 0;
        runtime_integrity_pit_run_ended(0, 1);
        Write(saves, kGlobal);
        Check(Scope(user, kGlobal, "pit") == 0, "a run that gained nothing permanent leaves the progression clean");
        g_sink(SOS_CHEAT_ACTIVITY_ITEM);
        Check(runtime_integrity_pit(nullptr) == 1, "an item added in Pit mode reads cheated at once, before any write");
        Write(saves, "GOWSOSSAVE0");
        Check(Scope(user, kGlobal, "pit") == 0, "writing a campaign slot does not mark the Pit progression");
        WriteSave(saves / kGlobal, "ashes-2");
        Write(saves, kGlobal);
        Check(Scope(user, kGlobal, "pit") == 1, "the global save write persists the Pit mark");
        Check(Scope(user, "GOWSOSSAVE0", "campaign") == 0 && Scope(user, "GOWSOSSAVE1", "campaign") == 0,
              "no campaign slot is marked because the global save was written");
        Mount(saves, kGlobal, true);
        Check(runtime_integrity_pit(nullptr) == 1, "the mark survives a remount");
    }

    // A cheated run that ended in a credited clear marks the progression once the global save is written, even when the
    // cheat was turned off before the end.
    {
        const fs::path user = root / "credited", saves = user / "saves";
        fs::create_directories(saves);
        WriteSave(saves / kGlobal, "ashes-1");
        runtime_integrity_start(sos::Utf8(user).c_str(), InPit);
        Mount(saves, kGlobal, true);
        g_gameplay = 1;
        runtime_integrity_frame();
        g_gameplay = 0;
        runtime_integrity_pit_run_ended(1, 1);
        WriteSave(saves / kGlobal, "ashes-2");
        Write(saves, kGlobal);
        Check(Scope(user, kGlobal, "pit") == 1, "a cheat turned off before a credited end still marks the progression");
    }

    // A campaign cheat marks the slot the game writes, not another one, and survives the cheat being turned off.
    {
        const fs::path user = root / "campaign", saves = user / "saves";
        fs::create_directories(saves);
        WriteSave(saves / kGlobal, "ashes-1");
        WriteSlot(saves / "GOWSOSSAVE0", "chapter-1");
        WriteSlot(saves / "GOWSOSSAVE1", "chapter-2");
        g_pit_context = 0;
        runtime_integrity_start(sos::Utf8(user).c_str(), InPit);
        Mount(saves, kGlobal, true);
        Mount(saves, "GOWSOSSAVE0", true);
        g_gameplay = 1;
        g_sink(SOS_CHEAT_ACTIVITY_ENABLED);
        g_gameplay = 0;
        Check(runtime_integrity_current() == 1, "campaign cheat activity reads cheated before the write");
        Write(saves, kGlobal);
        Check(Scope(user, kGlobal, "pit") == 0 && Scope(user, "GOWSOSSAVE1", "campaign") == 0, "other containers stay clean");
        WriteSlot(saves / "GOWSOSSAVE0", "chapter-3");
        Write(saves, "GOWSOSSAVE0");
        Check(Scope(user, "GOWSOSSAVE0", "campaign") == 1, "the slot the game wrote carries the mark");
        Check(Scope(user, "GOWSOSSAVE1", "campaign") == 0, "an unrelated slot stays clean");
        g_pit_context = 1;
    }

    // A ledger that cannot be updated at mount reads unknown too.
    {
        const fs::path user = root / "ledger", saves = user / "saves";
        fs::create_directories(saves);
        WriteSave(saves / kGlobal, "ashes-1");
        {
            std::ofstream out(user / "save_lineage.json", std::ios::binary | std::ios::trunc);
            out << "{broken";
        }
        runtime_integrity_start(sos::Utf8(user).c_str(), InPit);
        Mount(saves, kGlobal, true);
        Check(runtime_integrity_pit(nullptr) == -1, "an unreadable lineage ledger reads unknown");
    }

    // Cheats configured when existing progress is first seen: unknown, and never retroactively clean.
    {
        const fs::path user = root / "configured", saves = user / "saves";
        fs::create_directories(saves);
        WriteSave(saves / kGlobal, "ashes-1");
        g_configured = 1;
        runtime_integrity_start(sos::Utf8(user).c_str(), InPit);
        Mount(saves, kGlobal, true);
        g_configured = 0;
        Check(runtime_integrity_pit(nullptr) == -1, "progress found with cheats configured is unknown");
    }

    // Last, because a benefit whose mark could not be stored stays pending for the rest of the process.
    // Persistence that fails never reads clean: an unreadable store leaves the benefit pending and the progression unknown.
    {
        const fs::path user = root / "failure", saves = user / "saves";
        fs::create_directories(saves);
        WriteSave(saves / kGlobal, "ashes-1");
        runtime_integrity_start(sos::Utf8(user).c_str(), InPit);
        Mount(saves, kGlobal, true);
        g_sink(SOS_CHEAT_ACTIVITY_ITEM);
        {
            std::ofstream out(user / "online_integrity.dat", std::ios::binary | std::ios::trunc);
            out << "garbage";
        }
        WriteSave(saves / kGlobal, "ashes-2");
        Write(saves, kGlobal);
        Check(runtime_integrity_pit(nullptr) == -1, "a mark that could not be stored reads unknown, never clean");
        Mount(saves, kGlobal, true);
        Check(runtime_integrity_pit(nullptr) == -1, "an unreadable integrity file still reads unknown at the next mount");
    }

    std::printf("runtime integrity tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
