// The Leaderboards page's data: boards, filters and their requests to the lobby (leaderboards.* in docs/ONLINE.md), the
// answers parsed into plain rows, the local run history, and the request cache. No ImGui here.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "net/json.h"
#include "pit_history.h"

namespace sos::leaderboards {

enum class Tab { kPlayers, kThePit, kTrophies, kCommunity, kMyRecords };
inline constexpr Tab kTabs[] = {Tab::kPlayers, Tab::kThePit, Tab::kTrophies, Tab::kCommunity, Tab::kMyRecords};
const char* TabLabel(Tab tab);
// The lobby's Leaderboards format every tab of this launcher needs.
inline constexpr int kFormat = 1;

enum class Board {
    kRunsPlayed, kRunsCleared, kRoomsCleared, kSoloRuns, kLocalRuns, kOnlineRuns, kEnemiesDefeated, kTimePlayed,
    kHighestScore, kDeepestRun, kMostClears, kFastestClear, kMostAgonies, kAgonyMastery, kChallengesCompleted, kBestDuo,
    kTrophyCollection, kTrophyHunters, kMostDefeats, kMostDeaths
};
// Enemies Defeated has no board: the game keeps no count of them in The Pit (docs/ONLINE.md).
inline constexpr Board kPlayerBoards[] = {Board::kRunsPlayed, Board::kRunsCleared, Board::kMostDefeats, Board::kMostDeaths,
                                          Board::kRoomsCleared, Board::kSoloRuns, Board::kLocalRuns, Board::kOnlineRuns,
                                          Board::kTimePlayed};
inline constexpr Board kPitBoards[] = {Board::kHighestScore, Board::kDeepestRun,   Board::kMostClears,
                                       Board::kFastestClear, Board::kMostAgonies,  Board::kAgonyMastery,
                                       Board::kChallengesCompleted, Board::kBestDuo};
// The shared collection first; the clean new unlocks are the competitive board.
inline constexpr Board kTrophyBoards[] = {Board::kTrophyCollection, Board::kTrophyHunters};

const char* BoardWire(Board board);
const char* BoardLabel(Board board);
const char* BoardHelp(Board board);
const char* BoardEmptyHint(Board board);
bool BoardUsesMode(Board board);     // a play mode filter
bool BoardNeedsMode(Board board);    // never "All Modes" (Fastest Clear)
bool BoardUsesAgony(Board board);
bool BoardUsesChallenge(Board board);
bool BoardUsesConfig(Board board);   // one Agony configuration (Fastest Clear)
bool BoardIsTrophies(Board board);

struct Choice {
    const char* wire;
    const char* label;
};
inline constexpr Choice kPeriods[] = {{"all", "All Time"}, {"month", "This Month"}, {"week", "This Week"}};
inline constexpr Choice kModes[] = {{"all", "All Modes"}, {"solo", "Solo"}, {"local_coop", "Local Co-op"},
                                    {"online_coop", "Online Co-op"}};
inline constexpr Choice kScopes[] = {{"global", "Global"}, {"friends", "Friends"}};
// AgonyType in the game's order, with the in-game names.
inline constexpr Choice kAgonies[] = {{"all", "All Agonies"},    {"health", "Fear"},       {"magic", "Misery"},
                                      {"spirit", "Despair"},     {"regeneration", "Torment"}, {"explosion", "Calamity"},
                                      {"health_drain", "Pain"},  {"momentum", "Dread"},    {"status_effect", "Anguish"},
                                      {"meter_gate", "Terror"}};
// The gamble challenges the shipped room pools can place, with the game's own titles (GambleChallengeType names).
inline constexpr Choice kChallenges[] = {{"all", "All Challenges"}, {"nocrates", "Nocrates"}, {"goalie", "Defender"},
                                         {"pull", "Deadeye"},       {"chug", "Imbibe"},       {"eyes_up", "Foresight"}};
inline constexpr int kRooms = 21;

// Indexes into the lists above; `config` is Fastest Clear's Agony configuration ("" none).
struct Filters {
    int period = 0;
    int mode = 0;
    int scope = 0;
    int agony = 0;
    int challenge = 0;
    std::string config;
    bool operator==(const Filters&) const = default;
};
// What `board` can compare: filters it does not use go back to "All"; Fastest Clear gets one mode.
Filters Normalize(Board board, Filters filters);
net::Json RankingsBody(Board board, const Filters& filters, int page, std::string_view np = {}, std::string_view search = {});
std::string RankingsKey(Board board, const Filters& filters, int page, std::string_view np = {}, std::string_view search = {});

const char* WireLabel(const Choice* list, size_t count, std::string_view wire);
const char* ModeLabel(std::string_view wire);
const char* AgonyLabel(std::string_view wire);
const char* ChallengeLabel(std::string_view wire);
// "Fear 2, Misery 1"; "No Agonies" for "".
std::string ConfigLabel(std::string_view config);
// The configuration of a run as the lobby keys Fastest Clear: "base;health:1,magic:2", in the game's order. The tier is
// "base" when none of the clear-speed upgrades (1, 5, 6, 12) is owned and "upgraded" otherwise; a run whose upgrade levels
// were not read has no tier ("health:1,magic:2") and its time does not rank.
std::string ConfigOf(const net::Json& agonies, const net::Json& upgrades, const net::Json& initial_upgrades);

// Clears read as an achievement; Defeats and Deaths as setbacks. Everything else, Runs included, stays neutral: a run can
// also end in a retreat, a quit or an interruption.
enum class StatAccent { kNone, kClear, kDefeat };

enum class Column {
    kRank, kPlayer, kPartner, kMode, kValue, kTime, kDate, kConfig, kTrophyGrades, kCompletion, kRuns, kClears, kDeaths
};
std::vector<Column> ColumnsFor(Board board);
const char* ColumnLabel(Column column, Board board);
// The accent of a column's values and header mark: Clears gold, Defeats and Deaths red; the ranked value of a Clears,
// Defeats or Deaths board takes that board's accent.
StatAccent ColumnAccent(Column column, Board board);
const char* RankedNoun(Board board, int64_t count);
// A row's value as the board shows it: a count, a score, rooms, a time or a duration.
std::string ValueText(Board board, int64_t value);

struct RankRow {
    int rank = 0;
    std::string name, partner, mode, config;
    bool me = false, friend_ = false;
    int64_t value = 0, at = 0, runs = 0, clears = 0;
    std::optional<int64_t> score, depth, deaths; // deaths: none of the player's runs here observed them
    int agonies = 0;
    int platinum = 0, gold = 0, silver = 0, bronze = 0, total = 0;
    std::optional<double> completion;
};
struct RankPage {
    int64_t total = 0;
    int page = 0, pages = 1;
    std::optional<int> my_rank, my_page;
    std::vector<RankRow> rows;
    int64_t updated = 0;
    bool search = false;
};
std::optional<RankPage> ParseRankPage(const net::Json& body);

// Show Me: asks for the page holding the player's best row, then scrolls to that row once, when the answer for exactly
// that request is on screen. Another filter, page or search drops the request.
class ShowMe {
public:
    static constexpr int kNone = -1;
    static constexpr int kNotRanked = -2;
    void Request(std::string target_key) { target_ = std::move(target_key); }
    bool pending() const { return !target_.empty(); }
    void Follow(const std::string& shown_key);
    int Take(const std::string& key, const std::optional<RankPage>& fresh);

private:
    std::string target_;
};

enum class Medal { kNone, kGold, kSilver, kBronze };
Medal MedalOf(int rank);


// The small icon beside a summary number. Globe and gamepad are the launcher's own SVGs; the others are drawn from shapes.
enum class MetricIcon {
    kNone, kRuns, kClears, kDefeats, kWinRate, kParticipants, kSolo, kLocalCoop, kOnlineCoop, kDuos, kRooms, kTime, kDeaths, kTrophy, kGlobe, kFriends
};
// The SVG of an icon the launcher already ships, or nullptr when it is drawn from shapes.
const char* MetricIconFile(MetricIcon icon);

// Where a summary card puts its icon and value, relative to the card's corner: the icon first, then the value, both on the
// number's line; the label stays under them at `pad`. `scale` is the launcher's DPI scale.
struct CardMetrics {
    float mark, icon_x, icon_y, value_x;
};
CardMetrics CardLayout(float pad, float number_height, float scale, bool has_icon);

// Marks drawn from shapes in the unit square, so they take any size and the launcher's colours. The star is one polygon;
// the others are solid shapes with cut-outs painted in the card's own colour.
struct MarkPoint {
    float x, y;
};
std::array<MarkPoint, 10> StarMark();
struct MarkShape {
    enum class Kind { kDisc, kRect, kLine, kRing, kTriangle } kind;
    // disc: centre, radius; rect: corner, size; line: two ends, thickness; ring: centre, radius, thickness; triangle: 3 points
    float v[6];
    bool cut;
};
std::span<const MarkShape> SkullMark();
// Empty for the star and for the SVG icons.
std::span<const MarkShape> MetricShapes(MetricIcon icon);

// One snapshot for the counts the page shows twice (the header and Community): a value the lobby could not give is
// empty and shows a dash, never zero.
struct Summary {
    std::optional<int64_t> online_players, ranked_players, pit_runs, trophies_shared, clean_trophy_unlocks;
};
Summary ParseSummary(const net::Json& body);

struct NamedRate {
    std::string id;
    int64_t count = 0, success = 0, failure = 0;
    std::optional<double> rate;
};
struct Community {
    Summary summary;
    bool has_pit = false;
    int64_t runs = 0, solo_runs = 0, local_runs = 0, online_runs = 0, clears = 0, defeats = 0, quits = 0, cash_outs = 0,
            interrupted = 0, unknown = 0, rooms_cleared = 0, play_ms = 0, eligible_runs = 0, participants = 0, solo_players = 0,
            coop_players = 0, duos = 0, min_sample = 0;
    std::optional<double> win_rate;
    std::optional<int64_t> enemies_defeated, defeat_room;
    // From runs of clients that observe deaths (`death_runs` of them); empty before any.
    std::optional<int64_t> deaths, kratos_deaths, deimos_deaths, revives;
    int64_t death_runs = 0;
    std::vector<std::pair<int, int64_t>> death_rooms; // rooms cleared, deaths there
    std::vector<std::pair<int, int64_t>> depths; // room, runs that ended there
    std::vector<NamedRate> agonies, challenges;   // agonies: runs / clears / defeats; challenges: attempts / completed / failed
};
std::optional<Community> ParseCommunity(const net::Json& body);

int GradeOf(std::string_view wire); // 1 Platinum .. 4 Bronze, 0 unknown
struct TrophyStat {
    int trophy = 0;
    int grade = 0;
    int64_t players = 0;
    std::optional<double> rate;
    int64_t ranked_unlocks = 0;
};
struct TrophyStats {
    int64_t participants = 0, platinum_players = 0, hunters = 0, since = 0, trophy_count = 0;
    std::optional<double> average_completion;
    std::vector<TrophyStat> trophies; // most earned first
};
std::optional<TrophyStats> ParseTrophyStats(const net::Json& body);
// The rarest earned trophies, rarest first; empty while the earned trophies do not differ in popularity.
std::vector<TrophyStat> Rarest(const TrophyStats& stats, size_t count);

const char* NoteLabel(std::string_view id);
bool NoteIsTimeOnly(std::string_view id);
struct Note {
    std::string id;
    int64_t count = 0;
};

struct ModeRecord {
    std::string mode;
    int64_t runs = 0, clears = 0, defeats = 0;
    std::optional<int64_t> best_score, best_depth;
};
struct MyRecords {
    std::string name;
    bool participating = true;
    int64_t runs = 0, clears = 0, defeats = 0, rooms = 0, play_ms = 0;
    std::optional<int64_t> best_score, best_depth, best_agonies, deaths;
    std::string score_config, agonies_config;
    std::vector<ModeRecord> modes;
    std::vector<std::pair<std::string, int>> agonies;          // id, best level cleared
    std::vector<std::pair<std::string, int64_t>> challenges;   // id, completed
    struct Duo {
        std::string partner;
        int64_t runs = 0, clears = 0;
        std::optional<int64_t> best_score, best_depth;
    };
    std::vector<Duo> duos;
    std::optional<int64_t> score_rank, depth_rank, clears_rank, played_rank, friends_score_rank;
    bool has_trophies = false;
    int64_t trophies_total = 0, trophy_grades[4] = {};
    std::optional<int64_t> trophies_rank;
    bool has_collection = false;
    int64_t collection_count = 0, collection_total = 0;
    std::optional<int64_t> collection_rank;
    std::vector<Note> notes;
};
std::optional<MyRecords> ParseMyRecords(const net::Json& body);

// The runs this PC recorded (src/pit_history.h), newest first, ranked or not.
struct LocalRun {
    std::string run, outcome, mode, config;
    std::optional<int64_t> score, rooms, elapsed_ms;
    int64_t started_ms = 0;
    bool eligible = false, preexisting = false;
    std::optional<bool> consent; // empty: recorded before runs noted their publication consent
    std::string delivery, delivery_reason; // "accepted" or "rejected" once the lobby answered
    std::optional<int> integrity;
    std::vector<std::string> reasons, time_flags;
    std::vector<std::pair<std::string, bool>> challenges; // id, completed
    std::optional<int> kratos_deaths, deimos_deaths, revives; // empty: this run's deaths were not observed
    bool deaths_partial = false;                               // the game closed during the run
};
struct LocalRecords {
    std::vector<LocalRun> runs;
    int64_t played = 0, cleared = 0, defeated = 0, eligible = 0;
    int64_t accepted = 0, rejected = 0, local_only = 0; // local_only: recorded without publication consent
    int64_t deaths_runs = 0, deaths_partial_runs = 0;   // runs with a complete / an interrupted death count
    int64_t ineligible() const { return played - eligible; }
    std::optional<pit_history::QueueView> queue;
    // Eligible results still waiting in the telemetry queue; empty when the queue cannot be read or is another account's.
    std::optional<int64_t> PendingDelivery(const std::string& account) const;
    bool Queued(const std::string& run) const;
    std::optional<int64_t> best_score, best_rooms;
    std::optional<int64_t> kratos_deaths, deimos_deaths; // complete observations only
    std::vector<std::string> configs; // the Agony configurations of the player's own clears, most recent first
};
LocalRecords ParseLocalRecords(const std::vector<net::Json>& history);
LocalRecords ReadLocalRecords(const std::filesystem::path& user_dir);
const char* OutcomeLabel(std::string_view wire);
const char* DeliveryLabel(const LocalRun& run, const LocalRecords& records);
const char* ReasonLabel(std::string_view wire);

// Integrity as the page shows it: green when clean, red when it can never rank, grey when it could not be read.
enum class IntegrityTone { kClean, kIneligible, kUnknown };
struct IntegrityInfo {
    const char* label;
    const char* detail;
    IntegrityTone tone;
};
IntegrityInfo DescribeIntegrity(std::optional<int> integrity, bool preexisting);

// The trophy collection a player shares (leaderboards.collection): every unlocked id of the set, older ones included.
struct Collection {
    std::string np;
    int total = 0;
    std::vector<std::pair<int, int>> grades; // id, 1 Platinum .. 4 Bronze
    std::vector<std::pair<int, int64_t>> times;
};
net::Json CollectionBody(const Collection& collection);
// The account's last accepted collection signature (user/leaderboards_trophy_sync.txt), per account.
std::string ReadSentCollection(const std::filesystem::path& user_dir, const std::string& account);
bool WriteSentCollection(const std::filesystem::path& user_dir, const std::string& account, const std::string& signature);

std::string FormatTime(int64_t ms);
std::string FormatDuration(int64_t ms); // "12 h 05 m"
std::string FormatDate(int64_t unix_ms);
std::string FormatPercent(double fraction);
std::string Ellipsize(std::string_view text, size_t max_chars);

// Answers kept by request key; one request in flight at a time, an answer only ever fills its own key.
class AnswerCache {
public:
    static constexpr double kTtlSeconds = 60.0;
    static constexpr double kTimeoutSeconds = 15.0;
    static constexpr double kRetrySeconds = 10.0;
    static constexpr double kManualGapSeconds = 3.0;
    static constexpr size_t kMaxKeys = 48;

    enum class Failure { kNone, kTransient, kLimited, kRefused, kUnsupported };
    struct Entry {
        std::optional<net::Json> body;
        std::string error;
        Failure failure = Failure::kNone;
        double fetched_at = -1e9, started_at = -1e9, retry_at = -1e9;
        int retries = 0;
        bool loading = false;
    };
    static Failure Classify(const std::string& code);

    bool Due(const std::string& key, double now) const;
    bool Busy() const { return in_flight_ != nullptr; }
    void Begin(const std::string& key, double now);
    void Answer(const std::string& key, const net::Json& body, double now);
    void Fail(const std::string& key, const std::string& code, double now, int64_t retry_ms = 0);
    void Expire(double now);
    void Retry(const std::string& key);
    bool Refresh(double now);
    const Entry* Find(const std::string& key) const;
    void Clear();
    std::optional<double> last_success() const { return last_success_; }

private:
    void Trim();
    std::map<std::string, Entry> entries_;
    const std::string* in_flight_ = nullptr;
    std::optional<double> last_success_;
    double refreshed_at_ = -1e9;
};

} // namespace sos::leaderboards
