// The launcher's side of an online start: the real settings store, the Online page's switch and what PLAY gives the game.
// One process runs every step, as Android's launcher process does.
//   crossplay_launcher FOLDER STEP...   steps: show, on, off, set:KEY=VALUE, play, watch:BUILD SECONDS
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "online_client.h"
#include "online_settings.h"
#include "online_view.h"
#include "settings.h"

using namespace sos;

namespace {

// The Online page while BUILD is installed: friend requests are accepted, and an invitation the page allows is handed to the
// game by the same client call as the page's Accept button. False when none came in time or the page refuses it.
bool Watch(const LauncherSettings& settings, const std::filesystem::path& user, const std::string& build, double seconds) {
    OnlineClient client(user);
    const auto start = std::chrono::steady_clock::now();
    std::string last;
    for (double now = 0; now < seconds; now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()) {
        client.Update(true, EffectiveOnlineConfig(settings), {}, build, now);
        const OnlineClient::State& state = client.state();
        for (const OnlinePlayer& request : state.incoming) client.Accept(request.account);
        std::string line = "@{\"code\":\"" + state.friend_code + "\",\"friends\":[";
        for (const OnlinePlayer& player : state.friends) {
            const FriendStatus status = FriendStatusOf(player);
            line += (&player == &state.friends.front() ? "" : ",") + std::string("{\"player\":\"") + player.account + "\",\"online\":" +
                    (player.online ? "1" : "0") + ",\"image\":\"" + player.build + "\",\"text\":\"" + status.text + "\",\"incompatible\":" +
                    (status.incompatible ? "1" : "0") + "}";
        }
        line += "],\"invitations\":[";
        const auto acceptable = std::find_if(state.invitations.begin(), state.invitations.end(),
                                             [&](const SquadInvitation& invitation) { return CanAcceptInvitation(invitation, build); });
        for (const SquadInvitation& invitation : state.invitations) {
            line += (&invitation == &state.invitations.front() ? "" : ",") + std::string("{\"image\":\"") + invitation.build + "\",\"text\":\"" +
                    SquadInvitationText(invitation, build) + "\",\"accept\":" + (CanAcceptInvitation(invitation, build) ? "1" : "0") + "}";
        }
        line += "]}";
        if (line != last) std::printf("%s\n", (last = line).c_str());
        if (client.TakeAccepted()) return true;
        if (acceptable != state.invitations.end() && !client.Accepting()) client.AcceptInvitation(acceptable->invitation);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    std::puts("@up");  // machines.mjs: no shell says it on Windows
#endif
    LauncherSettings settings(std::filesystem::path(argv[1]) / "sons_of_sparta.ini");
    for (int i = 2; i < argc; ++i) {
        const std::string step = argv[i];
        if (step.starts_with("watch:")) {
            if (i + 1 >= argc) return 2;
            return Watch(settings, std::filesystem::path(argv[1]) / "user", step.substr(6), std::atof(argv[i + 1])) ? 0 : 1;
        }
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
