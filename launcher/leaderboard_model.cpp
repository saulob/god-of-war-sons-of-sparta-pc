#include "leaderboard_model.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

#include "pit_history.h"

namespace sos::leaderboards {
namespace {

struct BoardInfo {
    Board board;
    const char* wire;
    const char* label;
    const char* help;
    bool mode, needs_mode, agony, challenge, config;
};
constexpr BoardInfo kBoards[] = {
    {Board::kRunsPlayed, "runs_played", "Pit Runs Played",
     "Clean runs that started in The Pit, whatever their end: cleared, defeated, left or interrupted.", true, false, false,
     false, false},
    {Board::kRunsCleared, "runs_cleared", "Pit Runs Cleared", "Clean runs that cleared all 21 rooms. A guest who left before the end is not credited.",
     true, false, false, false, false},
    {Board::kRoomsCleared, "rooms_cleared", "Rooms Cleared", "Combat rooms the game scored as cleared in clean runs.", true,
     false, false, false, false},
    {Board::kSoloRuns, "solo_runs", "Solo Runs", "Clean runs played alone as Kratos.", false, false, false, false, false},
    {Board::kLocalRuns, "local_runs", "Local Co-op Runs", "Clean runs as Kratos and Deimos on one PC.", false, false, false,
     false, false},
    {Board::kOnlineRuns, "online_runs", "Online Co-op Runs",
     "Clean online runs, counted for the host and for the guest the online service saw seated.", false, false, false, false,
     false},
    {Board::kEnemiesDefeated, "enemies_defeated", "Enemies Defeated", "Not measured: the game keeps no count of them.", true,
     false, false, false, false},
    {Board::kTimePlayed, "time_played", "Time Played", "Wall-clock time of clean runs, from the jump into the Pit to the end.",
     true, false, false, false, false},
    {Board::kHighestScore, "highest_score", "Highest Score",
     "The game's own run score. It already counts the Agonies chosen; a co-op run's score belongs to both players.", true,
     false, false, false, false},
    {Board::kDeepestRun, "deepest_run", "Deepest Run", "Most combat rooms cleared in one clean run, out of 21.", true, false,
     false, false, false},
    {Board::kMostClears, "most_clears", "Most Clears", "Clean runs that cleared all 21 rooms.", true, false, false, false,
     false},
    {Board::kFastestClear, "fastest_clear", "Fastest Clear",
     "Fastest clean clear, compared only with runs of the same play mode and the same Agonies at the same levels.", true, true,
     false, false, true},
    {Board::kMostAgonies, "most_agonies", "Most Agonies", "Most Agonies active at once in a clean clear.", true, false,
     false, false, false},
    {Board::kAgonyMastery, "agony_mastery", "Agony Mastery",
     "The highest level of each Agony cleared in a clean run, added together.", false, false, true, false, false},
    {Board::kChallengesCompleted, "challenges_completed", "Challenges Completed",
     "Gamble room challenges the game counted as a success in clean runs.", false, false, false, true, false},
    {Board::kBestDuo, "best_duo", "Best Duo",
     "Online pairs by their best clean score together. The same two players are one duo whoever hosts.", false, false, false,
     false, false},
    {Board::kTrophyCollection, "trophy_collection", "Trophy Collection",
     "Each player's shared trophy collection, older trophies included. Not proof of clean play.", false, false, false, false,
     false},
    {Board::kTrophyHunters, "trophy_hunters", "Trophy Hunters", "New trophies earned with clean play.", false, false, false,
     false, false},
    {Board::kMostDefeats, "most_defeats", "Most Defeats", "Clean runs that ended in defeat. Not an achievement: a record of attempts.",
     true, false, false, false, false},
    {Board::kMostDeaths, "most_deaths", "Most Deaths",
     "Each time a player died in clean runs (a co-op partner can revive). Counted from this version on; older runs have none.",
     true, false, false, false, false},
};

const BoardInfo& Info(Board board) {
    for (const BoardInfo& info : kBoards)
        if (info.board == board) return info;
    return kBoards[0];
}

template <size_t N>
int Clamp(int index, const Choice (&)[N]) {
    return index >= 0 && index < int(N) ? index : 0;
}

struct NoteInfo {
    const char* id;
    const char* label;
    bool time_only;
};
constexpr NoteInfo kNotes[] = {
    {"cheats", "Cheats Used", false},
    {"editor", "Edited Save", false},
    {"integrity_unknown", "Unknown Save Integrity", false},
    {"party", "Online Party Not Confirmed", false},
    {"time_version", "Time Not Measured", true},
    {"time_unverified", "Time Not Ranked: Skip Dialogue or an Unverified Time", true},
    {"other", "Other", false},
};

int64_t Count(const net::Json& value) { return std::max<int64_t>(0, value.as_int()); }

std::optional<int64_t> Known(const net::Json& value) {
    if (!value.is_number() || value.as_int(-1) < 0) return std::nullopt;
    return value.as_int();
}

int AgonyIndex(std::string_view wire) {
    for (size_t i = 1; i < std::size(kAgonies); ++i)
        if (wire == kAgonies[i].wire) return int(i);
    return -1;
}

} // namespace

const char* TabLabel(Tab tab) {
    switch (tab) {
    case Tab::kPlayers: return "Players";
    case Tab::kThePit: return "The Pit";
    case Tab::kTrophies: return "Trophies";
    case Tab::kCommunity: return "Community";
    case Tab::kMyRecords: return "My Records";
    }
    return "";
}

const char* BoardWire(Board board) { return Info(board).wire; }
const char* BoardLabel(Board board) { return Info(board).label; }
const char* BoardHelp(Board board) { return Info(board).help; }
bool BoardUsesMode(Board board) { return Info(board).mode; }
bool BoardNeedsMode(Board board) { return Info(board).needs_mode; }
bool BoardUsesAgony(Board board) { return Info(board).agony; }
bool BoardUsesChallenge(Board board) { return Info(board).challenge; }
bool BoardUsesConfig(Board board) { return Info(board).config; }
bool BoardIsTrophies(Board board) { return board == Board::kTrophyCollection || board == Board::kTrophyHunters; }

const char* BoardEmptyHint(Board board) {
    switch (board) {
    case Board::kTrophyHunters: return "Unlock a trophy with Online Play on and clean play to set the first record.";
    case Board::kTrophyCollection: return "Trophy collections appear here once they are synced with Online Play on.";
    case Board::kBestDuo: return "Play The Pit online with a friend, both with Leaderboard Participation on.";
    case Board::kFastestClear: return "Clear The Pit with clean play in this mode and with these Agonies to set the first time.";
    default: return "Play The Pit with Online Play on and clean play to set the first record.";
    }
}

Filters Normalize(Board board, Filters f) {
    f.period = BoardIsTrophies(board) && board == Board::kTrophyCollection ? 0 : Clamp(f.period, kPeriods);
    f.mode = BoardUsesMode(board) ? Clamp(f.mode, kModes) : 0;
    if (BoardNeedsMode(board) && f.mode == 0) f.mode = 1;
    f.scope = Clamp(f.scope, kScopes);
    f.agony = BoardUsesAgony(board) ? Clamp(f.agony, kAgonies) : 0;
    f.challenge = BoardUsesChallenge(board) ? Clamp(f.challenge, kChallenges) : 0;
    if (!BoardUsesConfig(board)) f.config.clear();
    return f;
}

net::Json RankingsBody(Board board, const Filters& raw, int page, std::string_view np, std::string_view search) {
    const Filters f = Normalize(board, raw);
    net::Json body = net::Json::Object();
    body.set("board", BoardWire(board));
    body.set("period", kPeriods[f.period].wire);
    body.set("scope", kScopes[f.scope].wire);
    if (BoardUsesMode(board)) body.set("mode", kModes[f.mode].wire);
    if (BoardUsesAgony(board)) body.set("agony", kAgonies[f.agony].wire);
    if (BoardUsesChallenge(board)) body.set("challenge", kChallenges[f.challenge].wire);
    if (BoardUsesConfig(board)) body.set("config", f.config);
    if (BoardIsTrophies(board)) body.set("np", std::string(np));
    if (!search.empty()) body.set("search", std::string(search));
    else body.set("page", std::max(0, page));
    return body;
}

std::string RankingsKey(Board board, const Filters& filters, int page, std::string_view np, std::string_view search) {
    return RankingsBody(board, filters, page, np, search).dump();
}

const char* WireLabel(const Choice* list, size_t count, std::string_view wire) {
    for (size_t i = 0; i < count; ++i)
        if (wire == list[i].wire) return list[i].label;
    return "";
}
const char* ModeLabel(std::string_view wire) { return WireLabel(kModes, std::size(kModes), wire); }
const char* AgonyLabel(std::string_view wire) { return WireLabel(kAgonies, std::size(kAgonies), wire); }
const char* ChallengeLabel(std::string_view wire) { return WireLabel(kChallenges, std::size(kChallenges), wire); }

static std::string AgonyConfigLabel(std::string_view config);

std::string ConfigLabel(std::string_view config) {
    std::string tier;
    if (const size_t semicolon = config.find(';'); semicolon != std::string_view::npos) {
        tier = config.substr(0, semicolon) == "upgraded" ? "Upgraded" : "Base Upgrades";
        config.remove_prefix(semicolon + 1);
    }
    const std::string agonies = AgonyConfigLabel(config);
    return tier.empty() ? agonies : tier + " \xC2\xB7 " + agonies;
}

static std::string AgonyConfigLabel(std::string_view config) {
    if (config.empty()) return "No Agonies";
    std::string out;
    size_t at = 0;
    while (at <= config.size()) {
        const size_t comma = config.find(',', at);
        const std::string_view item = config.substr(at, comma == std::string_view::npos ? std::string_view::npos : comma - at);
        const size_t colon = item.find(':');
        if (colon != std::string_view::npos) {
            const char* name = AgonyLabel(item.substr(0, colon));
            out += (out.empty() ? "" : ", ") + std::string(*name ? name : "?") + " " + std::string(item.substr(colon + 1));
        }
        if (comma == std::string_view::npos) break;
        at = comma + 1;
    }
    return out;
}

std::string ConfigOf(const net::Json& agonies, const net::Json& upgrades, const net::Json& initial_upgrades) {
    constexpr size_t kUpgradeTypes = 14;
    constexpr int kClearUpgrades[] = {1, 5, 6, 12};
    std::string tier;
    if (upgrades.is_array() && upgrades.size() == kUpgradeTypes) {
        bool owned = false;
        for (const int type : kClearUpgrades) {
            owned = owned || upgrades.items()[size_t(type)].as_int() > 0 ||
                    (initial_upgrades.is_array() && initial_upgrades.size() == kUpgradeTypes &&
                     initial_upgrades.items()[size_t(type)].as_int() > 0);
        }
        tier = owned ? "upgraded;" : "base;";
    }
    std::vector<std::pair<int, int64_t>> levels;
    for (const net::Json& agony : agonies.items()) {
        const int index = AgonyIndex(agony["id"].as_string());
        if (index > 0 && agony["level"].as_int() > 0) levels.emplace_back(index, agony["level"].as_int());
    }
    std::sort(levels.begin(), levels.end());
    std::string out = tier;
    for (const auto& [index, level] : levels) {
        out += (out.size() == tier.size() ? "" : ",") + std::string(kAgonies[index].wire) + ":" + std::to_string(level);
    }
    return out;
}

std::vector<Column> ColumnsFor(Board board) {
    switch (board) {
    case Board::kFastestClear: return {Column::kRank, Column::kPlayer, Column::kTime, Column::kDate};
    case Board::kHighestScore:
    case Board::kMostAgonies: return {Column::kRank, Column::kPlayer, Column::kMode, Column::kConfig, Column::kValue};
    case Board::kDeepestRun: return {Column::kRank, Column::kPlayer, Column::kMode, Column::kValue};
    case Board::kBestDuo: return {Column::kRank, Column::kPlayer, Column::kPartner, Column::kRuns, Column::kValue};
    case Board::kTrophyHunters: return {Column::kRank, Column::kPlayer, Column::kTrophyGrades, Column::kValue};
    case Board::kTrophyCollection: return {Column::kRank, Column::kPlayer, Column::kTrophyGrades, Column::kValue, Column::kCompletion};
    case Board::kRunsPlayed:
    case Board::kSoloRuns:
    case Board::kLocalRuns:
    case Board::kOnlineRuns: return {Column::kRank, Column::kPlayer, Column::kValue, Column::kClears, Column::kDeaths};
    case Board::kRunsCleared:
    case Board::kMostClears: return {Column::kRank, Column::kPlayer, Column::kRuns, Column::kValue, Column::kDeaths};
    case Board::kMostDefeats: return {Column::kRank, Column::kPlayer, Column::kRuns, Column::kValue, Column::kDeaths};
    case Board::kMostDeaths: return {Column::kRank, Column::kPlayer, Column::kRuns, Column::kClears, Column::kValue};
    case Board::kRoomsCleared:
    case Board::kTimePlayed: return {Column::kRank, Column::kPlayer, Column::kRuns, Column::kValue};
    default: return {Column::kRank, Column::kPlayer, Column::kValue};
    }
}

const char* ColumnLabel(Column column, Board board) {
    switch (column) {
    case Column::kRank: return "Rank";
    case Column::kPlayer: return board == Board::kBestDuo ? "Players" : "Player";
    case Column::kPartner: return "";
    case Column::kMode: return "Mode";
    case Column::kTime: return "Time";
    case Column::kDate: return "Date";
    case Column::kConfig: return "Agonies";
    case Column::kTrophyGrades: return "";
    case Column::kCompletion: return "Completion";
    case Column::kRuns: return "Runs";
    case Column::kClears: return "Clears";
    case Column::kDeaths: return "Deaths";
    case Column::kValue:
        switch (board) {
        case Board::kHighestScore:
        case Board::kBestDuo: return "Score";
        case Board::kDeepestRun: return "Rooms";
        case Board::kTimePlayed: return "Time";
        case Board::kMostAgonies: return "Agonies";
        case Board::kAgonyMastery: return "Levels";
        case Board::kTrophyHunters:
        case Board::kTrophyCollection: return "Total";
        case Board::kRunsCleared:
        case Board::kMostClears: return "Clears";
        case Board::kMostDefeats: return "Defeats";
        case Board::kMostDeaths: return "Deaths";
        case Board::kRoomsCleared: return "Rooms";
        default: return "Runs";
        }
    }
    return "";
}

const char* RankedNoun(Board board, int64_t count) {
    if (board == Board::kBestDuo) return count == 1 ? "ranked duo" : "ranked duos";
    return count == 1 ? "ranked player" : "ranked players";
}

StatAccent ColumnAccent(Column column, Board board) {
    if (column == Column::kClears) return StatAccent::kClear;
    if (column == Column::kDeaths) return StatAccent::kDefeat;
    if (column != Column::kValue) return StatAccent::kNone;
    if (board == Board::kRunsCleared || board == Board::kMostClears) return StatAccent::kClear;
    if (board == Board::kMostDefeats || board == Board::kMostDeaths) return StatAccent::kDefeat;
    return StatAccent::kNone;
}

std::string ValueText(Board board, int64_t value) {
    if (board == Board::kTimePlayed) return FormatDuration(value);
    if (board == Board::kFastestClear) return FormatTime(value);
    if (board == Board::kDeepestRun) return std::to_string(value) + " / " + std::to_string(kRooms);
    return std::to_string(value);
}

std::optional<RankPage> ParseRankPage(const net::Json& body) {
    if (!body["rows"].is_array() || !body["total"].is_number()) return std::nullopt;
    RankPage page;
    page.total = Count(body["total"]);
    page.page = int(std::max<int64_t>(0, body["page"].as_int()));
    page.pages = int(std::max<int64_t>(1, body["pages"].as_int(1)));
    page.updated = body["updated"].as_int();
    page.search = body["search"].is_string();
    if (body["me"].is_object()) {
        page.my_rank = int(body["me"]["rank"].as_int());
        page.my_page = int(body["me"]["page"].as_int());
    }
    for (const net::Json& item : body["rows"].items()) {
        if (!item.is_object() || !item["rank"].is_number()) continue;
        RankRow row;
        row.rank = int(item["rank"].as_int());
        row.name = Ellipsize(item["name"].as_string(), 32);
        row.partner = Ellipsize(item["partner"].as_string(), 32);
        row.mode = item["mode"].as_string();
        row.config = item["agony_config"].as_string();
        row.me = item["me"].as_bool();
        row.friend_ = item["friend"].as_bool();
        row.value = Count(item["value"]);
        row.at = item["at"].as_int();
        row.runs = Count(item["runs"]);
        row.clears = Count(item["clears"]);
        row.deaths = Known(item["deaths"]);
        row.score = Known(item["score"]);
        row.depth = Known(item["depth"]);
        row.agonies = int(Count(item["agonies"]));
        row.platinum = int(Count(item["platinum"]));
        row.gold = int(Count(item["gold"]));
        row.silver = int(Count(item["silver"]));
        row.bronze = int(Count(item["bronze"]));
        row.total = int(Count(item["total"]));
        if (item["completion"].is_number()) row.completion = std::clamp(item["completion"].as_double(), 0.0, 1.0);
        if (item["score"].is_number() && !item["value"].is_number()) row.value = Count(item["score"]);
        page.rows.push_back(std::move(row));
    }
    return page;
}

void ShowMe::Follow(const std::string& shown_key) {
    if (!target_.empty() && shown_key != target_) target_.clear();
}

int ShowMe::Take(const std::string& key, const std::optional<RankPage>& fresh) {
    if (target_.empty() || key != target_ || !fresh) return kNone;
    target_.clear();
    for (size_t i = 0; i < fresh->rows.size(); ++i)
        if (fresh->rows[i].me) return int(i);
    return kNotRanked;
}

std::array<MarkPoint, 10> StarMark() {
    constexpr float kPi = 3.14159265358979f, kOuter = 0.5f, kInner = kOuter * 0.4f, kCentreY = 0.54f;
    std::array<MarkPoint, 10> points{};
    for (size_t i = 0; i < points.size(); ++i) {
        const float angle = -kPi * 0.5f + float(i) * kPi / 5.0f, r = i % 2 == 0 ? kOuter : kInner;
        points[i] = {0.5f + r * std::cos(angle), kCentreY + r * std::sin(angle)};
    }
    return points;
}

namespace {
using Kind = MarkShape::Kind;
constexpr MarkShape kSkull[] = {
    {Kind::kDisc, {0.5f, 0.42f, 0.40f}, false},        {Kind::kRect, {0.28f, 0.62f, 0.44f, 0.30f}, false},
    {Kind::kDisc, {0.35f, 0.46f, 0.10f}, true},        {Kind::kDisc, {0.65f, 0.46f, 0.10f}, true},
    {Kind::kRect, {0.46f, 0.60f, 0.08f, 0.10f}, true}, {Kind::kRect, {0.37f, 0.78f, 0.05f, 0.14f}, true},
    {Kind::kRect, {0.475f, 0.78f, 0.05f, 0.14f}, true}, {Kind::kRect, {0.58f, 0.78f, 0.05f, 0.14f}, true}};
constexpr MarkShape kSwords[] = {
    {Kind::kLine, {0.16f, 0.14f, 0.70f, 0.68f, 0.08f}, false}, {Kind::kLine, {0.60f, 0.78f, 0.80f, 0.58f, 0.08f}, false},
    {Kind::kLine, {0.70f, 0.68f, 0.86f, 0.84f, 0.09f}, false}, {Kind::kDisc, {0.88f, 0.86f, 0.05f}, false},
    {Kind::kLine, {0.84f, 0.14f, 0.30f, 0.68f, 0.08f}, false}, {Kind::kLine, {0.40f, 0.78f, 0.20f, 0.58f, 0.08f}, false},
    {Kind::kLine, {0.30f, 0.68f, 0.14f, 0.84f, 0.09f}, false}, {Kind::kDisc, {0.12f, 0.86f, 0.05f}, false}};
constexpr MarkShape kTrend[] = {
    {Kind::kLine, {0.10f, 0.80f, 0.38f, 0.52f, 0.09f}, false}, {Kind::kLine, {0.38f, 0.52f, 0.56f, 0.68f, 0.09f}, false},
    {Kind::kLine, {0.56f, 0.68f, 0.82f, 0.36f, 0.09f}, false},
    {Kind::kTriangle, {0.92f, 0.24f, 0.708f, 0.324f, 0.878f, 0.464f}, false}};
constexpr MarkShape kGroup[] = {
    {Kind::kDisc, {0.18f, 0.40f, 0.10f}, false},        {Kind::kRect, {0.04f, 0.56f, 0.26f, 0.26f}, false},
    {Kind::kDisc, {0.82f, 0.40f, 0.10f}, false},        {Kind::kRect, {0.70f, 0.56f, 0.26f, 0.26f}, false},
    {Kind::kDisc, {0.50f, 0.30f, 0.14f}, false},        {Kind::kRect, {0.30f, 0.50f, 0.40f, 0.34f}, false}};
constexpr MarkShape kPerson[] = {
    {Kind::kDisc, {0.50f, 0.30f, 0.17f}, false}, {Kind::kRect, {0.24f, 0.54f, 0.52f, 0.36f}, false}};
constexpr MarkShape kPair[] = {
    {Kind::kDisc, {0.32f, 0.32f, 0.14f}, false},        {Kind::kRect, {0.10f, 0.54f, 0.38f, 0.34f}, false},
    {Kind::kDisc, {0.68f, 0.32f, 0.14f}, false},        {Kind::kRect, {0.52f, 0.54f, 0.38f, 0.34f}, false}};
constexpr MarkShape kDoor[] = {
    {Kind::kRect, {0.20f, 0.08f, 0.60f, 0.86f}, false}, {Kind::kRect, {0.28f, 0.16f, 0.44f, 0.78f}, true},
    {Kind::kTriangle, {0.28f, 0.16f, 0.60f, 0.24f, 0.60f, 0.86f}, false},
    {Kind::kTriangle, {0.28f, 0.16f, 0.60f, 0.86f, 0.28f, 0.94f}, false}, {Kind::kDisc, {0.52f, 0.56f, 0.035f}, true}};
constexpr MarkShape kTrophy[] = {
    {Kind::kRect, {0.24f, 0.08f, 0.52f, 0.40f}, false}, {Kind::kDisc, {0.50f, 0.48f, 0.26f}, false},
    {Kind::kRing, {0.22f, 0.26f, 0.12f, 0.06f}, false}, {Kind::kRing, {0.78f, 0.26f, 0.12f, 0.06f}, false},
    {Kind::kRect, {0.44f, 0.70f, 0.12f, 0.12f}, false}, {Kind::kRect, {0.28f, 0.84f, 0.44f, 0.10f}, false}};
constexpr MarkShape kClock[] = {
    {Kind::kRing, {0.50f, 0.50f, 0.38f, 0.09f}, false}, {Kind::kLine, {0.50f, 0.50f, 0.50f, 0.26f, 0.08f}, false},
    {Kind::kLine, {0.50f, 0.50f, 0.68f, 0.60f, 0.08f}, false}, {Kind::kDisc, {0.50f, 0.50f, 0.05f}, false}};
} // namespace

CardMetrics CardLayout(float pad, float number_height, float scale, bool has_icon) {
    if (!has_icon) return {0.0f, pad, pad, pad};
    const float mark = std::round(number_height * 0.72f);
    return {mark, pad, std::round(pad + (number_height - mark) * 0.5f), pad + mark + std::round(6.0f * scale)};
}

std::span<const MarkShape> SkullMark() { return kSkull; }

std::span<const MarkShape> MetricShapes(MetricIcon icon) {
    switch (icon) {
    case MetricIcon::kRuns: return kSwords;
    case MetricIcon::kDefeats:
    case MetricIcon::kDeaths: return kSkull;
    case MetricIcon::kWinRate: return kTrend;
    case MetricIcon::kParticipants:
    case MetricIcon::kFriends: return kGroup;
    case MetricIcon::kTrophy: return kTrophy;
    case MetricIcon::kSolo: return kPerson;
    case MetricIcon::kDuos: return kPair;
    case MetricIcon::kRooms: return kDoor;
    case MetricIcon::kTime: return kClock;
    default: return {};
    }
}

const char* MetricIconFile(MetricIcon icon) {
    switch (icon) {
    case MetricIcon::kLocalCoop: return "gameplay.svg";
    case MetricIcon::kGlobe:
    case MetricIcon::kOnlineCoop: return "online.svg";
    default: return nullptr;
    }
}

Medal MedalOf(int rank) {
    switch (rank) {
    case 1: return Medal::kGold;
    case 2: return Medal::kSilver;
    case 3: return Medal::kBronze;
    default: return Medal::kNone;
    }
}

Summary ParseSummary(const net::Json& body) {
    Summary s;
    s.online_players = Known(body["online_players"]);
    s.ranked_players = Known(body["ranked_players"]);
    s.pit_runs = Known(body["pit_runs"]);
    s.trophies_shared = Known(body["trophies_shared"]);
    s.clean_trophy_unlocks = Known(body["clean_trophy_unlocks"]);
    return s;
}

std::optional<Community> ParseCommunity(const net::Json& body) {
    if (!body.is_object()) return std::nullopt;
    Community c;
    c.summary = ParseSummary(body);
    const net::Json& pit = body["pit"];
    if (!pit.is_object()) return c;
    c.has_pit = true;
    c.runs = Count(pit["runs"]);
    c.solo_runs = Count(pit["solo_runs"]);
    c.local_runs = Count(pit["local_runs"]);
    c.online_runs = Count(pit["online_runs"]);
    c.clears = Count(pit["clears"]);
    c.defeats = Count(pit["defeats"]);
    c.death_runs = Count(pit["death_runs"]);
    c.deaths = Known(pit["deaths"]);
    c.kratos_deaths = Known(pit["kratos_deaths"]);
    c.deimos_deaths = Known(pit["deimos_deaths"]);
    c.revives = Known(pit["revives"]);
    for (const net::Json& r : pit["death_rooms"].items()) {
        const int64_t room = Count(r["rooms_cleared"]);
        if (room <= kRooms) c.death_rooms.emplace_back(int(room), Count(r["deaths"]));
    }
    c.quits = Count(pit["quits"]);
    c.cash_outs = Count(pit["cash_outs"]);
    c.interrupted = Count(pit["interrupted"]);
    c.unknown = Count(pit["unknown"]);
    c.rooms_cleared = Count(pit["rooms_cleared"]);
    c.play_ms = Count(pit["play_ms"]);
    c.eligible_runs = Count(pit["eligible_runs"]);
    c.participants = Count(pit["participants"]);
    c.solo_players = Count(pit["solo_players"]);
    c.coop_players = Count(pit["coop_players"]);
    c.duos = Count(pit["duos"]);
    c.min_sample = Count(pit["min_sample"]);
    if (pit["win_rate"].is_number()) c.win_rate = std::clamp(pit["win_rate"].as_double(), 0.0, 1.0);
    c.defeat_room = Known(pit["most_common_defeat_room"]);
    for (const net::Json& d : pit["depths"].items()) c.depths.emplace_back(int(d["depth"].as_int()), Count(d["runs"]));
    for (const net::Json& a : pit["agonies"].items()) {
        NamedRate r{a["agony"].as_string(), Count(a["runs"]), Count(a["clears"]), Count(a["defeats"]), std::nullopt};
        if (a["clear_rate"].is_number()) r.rate = std::clamp(a["clear_rate"].as_double(), 0.0, 1.0);
        c.agonies.push_back(std::move(r));
    }
    for (const net::Json& a : pit["challenges"].items()) {
        NamedRate r{a["challenge"].as_string(), Count(a["attempts"]), Count(a["completed"]), Count(a["failed"]), std::nullopt};
        if (a["success_rate"].is_number()) r.rate = std::clamp(a["success_rate"].as_double(), 0.0, 1.0);
        c.challenges.push_back(std::move(r));
    }
    return c;
}

int GradeOf(std::string_view wire) {
    if (wire == "platinum") return 1;
    if (wire == "gold") return 2;
    if (wire == "silver") return 3;
    if (wire == "bronze") return 4;
    return 0;
}

std::optional<TrophyStats> ParseTrophyStats(const net::Json& body) {
    if (!body["trophies"].is_array() || !body["participants"].is_number()) return std::nullopt;
    TrophyStats stats;
    stats.participants = Count(body["participants"]);
    stats.platinum_players = Count(body["platinum_players"]);
    stats.hunters = Count(body["hunters"]);
    stats.trophy_count = Count(body["trophy_count"]);
    if (body["average_completion"].is_number()) stats.average_completion = std::clamp(body["average_completion"].as_double(), 0.0, 1.0);
    stats.since = body["since"].as_int();
    for (const net::Json& item : body["trophies"].items()) {
        if (!item["trophy"].is_number()) continue;
        TrophyStat t;
        t.trophy = int(item["trophy"].as_int());
        t.grade = GradeOf(item["grade"].as_string());
        t.players = Count(item["players"]);
        if (item["rate"].is_number()) t.rate = std::clamp(item["rate"].as_double(), 0.0, 1.0);
        t.ranked_unlocks = Count(item["ranked_unlocks"]);
        stats.trophies.push_back(t);
    }
    return stats;
}

std::vector<TrophyStat> Rarest(const TrophyStats& stats, size_t count) {
    std::vector<TrophyStat> earned;
    bool differ = false;
    int64_t first = -1;
    for (const TrophyStat& t : stats.trophies) {
        if (t.players <= 0) continue;
        if (first < 0) first = t.players;
        differ = differ || t.players != first;
        if (!t.rate || *t.rate < 1.0) earned.push_back(t);
    }
    if (!differ) return {};
    std::stable_sort(earned.begin(), earned.end(), [](const TrophyStat& a, const TrophyStat& b) {
        return a.players != b.players ? a.players < b.players : a.trophy < b.trophy;
    });
    if (earned.size() > count) earned.resize(count);
    return earned;
}

const char* NoteLabel(std::string_view id) {
    for (const NoteInfo& note : kNotes)
        if (id == note.id) return note.label;
    return "Other";
}

bool NoteIsTimeOnly(std::string_view id) {
    for (const NoteInfo& note : kNotes)
        if (id == note.id) return note.time_only;
    return false;
}

std::optional<MyRecords> ParseMyRecords(const net::Json& body) {
    if (!body["pit"].is_object()) return std::nullopt;
    MyRecords m;
    m.name = Ellipsize(body["name"].as_string(), 32);
    m.participating = body["participating"].as_bool(true);
    const net::Json& pit = body["pit"];
    m.runs = Count(pit["runs"]);
    m.clears = Count(pit["clears"]);
    m.defeats = Count(pit["defeats"]);
    m.deaths = Known(pit["deaths"]);
    m.rooms = Count(pit["rooms"]);
    m.play_ms = Count(pit["play_ms"]);
    m.best_score = Known(pit["best_score"]);
    m.best_depth = Known(pit["best_depth"]);
    m.best_agonies = Known(pit["best_agonies"]);
    m.score_config = pit["score_config"].as_string();
    m.agonies_config = pit["agonies_config"].as_string();
    for (const Choice& mode : kModes) {
        const net::Json& item = body["modes"][mode.wire];
        if (!item.is_object()) continue;
        m.modes.push_back({mode.wire, Count(item["runs"]), Count(item["clears"]), Count(item["defeats"]), Known(item["best_score"]),
                           Known(item["best_depth"])});
    }
    for (const net::Json& a : body["agonies"].items()) m.agonies.emplace_back(a["agony"].as_string(), int(Count(a["level"])));
    for (const net::Json& c : body["challenges"].items()) m.challenges.emplace_back(c["challenge"].as_string(), Count(c["completed"]));
    for (const net::Json& d : body["duos"].items()) {
        m.duos.push_back({Ellipsize(d["partner"].as_string(), 32), Count(d["runs"]), Count(d["clears"]), Known(d["best_score"]),
                          Known(d["best_depth"])});
    }
    const net::Json& ranks = body["ranks"];
    m.score_rank = Known(ranks["highest_score"]);
    m.depth_rank = Known(ranks["deepest_run"]);
    m.clears_rank = Known(ranks["runs_cleared"]);
    m.played_rank = Known(ranks["runs_played"]);
    m.friends_score_rank = Known(ranks["friends_score"]);
    if (body["trophies"].is_object()) {
        const net::Json& t = body["trophies"];
        m.has_trophies = true;
        m.trophies_total = Count(t["total"]);
        m.trophy_grades[0] = Count(t["platinum"]);
        m.trophy_grades[1] = Count(t["gold"]);
        m.trophy_grades[2] = Count(t["silver"]);
        m.trophy_grades[3] = Count(t["bronze"]);
        m.trophies_rank = Known(t["rank"]);
        if (t["collection"].is_object()) {
            m.has_collection = true;
            m.collection_count = Count(t["collection"]["count"]);
            m.collection_total = Count(t["collection"]["total"]);
            m.collection_rank = Known(t["collection"]["rank"]);
        }
    }
    for (const NoteInfo& note : kNotes) {
        const int64_t n = Count(body["notes"][note.id]);
        if (n > 0) m.notes.push_back({note.id, n});
    }
    return m;
}

LocalRecords ParseLocalRecords(const std::vector<net::Json>& history) {
    LocalRecords out;
    for (auto it = history.rbegin(); it != history.rend(); ++it) {
        const net::Json& item = *it;
        LocalRun run;
        run.run = item["run"].as_string();
        run.outcome = item["outcome"].as_string();
        run.mode = item["mode"].as_string();
        run.config = ConfigOf(item["agonies"], item["upgrades"], item["initial_upgrades"]);
        run.score = Known(item["score"]);
        run.rooms = Known(item["rooms_cleared"]);
        run.elapsed_ms = Known(item["elapsed_ms"]);
        run.started_ms = item["started_ms"].as_int();
        run.eligible = item["eligible"].as_bool() && run.outcome != "interrupted";
        if (item["publish"].is_bool()) run.consent = item["publish"].as_bool();
        run.delivery = item["delivery"].as_string();
        run.delivery_reason = item["delivery_reason"].as_string();
        run.preexisting = item["preexisting"].as_bool();
        if (item["integrity"].is_number()) run.integrity = int(item["integrity"].as_int());
        for (const net::Json& reason : item["ineligible"].items()) run.reasons.push_back(reason.as_string());
        for (const net::Json& flag : item["time_flags"].items()) run.time_flags.push_back(flag.as_string());
        for (const net::Json& c : item["challenges"].items()) run.challenges.emplace_back(c["id"].as_string(), c["result"].as_string() == "completed");
        if (const net::Json& d = item["player_deaths"]; d.is_object()) {
            run.kratos_deaths = int(Count(d["kratos"]));
            run.deimos_deaths = int(Count(d["deimos"]));
            run.revives = int(Count(d["revives"]["kratos"]) + Count(d["revives"]["deimos"]));
            run.deaths_partial = d["partial"].as_bool() || run.outcome == "interrupted";
            ++(run.deaths_partial ? out.deaths_partial_runs : out.deaths_runs);
            if (!run.deaths_partial) {
                out.kratos_deaths = out.kratos_deaths.value_or(0) + *run.kratos_deaths;
                out.deimos_deaths = out.deimos_deaths.value_or(0) + *run.deimos_deaths;
            }
        }
        ++out.played;
        if (run.outcome == "clear") {
            ++out.cleared;
            if (std::find(out.configs.begin(), out.configs.end(), run.config) == out.configs.end()) out.configs.push_back(run.config);
        }
        if (run.outcome == "defeat") ++out.defeated;
        if (run.eligible) {
            ++out.eligible;
            if (run.score && (!out.best_score || *run.score > *out.best_score)) out.best_score = run.score;
            if (run.rooms && (!out.best_rooms || *run.rooms > *out.best_rooms)) out.best_rooms = run.rooms;
        }
        if (run.consent == false) ++out.local_only;
        else if (run.delivery == "accepted") ++out.accepted;
        else if (run.delivery == "rejected") ++out.rejected;
        out.runs.push_back(std::move(run));
    }
    return out;
}

LocalRecords ReadLocalRecords(const std::filesystem::path& user_dir) {
    LocalRecords records = ParseLocalRecords(pit_history::Read(user_dir));
    records.queue = pit_history::ReadQueue(user_dir);
    return records;
}

bool LocalRecords::Queued(const std::string& run) const {
    return queue && std::any_of(queue->runs.begin(), queue->runs.end(), [&](const pit_history::QueuedRun& q) { return q.run == run; });
}

std::optional<int64_t> LocalRecords::PendingDelivery(const std::string& account) const {
    if (!queue) return std::nullopt;
    if (!queue->runs.empty() && (account.empty() || queue->account != account)) return std::nullopt;
    return std::count_if(queue->runs.begin(), queue->runs.end(), [](const pit_history::QueuedRun& q) { return q.eligible; });
}

const char* DeliveryLabel(const LocalRun& run, const LocalRecords& records) {
    if (!run.eligible) return "Not Ranked";
    if (run.consent == false) return "Eligible, local only";
    if (run.delivery == "accepted") return "Eligible, accepted";
    if (run.delivery == "rejected") return "Rejected by the lobby";
    if (records.Queued(run.run)) return "Eligible, pending delivery";
    return run.consent ? "Eligible, not delivered" : "Eligible";
}

const char* OutcomeLabel(std::string_view wire) {
    if (wire == "clear") return "Cleared";
    if (wire == "defeat") return "Defeated";
    if (wire == "quit") return "Left";
    if (wire == "cash_out") return "Willful Retreat";
    if (wire == "interrupted") return "Interrupted";
    return "Ended without an outcome";
}

const char* ReasonLabel(std::string_view wire) {
    if (wire == "save_cheats") return "The Pit progress used cheats";
    if (wire == "save_editor") return "The save was edited";
    if (wire == "integrity_unknown") return "Unknown save integrity";
    if (wire == "cheat_active") return "A cheat was on during the run";
    if (wire == "cheat_used") return "A cheat was used during the run";
    if (wire == "timing_unknown") return "The run time could not be measured";
    return "Other";
}

IntegrityInfo DescribeIntegrity(std::optional<int> integrity, bool preexisting) {
    if (!integrity || *integrity < 0 || *integrity > 3) {
        return {"Unknown Integrity", "This progress is a copy, import or change no record explains; its runs do not rank.", IntegrityTone::kUnknown};
    }
    if (*integrity == 0) {
        return preexisting ? IntegrityInfo{"No Cheats Recorded",
                                           "Progress from before integrity tracking is not certified; new clean runs rank.",
                                           IntegrityTone::kClean}
                           : IntegrityInfo{"Clean Progress", "Eligible for the competitive Leaderboards.", IntegrityTone::kClean};
    }
    return {"Cheats Used", "The Pit progress benefited from cheats: new runs do not rank.", IntegrityTone::kIneligible};
}

net::Json CollectionBody(const Collection& c) {
    uint8_t digits[32] = {};
    net::Json grades = net::Json::Array(), times = net::Json::Array();
    for (const auto& [id, grade] : c.grades) {
        if (id < 0 || id >= c.total || grade < 1 || grade > 4) continue;
        net::Json pair = net::Json::Array();
        pair.push(id);
        pair.push(grade);
        grades.push(std::move(pair));
    }
    for (const auto& [id, at] : c.times) {
        if (id < 0 || id >= c.total || id >= 128) continue;
        digits[31 - (id >> 2)] |= uint8_t(1u << (id & 3));
        net::Json pair = net::Json::Array();
        pair.push(id);
        pair.push(at);
        times.push(std::move(pair));
    }
    std::string mask;
    for (const uint8_t d : digits) mask.push_back("0123456789abcdef"[d]);
    net::Json body = net::Json::Object();
    body.set("np", c.np);
    body.set("format", 1);
    body.set("total", c.total);
    body.set("mask", mask);
    body.set("grades", std::move(grades));
    body.set("times", std::move(times));
    return body;
}

std::string ReadSentCollection(const std::filesystem::path& user_dir, const std::string& account) {
    std::ifstream in(user_dir / "leaderboards_trophy_sync.txt", std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind(account + " ", 0) == 0) return line.substr(account.size() + 1);
    }
    return {};
}

