// The Online page without a window: its sections, the connection status built from the live link and the last
// Connection test, the stored test result, friends, Pit invitations and the Lobby rows.
#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "localization/ui_text.h"
#include "online/connection_test.h"
#include "online/pit_gate.h"
#include "online/protocol.h"
#include "online_view.h"
#include "sos_online_menu.h"

using namespace sos;

namespace {

int g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

using Mark = online::ConnectionReport::Mark;

online::ConnectionFacts ReadyFacts() {
    online::ConnectionFacts f;
    f.lobby_ok = true;
    f.relay_ok = true;
    f.lobby_latency_ms = 42;
    f.udp_port = 7201;
    f.udp_ok = true;
    f.second_answer = true;
    f.same_mapping = true;
    return f;
}

std::vector<std::string> Labels(const ConnectionStatus& status) {
    std::vector<std::string> labels;
    for (const ConnectionStatusRow& row : status.rows) labels.push_back(row.label);
    return labels;
}

void Sections() {
    CHECK(OnlinePageSections(false, OnlineTab::kSettings, 0, false) ==
          std::vector<OnlineSection>{OnlineSection::kOnlinePlay});
    const auto settings = OnlinePageSections(true, OnlineTab::kSettings, 0, false);
    CHECK(settings == (std::vector<OnlineSection>{OnlineSection::kOnlinePlay, OnlineSection::kTabs,
                                                  OnlineSection::kOnlineName, OnlineSection::kFriendCode,
                                                  OnlineSection::kConnectionTest}));
    const auto friends = OnlinePageSections(true, OnlineTab::kFriends, 2, false);
    CHECK(friends.size() >= 4 && friends[2] == OnlineSection::kStatusLine);
    CHECK(std::find(friends.begin(), friends.end(), OnlineSection::kFriendRequests) != friends.end());
    const auto lobby = OnlinePageSections(true, OnlineTab::kLobby, 0, true);
    CHECK(lobby[2] == OnlineSection::kStatusLine &&
          std::find(lobby.begin(), lobby.end(), OnlineSection::kLobbyPlayers) != lobby.end());
    CHECK(OnlineTabLabel(OnlineTab::kSettings) == std::string("Settings"));
}

void StatusOffline() {
    const ConnectionStatus off = ConnectionStatusOf(false, OnlineLink::kOff, nullptr, false);
    CHECK(off.state == ConnectionState::kOffline && off.rows.empty());
    CHECK(std::string(ConnectionStateText(off.state)) == "Offline");
}

void StatusWithoutTest() {
    const ConnectionStatus connecting = ConnectionStatusOf(true, OnlineLink::kConnecting, nullptr, false);
    CHECK(connecting.state == ConnectionState::kConnecting);
    CHECK(Labels(connecting) == (std::vector<std::string>{"Lobby", "Public", "Direct", "Router", "Relay"}));
    CHECK(std::string(connecting.rows[0].status) == "Connecting");
    for (size_t i = 1; i < connecting.rows.size(); ++i) CHECK(std::string(connecting.rows[i].status) == "Not tested");
    const ConnectionStatus up = ConnectionStatusOf(true, OnlineLink::kUp, nullptr, false);
    CHECK(up.state == ConnectionState::kConnected && !up.tested && std::string(up.rows[0].status) == "Ready");
    for (size_t i = 1; i < up.rows.size(); ++i) CHECK(up.rows[i].mark != Mark::kOk);
    const ConnectionStatus down = ConnectionStatusOf(true, OnlineLink::kUnreachable, nullptr, false);
    CHECK(down.state == ConnectionState::kNotReady && down.rows[0].mark == Mark::kProblem);
    CHECK(down.rows[0].text.find("Lobby unavailable") == 0);
}

void StatusFromTest() {
    const online::ConnectionFacts ready = ReadyFacts();
    const ConnectionStatus ok = ConnectionStatusOf(true, OnlineLink::kUp, &ready, false);
    CHECK(ok.state == ConnectionState::kConnected && ok.tested);
    CHECK(Labels(ok) == (std::vector<std::string>{"Lobby", "Public", "Direct", "Router", "Relay"}));
    CHECK(ok.rows[1].mark == Mark::kOk && ok.rows[2].mark == Mark::kOk && ok.rows[4].mark == Mark::kOk);
    CHECK(ok.headline == "Connected. Ready for online play.");

    online::ConnectionFacts symmetric = ready;
    symmetric.same_mapping = false;
    const ConnectionStatus relay = ConnectionStatusOf(true, OnlineLink::kUp, &symmetric, false);
    CHECK(relay.state == ConnectionState::kConnected && relay.rows[2].mark == Mark::kNote && relay.rows[4].mark == Mark::kOk);
    CHECK(relay.headline.find("relay") != std::string::npos);

    online::ConnectionFacts closed = symmetric;
    closed.relay_ok = false;
    const ConnectionStatus limited = ConnectionStatusOf(true, OnlineLink::kUp, &closed, false);
    CHECK(limited.state == ConnectionState::kLimited && limited.rows[4].mark == Mark::kProblem);
    CHECK(limited.headline.rfind("Limited", 0) == 0);

    online::ConnectionFacts port = ready;
    port.closed_ports = "7201-7210";
    const ConnectionStatus blocked = ConnectionStatusOf(true, OnlineLink::kUp, &port, false);
    CHECK(blocked.state == ConnectionState::kLimited && blocked.rows[1].mark == Mark::kProblem);

    const ConnectionStatus lost = ConnectionStatusOf(true, OnlineLink::kUnreachable, &ready, false);
    CHECK(lost.state == ConnectionState::kNotReady && lost.rows[4].mark == Mark::kProblem);
    const ConnectionStatus reconnecting = ConnectionStatusOf(true, OnlineLink::kConnecting, &ready, false);
    CHECK(reconnecting.state == ConnectionState::kConnecting && reconnecting.rows[4].mark == Mark::kOk);
    CHECK(ConnectionStatusOf(true, OnlineLink::kUp, &ready, true).headline.find("Testing") != std::string::npos);
}

void FactsCodec() {
    online::ConnectionFacts f = ReadyFacts();
    f.router = online::ConnectionFacts::Router::kMappedBehindNat;
    f.closed_ports = "7201-7210";
    const std::string text = online::EncodeConnectionFacts(f, 1762900000);
    CHECK(text.find('.') == std::string::npos);
    online::ConnectionFacts back;
    int64_t when = 0;
    CHECK(online::DecodeConnectionFacts(text, back, when) && when == 1762900000);
    CHECK(back.lobby_ok && back.relay_ok && back.udp_ok && back.second_answer && back.same_mapping);
    CHECK(back.router == online::ConnectionFacts::Router::kMappedBehindNat && back.udp_port == 7201 &&
          back.lobby_latency_ms == 42 && back.closed_ports == "7201-7210");
    for (const char* bad : {"", "2:111111111:7201:1:5", "1:11111111:7201:1:5", "1:111111111:70000:1:5",
                            "1:111111111:7201:1:0", "garbage"}) {
        CHECK(!online::DecodeConnectionFacts(bad, back, when));
    }
    CHECK(TestedAgoText(5) == "Tested just now" && TestedAgoText(300) == "Tested 5 min ago");
    CHECK(TestedAgoText(7200) == "Tested 2 h ago" && TestedAgoText(3 * 86400) == "Tested 3 days ago");
    CHECK(online::ConnectionTestPort(0) == 7201 && online::ConnectionTestPort(7300) == 7300);
}

void TestGating() {
    CHECK(ConnectionTestLookOf(true).panel && ConnectionTestLookOf(true).primary_button &&
          std::string(ConnectionTestLookOf(true).required_text) == "Connection test required");
    CHECK(!ConnectionTestLookOf(false).panel && !ConnectionTestLookOf(false).primary_button);
    CHECK(ConnectionTestEmphasis(-1.0) == 0.0f && ConnectionTestEmphasis(10.0) == 0.0f);
    const float pulse = ConnectionTestEmphasis(0.2);
    CHECK(pulse >= 0.0f && pulse <= 1.0f);
    CHECK(ConnectionTestNeeded(true, false, 0, 7201));
    CHECK(ConnectionTestNeeded(true, true, 7201, 7201));
    CHECK(!ConnectionTestNeeded(true, false, 7201, 7201));
    CHECK(!ConnectionTestNeeded(false, false, 0, 7201));
    PlayAttemptDetector detector;
    CHECK(!detector.Pressed(1) && detector.Pressed(1) && !detector.Pressed(2));
}

void InviteShortcut() {
    using online::InviteGateFor;
    const auto gate = [](bool configured, bool enabled, bool service, bool pit, bool playing, bool second, bool joining,
                         bool pending, int seat, bool room, bool open, int players) {
        return InviteGateFor(configured, enabled, service, pit, playing, second, joining, pending, seat, room, open, players);
    };
    CHECK(!gate(false, true, true, true, false, false, false, false, -1, false, false, 0).visible);
    CHECK(!gate(true, false, true, true, false, false, false, false, -1, false, false, 0).visible);
    CHECK(!gate(true, true, false, true, false, false, false, false, -1, false, false, 0).visible);
    CHECK(!gate(true, true, true, false, false, false, false, false, -1, false, false, 0).visible);
    CHECK(!gate(true, true, true, true, true, false, false, false, -1, false, false, 0).visible);
    CHECK(!gate(true, true, true, true, false, true, false, false, -1, false, false, 0).visible);
    CHECK(!gate(true, true, true, true, false, false, true, false, -1, false, false, 0).visible);
    CHECK(!gate(true, true, true, true, false, false, false, true, -1, false, false, 0).visible);
    CHECK(!gate(true, true, true, true, false, false, false, false, 1, true, true, 1).visible);
    CHECK(!gate(true, true, true, true, false, false, false, false, 0, true, true, 2).visible);
    CHECK(gate(true, true, true, true, false, false, false, false, -1, false, false, 0).visible);
    CHECK(gate(true, true, true, true, false, false, false, false, 0, true, true, 1).visible);
    CHECK(gate(true, true, true, true, false, false, false, false, -1, false, false, 0).reason == std::string("host_no_session"));
}

void Friends() {
    OnlinePlayer alpha{"AAAA-AAAA", "Alpha", true, true, "Windows", "0.1.2", "CUSA57767-1.00", false, "", true};
    OnlinePlayer bravo{"BBBB-BBBB", "Bravo", true, false, "Linux", "0.1.2", "CUSA57767-1.01", false, "", true};
    OnlinePlayer charlie{"CCCC-CCCC", "Charlie", false, false, "", "", "", false, "", true};
    CHECK(FriendStatusOf(alpha).text.rfind("Online, in a room", 0) == 0);
    CHECK(!CanJoinFriend(alpha, "CUSA57767-1.00"));
    CHECK(!FriendStatusOf(alpha).incompatible && !FriendStatusOf(bravo).incompatible);
    alpha.compatible = bravo.compatible = charlie.compatible = false;
    CHECK(FriendStatusOf(alpha).incompatible && FriendStatusOf(bravo).incompatible);
    CHECK(FriendStatusOf(charlie).text == "Offline" && !FriendStatusOf(charlie).incompatible);
    CHECK(FriendSectionTitle("Friends", 2) == "Friends (2)");
    CHECK(FriendSectionTitle("Outgoing requests", 0) == "Outgoing requests (0)");
}

void Invitations() {
    SquadInvitation invite{"invite-1", "", "Alpha", "CUSA57767-1.00", 1, 2, 0, true, true};
    CHECK(CanAcceptInvitation(invite, "CUSA57767-1.00"));
    CHECK(SquadInvitationText(invite, "CUSA57767-1.00") == "1/2 players \xC2\xB7 just now");
    SquadInvitation other = invite;
    other.build = "CUSA57767-1.01";
    CHECK(CanAcceptInvitation(other, "CUSA57767-1.00") && CanAcceptInvitation(invite, "CUSA57767-1.01"));
    CHECK(SquadInvitationText(other, "CUSA57767-1.00") == SquadInvitationText(invite, "CUSA57767-1.00"));
    other.compatible = false;
    CHECK(!CanAcceptInvitation(other, "CUSA57767-1.00") && !CanAcceptInvitation(other, "CUSA57767-1.01"));
    CHECK(SquadInvitationText(other, "CUSA57767-1.00") == "Version mismatch");
    CHECK(!CanAcceptInvitation(invite, ""));
    CHECK(SquadInvitationText(invite, "") == "Install the game to join.");
    CHECK(PendingJoinText("", "invite-1", 1762900000) == "invite=invite-1\nat=1762900000\n");
    const auto sections = OnlinePageSections(true, OnlineTab::kFriends, 1, false, 2);
    CHECK(sections.size() >= 5 && sections[3] == OnlineSection::kInvitations &&
          sections[4] == OnlineSection::kFriendRequests);
}

void Lobby() {
    std::vector<LobbyPlayer> players{{"DDDD-DDDD", "delta", "", LobbyRelation::kNone},
                                     {"BBBB-BBBB", "Bravo", "0.1.2", LobbyRelation::kFriend},
                                     {"CCCC-CCCC", "charlie", "", LobbyRelation::kIncoming},
                                     {"AAAA-AAAA", "Alpha", "", LobbyRelation::kPending}};
    SortLobbyPlayers(players);
    CHECK(players[0].relation == LobbyRelation::kIncoming && players[1].relation == LobbyRelation::kPending);
    CHECK(LobbyVersionLabel(players[1]) == "Version unknown");
    CHECK(LobbyUpdatedText(0) == "Updated just now" && LobbyUpdatedText(3) == "Updated 3 min ago");
    const LobbyAction incoming = LobbyActionOf(LobbyRelation::kIncoming);
    CHECK(incoming.enabled && incoming.primary && incoming.decline && std::string(incoming.text) == "Accept");
    CHECK(!LobbyActionOf(LobbyRelation::kFriend).enabled);
    LobbyRefresh refresh;
    CHECK(refresh.Due(10.0));
    refresh.Start(10.0);
    CHECK(!refresh.Due(11.0));
    refresh.Soon(11.0);
    refresh.Finish();
    CHECK(refresh.Due(11.0));
}

// Every online sentence a Portuguese player meets, built by the code that builds it in the port.
void PortugueseTexts() {
    std::set<std::string> texts;
    for (int bits = 0; bits < 1 << 8; ++bits) {
        for (const auto router : {online::ConnectionFacts::Router::kNone, online::ConnectionFacts::Router::kMapped,
                                  online::ConnectionFacts::Router::kMappedBehindNat}) {
            online::ConnectionFacts f;
            f.identity_ok = bits & 1;
            f.lobby_ok = bits & 2;
            f.lobby_latency_ms = bits & 4 ? 42 : -1;
            f.udp_ok = bits & 8;
            f.second_answer = bits & 16;
            f.same_mapping = f.second_answer && (bits & 32);
            f.relay_ok = bits & 64;
            f.udp_port = bits & 128 ? 7201 : 0;
            f.closed_ports = (bits & 128) && !f.udp_ok ? "7101-7110" : "";
            f.router = router;
            for (const auto& line : online::SummarizeConnection(f).lines) texts.insert(line.text);
        }
    }
    for (const char* code : {"version_mismatch", "not_found", "not_friends", "offline", "busy", "room_full", "room_not_open",
                             "need_players", "bad_request", "limit", "proto", "unauthorized", "unreachable", "relay_unavailable",
                             "internal"}) {
        texts.insert(online::DescribeServiceError(code));
    }
    for (const auto kind : {online_menu::DepartureKind::Left, online_menu::DepartureKind::Lost, online_menu::DepartureKind::Ended}) {
        const auto lines = online_menu::DepartureLines(kind, "Deimos");
        texts.insert({lines.title, lines.line1, lines.line2});
    }
    SetUiLanguage(kUiLanguagePortugueseBrazil, "", "");
    for (const std::string& text : texts) {
        if (TrValue(text) != text) continue;
        std::printf("FAIL no Portuguese text: %s\n", text.c_str());
        ++g_failures;
    }
    CHECK(TrValue("Deimos left the session") == "Deimos saiu da sessão");
    SetUiLanguage(kUiLanguageEnglish, "", "");
    CHECK(TrValue(*texts.begin()) == *texts.begin());
}

}  // namespace

int main() {
    Sections();
    StatusOffline();
    StatusWithoutTest();
    StatusFromTest();
    FactsCodec();
    TestGating();
    InviteShortcut();
    Friends();
    Invitations();
    Lobby();
    PortugueseTexts();
    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "online view tests OK", g_failures);
    return g_failures ? 1 : 0;
}
