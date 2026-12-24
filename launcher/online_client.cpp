#include "online_client.h"

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <utility>

#include "online/constants.h"
#include "online/identity.h"
#include "online/protocol.h"

#ifndef SOS_PORT_VERSION
#define SOS_PORT_VERSION "unknown"
#endif

namespace sos {
namespace {

std::string PlatformName() {
#if defined(_WIN32)
    return "Windows";
#elif defined(__ANDROID__)
    return "Android";
#else
    std::FILE* file = std::fopen("/sys/devices/virtual/dmi/id/product_name", "rb");
    if (!file) return "Linux";
    char text[128] = {};
    std::fgets(text, sizeof(text) - 1, file);
    std::fclose(file);
    std::string product(text);
    while (!product.empty() && (product.back() == '\n' || product.back() == '\r')) product.pop_back();
    return product == "Jupiter" || product == "Galileo" ? "Steam Deck" : "Linux";
#endif
}

OnlineLink LinkOf(online::Connection connection) {
    switch (connection) {
    case online::Connection::kChecking: return OnlineLink::kConnecting;
    case online::Connection::kOnline: return OnlineLink::kUp;
    case online::Connection::kOffline:
    case online::Connection::kError: return OnlineLink::kUnreachable;
    case online::Connection::kOff: break;
    }
    return OnlineLink::kOff;
}

OnlinePlayer PlayerOf(const online::Friend& friend_entry) {
    OnlinePlayer player;
    player.account = friend_entry.player;
    player.name = friend_entry.name.empty() ? friend_entry.player : friend_entry.name;
    player.online = friend_entry.online;
    player.in_room = friend_entry.state == online::FriendState::kHosting ||
                     friend_entry.state == online::FriendState::kInGame;
    player.platform = friend_entry.platform;
    player.version = friend_entry.version;
    player.build = friend_entry.image;
    player.compatible = friend_entry.compatible;
    return player;
}

OnlinePlayer RequestOf(const online::Request& request) {
    OnlinePlayer player;
    player.account = request.player;
    player.name = request.name.empty() ? request.player : request.name;
    return player;
}

SquadInvitation InvitationOf(const online::Invite& invite) {
    SquadInvitation invitation;
    invitation.invitation = invite.id;
    invitation.name = invite.host_name.empty() ? invite.host : invite.host_name;
    invitation.build = invite.image;
    invitation.players = invite.players;
    invitation.slots = invite.capacity;
    invitation.joinable = !invite.id.empty();
    invitation.compatible = invite.compatible;
    return invitation;
}

bool Has(const std::vector<OnlinePlayer>& players, const std::string& account) {
    for (const OnlinePlayer& player : players) {
        if (player.account == account) return true;
    }
    return false;
}

LobbyRelation RelationOf(const std::string& account, const OnlineClient::State& state) {
    if (Has(state.incoming, account)) return LobbyRelation::kIncoming;
    if (Has(state.outgoing, account)) return LobbyRelation::kPending;
    if (Has(state.friends, account)) return LobbyRelation::kFriend;
    return LobbyRelation::kNone;
}

constexpr double kHoldReplySeconds = 10.0;
constexpr double kDeclineFlushSeconds = 1.0;

}  // namespace

OnlineClient::OnlineClient(std::filesystem::path user_dir) : user_dir_(std::move(user_dir)) {}

OnlineClient::~OnlineClient() {
    if (service_) service_->Apply({false, name_, false, false, std::nullopt});
}

void OnlineClient::Update(bool on, const OnlineConfig& config, const std::string&, const std::string& build, double now) {
    now_ = now;
    if (!on) {
        ReleaseAccepted();
        if (service_) {
            service_->Apply({false, name_, false, false, std::nullopt});
            service_.reset();
        }
        const int finished = state_.tests_finished;
        state_ = {};
        state_.tests_finished = finished;
        local_notice_.clear();
        service_config_ = {};
        name_.clear();
        build_.clear();
        wanted_name_.clear();
        return;
    }
    const bool first = !service_;
    if (config.name != wanted_name_) {
        wanted_name_ = config.name;
        name_since_ = now;
    }
    const bool name_settled = first || now - name_since_ >= 1.5;
    const bool network_changed = config.lobby != service_config_.lobby || config.stun != service_config_.stun ||
                                 config.upnp != service_config_.upnp || config.udp_port != service_config_.udp_port;
    if (!service_ || (!state_.testing && (network_changed || build != build_ || (config.name != name_ && name_settled)))) {
        if (service_) service_->Apply({false, name_, false, false, std::nullopt});
        service_.reset();
        online::ServiceConfig service_config;
        service_config.url = config.lobby;
        service_config.image = build.empty() ? online::kImageId : build;
        service_config.build = online::kBuildNumber;
        service_config.version = SOS_PORT_VERSION;
        service_config.platform = PlatformName();
        service_config.stun = config.stun;
        service_config.upnp = config.upnp;
        service_config.game_ports = config.udp_port ? std::vector<uint16_t>{config.udp_port} : online::GamePortRange();
        service_config.identity = [dir = user_dir_] { return online::LoadOrCreateIdentity(dir); };
        service_config.log = [](const std::string& line) { std::printf("%s\n", line.c_str()); };
        service_ = std::make_unique<online::OnlineService>(std::move(service_config));
        service_config_ = config;
        service_tests_finished_ = 0;
        name_ = config.name;
        build_ = build;
    }
    service_->Apply({true, config.name == name_ || name_settled ? config.name : name_, config.lobby_visible,
                     config.leaderboard_publish, config.leaderboard_participation});
    service_->Update(now);

    const online::Snapshot snapshot = service_->snapshot();
    state_.link = LinkOf(snapshot.connection);
    state_.friend_code = snapshot.friend_code;
    state_.friends.clear();
    for (const online::Friend& friend_entry : snapshot.friends) state_.friends.push_back(PlayerOf(friend_entry));
    state_.incoming.clear();
    for (const online::Request& request : snapshot.incoming) state_.incoming.push_back(RequestOf(request));
    state_.outgoing.clear();
    for (const online::Request& request : snapshot.outgoing) state_.outgoing.push_back(RequestOf(request));
    state_.invitations.clear();
    for (const online::Invite& invite : snapshot.invites) state_.invitations.push_back(InvitationOf(invite));
    FinishAccept(snapshot.hold);
    state_.fetched = snapshot.fetched;
    state_.notice = local_notice_.empty() ? snapshot.notice : local_notice_;
    state_.lobby.clear();
    for (const online::Friend& entry : snapshot.lobby) {
        LobbyPlayer player{entry.player, entry.name.empty() ? entry.player : entry.name, entry.version};
        player.relation = RelationOf(entry.player, state_);
        state_.lobby.push_back(std::move(player));
    }
    SortLobbyPlayers(state_.lobby);
    state_.lobby_total = state_.lobby.size();
    state_.lobby_fetched = snapshot.lobby_fetched;
    state_.lobby_updated_at = now;
    state_.lobby_problem = snapshot.connection == online::Connection::kError ? "The Lobby is not available right now." : "";
    const online::ServiceCapabilities capabilities = service_->Capabilities();
    state_.leaderboards = snapshot.connection == online::Connection::kOnline ? capabilities.leaderboards : 0;
    state_.account = snapshot.friend_code;
    state_.testing = snapshot.testing;
    if (snapshot.tests_finished > service_tests_finished_) {
        service_tests_finished_ = snapshot.tests_finished;
        ++state_.tests_finished;
        state_.test = snapshot.test;
    }
}

void OnlineClient::AddFriend(const std::string& code) {
    local_notice_.clear();
    if (!service_) {
        local_notice_ = "The online service did not answer. Try again.";
        return;
    }
    switch (service_->AddFriend(code)) {
    case online::FriendRequestResult::kSent: local_notice_ = "Friend request sent."; break;
    case online::FriendRequestResult::kNotConnected:
        local_notice_ = "The online service did not answer. Try again.";
        break;
    case online::FriendRequestResult::kInvalid: local_notice_ = "That is not a valid friend code."; break;
    case online::FriendRequestResult::kOwnCode: local_notice_ = "That is your own friend code."; break;
    case online::FriendRequestResult::kAlreadyFriends: local_notice_ = "You are already friends."; break;
    case online::FriendRequestResult::kAlreadyPending: local_notice_ = "A request is already waiting."; break;
    }
}

void OnlineClient::Accept(const std::string& account) {
    if (service_) service_->AcceptFriend(account);
}

void OnlineClient::Decline(const std::string& account) {
    if (service_) service_->DeclineFriend(account);
}

void OnlineClient::Remove(const std::string& account) {
    if (service_) service_->RemoveFriend(account);
}

void OnlineClient::DeclineInvitation(const std::string& invitation) {
    if (accepting_ == invitation) accepting_.clear();
    if (accepted_ == invitation) ReleaseAccepted();
    else if (service_) service_->DeclineInvite(invitation);
}

void OnlineClient::AcceptInvitation(const std::string& invitation) {
    local_notice_.clear();
    if (!service_ || !service_->HoldInvite(invitation)) {
        local_notice_ = "The invitation is no longer available.";
        return;
    }
    accepting_ = invitation;
    accept_deadline_ = now_ + kHoldReplySeconds;
}

void OnlineClient::FinishAccept(const online::InviteHold& hold) {
    if (accepting_.empty()) return;
    using HoldState = online::InviteHold::State;
    const bool answered = hold.invite == accepting_;
    if (answered && hold.state == HoldState::kHeld) {
        std::error_code ec;
        std::filesystem::create_directories(user_dir_, ec);
        std::ofstream out(PendingJoinFile(), std::ios::binary | std::ios::trunc);
        out << PendingJoinText({}, accepting_, int64_t(std::time(nullptr)));
        out.close();
        if (out) {
            std::printf("Online: invitation accepted; starting the game\n");
            accepted_ = accepting_;
            saved_ = true;
        } else {
            std::printf("Online: could not save the invitation for the game\n");
            service_->DeclineInvite(accepting_);
        }
        accepting_.clear();
    } else if ((answered && hold.state == HoldState::kRefused) || now_ >= accept_deadline_) {
        std::printf("Online: the invitation could not be kept for the game\n");
        local_notice_ = "The invitation is no longer available.";
        accepting_.clear();
    }
}

bool OnlineClient::TakeAccepted() {
    const bool saved = saved_;
    saved_ = false;
    return saved;
}

void OnlineClient::ReleaseAccepted() {
    accepting_.clear();
    saved_ = false;
    if (accepted_.empty()) return;
    if (service_) {
        service_->DeclineInvite(accepted_);
        service_->LeaveForExit(kDeclineFlushSeconds);
    }
    std::error_code ec;
    std::filesystem::remove(PendingJoinFile(), ec);
    accepted_.clear();
}

void OnlineClient::RequestFromLobby(const std::string& player) {
    local_notice_.clear();
    if (!service_) {
        local_notice_ = "The online service did not answer. Try again.";
        return;
    }
    switch (service_->AddFriend(player)) {
    case online::FriendRequestResult::kSent: local_notice_ = "Friend request sent."; break;
    case online::FriendRequestResult::kNotConnected:
        local_notice_ = "The online service did not answer. Try again.";
        break;
    case online::FriendRequestResult::kInvalid: local_notice_ = "That player is no longer in the Lobby."; break;
    case online::FriendRequestResult::kOwnCode: local_notice_ = "That is your own friend code."; break;
    case online::FriendRequestResult::kAlreadyFriends: local_notice_ = "You are already friends."; break;
    case online::FriendRequestResult::kAlreadyPending: local_notice_ = "A request is already waiting."; break;
    }
}

void OnlineClient::DeclineFromLobby(const std::string& player) {
    if (service_) service_->DeclineFriend(player);
}

void OnlineClient::RefreshLobby(double) {
    if (service_) service_->RefreshLobbyNow();
}

int OnlineClient::Call(const std::string& op, const std::string& fields) {
    return service_ ? service_->Call(op, fields) : 0;
}

std::vector<online::OnlineService::CallReply> OnlineClient::TakeReplies() {
    return service_ ? service_->TakeCallReplies() : std::vector<online::OnlineService::CallReply>{};
}

bool OnlineClient::TestConnection() {
    if (!service_ || state_.testing) return false;
    service_->TestConnection();
    state_.testing = true;
    return true;
}

}  // namespace sos