bool WriteSentCollection(const std::filesystem::path& user_dir, const std::string& account, const std::string& signature) {
    std::ifstream in(user_dir / "leaderboards_trophy_sync.txt", std::ios::binary);
    std::string line, text;
    while (std::getline(in, line)) {
        if (line.rfind(account + " ", 0) != 0 && !line.empty()) text += line + "\n";
    }
    in.close();
    text += account + " " + signature + "\n";
    const std::filesystem::path path = user_dir / "leaderboards_trophy_sync.txt";
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) return false;
    }
    std::error_code ec;
    std::filesystem::rename(temporary, path, ec);
    return !ec;
}

std::string FormatTime(int64_t ms) {
    if (ms < 0) return "--";
    const int64_t centis = (ms + 5) / 10;
    const int64_t hours = centis / 360000, minutes = centis / 6000 % 60, seconds = centis / 100 % 60, rest = centis % 100;
    char text[40];
    if (hours > 0) {
        std::snprintf(text, sizeof(text), "%lld:%02lld:%02lld.%02lld", (long long)hours, (long long)minutes, (long long)seconds,
                      (long long)rest);
    } else {
        std::snprintf(text, sizeof(text), "%lld:%02lld.%02lld", (long long)minutes, (long long)seconds, (long long)rest);
    }
    return text;
}

