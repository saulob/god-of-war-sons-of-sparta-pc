// What the Online page shows, apart from drawing it: its tabs and sections, the Online play switch and the players the
// Lobby lists.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "online/connection_test.h"

namespace sos {

// The launcher's own lobby link.
enum class OnlineLink { kOff, kConnecting, kUp, kUnreachable };

enum class OnlineSection {
    kOnlinePlay,
    kTabs,
    kStatusLine,
    kFriendRequests,
    kInvitations,
    kOnlineName,
    kFriendCode,
    kConnectionTest,
    kFriends,
    kPublicRooms,
    kLobbyVisibility,
    kLobbyPlayers
};

enum class OnlineTab { kSettings, kFriends, kLobby };
inline constexpr OnlineTab kOnlineTabs[] = {OnlineTab::kSettings, OnlineTab::kFriends, OnlineTab::kLobby};
const char* OnlineTabLabel(OnlineTab tab);

// With online play off only its switch is shown; on, the tabs and the sections of the selected one follow it.
std::vector<OnlineSection> OnlinePageSections(bool on, OnlineTab tab, size_t friend_requests, bool lobby_visible,
                                              size_t invitations = 0);

// `on` is the effective state: SOS_ONLINE, when set, wins over the saved switch and locks it.
struct OnlinePlaySwitch {
    bool on = false;
    bool locked = false;
};
OnlinePlaySwitch ResolveOnlinePlay(bool saved);

inline constexpr char kConnectionTestRequired[] = "Run the Connection test on the Online page before playing online.";

// What the Online page says about the connection: the Lobby row is the launcher's link as it is now; Public, Direct,
// Router and Relay come from the last finished Connection test, never assumed.
enum class ConnectionState { kOffline, kConnecting, kConnected, kLimited, kNotReady };
const char* ConnectionStateText(ConnectionState state);

struct ConnectionStatusRow {
    std::string label;
    online::ConnectionReport::Mark mark = online::ConnectionReport::Mark::kNote;
    const char* status = "";  // Ready, Limited, Not ready, Connecting or Not tested
    std::string text;
};

struct ConnectionStatus {
    ConnectionState state = ConnectionState::kOffline;
    std::string headline;
    std::vector<ConnectionStatusRow> rows;
    bool tested = false;
};

// `last_test` is null when no test has finished with Online play on.
ConnectionStatus ConnectionStatusOf(bool online_on, OnlineLink link, const online::ConnectionFacts* last_test, bool testing);
// "Tested just now", "Tested 5 min ago", "Tested 3 h ago", "Tested 2 days ago".
std::string TestedAgoText(int64_t seconds);
// Under the running Connection test on Windows, whose firewall may ask about the multiplayer port's first use; none
// elsewhere.
const char* ConnectionTestRunningNote(bool windows);

// How the Connection test section is drawn: while PLAY waits for the test it is a gold panel with the Run test button as
// the primary action; otherwise the plain row.
struct ConnectionTestLook {
    bool panel = false;
    bool primary_button = false;
    const char* required_text = nullptr;
};
ConnectionTestLook ConnectionTestLookOf(bool required);

// The panel's border and tint, 0 to 1, for the seconds since a blocked PLAY pointed at it: a few soft pulses that fade
// out; 0 before and after.
inline constexpr double kConnectionTestEmphasisSeconds = 2.5;
float ConnectionTestEmphasis(double seconds_since_blocked);

// Whether Online play is on and no test has finished on the game's UDP port, or one is running.
bool ConnectionTestNeeded(bool online_on, bool testing, uint16_t saved_port, uint16_t port);

// The launcher asks whether PLAY may start every frame to grey its button, and once more when PLAY is pressed.
class PlayAttemptDetector {
public:
    bool Pressed(int frame) {
        const bool again = frame == last_frame_;
        last_frame_ = frame;
        return again;
    }

private:
    int last_frame_ = -1;
};

struct OnlinePlayer {
    std::string account;  // the friend code; never shown beside the name
    std::string name;
    bool online = false;
    bool in_room = false;
    std::string platform;
    std::string version;
    int online_protocol = 0;
    std::string build;     // the game build of the friend's room ("CUSA57767-1.00")
    bool joinable = false; // the Pit is invitation-only, so never from the friend list
    std::string session;
    bool compatible = true;
};

const char* FriendPresence(const OnlinePlayer& player);

// The Friends tab's headings with their counts: "Friends (2)", "Incoming requests (1)", "Outgoing requests (0)".
std::string FriendSectionTitle(const char* section, size_t count);
inline constexpr char kFriendsOnlyByRequest[] =
    "Players in the Lobby are not your friends until one sends a friend request and the other accepts it.";

// The line under a friend's name and whether to add "Incompatible".
struct FriendStatus {
    std::string text;
    bool incompatible = false;
};
FriendStatus FriendStatusOf(const OnlinePlayer& player, const std::string& local_build);
bool CanJoinFriend(const OnlinePlayer& player, const std::string& local_build);

// A Pit invitation from a friend.
struct SquadInvitation {
    std::string invitation;  // names it in invite.answer; never shown
    std::string session;
    std::string name;
    std::string build;
    int players = 0, slots = 0, minutes = 0;
    bool joinable = false;
};

// "2/2 players · just now", or why it cannot be accepted now.
std::string SquadInvitationText(const SquadInvitation& invitation, const std::string& local_build);
bool CanAcceptInvitation(const SquadInvitation& invitation, const std::string& local_build);

// The online_join.ini text the game reads at start.
std::string PendingJoinText(const std::string& session, const std::string& invitation, int64_t unix_seconds);

// What the lobby says this player is to the one reading the list.
enum class LobbyRelation { kNone, kPending, kFriend, kIncoming };

struct LobbyPlayer {
    std::string player;  // the friend code of this listing; never shown
    std::string name;
    std::string version;
    LobbyRelation relation = LobbyRelation::kNone;
};

// Requests to answer first, then pending, friends and everyone else, by name within each.
void SortLobbyPlayers(std::vector<LobbyPlayer>& players);
std::string LobbyVersionLabel(const LobbyPlayer& player);
std::string LobbyUpdatedText(int minutes);

struct LobbyAction {
    const char* text = nullptr;
    bool enabled = false;
    bool primary = false;
    bool decline = false;  // Decline sits beside it
};
LobbyAction LobbyActionOf(LobbyRelation relation);

// When the Lobby list is read: rarely by itself, at once for a friend event or the button, one read at a time.
class LobbyRefresh {
public:
    static constexpr double kAutoSeconds = 300.0;
    static constexpr double kManualGapSeconds = 5.0;
    static constexpr double kRetrySeconds = 30.0;

    bool active() const { return active_; }
    bool Due(double now) const { return !active_ && now >= next_; }
    void Start(double now) {
        active_ = true;
        started_ = now;
        next_ = now + kAutoSeconds;
    }
    void Finish() { active_ = false; }
    void Fail(double now) {
        active_ = false;
        next_ = next_ < now + kRetrySeconds ? next_ : now + kRetrySeconds;
    }
    void Soon(double now) { next_ = now; }
    bool Manual(double now) {
        if (active_ || now - started_ < kManualGapSeconds) return false;
        next_ = now;
        return true;
    }
    void Reset() {
        active_ = false;
        next_ = 0;
    }

private:
    bool active_ = false;
    double next_ = 0;
    double started_ = -1e9;
};

}  // namespace sos
