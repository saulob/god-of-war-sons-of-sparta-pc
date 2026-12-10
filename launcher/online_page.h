#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "online/connection_test.h"
#include "online_client.h"
#include "online_view.h"
#include "trg/launcher.h"
#include "trg/settings.h"

namespace sos {

class LauncherSettings;

// The launcher's Online page: online play, then with it on the Settings, Friends and Lobby tabs. Its lobby link
// (OnlineClient) runs on every launcher frame, not only while the page is shown.
class OnlinePage {
public:
    explicit OnlinePage(std::filesystem::path user_dir);
    ~OnlinePage();

    // `build` is the installed game build ("CUSA57767-1.00"), empty when none is.
    void Tick(LauncherSettings& settings, const std::string& build, double now);
    // Friend requests and Pit invitations waiting for an answer.
    size_t PendingRequests() const { return client_.state().incoming.size() + client_.state().invitations.size(); }
    // An accepted invitation left the pending join for the game: start it.
    bool TakePlayRequest(std::string* pending_join);
    bool Busy() const { return play_requested_; }
    // Online play is on and no Connection test has finished on the game's UDP port, or one is running.
    bool PlayNeedsTest(const trg::SettingsStore& settings) const;
    // PLAY was pressed while it waits for the test: the next Draw opens its tab, scrolls to the section, brightens it for
    // a moment and focuses Run test.
    void PointToConnectionTest() {
        tab_ = OnlineTab::kSettings;
        pointed_ = true;
    }
    void Draw(trg::Ui& ui);
    const OnlineClient::State& state() const { return client_.state(); }
    OnlineClient* client() { return &client_; }

private:
    void RecordFinishedTest(LauncherSettings& settings);
    void AcceptInvite(const SquadInvitation& invitation);
    void DrawOnlinePlay(trg::Ui& ui, const OnlinePlaySwitch& online);
    void DrawTabs(trg::Ui& ui, size_t friend_requests);
    void DrawFriendRequests(trg::Ui& ui);
    void DrawInvitations(trg::Ui& ui);
    void DrawFriendCode(trg::Ui& ui);
    void DrawConnectionTest(trg::Ui& ui);
    ConnectionStatus Status() const;
    void DrawStatusLine(trg::Ui& ui);
    void DrawStatusRows(trg::Ui& ui, const ConnectionStatus& status);
    bool DrawRequiredTestRow(trg::Ui& ui, const ConnectionTestLook& look, const char* button, bool focus);
    void DrawFriends(trg::Ui& ui);
    void DrawPublicRooms(trg::Ui& ui);
    void DrawLobbyVisibility(trg::Ui& ui);
    void DrawLobbyPlayers(trg::Ui& ui);
    void DrawLobbyHeader(trg::Ui& ui, const OnlineClient::State& state);
    void DrawLobbyList(trg::Ui& ui, const OnlineClient::State& state);
    void DrawLobbyPlayer(trg::Ui& ui, const LobbyPlayer& player);
    void PersistChoices(LauncherSettings& settings);

    std::filesystem::path user_dir_;
    std::string build_;
    bool online_on_ = false;
    std::string last_test_text_;
    bool has_last_test_ = false;
    online::ConnectionFacts last_test_{};
    int64_t last_test_at_ = 0;
    int recorded_tests_ = 0;
    bool test_requested_ = false;
    std::optional<OnlineConfig> tested_config_;
    std::string last_test_diagnostic_;
    OnlineClient client_;
    std::optional<bool> sent_participation_;
    OnlineTab tab_ = OnlineTab::kSettings;
    bool was_on_ = false;
    // The online choices that could not be written, so a failed write is shown and not retried every frame.
    std::string unsaved_choices_;
    bool pointed_ = false;
    double pointed_at_ = -1e9;
    char add_code_[16] = {};
    int updated_minutes_ = -1;
    std::string updated_text_;
    bool play_requested_ = false;
};

}  // namespace sos