std::string FormatDuration(int64_t ms) {
    if (ms < 0) return "--";
    const int64_t minutes = ms / 60000;
    char text[32];
    if (minutes >= 60) std::snprintf(text, sizeof(text), "%lld h %02lld m", (long long)(minutes / 60), (long long)(minutes % 60));
    else std::snprintf(text, sizeof(text), "%lld m", (long long)minutes);
    return text;
}

std::string FormatDate(int64_t unix_ms) {
    if (unix_ms <= 0) return "--";
    const std::time_t seconds = std::time_t(unix_ms / 1000);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &seconds) != 0) return "--";
#else
    if (!gmtime_r(&seconds, &utc)) return "--";
#endif
    char text[40];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday);
    return text;
}

std::string FormatPercent(double fraction) {
    if (!std::isfinite(fraction) || fraction < 0) return "--";
    return std::to_string(int(std::lround(std::min(fraction, 1.0) * 100.0))) + "%";
}

std::string Ellipsize(std::string_view text, size_t max_chars) {
    std::vector<size_t> starts;
    for (size_t i = 0; i < text.size();) {
        starts.push_back(i);
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        const size_t length = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
        i += std::min(length, text.size() - i);
    }
    if (starts.size() <= max_chars) return std::string(text);
    const size_t keep = max_chars > 3 ? max_chars - 3 : 0;
    return std::string(text.substr(0, starts[keep])) + "...";
}

