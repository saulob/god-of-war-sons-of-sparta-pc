#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <thread>
#include <vector>

#include "game_process.h"
#include "online/game_socket.h"
#include "online/instance.h"
#include "sos_instance.h"
#include "sos_launcher.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;

int main(int argc, char** argv) {
    fs::path user, logs;
    bool game = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--user" && i + 1 < argc) user = argv[++i];
        else if (arg == "--logs" && i + 1 < argc) logs = argv[++i];
        else if (arg == sos::kGameProcessArgument) game = true;
        else if (arg != "--launcher") return 1;
    }
    if (!user.is_absolute() || !logs.is_absolute() || user == logs) return 2;

    auto report = [&](const fs::path& output) {
        const fs::path temporary = output.string() + ".new";
        std::ofstream out(temporary);
        out << "user=" << user.string() << '\n' << "logs=" << logs.string() << '\n';
        out << "suffix=" << sos::InstanceSuffix() << '\n';
        for (const char* key : {"SOS_INSTANCE", "SOS_GAME_BUILD", "SOS_ONLINE", "SOS_ONLINE_NAME", "SOS_ONLINE_PORT",
                               "SOS_LOBBY", "SOS_AUDIO", "RECOMPLAUNCHER", "RECOMPLAUNCHER_DATA"}) {
            const char* value = std::getenv(key);
            out << key << '=' << (value ? value : "") << '\n';
        }
        out.close();
        if (!out) return false;
        fs::rename(temporary, output);
        return true;
    };

    if (!game) {
        if (!report(logs / "launcher.txt")) return 3;
        const std::vector<std::string> arguments(argv + 1, argv + argc);
        const auto args = sos::GameProcessArguments(arguments, {});
        std::string error;
        if (!sos::CreateGameProcess(fs::absolute(argv[0]), args, error) || !sos_resume_game_process()) return 4;
        return 0;
    }

    const auto lock = sos::online::InstanceLock::TryAcquire(user);
    if (!lock || sos::online::InstanceLock::TryAcquire(user)) return 5;
    const char* port = std::getenv("SOS_ONLINE_PORT");
    sos::online::OnlineGameSocket socket;
    if (!port || !socket.Open({static_cast<uint16_t>(std::atoi(port))}, true)) return 6;
    if (!report(logs / "game.txt")) return 7;
    for (int i = 0; i < 250 && !fs::exists(logs.parent_path() / "release"); ++i) std::this_thread::sleep_for(20ms);
    return report(logs / "done.txt") ? 0 : 8;
}
