// The launcher's Leaderboards page: public Players, The Pit and Trophies rankings, community statistics and the player's
// own records. Rankings are read over the Online page's lobby link, one request at a time, only while Online Play is on;
// local records are read on a worker thread.
#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "leaderboard_model.h"
#include "page_icons.h"

namespace trg {
class Ui;
class SettingsStore;
}

namespace sos {

class OnlineClient;

// One summary card: the number with its icon, then the label. Clears, Defeats and Deaths carry an accent; unknown values
// never do.
struct StatCard {
    std::string label, value;
    leaderboards::MetricIcon icon = leaderboards::MetricIcon::kNone;
    leaderboards::StatAccent accent = leaderboards::StatAccent::kNone;
    const char* tooltip = nullptr;
};

// The installed game's trophy list as this PC holds it: names are shown from here, never from the lobby.
struct LocalTrophy {
    int id = 0;
    int grade = 0;
    bool hidden = false, unlocked = false;
    std::string name;
};
struct LocalTrophies {
    std::string np_comm_id;
    int unlocked = 0, total = 0;
    std::vector<LocalTrophy> trophies;
    leaderboards::Collection collection;
};

struct LocalSnapshot {
    leaderboards::LocalRecords records;
    std::optional<LocalTrophies> trophies;
    std::optional<int> pit_integrity;
    bool pit_preexisting = false, pit_tracked = false;
};

struct LeaderboardHooks {
    std::function<OnlineClient*()> client;
    std::function<void()> confirm_notice;
    std::function<void()> open_online_page;
    std::function<void()> open_trophies_page;
    std::function<void()> enable_participation;
    // The installed game's app0, empty without one.
    std::function<std::filesystem::path()> app0;
    // The texture of an embedded icon (page_icons.h) at a pixel size; null or empty draws a shape instead.
    std::function<ImTextureID(const FileIconAsset& icon, int pixels)> icon_texture;
};

// The Leaderboards notice card (Online and Leaderboards pages); true when Confirm was pressed.
bool DrawLeaderboardsNotice(trg::Ui& ui);
// The local snapshot, read from files only (worker thread).
LocalSnapshot LoadLocalSnapshot(const std::filesystem::path& user_dir, const std::filesystem::path& app0);

class LeaderboardPage {
public:
    LeaderboardPage(std::filesystem::path user_dir, LeaderboardHooks hooks);
    ~LeaderboardPage();
    // Every frame, shown or not: answers to this page's requests, and the trophy collection's sync once per run.
    void Tick(const trg::SettingsStore& settings, double now);
    void Draw(trg::Ui& ui);
    void InvalidateLocal();

private:
    enum class Access { kOnlineOff, kConnecting, kUnreachable, kUnsupported, kReady };
    struct Search {
        char text[40] = {};
        std::string applied;
        double edited_at = -1;
    };
    struct Background;
    struct Wanted {
        std::string key;
        const char* op;
        net::Json body;
    };
    struct Group {
        leaderboards::Board board;
        leaderboards::Filters filters;
        int page = 0;
        Search search;
        std::optional<leaderboards::RankPage> shown;
    };

    Access AccessNow(bool online_on) const;
    void Want(const std::string& key, const char* op, net::Json body);
    void SendWanted(double now);
    void TakeReplies(double now);
    void LoadLocal();
    void PollLocal();
    void SyncCollection(const trg::SettingsStore& settings);

    void DrawBanner(trg::Ui& ui, bool online_on);
    void DrawTop(trg::Ui& ui, Access access);
    void DrawTabs(trg::Ui& ui, Access access, double now);
    bool DrawTabGate(trg::Ui& ui, Access access);
    bool DrawAnswerState(trg::Ui& ui, const std::string& key, const leaderboards::AnswerCache::Entry* entry, double now);
    void DrawLoading(trg::Ui& ui, const char* text);
    void DrawBoard(trg::Ui& ui, const leaderboards::Board* boards, size_t count, Group& group, double now);
    void DrawTable(trg::Ui& ui, leaderboards::Board board, const leaderboards::RankPage& page, bool stale, int scroll_row);
    void DrawPager(trg::Ui& ui, leaderboards::Board board, const leaderboards::RankPage& page, int& current);
    bool DrawShowMe(trg::Ui& ui, float line_top, double now);
    void DrawSearchStatus(trg::Ui& ui, const std::optional<leaderboards::RankPage>& shown, int& page, Search& search);
    void DrawTrophies(trg::Ui& ui, double now);
    void DrawTrophyList(trg::Ui& ui, const char* title, const std::vector<leaderboards::TrophyStat>& list, size_t count,
                        const char* empty);
    void DrawCommunity(trg::Ui& ui, double now);
    void DrawMyRecords(trg::Ui& ui, double now);
    void DrawEligibilitySummary(trg::Ui& ui, const leaderboards::LocalRecords& records);
    void DrawLocalRuns(trg::Ui& ui);
    void DrawCards(trg::Ui& ui, const std::vector<StatCard>& cards, int columns);
    void DrawBars(trg::Ui& ui, const char* title, const std::vector<std::pair<std::string, int64_t>>& rows,
                  const std::vector<std::string>& notes);
    const LocalTrophy* FindLocalTrophy(int id) const;
    std::string TrophyName(int id) const;
    std::string NpCommId() const;

    std::filesystem::path user_dir_;
    LeaderboardHooks hooks_;
    std::shared_ptr<leaderboards::AnswerCache> cache_ = std::make_shared<leaderboards::AnswerCache>();
    std::vector<Wanted> wanted_;
    std::map<int, std::string> tickets_;
    int collection_ticket_ = 0;
    std::string collection_sent_, collection_account_;
    leaderboards::Tab tab_ = leaderboards::Tab::kPlayers;
    bool participating_ = true;
    bool online_on_ = false;
    Access access_ = Access::kOnlineOff;
    Group players_{leaderboards::Board::kRunsPlayed, {}, 0, {}, {}};
    Group pit_{leaderboards::Board::kHighestScore, {}, 0, {}, {}};
    Group trophies_{leaderboards::Board::kTrophyCollection, {}, 0, {}, {}};
    leaderboards::ShowMe show_me_;
    double not_ranked_until_ = -1.0;
    std::string account_;
    std::shared_ptr<Background> local_job_;
    std::optional<LocalSnapshot> local_;
    int last_frame_ = -10;
};

} // namespace sos