AnswerCache::Failure AnswerCache::Classify(const std::string& code) {
    if (code == "limit") return Failure::kLimited;
    if (code == "bad_request" || code == "no_session") return Failure::kRefused;
    if (code == "unsupported") return Failure::kUnsupported;
    return Failure::kTransient;
}

bool AnswerCache::Due(const std::string& key, double now) const {
    const auto it = entries_.find(key);
    if (it == entries_.end()) return true;
    const Entry& e = it->second;
    if (e.loading) return false;
    if (!e.error.empty()) return now >= e.retry_at;
    return !e.body || now - e.fetched_at >= kTtlSeconds || e.fetched_at < refreshed_at_;
}

void AnswerCache::Begin(const std::string& key, double now) {
    const auto [it, created] = entries_.try_emplace(key);
    it->second.loading = true;
    it->second.started_at = now;
    in_flight_ = &it->first;
    Trim();
}

void AnswerCache::Answer(const std::string& key, const net::Json& body, double now) {
    Entry& e = entries_[key];
    e.body = body;
    e.error.clear();
    e.failure = Failure::kNone;
    e.retries = 0;
    e.fetched_at = now;
    e.loading = false;
    if (in_flight_ && *in_flight_ == key) in_flight_ = nullptr;
    last_success_ = now;
    Trim();
}

