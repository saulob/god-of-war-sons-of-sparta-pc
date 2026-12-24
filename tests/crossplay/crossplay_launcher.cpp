// The launcher's side of an online start: the real settings store, the Online page's switch and what PLAY gives the game.
// One process runs every step, as Android's launcher process does.
//   crossplay_launcher FOLDER STEP...   steps: show, on, off, set:KEY=VALUE, play
#include <cstdio>
#include <cstdlib>
#include <string>

#include "online_settings.h"
#include "online_view.h"
#include "settings.h"

using namespace sos;

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    LauncherSettings settings(std::filesystem::path(argv[1]) / "sons_of_sparta.ini");
    for (int i = 2; i < argc; ++i) {
        const std::string step = argv[i];
        bool ok = true;
        if (step == "on" || step == "off") {
            settings.Set(kOnlineEnabledKey, step == "on" ? "1" : "0");
            ok = PersistOnlineChoices(settings) && (step == "off" || ConfirmLeaderboards(settings));
        } else if (step.starts_with("set:")) {
            const size_t equals = step.find('=');
            const std::string key = step.substr(4, equals - 4), value = step.substr(equals + 1);
            ok = IsOnlineSetting(key) && IsValidOnlineSetting(key, value);
            settings.Set(key, value);
            ok = ok && settings.SaveNow({{key, value}});
        } else if (step == "play") {
            HandOnlineToGame(EffectiveOnlineConfig(settings));
            for (const char* name : {"SOS_ONLINE", "SOS_ONLINE_NAME", "SOS_LOBBY", "SOS_UPNP", "SOS_ONLINE_PORT", "SOS_STUN"}) {
                if (const char* value = std::getenv(name); value && *value) std::printf("env %s=%s\n", name, value);
            }
        }
        const OnlineConfig config = EffectiveOnlineConfig(settings);
        const OnlinePlaySwitch shown = ResolveOnlinePlay(settings.GetBool(kOnlineEnabledKey, false));
        std::printf("@{\"step\":\"%s\",\"ok\":%d,\"on\":%d,\"locked\":%d,\"name\":\"%s\",\"port\":%u,\"listed\":%d,\"publish\":%d}\n", step.c_str(), ok, shown.on,
                    shown.locked, config.name.c_str(), unsigned(config.udp_port), config.lobby_visible, config.leaderboard_publish);
        if (!ok) return 1;
    }
    return 0;
}
