#include "online_view.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <tuple>

#include "online/constants.h"

namespace sos {

const char* OnlineTabLabel(OnlineTab tab) {
    switch (tab) {
    case OnlineTab::kSettings: return "Settings";
    case OnlineTab::kFriends: return "Friends";
    case OnlineTab::kLobby: return "Lobby";
    }
    return "";
}

std::vector<OnlineSection> OnlinePageSections(bool on, OnlineTab tab, size_t friend_requests, bool lobby_visible,
                                              size_t invitations) {
    if (!on) {
        return {OnlineSection::kOnlinePlay};
    }
    std::vector<OnlineSection> sections{OnlineSection::kOnlinePlay, OnlineSection::kTabs};
    if (tab != OnlineTab::kSettings) sections.push_back(OnlineSection::kStatusLine);
    switch (tab) {
    case OnlineTab::kSettings:
        for (const OnlineSection section :
             {OnlineSection::kOnlineName, OnlineSection::kFriendCode, OnlineSection::kConnectionTest}) {
            sections.push_back(section);
        }
        break;
    case OnlineTab::kFriends:
        if (invitations > 0) sections.push_back(OnlineSection::kInvitations);
        if (friend_requests > 0) sections.push_back(OnlineSection::kFriendRequests);
        sections.push_back(OnlineSection::kFriends);
        break;
    case OnlineTab::kLobby:
        sections.push_back(OnlineSection::kPublicRooms);
        sections.push_back(OnlineSection::kLobbyVisibility);
        if (lobby_visible) sections.push_back(OnlineSection::kLobbyPlayers);
        break;
    }
    return sections;
}

OnlinePlaySwitch ResolveOnlinePlay(bool saved) {
    const char* forced = std::getenv("SOS_ONLINE");
    if (!forced || !*forced) return {saved, false};
    const std::string value(forced);
    return {value == "1" || value == "true" || value == "on" || value == "yes", true};
}

const char* ConnectionTestRunningNote(bool windows) {
    return windows ? "If Windows asks whether to allow network access, choose Allow access so other players can connect "
                     "to you."
                   : nullptr;
}

const char* ConnectionStateText(ConnectionState state) {
    switch (state) {
    case ConnectionState::kOffline: return "Offline";
    case ConnectionState::kConnecting: return "Connecting";
    case ConnectionState::kConnected: return "Connected";
    case ConnectionState::kLimited: return "Limited";
    case ConnectionState::kNotReady: return "Not ready";
    }
    return "";
}

namespace {

using Mark = online::ConnectionReport::Mark;
using Router = online::ConnectionFacts::Router;

std::string PortText(const online::ConnectionFacts& facts) {
    return facts.udp_port ? " on UDP port " + std::to_string(facts.udp_port) : std::string();
}

ConnectionStatusRow Row(const char* label, Mark mark, std::string text) {
    return {label, mark, online::ConnectionStatusText(mark), std::move(text)};
}

ConnectionStatusRow RowStatus(const char* label, Mark mark, const char* status, std::string text) {
    return {label, mark, status, std::move(text)};
}

std::vector<ConnectionStatusRow> TestRows(const online::ConnectionFacts& f) {
    std::vector<ConnectionStatusRow> rows;
    const std::string where = PortText(f);
    const bool symmetrical = f.udp_ok && f.second_answer && !f.same_mapping && !f.public_address;
    if (!f.closed_ports.empty()) {
        rows.push_back(Row("Public", Mark::kProblem,
                           "Cannot open UDP port " + f.closed_ports +
                               ". Another program may already be using it, or network security may be blocking it."));
    } else if (f.stun_off) {
        rows.push_back(Row("Public", Mark::kNote, "Not checked: no STUN server is set."));
    } else if (!f.udp_ok) {
        rows.push_back(Row("Public", Mark::kProblem,
                           "No STUN server answered: your network or firewall may block UDP" + where + "."));
    } else if (symmetrical) {
        rows.push_back(Row("Public", Mark::kNote,
                           "Found, but your router gives each player another public port (symmetric NAT)."));
    } else if (f.public_address) {
        rows.push_back(Row("Public", Mark::kOk, "Found: this PC has a public address."));
    } else {
        rows.push_back(Row("Public", Mark::kOk,
                           f.second_answer ? "Found: your router keeps one public port for every player."
                                           : "Found (only one STUN server answered)."));
    }

    const bool direct = f.udp_ok && (f.public_address || !f.second_answer || f.same_mapping);
    const bool router_opened = f.router == Router::kMapped;
    if (!f.closed_ports.empty()) {
        rows.push_back(Row("Direct", Mark::kProblem, "Needs the UDP port."));
    } else if (f.stun_off && !router_opened) {
        rows.push_back(Row("Direct", Mark::kNote, "Not checked."));
    } else if (direct || router_opened) {
        rows.push_back(Row("Direct", Mark::kOk,
                           "Other players can probably connect to you directly" + where +
                               ". Each connection is verified when joining a session."));
    } else {
        rows.push_back(Row("Direct", Mark::kNote,
                           "Some players may not be able to connect to you directly" + where + "."));
    }

    if (f.router == Router::kMappedBehindNat) {
        rows.push_back(Row("Router", Mark::kNote,
                           "Another router is in front of yours (often your provider's), so it cannot be opened "
                           "automatically."));
    } else if (!f.closed_ports.empty()) {
        rows.push_back(Row("Router", Mark::kProblem, "Not tried: the UDP port is not open."));
    } else if (router_opened) {
        rows.push_back(Row("Router", Mark::kOk, "UPnP opened UDP port " + std::to_string(f.udp_port) + " on your router."));
    } else {
        rows.push_back(Row("Router", Mark::kNote,
                           "Automatic setup (UPnP) is not available on your router. It is not required."));
    }

    const bool relay = f.identity_ok && f.lobby_ok && f.relay_ok && f.closed_ports.empty();
    if (relay) {
        rows.push_back(Row("Relay", Mark::kOk,
                           "Available: two players who cannot connect directly play through the online service."));
    } else if (!f.identity_ok || !f.lobby_ok) {
        rows.push_back(Row("Relay", Mark::kProblem, "Needs the online service."));
    } else if (!f.relay_ok) {
        rows.push_back(Row("Relay", Mark::kProblem, "Not offered by the online service."));
    } else {
        rows.push_back(Row("Relay", Mark::kProblem, "Needs the UDP port."));
    }
    return rows;
}

bool FactsReady(const online::ConnectionFacts& f) {
    const bool direct = f.udp_ok && (f.public_address || !f.second_answer || f.same_mapping);
    const bool router_opened = f.router == Router::kMapped;
    const bool relay = f.identity_ok && f.lobby_ok && f.relay_ok && f.closed_ports.empty();
    return f.identity_ok && f.lobby_ok && f.closed_ports.empty() && (direct || router_opened || relay);
}

std::string FactsVerdict(const online::ConnectionFacts& f) {
    if (!f.identity_ok || !f.lobby_ok) return "Not ready: cannot reach the online service";
    if (FactsReady(f)) return "Ready for online play";
    if (!f.closed_ports.empty()) return "Limited: the multiplayer UDP port could not be opened";
    if (!f.udp_ok && !f.stun_off) return "Limited: direct connections may be blocked by your network";
    return "Limited: some players may not be able to connect to you";
}

}  // namespace

ConnectionStatus ConnectionStatusOf(bool online_on, OnlineLink link, const online::ConnectionFacts* last_test,
                                    bool testing) {
    ConnectionStatus status;
    if (!online_on) {
        status.headline = "Online play is off: the game makes no online connections.";
        return status;
    }
    const bool up = link == OnlineLink::kUp;
    const bool unreachable = link == OnlineLink::kUnreachable;
    if (up) {
        status.rows.push_back(RowStatus("Lobby", Mark::kOk, "Ready", "Connected to the online service."));
    } else if (unreachable) {
        status.rows.push_back(
            RowStatus("Lobby", Mark::kProblem, "Not ready", "Lobby unavailable: the online service cannot be reached."));
    } else {
        status.rows.push_back(RowStatus("Lobby", Mark::kNote, "Connecting", "Connecting to the online service..."));
    }
    bool ready = false;
    std::string verdict;
    if (last_test) {
        online::ConnectionFacts facts = *last_test;
        if (up || unreachable) facts.lobby_ok = up;
        for (ConnectionStatusRow& row : TestRows(facts)) status.rows.push_back(std::move(row));
        status.tested = true;
        ready = FactsReady(facts);
        verdict = FactsVerdict(facts);
    } else {
        for (const char* label : {"Public", "Direct", "Router", "Relay"}) {
            status.rows.push_back({label, Mark::kNote, "Not tested", "Run the Connection test."});
        }
    }
    if (unreachable) {
        status.state = ConnectionState::kNotReady;
        status.headline = "Not ready: the online service cannot be reached right now.";
    } else if (!up) {
        status.state = ConnectionState::kConnecting;
        status.headline = "Connecting to the online service...";
    } else if (testing) {
        status.state = ConnectionState::kConnected;
        status.headline = "Connected. Testing how other players reach you...";
    } else if (!status.tested) {
        status.state = ConnectionState::kConnected;
        status.headline = "Connected. Run the Connection test to check how other players reach you.";
    } else if (ready) {
        const bool direct = last_test && last_test->udp_ok &&
                            (last_test->public_address || !last_test->second_answer || last_test->same_mapping);
        status.state = ConnectionState::kConnected;
        status.headline = direct ? "Connected. Ready for online play."
                                 : "Connected. Ready for online play: players who cannot connect to you directly play "
                                   "through the relay.";
    } else {
        status.state = ConnectionState::kLimited;
        status.headline = verdict + ".";
    }
    return status;
}

std::string TestedAgoText(int64_t seconds) {
    if (seconds < 60) return "Tested just now";
    if (seconds < 3600) return "Tested " + std::to_string(seconds / 60) + " min ago";
    if (seconds < 2 * 86400) return "Tested " + std::to_string(seconds / 3600) + " h ago";
    return "Tested " + std::to_string(seconds / 86400) + " days ago";
}

ConnectionTestLook ConnectionTestLookOf(bool required) {
    return required ? ConnectionTestLook{true, true, "Connection test required"} : ConnectionTestLook{};
}

float ConnectionTestEmphasis(double seconds_since_blocked) {
    if (seconds_since_blocked < 0.0 || seconds_since_blocked >= kConnectionTestEmphasisSeconds) return 0.0f;
    const double progress = seconds_since_blocked / kConnectionTestEmphasisSeconds;
    const double pulse = 0.5 * (1.0 - std::cos(2.0 * 3.14159265358979 * 3.0 * progress));
    return static_cast<float>(pulse * (1.0 - 0.5 * progress));
}

bool ConnectionTestNeeded(bool online_on, bool testing, uint16_t saved_port, uint16_t port) {
    return online_on && (testing || saved_port != port);
}

const char* FriendPresence(const OnlinePlayer& player) {
    if (player.in_room) return "Online, in a room";
    return player.online ? "Online" : "Offline";
}

FriendStatus FriendStatusOf(const OnlinePlayer& player, const std::string& local_build) {
    FriendStatus status{FriendPresence(player)};
    if (!player.online) return status;
    if (!player.platform.empty()) status.text += " \xC2\xB7 " + player.platform;
    if (!player.version.empty()) status.text += " \xC2\xB7 v" + player.version;
    status.incompatible = !player.compatible ||
                          (!player.build.empty() && !local_build.empty() && player.build != local_build) ||
                          (player.in_room && player.online_protocol != online::kProtocolVersion);
    return status;
}

std::string FriendSectionTitle(const char* section, size_t count) {
    return std::string(section) + " (" + std::to_string(count) + ")";
}

bool CanJoinFriend(const OnlinePlayer&, const std::string&) { return false; }

bool CanAcceptInvitation(const SquadInvitation& invitation, const std::string& local_build) {
    return invitation.joinable && !invitation.invitation.empty() && !local_build.empty() &&
           (invitation.build.empty() || invitation.build == local_build);
}

std::string SquadInvitationText(const SquadInvitation& invitation, const std::string& local_build) {
    if (local_build.empty()) return "Install the game to join.";
    if (!invitation.build.empty() && invitation.build != local_build) {
        return "Another game version or region: " + invitation.build + ".";
    }
    if (!invitation.joinable) return "The session is full or closed.";
    return std::to_string(invitation.players) + "/" + std::to_string(invitation.slots) + " players \xC2\xB7 " +
           (invitation.minutes < 1 ? std::string("just now") : std::to_string(invitation.minutes) + " min ago");
}

std::string PendingJoinText(const std::string&, const std::string& invitation, int64_t unix_seconds) {
    return "invite=" + invitation + "\nat=" + std::to_string(unix_seconds) + "\n";
}

void SortLobbyPlayers(std::vector<LobbyPlayer>& players) {
    const auto rank = [](LobbyRelation relation) {
        switch (relation) {
        case LobbyRelation::kIncoming: return 0;
        case LobbyRelation::kPending: return 1;
        case LobbyRelation::kFriend: return 2;
        case LobbyRelation::kNone: break;
        }
        return 3;
    };
    const auto folded = [](std::string text) {
        for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
        return text;
    };
    std::stable_sort(players.begin(), players.end(), [&](const LobbyPlayer& a, const LobbyPlayer& b) {
        return std::tuple(rank(a.relation), folded(a.name), a.player) <
               std::tuple(rank(b.relation), folded(b.name), b.player);
    });
}

std::string LobbyVersionLabel(const LobbyPlayer& player) {
    return player.version.empty() ? "Version unknown" : "v" + player.version;
}

std::string LobbyUpdatedText(int minutes) {
    return minutes < 1 ? "Updated just now" : "Updated " + std::to_string(minutes) + " min ago";
}

LobbyAction LobbyActionOf(LobbyRelation relation) {
    switch (relation) {
    case LobbyRelation::kNone: return {"Send friend request", true, false};
    case LobbyRelation::kPending: return {"Pending", false, false};
    case LobbyRelation::kFriend: return {"Friend", false, false};
    case LobbyRelation::kIncoming: return {"Accept", true, true, true};
    }
    return {};
}

}  // namespace sos