void AnswerCache::Fail(const std::string& key, const std::string& code, double now, int64_t retry_ms) {
    Entry& e = entries_[key];
    if (!e.loading && !e.error.empty()) return;
    e.error = code.empty() ? "unavailable" : code;
    e.failure = Classify(e.error);
    e.loading = false;
    if (in_flight_ && *in_flight_ == key) in_flight_ = nullptr;
    switch (e.failure) {
    case Failure::kLimited: e.retry_at = now + std::max(1.0, double(retry_ms) / 1000.0); break;
    case Failure::kTransient: e.retry_at = e.retries++ == 0 ? now + kRetrySeconds : 1e18; break;
    default: e.retry_at = 1e18; break;
    }
}

void AnswerCache::Expire(double now) {
    if (!in_flight_) return;
    const std::string key = *in_flight_;
    const Entry& e = entries_.at(key);
    if (e.loading && now - e.started_at >= kTimeoutSeconds) Fail(key, "timeout", now);
}

void AnswerCache::Retry(const std::string& key) {
    if (const auto it = entries_.find(key); it != entries_.end() && !it->second.loading) {
        it->second.error.clear();
        it->second.failure = Failure::kNone;
        it->second.retries = 0;
        it->second.retry_at = -1e9;
    }
}

bool AnswerCache::Refresh(double now) {
    if (now - refreshed_at_ < kManualGapSeconds) return false;
    refreshed_at_ = now;
    for (auto& [key, e] : entries_) {
        if (e.failure == Failure::kLimited) continue;
        e.error.clear();
        e.failure = Failure::kNone;
        e.retries = 0;
        e.retry_at = -1e9;
    }
    return true;
}

const AnswerCache::Entry* AnswerCache::Find(const std::string& key) const {
    const auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : &it->second;
}

void AnswerCache::Clear() {
    entries_.clear();
    in_flight_ = nullptr;
    last_success_.reset();
    refreshed_at_ = -1e9;
}

void AnswerCache::Trim() {
    while (entries_.size() > kMaxKeys) {
        auto oldest = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->second.loading) continue;
            if (oldest == entries_.end() || it->second.fetched_at < oldest->second.fetched_at) oldest = it;
        }
        if (oldest == entries_.end()) return;
        entries_.erase(oldest);
    }
}

} // namespace sos::leaderboards
