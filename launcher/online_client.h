#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "online/online_service.h"
#include "online_settings.h"
#include "online_view.h"

namespace sos {

// The launcher's lobby link while online play is on. It shows the player online to friends and keeps the friend code,
// the friends, the requests and the Pit invitations current from the service. Used from one thread.
class OnlineClient {
public:
    using Link = OnlineLink;
    struct State {
        Link link = Link::kOff;
        std::string friend_code;
        std::vector<OnlinePlayer> friends, incoming, outgoing;
        std::vector<SquadInvitation> invitations;
        bool fetched = false;
        std::string notice;
        std::vector<LobbyPlayer> lobby;
        size_t lobby_total = 0;
        bool lobby_fetched = false;
        double lobby_updated_at = 0;
        std::string lobby_problem;
        bool testing = false;
        std::optional<online::ConnectionReport> test;
        int tests_finished = 0;
        int leaderboards = 0;  // the service's Leaderboards format; 0 for a service without them
        std::string account;   // this player's friend code once signed in
    };

    explicit OnlineClient(std::filesystem::path user_dir);
    ~OnlineClient();

    void Update(bool on, const OnlineConfig& config, const std::string& game, const std::string& build, double now);

    void AddFriend(const std::string& code);
    void Accept(const std::string& account);
    void Decline(const std::string& account);
    void Remove(const std::string& account);
    void DeclineInvitation(const std::string& invitation);
    void RequestFromLobby(const std::string& player);
    void DeclineFromLobby(const std::string& player);
    void RefreshLobby(double now);
    void RefreshRooms(double) {}
    bool TestConnection();
    // A request of the Leaderboards page: `fields` are the body's JSON members without braces. 0 when not signed in.
    int Call(const std::string& op, const std::string& fields);
    std::vector<online::OnlineService::CallReply> TakeReplies();
    bool LobbyRefreshing() const { return false; }
    void WatchLobby(double) {}

    const State& state() const { return state_; }

private:
    void Sync(const OnlineConfig& config, const std::string& build, double now);

    std::filesystem::path user_dir_;
    std::unique_ptr<online::OnlineService> service_;
    OnlineConfig service_config_;
    int service_tests_finished_ = 0;
    std::string name_, build_;
    std::string wanted_name_;
    double name_since_ = 0;
    std::string local_notice_;
    State state_;
};

}  // namespace sos
