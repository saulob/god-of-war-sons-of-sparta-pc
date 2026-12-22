#include "leaderboard_page.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>

#include "imgui.h"
#include "localization/ui_text.h"
#include "online_client.h"
#include "online_settings.h"
#include "integrity_badge.h"
#include "online_view.h"
#include "page_margin.h"
#include "save_integrity.h"
#include "settings.h"
#include "trg/launcher.h"
#include "trg/layout.h"
#include "trophy_content.h"

namespace sos {
namespace {

using namespace leaderboards;

const ImVec4 kGold(0.98f, 0.79f, 0.30f, 1.0f);
const ImVec4 kSilver(0.80f, 0.83f, 0.88f, 1.0f);
const ImVec4 kBronze(0.84f, 0.55f, 0.32f, 1.0f);
const ImVec4 kPlatinum(0.62f, 0.80f, 1.0f, 1.0f);
// The Leaderboards read one step larger than the launcher's settings pages: dense tables of names and numbers.
constexpr float kGrow = 1.5f;
constexpr float kBodySize = trg::layout::kTextBody + kGrow;
constexpr float kHelpSize = trg::layout::kTextHelp + kGrow;
constexpr float kLabelSize = trg::layout::kTextLabel + kGrow;
constexpr char kTitleId[] = "CUSA57767";
constexpr char kGlobalSave[] = "GOWSOSSAVE999";
constexpr double kNotRankedSeconds = 4.0;

const char* kCleanPlayHelp = "Competitive Leaderboards show eligible results of clean play. Cheats and unknown integrity never rank.";
const char* kNoticeTitle = "Leaderboards are part of Online Play";
const char* kNoticeText =
    "With Leaderboard Participation on, your Online Name, your eligible Pit results (score, rooms, clears, Agonies, "
    "challenges, play mode and times) and your trophy collection appear in public Leaderboards. Online co-op partners are "
    "shown together only when both take part. Results from before you confirm are never published.";
const char* kOfflineText = "Online Play is required to participate in the Leaderboards";
const char* kParticipationOff = "Leaderboard participation is disabled";
const char* kParticipationOffText = "Enable Leaderboard Participation to compete and view global rankings";

ImVec4 GradeColor(int grade) {
    switch (grade) {
    case 1: return kPlatinum;
    case 2: return kGold;
    case 3: return kSilver;
    case 4: return kBronze;
    default: return ImVec4(0.55f, 0.60f, 0.70f, 1.0f);
    }
}

ImVec4 Mix(const ImVec4& from, const ImVec4& to, float amount) {
    return ImVec4(from.x + (to.x - from.x) * amount, from.y + (to.y - from.y) * amount, from.z + (to.z - from.z) * amount, 1.0f);
}

// Gold for Clears and the ineligible red for Defeats, so the page's reds stay one colour.
ImVec4 AccentTint(const trg::Theme& t, StatAccent accent) {
    return accent == StatAccent::kClear ? kGold : IntegrityColor(t, IntegrityTone::kIneligible);
}

void DrawMetricIcon(ImDrawList* draw, ImVec2 at, float size, MetricIcon icon, ImU32 color, ImU32 cut,
                    const LeaderboardHooks& hooks) {
    const auto point = [&](float x, float y) { return ImVec2(at.x + x * size, at.y + y * size); };
    if (MetricIconFile(icon)) {
        const int pixels = int(size * std::max(ImGui::GetIO().DisplayFramebufferScale.x, 1.0f) + 0.5f);
        const ImTextureID texture =
            hooks.icon_texture ? hooks.icon_texture(icon == MetricIcon::kOnlineCoop || icon == MetricIcon::kGlobe ? kGlobeIcon : kGamepadIcon, pixels) : ImTextureID{};
        if (texture != ImTextureID{}) draw->AddImage(ImTextureRef(texture), at, point(1.0f, 1.0f), ImVec2(0, 0), ImVec2(1, 1), color);
        return;
    }
    if (icon == MetricIcon::kClears) {
        const std::array<MarkPoint, 10> star = StarMark();
        ImVec2 inner[5];
        for (size_t i = 0; i < 5; ++i) inner[i] = point(star[i * 2 + 1].x, star[i * 2 + 1].y);
        draw->AddConvexPolyFilled(inner, 5, color);
        for (size_t i = 0; i < 5; ++i) {
            const MarkPoint& tip = star[i * 2];
            draw->AddTriangleFilled(inner[(i + 4) % 5], point(tip.x, tip.y), inner[i], color);
        }
        return;
    }
    for (const MarkShape& shape : MetricShapes(icon)) {
        const ImU32 fill = shape.cut ? cut : color;
        const float* v = shape.v;
        switch (shape.kind) {
        case MarkShape::Kind::kDisc: draw->AddCircleFilled(point(v[0], v[1]), v[2] * size, fill, 20); break;
        case MarkShape::Kind::kRect:
            draw->AddRectFilled(point(v[0], v[1]), point(v[0] + v[2], v[1] + v[3]), fill, shape.cut ? 0.0f : size * 0.08f);
            break;
        case MarkShape::Kind::kLine: draw->AddLine(point(v[0], v[1]), point(v[2], v[3]), fill, std::max(1.0f, v[4] * size)); break;
        case MarkShape::Kind::kRing: draw->AddCircle(point(v[0], v[1]), v[2] * size, fill, 24, std::max(1.0f, v[3] * size)); break;
        case MarkShape::Kind::kTriangle: draw->AddTriangleFilled(point(v[0], v[1]), point(v[2], v[3]), point(v[4], v[5]), fill); break;
        }
    }
}

ImVec4 MedalColor(Medal medal) { return medal == Medal::kGold ? kGold : medal == Medal::kSilver ? kSilver : kBronze; }
ImVec4 Panel(const trg::Theme& t) { return ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f); }
ImVec4 Accent(const trg::Theme& t, float alpha) { return ImVec4(t.accent.x, t.accent.y, t.accent.z, alpha); }

void BeginCard(const char* id, const ImVec4& background, const ImVec4& border, float border_width) {
    const float s = ImGui::GetFontSize() / trg::layout::kTextBody;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, border_width * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 10.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::BeginChild("##card", ImVec2(-FLT_MIN, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY |
                          ImGuiChildFlags_NavFlattened);
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    ImGui::PopID();
}

// The yellow card of the Leaderboards' notices: a title, an optional line and one accent button; true when pressed.
bool AttentionCard(trg::Ui& ui, const char* id, const char* title, const char* text, const char* button) {
    const trg::Theme& t = ui.theme();
    BeginCard(id, Panel(t), Accent(t, 0.85f), 1.5f);
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextWrapped("%s", Tr(title));
    ImGui::PopFont();
    if (text && *text) {
        ImGui::PushStyleColor(ImGuiCol_Text, t.dim);
        ImGui::TextWrapped("%s", Tr(text));
        ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0, 2.0f * ui.scale()));
    const bool pressed = ui.AccentButton(Tr(button), ImVec2(0, 0));
    EndCard();
    ui.Spacer(4);
    return pressed;
}

void Dim(const trg::Ui& ui, const std::string& text) {
    ImGui::PushFont(nullptr, kHelpSize);
    ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().dim);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void Title(const trg::Ui& ui, const char* text) {
    ImGui::PushFont(ui.fonts().semibold, kLabelSize);
    ImGui::TextUnformatted(Tr(text));
    ImGui::PopFont();
}

void Star(ImDrawList* draw, ImVec2 center, float radius, ImU32 color) {
    ImVec2 points[10];
    for (int i = 0; i < 10; ++i) {
        const float r = i % 2 ? radius * 0.45f : radius;
        const float a = -1.5707963f + float(i) * 0.6283185f;
        points[i] = ImVec2(center.x + std::cos(a) * r, center.y + std::sin(a) * r);
    }
    draw->AddConcavePolyFilled(points, 10, color);
}

// The SVG medal: its coin in the medal's colour and its numeral in dark ink; a drawn coin when the icons are missing.
void DrawMedal(ImVec2 at, float size, Medal medal, const LeaderboardHooks& hooks) {
    const int index = medal == Medal::kGold ? 0 : medal == Medal::kSilver ? 1 : 2;
    const int pixels = int(size * std::max(ImGui::GetIO().DisplayFramebufferScale.x, 1.0f) + 0.5f);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImTextureID coin = hooks.icon_texture ? hooks.icon_texture(kMedalCoin[index], pixels) : ImTextureID{};
    const ImTextureID number = hooks.icon_texture ? hooks.icon_texture(kMedalNumber[index], pixels) : ImTextureID{};
    const ImVec2 end(at.x + size, at.y + size);
    const ImU32 ink = IM_COL32(30, 26, 20, 255);
    if (coin != ImTextureID{} && number != ImTextureID{}) {
        draw->AddImage(ImTextureRef(coin), at, end, ImVec2(0, 0), ImVec2(1, 1), trg::Col(MedalColor(medal)));
        draw->AddImage(ImTextureRef(number), at, end, ImVec2(0, 0), ImVec2(1, 1), ink);
        return;
    }
    const ImVec2 center(at.x + size * 0.5f, at.y + size * 0.5f);
    draw->AddCircleFilled(center, size * 0.46f, trg::Col(MedalColor(medal)), 24);
    draw->AddCircle(center, size * 0.36f, IM_COL32(30, 26, 20, 90), 24, std::max(1.0f, size * 0.05f));
    const std::string text = std::to_string(index + 1);
    const ImVec2 extent = ImGui::CalcTextSize(text.c_str());
    draw->AddText(ImVec2(center.x - extent.x * 0.5f, center.y - extent.y * 0.5f), ink, text.c_str());
}

void DrawGradeCup(ImVec2 at, float size, int grade) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 color = trg::Col(GradeColor(grade));
    draw->AddRectFilled(ImVec2(at.x + size * 0.22f, at.y + size * 0.12f), ImVec2(at.x + size * 0.78f, at.y + size * 0.55f), color,
                        size * 0.2f, ImDrawFlags_RoundCornersBottom);
    draw->AddRectFilled(ImVec2(at.x + size * 0.44f, at.y + size * 0.55f), ImVec2(at.x + size * 0.56f, at.y + size * 0.75f), color);
    draw->AddRectFilled(ImVec2(at.x + size * 0.28f, at.y + size * 0.75f), ImVec2(at.x + size * 0.72f, at.y + size * 0.88f), color,
                        size * 0.05f);
}

template <size_t N>
bool PickChoice(const char* id, const char* tooltip, const Choice (&list)[N], int& index, int first = 0) {
    bool changed = false;
    index = std::clamp(index, first, int(N) - 1);
    if (ImGui::BeginCombo(id, Tr(list[index].label), ImGuiComboFlags_HeightLarge)) {
        for (int i = first; i < int(N); ++i) {
            const bool selected = i == index;
            if (trg::Selectable(Tr(list[i].label), selected)) {
                changed = i != index;
                index = i;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr(tooltip));
    return changed;
}

// Filters side by side at one height, wrapping to a new line only when the next one does not fit.
class FlowRow {
public:
    FlowRow(float avail, float gap) : avail_(avail), gap_(gap) {}
    void Item(float width) {
        width = std::min(width, avail_);
        if (!first_ && used_ + gap_ + width <= avail_ + 0.5f) {
            ImGui::SameLine(0.0f, gap_);
            used_ += gap_ + width;
        } else {
            used_ = width;
        }
        first_ = false;
        ImGui::SetNextItemWidth(width);
    }
    float Left() const { return std::max(0.0f, avail_ - used_ - gap_); }

private:
    float avail_, gap_, used_ = 0;
    bool first_ = true;
};

std::string CountText(int64_t value) {
    std::string digits = std::to_string(value < 0 ? -value : value), out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out.push_back(',');
        out.push_back(digits[i]);
    }
    return value < 0 ? "-" + out : out;
}

std::string Optional(const std::optional<int64_t>& value) { return value ? CountText(*value) : std::string("--"); }

void RightAligned(const std::string& text, const ImVec4& color) {
    const float width = ImGui::CalcTextSize(text.c_str()).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
    ImGui::TextColored(color, "%s", text.c_str());
}

void PushTable(const trg::Theme& t) {
    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TableRowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TableRowBgAlt, ImVec4(t.text.x, t.text.y, t.text.z, 0.035f));
    const float s = ImGui::GetFontSize() / trg::layout::kTextBody;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(7.0f * s, 4.0f * s));
}

void PopTable() {
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
}

constexpr ImGuiTableFlags kTableFlags =
    ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_NoSavedSettings;

bool ColumnIsText(Column column) {
    return column == Column::kPlayer || column == Column::kRank || column == Column::kPartner || column == Column::kMode ||
           column == Column::kConfig;
}

// A data table wider than a narrow screen scrolls sideways by itself; the page around it never does. True when
// EndSideways has a child to close.
bool BeginSideways(const char* id, float least) {
    const float width = trg::TouchTableSize(least).x;
    if (width <= 0.0f) return false;
    ImGui::SetNextWindowContentSize(ImVec2(width, 0.0f));
    ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_HorizontalScrollbar);
    return true;
}

void EndSideways(bool open) {
    if (open) ImGui::EndChild();
}

} // namespace

struct LeaderboardPage::Background {
    std::mutex mutex;
    bool done = false;
    std::optional<LocalSnapshot> result;
};

bool DrawLeaderboardsNotice(trg::Ui& ui) { return AttentionCard(ui, "leaderboards-notice", kNoticeTitle, kNoticeText, "Confirm"); }

LocalSnapshot LoadLocalSnapshot(const std::filesystem::path& user_dir, const std::filesystem::path& app0) {
    LocalSnapshot snapshot;
    snapshot.records = ReadLocalRecords(user_dir);
    const ScopeState pit = ReadScopeState(user_dir, {kTitleId, kGlobalSave}, kPitScope);
    if (pit.integrity >= 0) snapshot.pit_integrity = pit.integrity;
    snapshot.pit_preexisting = pit.preexisting;
    snapshot.pit_tracked = pit.tracked;
    if (app0.empty()) return snapshot;
    const TrophyPageContent content = LoadTrophyPage(app0, user_dir);
    if (content.np_comm_id.empty()) return snapshot;
    LocalTrophies trophies;
    trophies.np_comm_id = content.np_comm_id;
    trophies.total = content.view.total;
    trophies.unlocked = int(content.saved_unlocks.size());
    for (const trophies::TrophyRow& row : content.view.rows) {
        trophies.trophies.push_back({row.id, int(row.grade), row.masked, row.unlocked, row.masked ? std::string() : row.name});
        trophies.collection.grades.emplace_back(row.id, int(row.grade));
    }
    trophies.collection.np = content.np_comm_id;
    // The list's own count, or the set's known size when the list cannot be read (no Trophy Key is needed to share).
    trophies.collection.total = content.view.total > 0 ? content.view.total : 36;
    for (const SavedUnlock& unlock : content.saved_unlocks) trophies.collection.times.emplace_back(unlock.id, unlock.unix_time);
    snapshot.trophies = std::move(trophies);
    return snapshot;
}

LeaderboardPage::LeaderboardPage(std::filesystem::path user_dir, LeaderboardHooks hooks)
    : user_dir_(std::move(user_dir)), hooks_(std::move(hooks)) {}

LeaderboardPage::~LeaderboardPage() = default;

LeaderboardPage::Access LeaderboardPage::AccessNow(bool online_on) const {
    if (!online_on) return Access::kOnlineOff;
    OnlineClient* client = hooks_.client ? hooks_.client() : nullptr;
    if (!client) return Access::kConnecting;
    const OnlineClient::State& state = client->state();
    switch (state.link) {
    case OnlineClient::Link::kUnreachable: return Access::kUnreachable;
    case OnlineClient::Link::kUp: return state.leaderboards >= kFormat ? Access::kReady : Access::kUnsupported;
    default: return Access::kConnecting;
    }
}

void LeaderboardPage::Want(const std::string& key, const char* op, net::Json body) { wanted_.push_back({key, op, std::move(body)}); }

// The body's members without the braces, as OnlineClient::Call takes them.
static std::string Fields(const net::Json& body) {
    const std::string text = body.dump();
    return text.size() > 2 ? text.substr(1, text.size() - 2) : std::string();
}

// One request in flight: the first wanted key that is due goes, in the order the visible tab asked for them.
void LeaderboardPage::SendWanted(double now) {
    std::vector<Wanted> wanted;
    wanted.swap(wanted_);
    cache_->Expire(now);
    OnlineClient* client = hooks_.client ? hooks_.client() : nullptr;
    if (!client || cache_->Busy()) return;
    for (Wanted& w : wanted) {
        if (!cache_->Due(w.key, now)) continue;
        if (const int ticket = client->Call(w.op, Fields(w.body))) {
            tickets_[ticket] = w.key;
            cache_->Begin(w.key, now);
        }
        return;
    }
}

void LeaderboardPage::TakeReplies(double now) {
    OnlineClient* client = hooks_.client ? hooks_.client() : nullptr;
    if (!client) return;
    for (const auto& reply : client->TakeReplies()) {
        std::optional<net::Json> body = net::Json::parse(reply.text);
        if (reply.ticket == collection_ticket_) {
            collection_ticket_ = 0;
            if (reply.code == "ok" && WriteSentCollection(user_dir_, collection_account_, collection_sent_)) {
                std::printf("Leaderboards: trophy collection synced, %lld trophies\n", body ? (long long)(*body)["count"].as_int() : 0LL);
            } else if (reply.code != "ok") {
                std::printf("Leaderboards: trophy collection not synced (%s)\n", reply.code.c_str());
            }
            continue;
        }
        const auto found = tickets_.find(reply.ticket);
        if (found == tickets_.end()) continue;
        const std::string key = found->second;
        tickets_.erase(found);
        if (reply.code == "ok" && body) {
            cache_->Answer(key, *body, now);
        } else {
            std::printf("Leaderboards: %s answered %s\n", key.substr(0, 40).c_str(), reply.code.c_str());
            cache_->Fail(key, reply.code, now, body ? (*body)["retry_ms"].as_int() : 0);
        }
    }
}

void LeaderboardPage::LoadLocal() {
    if (local_job_) return;
    const std::filesystem::path app0 = hooks_.app0 ? hooks_.app0() : std::filesystem::path();
    auto job = std::make_shared<Background>();
    local_job_ = job;
    std::thread([job, user = user_dir_, app0] {
        LocalSnapshot snapshot = LoadLocalSnapshot(user, app0);
        std::lock_guard<std::mutex> lock(job->mutex);
        job->result = std::move(snapshot);
        job->done = true;
    }).detach();
}

void LeaderboardPage::PollLocal() {
    if (!local_job_) return;
    std::lock_guard<std::mutex> lock(local_job_->mutex);
    if (!local_job_->done) return;
    local_ = std::move(local_job_->result);
    local_job_.reset();
}

void LeaderboardPage::InvalidateLocal() {
    local_job_.reset();
    local_.reset();
    last_frame_ = -10;
}

// The collection is sent when it differs from what the lobby last accepted for this account; never the Trophy Key, a
// trophy file or an icon.
void LeaderboardPage::SyncCollection(const trg::SettingsStore& settings) {
    OnlineClient* client = hooks_.client ? hooks_.client() : nullptr;
    if (!client || collection_ticket_ || !local_ || !local_->trophies || local_->trophies->collection.times.empty()) return;
    if (!online_on_ || !settings.GetBool(kLeaderboardParticipationKey, true) || !LeaderboardsConfirmed(settings)) return;
    const OnlineClient::State& state = client->state();
    if (state.link != OnlineClient::Link::kUp || state.leaderboards < kFormat || state.account.empty()) return;
    const net::Json body = CollectionBody(local_->trophies->collection);
    const std::string signature = body.dump();
    if (signature == collection_sent_ && state.account == collection_account_) return;
    collection_account_ = state.account;
    collection_sent_ = signature;
    if (ReadSentCollection(user_dir_, state.account) == signature) return;
    collection_ticket_ = client->Call("leaderboards.collection", Fields(body));
}

void LeaderboardPage::Tick(const trg::SettingsStore& settings, double now) {
    online_on_ = ResolveOnlinePlay(settings.GetBool(kOnlineEnabledKey, false)).on;
    if (online_on_ && !local_ && !local_job_) LoadLocal();
    PollLocal();
    TakeReplies(now);
    SyncCollection(settings);
}

std::string LeaderboardPage::NpCommId() const { return local_ && local_->trophies ? local_->trophies->np_comm_id : std::string(); }

const LocalTrophy* LeaderboardPage::FindLocalTrophy(int id) const {
    if (!local_ || !local_->trophies) return nullptr;
    for (const LocalTrophy& t : local_->trophies->trophies)
        if (t.id == id) return &t;
    return nullptr;
}

std::string LeaderboardPage::TrophyName(int id) const {
    const LocalTrophy* t = FindLocalTrophy(id);
    if (!t || t->name.empty()) return TrValue("Trophy " + std::to_string(id));
    return t->name;
}

void LeaderboardPage::Draw(trg::Ui& ui) {
    const double now = ImGui::GetTime();
    const int frame = ImGui::GetFrameCount();
    if (frame > last_frame_ + 1) {
        local_job_.reset();
        LoadLocal();
    }
    last_frame_ = frame;
    PollLocal();

    online_on_ = ResolveOnlinePlay(ui.settings().GetBool(kOnlineEnabledKey, false)).on;
    participating_ = ui.settings().GetBool(kLeaderboardParticipationKey, true);
    const Access access = AccessNow(online_on_);
    access_ = access;
    OnlineClient* client = hooks_.client ? hooks_.client() : nullptr;
    const std::string account = online_on_ && client ? client->state().account : std::string();
    if (!online_on_ || (!account.empty() && account != account_)) {
        if (!account_.empty() || !online_on_) cache_->Clear();
        account_ = account;
        players_.shown.reset();
        pit_.shown.reset();
        trophies_.shown.reset();
    }

    KeepClearOfScrollbar(std::floor(trg::layout::kContentPadding * ui.scale()));
    ImGui::PushFont(nullptr, kBodySize);
    DrawBanner(ui, online_on_);
    DrawTop(ui, access);
    DrawTabs(ui, access, now);
    switch (tab_) {
    case Tab::kPlayers:
        if (!DrawTabGate(ui, access_)) DrawBoard(ui, kPlayerBoards, std::size(kPlayerBoards), players_, now);
        break;
    case Tab::kThePit:
        if (!DrawTabGate(ui, access_)) DrawBoard(ui, kPitBoards, std::size(kPitBoards), pit_, now);
        break;
    case Tab::kTrophies: DrawTrophies(ui, now); break;
    case Tab::kCommunity: DrawCommunity(ui, now); break;
    case Tab::kMyRecords: DrawMyRecords(ui, now); break;
    }
    if (access == Access::kReady && participating_) {
        Want("summary", "leaderboards.summary", net::Json::Object());
        SendWanted(now);
    } else {
        wanted_.clear();
    }
    ImGui::PopFont();
    ui.EndRows();
}

void LeaderboardPage::DrawBanner(trg::Ui& ui, bool online_on) {
    if (!online_on) {
        if (AttentionCard(ui, "leaderboards-offline", kOfflineText, nullptr, "Go to Online") && hooks_.open_online_page) {
            hooks_.open_online_page();
        }
        return;
    }
    if (!participating_) {
        if (AttentionCard(ui, "leaderboards-participation", kParticipationOff, kParticipationOffText, "Enable Participation") &&
            hooks_.enable_participation) {
            hooks_.enable_participation();
            cache_->Clear();
        }
        return;
    }
    if (!LeaderboardsConfirmed(ui.settings()) && DrawLeaderboardsNotice(ui) && hooks_.confirm_notice) hooks_.confirm_notice();
}

void LeaderboardPage::DrawCards(trg::Ui& ui, const std::vector<StatCard>& cards, int columns) {
    if (cards.empty()) return;
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const float width = ImGui::GetContentRegionAvail().x;
    columns = std::max(1, std::min(columns, width < 520.0f * s ? 2 : columns));
    const float gap = 6.0f * s, pad = 8.0f * s;
    const float card_w = (width - gap * float(columns - 1)) / float(columns);
    ImGui::PushFont(ui.fonts().bold, kLabelSize + 3.0f);
    ImFont* number_font = ImGui::GetFont();
    const float number_h = ImGui::GetFontSize();
    ImGui::PopFont();
    ImGui::PushFont(ui.fonts().regular, kHelpSize);
    ImFont* label_font = ImGui::GetFont();
    const float label_h = ImGui::GetFontSize();
    ImGui::PopFont();
    const float card_h = std::round(pad * 2 + number_h + 2.0f * s + label_h);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const int count = int(cards.size());
    for (int i = 0; i < count; ++i) {
        const ImVec2 min(std::floor(origin.x + float(i % columns) * (card_w + gap)), std::floor(origin.y + float(i / columns) * (card_h + gap)));
        const ImVec2 max(std::floor(min.x + card_w), min.y + card_h);
        const StatCard& card = cards[size_t(i)];
        const bool known = card.value != "--" && card.value != "...";
        const StatAccent accent = known ? card.accent : StatAccent::kNone;
        const ImVec4 tint = accent == StatAccent::kNone ? t.accent : AccentTint(t, accent);
        const ImVec4 fill = accent == StatAccent::kNone ? Panel(t) : Mix(Panel(t), tint, 0.14f);
        draw->AddRectFilled(min, max, accent == StatAccent::kNone ? trg::Col(t.border_panel) : trg::Col(tint, 0.6f), 7.0f * s);
        draw->AddRectFilled(ImVec2(min.x + 1, min.y + 1), ImVec2(max.x - 1, max.y - 1), trg::Col(fill), 7.0f * s);
        draw->PushClipRect(min, max, true);
        const CardMetrics layout = CardLayout(pad, number_h, s, card.icon != MetricIcon::kNone);
        if (card.icon != MetricIcon::kNone) {
            DrawMetricIcon(draw, ImVec2(min.x + layout.icon_x, min.y + layout.icon_y), layout.mark, card.icon,
                           trg::Col(accent == StatAccent::kNone ? t.dim : tint), trg::Col(fill), hooks_);
        }
        draw->AddText(number_font, number_h, ImVec2(min.x + layout.value_x, min.y + pad), trg::Col(known ? tint : t.dim),
                      card.value.c_str());
        draw->AddText(label_font, label_h, ImVec2(min.x + pad, min.y + pad + number_h + 2.0f * s), trg::Col(t.text, 0.72f),
                      Tr(card.label.c_str()));
        draw->PopClipRect();
        if (card.tooltip && ImGui::IsMouseHoveringRect(min, max) && ImGui::IsWindowHovered()) ImGui::SetTooltip("%s", Tr(card.tooltip));
    }
    const int rows = (count + columns - 1) / columns;
    ImGui::Dummy(ImVec2(width, float(rows) * card_h + float(rows - 1) * gap));
    ui.Spacer(4);
}

void LeaderboardPage::DrawTop(trg::Ui& ui, Access access) {
    if (access != Access::kReady || !participating_) return;
    const AnswerCache::Entry* entry = cache_->Find("summary");
    const Summary s = entry && entry->body ? ParseSummary(*entry->body) : Summary{};
    const bool loading = !entry || (!entry->body && entry->loading);
    const auto value = [&](const std::optional<int64_t>& v) { return loading ? std::string("...") : Optional(v); };
    DrawCards(ui, {{"Players Online", value(s.online_players)}, {"Ranked Players", value(s.ranked_players)},
                   {"Pit Runs", value(s.pit_runs)}, {"Trophies Shared", value(s.trophies_shared)}},
              4);
}

// Pill tabs: plain buttons, so keyboard and controller navigation work as anywhere else.
void LeaderboardPage::DrawTabs(trg::Ui& ui, Access access, double now) {
    ui.EndRows();
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    float row_top = ImGui::GetCursorPosY();
    ImGui::PushFont(ui.fonts().semibold, kHelpSize + 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * s, 5.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f * s);
    float tabs_right = 0;
    const float left = ImGui::GetCursorPosX();
    for (const Tab tab : kTabs) {
        const bool selected = tab == tab_;
        const float width = ImGui::CalcTextSize(Tr(TabLabel(tab))).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        if (tab != kTabs[0] && tabs_right + 5.0f * s + width <= right) {
            ImGui::SameLine(0.0f, 5.0f * s);
        } else if (tab != kTabs[0]) {
            ImGui::SetCursorPosX(left);
            row_top = ImGui::GetCursorPosY();
        }
        ImGui::PushID(static_cast<int>(tab));
        ImGui::PushStyleColor(ImGuiCol_Button, selected ? t.accent : t.frame);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selected ? t.accent_hot : t.frame_hot);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, selected ? t.accent : t.frame_active);
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? t.on_accent : t.text);
        if (ImGui::Button(Tr(TabLabel(tab)))) tab_ = tab;
        ImGui::PopStyleColor(4);
        ImGui::PopID();
        tabs_right = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    if (access == Access::kReady && participating_) {
        const ImGuiStyle& style = ImGui::GetStyle();
        const char* refresh = Tr("Refresh");
        const float button = ImGui::CalcTextSize(refresh).x + style.FramePadding.x * 2.0f;
        std::string status;
        if (cache_->Busy()) status = Tr("Updating...");
        else if (cache_->last_success()) status = TrValue(LobbyUpdatedText(int((now - *cache_->last_success()) / 60.0)));
        ImGui::PushFont(nullptr, kHelpSize);
        const float status_w = ImGui::CalcTextSize(status.c_str()).x;
        ImGui::PopFont();
        const float x = right - button - (status.empty() ? 0.0f : status_w + style.ItemSpacing.x);
        if (x > tabs_right + 12.0f * s) {
            ImGui::SameLine(x);
            ImGui::SetCursorPosY(row_top + 3.0f * s);
            ImGui::PushFont(nullptr, kHelpSize);
            ImGui::TextColored(t.dim, "%s", status.c_str());
            ImGui::PopFont();
            ImGui::SameLine(right - button);
            ImGui::SetCursorPosY(row_top);
            if (ImGui::Button((std::string(refresh) + "###leaderboards_refresh").c_str(), ImVec2(button, 0)) && cache_->Refresh(now)) {
                InvalidateLocal();
            }
        }
    }
    ui.Spacer(6);
}

void LeaderboardPage::DrawLoading(trg::Ui& ui, const char* text) {
    ui.Spacer(8);
    Dim(ui, Tr(text));
}

// Everything that keeps a ranking tab from showing data, in plain words; true when the tab stops here.
bool LeaderboardPage::DrawTabGate(trg::Ui& ui, Access access) {
    const auto state = [&](const char* title, const char* text) {
        ui.Spacer(8);
        Title(ui, title);
        if (text) Dim(ui, Tr(text));
        return true;
    };
    switch (access) {
    case Access::kOnlineOff: return state("Online Play is off", nullptr);
    case Access::kConnecting: DrawLoading(ui, "Connecting..."); return true;
    case Access::kUnreachable: return state("Connection failed", "The online service cannot be reached right now.");
    case Access::kUnsupported:
        return state("Unsupported server version", "This online service does not offer Leaderboards yet. Play is not affected.");
    case Access::kReady: break;
    }
    if (!participating_) return state("Leaderboard participation is disabled", nullptr);
    return false;
}

bool LeaderboardPage::DrawAnswerState(trg::Ui& ui, const std::string& key, const AnswerCache::Entry* entry, double now) {
    if (!entry || (entry->loading && !entry->body)) {
        DrawLoading(ui, "Loading...");
        return true;
    }
    if (entry->error.empty()) return !entry->body;
    const auto retry_line = [&] {
        if (entry->failure == AnswerCache::Failure::kLimited) {
            Dim(ui, TrValue("Trying again in " + std::to_string(int(std::ceil(std::max(0.0, entry->retry_at - now)))) + " s"));
        } else if (entry->retry_at < 1e17) {
            Dim(ui, Tr("Trying again..."));
        } else if (entry->failure != AnswerCache::Failure::kRefused && ImGui::Button(Tr("Retry"))) {
            cache_->Retry(key);
        }
    };
    if (entry->body) {
        ImGui::PushFont(nullptr, kHelpSize);
        ImGui::TextColored(ui.theme().warn_dot, "%s", Tr("Update failed. Showing the last data."));
        ImGui::PopFont();
        ImGui::SameLine();
        retry_line();
        return false;
    }
    const std::string& code = entry->error;
    const char* title = code == "not_participating"                     ? "Leaderboard participation is disabled"
                        : entry->failure == AnswerCache::Failure::kLimited ? "Too many requests"
                        : entry->failure == AnswerCache::Failure::kRefused ? "Unsupported server version"
                        : code == "unavailable" || code == "internal"      ? "Server unavailable"
                                                                           : "Connection failed";
    ui.Spacer(8);
    ImGui::PushFont(ui.fonts().semibold, kLabelSize);
    ImGui::TextColored(ui.theme().warn_dot, "%s", Tr(title));
    ImGui::PopFont();
    retry_line();
    return true;
}

void LeaderboardPage::DrawBoard(trg::Ui& ui, const Board* boards, size_t count, Group& group, double now) {
    const float s = ui.scale();
    Board& board = group.board;
    Filters& filters = group.filters;
    const Filters before = filters;
    const Board before_board = board;
    FlowRow row(ImGui::GetContentRegionAvail().x, 6.0f * s);
    if (count > 1) {
        row.Item(230.0f * s);
        if (ImGui::BeginCombo("##board", Tr(BoardLabel(board)), ImGuiComboFlags_HeightLarge)) {
            for (size_t i = 0; i < count; ++i) {
                if (trg::Selectable(Tr(BoardLabel(boards[i])), boards[i] == board)) board = boards[i];
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr(BoardHelp(boards[i])));
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr(BoardHelp(board)));
    }
    if (board != Board::kTrophyCollection) {
        row.Item(120.0f * s);
        PickChoice("##period", "Period", kPeriods, filters.period);
    }
    if (BoardUsesMode(board)) {
        row.Item(140.0f * s);
        PickChoice("##mode", "Play Mode", kModes, filters.mode, BoardNeedsMode(board) ? 1 : 0);
    }
    if (BoardUsesAgony(board)) {
        row.Item(140.0f * s);
        PickChoice("##agony", "Agony", kAgonies, filters.agony);
    }
    if (BoardUsesChallenge(board)) {
        row.Item(170.0f * s);
        PickChoice("##challenge", "Challenge", kChallenges, filters.challenge);
    }
    if (BoardUsesConfig(board)) {
        std::vector<std::string> configs = {""};
        if (local_) {
            for (const std::string& config : local_->records.configs)
                if (std::find(configs.begin(), configs.end(), config) == configs.end()) configs.push_back(config);
        }
        if (std::find(configs.begin(), configs.end(), filters.config) == configs.end()) configs.push_back(filters.config);
        row.Item(220.0f * s);
        if (ImGui::BeginCombo("##config", ConfigLabel(filters.config).c_str(), ImGuiComboFlags_HeightLarge)) {
            for (const std::string& config : configs) {
                if (trg::Selectable(ConfigLabel(config).c_str(), config == filters.config)) filters.config = config;
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr("Agonies at their final levels and the upgrade tier: Base has none of the clear-speed upgrades, Upgraded has any. "
                                                              "Your own clears are listed."));
    }
    row.Item(100.0f * s);
    PickChoice("##scope", "Scope", kScopes, filters.scope);
    row.Item(std::max(150.0f * s, row.Left()));
    if (ImGui::InputTextWithHint("##search", Tr("Search player"), group.search.text, sizeof(group.search.text))) group.search.edited_at = now;
    const bool done = ImGui::IsItemDeactivatedAfterEdit();
    if (group.search.edited_at >= 0 && (done || now - group.search.edited_at > 0.5)) {
        std::string text = group.search.text;
        text.erase(0, text.find_first_not_of(' '));
        const size_t last = text.find_last_not_of(' ');
        text.erase(last == std::string::npos ? 0 : last + 1);
        group.search.applied = text;
        group.search.edited_at = -1;
    }
    filters = Normalize(board, filters);
    if (!(filters == before) || board != before_board) {
        group.page = 0;
        if (board != before_board) group.shown.reset();
    }
    const std::string np = NpCommId();
    if (!group.search.applied.empty()) DrawSearchStatus(ui, group.shown, group.page, group.search);
    const float line_top = ImGui::GetCursorPosY();
    const bool competitive = board != Board::kTrophyCollection;
    ImGui::PushFont(ui.fonts().semibold, kHelpSize);
    ImGui::TextColored(competitive ? ui.theme().good_dot : ui.theme().dim, "%s",
                       Tr(competitive ? "Clean Play Only" : "Shared collections, older trophies included"));
    ImGui::PopFont();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr(competitive ? kCleanPlayHelp : BoardHelp(board)));
    if (DrawShowMe(ui, line_top, now) && group.shown) {
        if (group.shown->my_page) {
            group.search = Search{};
            group.page = *group.shown->my_page;
            show_me_.Request(RankingsKey(board, filters, group.page, np, ""));
        } else {
            not_ranked_until_ = now + kNotRankedSeconds;
        }
    }
    const std::string key = RankingsKey(board, filters, group.page, np, group.search.applied);
    show_me_.Follow(key);
    Want(key, "leaderboards.rankings", RankingsBody(board, filters, group.page, np, group.search.applied));
    const AnswerCache::Entry* entry = cache_->Find(key);
    const std::optional<RankPage> current = entry && entry->body ? ParseRankPage(*entry->body) : std::nullopt;
    if (current) group.shown = current;
    const bool updating = !current && entry && entry->loading && group.shown;
    if (!current && !updating && DrawAnswerState(ui, key, entry, now)) return;
    if (current) DrawAnswerState(ui, key, entry, now);
    if (!group.shown) return;
    if (group.shown->rows.empty() && current) {
        ui.Spacer(8);
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(Tr(!group.search.applied.empty() ? "No player matches this search."
                                  : filters.scope == 1           ? "None of your friends is ranked here yet."
                                                                 : "No ranked players yet."));
        ImGui::PopFont();
        if (group.search.applied.empty() && filters.scope == 0) Dim(ui, Tr(BoardEmptyHint(board)));
        return;
    }
    const int scroll_row = show_me_.Take(key, current);
    if (scroll_row == ShowMe::kNotRanked) not_ranked_until_ = now + kNotRankedSeconds;
    DrawTable(ui, board, *group.shown, !current, scroll_row);
    if (!group.shown->search) DrawPager(ui, board, *group.shown, group.page);
    Dim(ui, Tr(BoardHelp(board)));
}

bool LeaderboardPage::DrawShowMe(trg::Ui& ui, float line_top, double now) {
    const char* label = Tr("Show Me");
    const float s = ui.scale();
    const float star = std::round(12.0f * s), gap = std::round(6.0f * s);
    const float width = star + gap + ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float right = ImGui::GetContentRegionMax().x;
    if (now < not_ranked_until_) {
        const char* note = Tr("You are not ranked in this category yet");
        ImGui::PushFont(nullptr, kHelpSize);
        const float note_w = ImGui::CalcTextSize(note).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - width - note_w - 12.0f * s));
        ImGui::SetCursorPosY(line_top + std::floor((ImGui::GetFrameHeight() - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextColored(ui.theme().dim, "%s", note);
        ImGui::PopFont();
    }
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - width));
    ImGui::SetCursorPosY(line_top);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::Button("##show_me", ImVec2(width, 0));
    const float height = ImGui::GetItemRectSize().y, middle = at.y + std::floor(height * 0.5f);
    const float left = at.x + ImGui::GetStyle().FramePadding.x;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    Star(draw, ImVec2(left + star * 0.5f, middle), star * 0.5f, trg::Col(ui.theme().accent));
    const ImVec2 text = ImGui::CalcTextSize(label);
    draw->AddText(ImVec2(left + star + gap, middle - std::floor(text.y * 0.5f)), ImGui::GetColorU32(ImGuiCol_Text), label);
    return pressed;
}

void LeaderboardPage::DrawSearchStatus(trg::Ui& ui, const std::optional<RankPage>& shown, int& page, Search& search) {
    const char* clear = Tr("Clear search");
    const float button = ImGui::CalcTextSize(clear).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    std::string status = Tr("Searching...");
    if (shown && shown->search) {
        status = shown->total == 0 ? std::string(Tr("No matches")) : TrValue(CountText(shown->total) + (shown->total == 1 ? " match" : " matches"));
    }
    ImGui::PushFont(nullptr, kHelpSize);
    const float status_w = ImGui::CalcTextSize(status.c_str()).x;
    ImGui::PopFont();
    const float right = ImGui::GetContentRegionMax().x;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right - button - status_w - 10.0f * ui.scale()));
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(nullptr, kHelpSize);
    ImGui::TextColored(ui.theme().dim, "%s", status.c_str());
    ImGui::PopFont();
    ImGui::SameLine(right - button);
    if (ImGui::Button(clear, ImVec2(button, 0))) {
        search = Search{};
        page = 0;
    }
}

void LeaderboardPage::DrawTable(trg::Ui& ui, Board board, const RankPage& page, bool stale, int scroll_row) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const std::vector<Column> columns = ColumnsFor(board);
    int count = 0;
    for (const Column c : columns) count += c == Column::kTrophyGrades ? 4 : 1;
    if (stale) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
    const bool sideways = BeginSideways("##ranking_wide", 600.0f);
    PushTable(t);
    const float cup = std::round(16.0f * s);
    const float medal = std::round(24.0f * s);
    if (ImGui::BeginTable("##ranking", count, kTableFlags)) {
        for (const Column column : columns) {
            float weight = 0.9f;
            if (column == Column::kRank) weight = 0.5f;
            if (column == Column::kPlayer) weight = 2.2f;
            if (column == Column::kPartner) weight = 2.0f;
            if (column == Column::kConfig) weight = 2.0f;
            if (column == Column::kMode || column == Column::kCompletion) weight = 1.1f;
            const int repeat = column == Column::kTrophyGrades ? 4 : 1;
            for (int i = 0; i < repeat; ++i) ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, repeat > 1 ? 0.45f : weight);
        }
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        ImGui::PushFont(ui.fonts().semibold, kHelpSize);
        for (const Column column : columns) {
            if (column == Column::kTrophyGrades) {
                for (int grade = 1; grade <= 4; ++grade) {
                    ImGui::TableNextColumn();
                    const ImVec2 at = ImGui::GetCursorScreenPos();
                    DrawGradeCup(ImVec2(at.x + std::max(0.0f, ImGui::GetContentRegionAvail().x - cup), at.y), cup, grade);
                    ImGui::Dummy(ImVec2(cup, cup));
                }
                continue;
            }
            ImGui::TableNextColumn();
            const char* label = Tr(ColumnLabel(column, board));
            const StatAccent accent = ColumnAccent(column, board);
            if (ColumnIsText(column)) {
                ImGui::TextColored(t.dim, "%s", label);
            } else if (accent == StatAccent::kNone) {
                RightAligned(label, t.dim);
            } else {
                const float mark = std::round(ImGui::GetTextLineHeight() * 0.78f);
                const float gap = 4.0f * s;
                const float width = ImGui::CalcTextSize(label).x + mark + gap;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const MetricIcon icon = accent == StatAccent::kClear ? MetricIcon::kClears : MetricIcon::kDeaths;
                DrawMetricIcon(ImGui::GetWindowDrawList(), ImVec2(at.x, std::round(at.y + (ImGui::GetTextLineHeight() - mark) * 0.5f)), mark,
                               icon, trg::Col(AccentTint(t, accent)), trg::Col(t.panel), hooks_);
                ImGui::Dummy(ImVec2(mark, ImGui::GetTextLineHeight()));
                ImGui::SameLine(0.0f, gap);
                ImGui::TextColored(t.dim, "%s", label);
            }
            if ((column == Column::kDeaths || (column == Column::kValue && board == Board::kMostDeaths)) && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", Tr("Each time a player died in The Pit; a co-op partner can revive. Counted from this version on: a dash means no run here observed deaths."));
            }
        }
        ImGui::PopFont();
        const float row_height = std::round(std::max(ImGui::GetFrameHeight(), medal + 6.0f * s));
        const float inner = row_height - ImGui::GetStyle().CellPadding.y * 2.0f;
        for (size_t index = 0; index < page.rows.size(); ++index) {
            const RankRow& row = page.rows[index];
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
            if (row.me) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, trg::Col(Accent(t, 0.10f)));
            if (int(index) == scroll_row) {
                ImGui::TableSetColumnIndex(0);
                ImGui::SetScrollHereY(0.5f);
            }
            const Medal rank_medal = MedalOf(row.rank);
            float top = 0.0f;
            const auto center = [&](float height) { ImGui::SetCursorPosY(top + std::floor((inner - height) * 0.5f)); };
            const auto next = [&] {
                ImGui::TableNextColumn();
                top = ImGui::GetCursorPosY();
            };
            const auto text_line = [&] { center(ImGui::GetTextLineHeight()); };
            for (const Column column : columns) {
                if (column == Column::kTrophyGrades) {
                    const int values[4] = {row.platinum, row.gold, row.silver, row.bronze};
                    for (int i = 0; i < 4; ++i) {
                        next();
                        text_line();
                        RightAligned(std::to_string(values[i]), values[i] ? GradeColor(i + 1) : t.dim);
                    }
                    continue;
                }
                next();
                switch (column) {
                case Column::kRank:
                    if (rank_medal != Medal::kNone) {
                        center(medal);
                        DrawMedal(ImGui::GetCursorScreenPos(), medal, rank_medal, hooks_);
                        ImGui::Dummy(ImVec2(medal, medal));
                    } else {
                        text_line();
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (medal - ImGui::CalcTextSize("00").x) * 0.5f));
                        ImGui::TextColored(t.dim, "%d", row.rank);
                    }
                    break;
                case Column::kPlayer:
                case Column::kPartner: {
                    const std::string& name = column == Column::kPlayer ? row.name : row.partner;
                    if (row.me && column == Column::kPlayer) {
                        const float star = std::round(12.0f * s);
                        center(star);
                        const ImVec2 at = ImGui::GetCursorScreenPos();
                        Star(ImGui::GetWindowDrawList(), ImVec2(at.x + star * 0.5f, at.y + star * 0.5f), star * 0.5f, trg::Col(t.accent));
                        ImGui::Dummy(ImVec2(star, star));
                        ImGui::SameLine(0.0f, 4.0f * s);
                    }
                    ImGui::PushFont(row.me || rank_medal != Medal::kNone ? ui.fonts().semibold : nullptr, 0.0f);
                    text_line();
                    ImGui::TextColored(row.me ? t.accent : t.text, "%s", name.c_str());
                    ImGui::PopFont();
                    if (column == Column::kPlayer && row.friend_ && !row.me) {
                        ImGui::SameLine(0.0f, 6.0f * s);
                        ImGui::PushFont(nullptr, kHelpSize);
                        text_line();
                        ImGui::TextColored(t.dim, "%s", Tr("Friend"));
                        ImGui::PopFont();
                    }
                    break;
                }
                case Column::kMode:
                    text_line();
                    ImGui::TextColored(row.mode.empty() ? t.dim : t.text, "%s", row.mode.empty() ? "--" : Tr(ModeLabel(row.mode)));
                    break;
                case Column::kConfig:
                    text_line();
                    ImGui::TextColored(t.dim, "%s", Ellipsize(ConfigLabel(row.config), 40).c_str());
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ConfigLabel(row.config).c_str());
                    break;
                case Column::kRuns:
                    text_line();
                    RightAligned(CountText(row.runs), t.text);
                    break;
                case Column::kClears:
                    text_line();
                    RightAligned(CountText(row.clears), kGold);
                    break;
                case Column::kDeaths:
                    text_line();
                    RightAligned(row.deaths ? CountText(*row.deaths) : std::string("--"),
                                 row.deaths ? AccentTint(t, StatAccent::kDefeat) : t.dim);
                    break;
                case Column::kTime:
                    text_line();
                    RightAligned(FormatTime(row.value), rank_medal != Medal::kNone ? MedalColor(rank_medal) : t.accent);
                    break;
                case Column::kDate:
                    text_line();
                    RightAligned(FormatDate(row.at), t.dim);
                    break;
                case Column::kCompletion:
                    text_line();
                    RightAligned(row.completion ? FormatPercent(*row.completion) : std::string("--"), t.text);
                    break;
                case Column::kValue:
                    text_line();
                    if (BoardIsTrophies(board)) RightAligned(CountText(row.total), t.accent);
                    else RightAligned(board == Board::kDeepestRun || board == Board::kTimePlayed ? ValueText(board, row.value)
                                                                                                    : CountText(row.value),
                                      ColumnAccent(column, board) == StatAccent::kNone ? t.accent
                                                                                       : AccentTint(t, ColumnAccent(column, board)));
                    break;
                case Column::kTrophyGrades: break;
                }
            }
        }
        ImGui::EndTable();
    }
    PopTable();
    EndSideways(sideways);
    if (stale) ImGui::PopStyleVar();
}

void LeaderboardPage::DrawPager(trg::Ui& ui, Board board, const RankPage& page, int& current) {
    ui.Spacer(3);
    const trg::Theme& t = ui.theme();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(t.dim, "%s", TrValue(CountText(page.total) + " " + RankedNoun(board, page.total)).c_str());
    if (page.pages <= 1) return;
    const ImGuiStyle& style = ImGui::GetStyle();
    const std::string label = std::to_string(page.page + 1) + " / " + std::to_string(page.pages);
    const float arrow = ImGui::GetFrameHeight();
    const float width = arrow * 2.0f + ImGui::CalcTextSize(label.c_str()).x + style.ItemSpacing.x * 2.0f;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - width));
    ImGui::BeginDisabled(page.page <= 0);
    if (ImGui::ArrowButton("##previous", ImGuiDir_Left)) current = std::max(0, page.page - 1);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label.c_str());
    ImGui::SameLine();
    ImGui::BeginDisabled(page.page + 1 >= page.pages);
    if (ImGui::ArrowButton("##next", ImGuiDir_Right)) current = page.page + 1;
    ImGui::EndDisabled();
}

void LeaderboardPage::DrawTrophyList(trg::Ui& ui, const char* title, const std::vector<TrophyStat>& list, size_t count, const char* empty) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    Title(ui, title);
    if (list.empty()) {
        Dim(ui, Tr(empty));
        return;
    }
    const float small = std::round(16.0f * s);
    const float bar = std::round(7.0f * s);
    for (size_t i = 0; i < list.size() && i < count; ++i) {
        const TrophyStat& stat = list[i];
        const LocalTrophy* local = FindLocalTrophy(stat.trophy);
        const int grade = local ? local->grade : stat.grade;
        const bool hidden = local && local->hidden && !local->unlocked;
        ImGui::PushID(int(i));
        const float width = ImGui::GetContentRegionAvail().x;
        const float line = ImGui::GetTextLineHeight();
        const ImVec2 line_at = ImGui::GetCursorScreenPos();
        DrawGradeCup(ImVec2(line_at.x, line_at.y + std::floor((line - small) * 0.5f)), small, grade);
        ImGui::Dummy(ImVec2(small, line));
        ImGui::SameLine(0.0f, 4.0f * s);
        const std::string rate = stat.rate ? FormatPercent(*stat.rate) : std::string("--");
        const std::string players = TrValue(CountText(stat.players) + (stat.players == 1 ? " player" : " players"));
        const std::string right = width > 300.0f * s ? players + "  \xC2\xB7  " + rate : rate;
        const float right_w = ImGui::CalcTextSize(right.c_str()).x;
        const std::string name = hidden ? std::string(Tr("Hidden Trophy")) : TrophyName(stat.trophy);
        const float room = std::max(0.0f, width - small - 4.0f * s - right_w - 8.0f * s);
        ImGui::PushClipRect(ImGui::GetCursorScreenPos(), ImVec2(ImGui::GetCursorScreenPos().x + room, line_at.y + line), true);
        ImGui::TextUnformatted(Ellipsize(name, 40).c_str());
        ImGui::PopClipRect();
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorScreenPos(ImVec2(line_at.x + width - right_w, line_at.y));
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextColored(t.accent, "%s", right.c_str());
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(line_at.x, line_at.y + line + 5.0f * s));
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, GradeColor(grade));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, t.frame);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f * s);
        ImGui::ProgressBar(float(stat.rate.value_or(0.0)), ImVec2(width, bar), "");
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        ImGui::PopID();
        ui.Spacer(6);
    }
}

void LeaderboardPage::DrawTrophies(trg::Ui& ui, double now) {
    if (DrawTabGate(ui, access_)) return;
    if (!local_) {
        DrawLoading(ui, "Loading...");
        return;
    }
    const std::string np = NpCommId();
    if (np.empty()) {
        Title(ui, "The installed game's trophy list is needed");
        if (ImGui::Button(Tr("View Trophies")) && hooks_.open_trophies_page) hooks_.open_trophies_page();
        return;
    }
    net::Json body = net::Json::Object();
    body.set("np", np);
    const std::string key = "trophies|" + np;
    Want(key, "leaderboards.trophies", body);
    const AnswerCache::Entry* entry = cache_->Find(key);
    const std::optional<TrophyStats> stats = entry && entry->body ? ParseTrophyStats(*entry->body) : std::nullopt;
    DrawCards(ui, {{"Trophy Hunters", stats ? CountText(stats->hunters) : "--"},
                   {"Platinum Players", stats ? CountText(stats->platinum_players) : "--"},
                   {"Average Completion", stats && stats->average_completion ? FormatPercent(*stats->average_completion) : "--"}},
              3);
    DrawBoard(ui, kTrophyBoards, std::size(kTrophyBoards), trophies_, now);
    ui.Spacer(8);
    if (!stats) {
        DrawAnswerState(ui, key, entry, now);
        return;
    }
    Dim(ui, TrValue("Based on " + CountText(stats->participants) + (stats->participants == 1 ? " synced collection" : " synced collections") +
                    ". Unlock rate: collections holding the trophy / collections synced."));
    ui.Spacer(4);
    DrawTrophyList(ui, "Most Earned", stats->trophies, 10, "No trophy shared yet.");
    ui.Spacer(6);
    DrawTrophyList(ui, "Rarest", Rarest(*stats, 5), 5, "Not enough data yet.");
}

void LeaderboardPage::DrawBars(trg::Ui& ui, const char* title, const std::vector<std::pair<std::string, int64_t>>& rows,
                               const std::vector<std::string>& notes) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    Title(ui, title);
    int64_t top = 0;
    for (const auto& [_, n] : rows) top = std::max(top, n);
    if (rows.empty() || top <= 0) {
        Dim(ui, Tr("No data yet"));
        ui.Spacer(6);
        return;
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& [label, n] = rows[i];
        const float width = ImGui::GetContentRegionAvail().x;
        const std::string right = CountText(n) + (i < notes.size() && !notes[i].empty() ? "  \xC2\xB7  " + notes[i] : "");
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::TextUnformatted(label.c_str());
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorScreenPos(ImVec2(at.x + width - ImGui::CalcTextSize(right.c_str()).x, at.y));
        ImGui::TextColored(t.accent, "%s", right.c_str());
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, t.accent);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, t.frame);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f * s);
        ImGui::ProgressBar(float(double(n) / double(top)), ImVec2(width, std::round(6.0f * s)), "");
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        ui.Spacer(3);
    }
    ui.Spacer(6);
}

void LeaderboardPage::DrawCommunity(trg::Ui& ui, double now) {
    if (DrawTabGate(ui, access_)) return;
    Want("community", "leaderboards.community", net::Json::Object());
    const AnswerCache::Entry* entry = cache_->Find("community");
    const std::optional<Community> c = entry && entry->body ? ParseCommunity(*entry->body) : std::nullopt;
    if (!c) {
        DrawAnswerState(ui, "community", entry, now);
        return;
    }
    DrawAnswerState(ui, "community", entry, now);
    if (!c->has_pit) {
        Dim(ui, Tr("Pit statistics are not available right now."));
        return;
    }
    const auto rate = [](const std::optional<double>& v) { return v ? FormatPercent(*v) : std::string("--"); };
    using M = MetricIcon;
    DrawCards(ui, {{"Pit Runs", CountText(c->runs), M::kRuns},
                   {"Clears", CountText(c->clears), M::kClears, StatAccent::kClear},
                   {"Defeats", CountText(c->defeats), M::kDefeats, StatAccent::kDefeat},
                   {"Win Rate", rate(c->win_rate), M::kWinRate},
                   {"Unique Participants", CountText(c->participants), M::kParticipants},
                   {"Solo Runs", CountText(c->solo_runs), M::kSolo},
                   {"Local Co-op Runs", CountText(c->local_runs), M::kLocalCoop},
                   {"Online Co-op Runs", CountText(c->online_runs), M::kOnlineCoop},
                   {"Online Duos", CountText(c->duos), M::kDuos},
                   {"Rooms Cleared", CountText(c->rooms_cleared), M::kRooms},
                   {"Time Played", FormatDuration(c->play_ms), M::kTime},
                   {"Rooms Cleared Before Defeat", Optional(c->defeat_room), M::kDefeats, StatAccent::kNone,
                    "The most common number of combat rooms a defeated run had cleared."},
                   {"Total Deaths", Optional(c->deaths), M::kDeaths, StatAccent::kDefeat, "Each time a player died in The Pit; a co-op partner can revive. Counted from this version on: a dash means no run here observed deaths."}},
              4);
    Dim(ui, Tr("Pit Runs: every run that started. Clears: runs completed successfully. Defeats: runs that ended in defeat. "
               "Deaths: each time a player died. Win Rate: clears / (clears + defeats)."));
    Dim(ui, TrValue("Every run counts once, whoever played it. Left: " + CountText(c->quits) + ", Willful Retreat: " +
                    CountText(c->cash_outs) + ", interrupted: " + CountText(c->interrupted) + ", without an outcome: " +
                    CountText(c->unknown) + ". Enemies defeated are not counted by the game."));
    if (c->deaths) {
        Dim(ui, TrValue("Deaths: Kratos " + Optional(c->kratos_deaths) + ", Deimos " + Optional(c->deimos_deaths) + "; revives " +
                        Optional(c->revives) + ". From " + CountText(c->death_runs) +
                        " runs that observed them; earlier runs have no death data."));
    } else {
        Dim(ui, Tr("Historical death data unavailable: deaths are counted from this version on."));
    }
    ui.Spacer(6);
    std::vector<std::pair<std::string, int64_t>> depths;
    for (const auto& [room, runs] : c->depths) depths.emplace_back(TrValue(std::to_string(room) + " cleared"), runs);
    DrawBars(ui, "Rooms Cleared per Run", depths, {});
    std::vector<std::pair<std::string, int64_t>> death_rooms;
    for (const auto& [room, n] : c->death_rooms) death_rooms.emplace_back(TrValue("After " + std::to_string(room) + " cleared"), n);
    if (!death_rooms.empty()) DrawBars(ui, "Deaths by Rooms Cleared", death_rooms, {});
    std::vector<NamedRate> agonies = c->agonies;
    std::stable_sort(agonies.begin(), agonies.end(), [](const NamedRate& a, const NamedRate& b) { return a.count > b.count; });
    std::vector<std::pair<std::string, int64_t>> agony_rows;
    std::vector<std::string> agony_notes;
    for (const NamedRate& a : agonies) {
        agony_rows.emplace_back(Tr(AgonyLabel(a.id)), a.count);
        agony_notes.push_back(a.rate ? TrValue("cleared " + FormatPercent(*a.rate)) : std::string());
    }
    DrawBars(ui, "Most Popular Agonies", agony_rows, agony_notes);
    std::vector<std::pair<std::string, int64_t>> challenge_rows;
    std::vector<std::string> challenge_notes;
    for (const NamedRate& ch : c->challenges) {
        challenge_rows.emplace_back(Tr(ChallengeLabel(ch.id)), ch.count);
        challenge_notes.push_back(ch.rate ? TrValue("success " + FormatPercent(*ch.rate)) : std::string());
    }
    DrawBars(ui, "Challenge Attempts", challenge_rows, challenge_notes);
    Dim(ui, TrValue("Rates are shown from " + std::to_string(c->min_sample) + " concluded results."));
}

void LeaderboardPage::DrawLocalRuns(trg::Ui& ui) {
    const trg::Theme& t = ui.theme();
    Title(ui, "Recent Runs on This PC");
    if (!local_ || local_->records.runs.empty()) {
        Dim(ui, Tr("No Pit run recorded on this PC yet. Runs from before this version are not invented from the saved high score."));
        return;
    }
    const bool sideways = BeginSideways("##local_runs_wide", 560.0f);
    PushTable(t);
    if (ImGui::BeginTable("##local_runs", 7, kTableFlags)) {
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        for (const char* label : {"Date", "Mode", "Outcome", "Score", "Rooms", "Deaths", "Status"}) {
            ImGui::TableNextColumn();
            ImGui::TextColored(t.dim, "%s", Tr(label));
        }
        size_t shown = 0;
        for (const LocalRun& run : local_->records.runs) {
            if (++shown > 20) break;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(t.dim, "%s", FormatDate(run.started_ms).c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(run.mode.empty() ? "--" : Tr(ModeLabel(run.mode)));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(Tr(OutcomeLabel(run.outcome)));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(run.score ? CountText(*run.score).c_str() : "--");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(run.rooms ? (std::to_string(*run.rooms) + " / 21").c_str() : "--");
            ImGui::TableNextColumn();
            if (run.kratos_deaths) {
                const int total = *run.kratos_deaths + run.deimos_deaths.value_or(0);
                ImGui::TextColored(total ? AccentTint(t, StatAccent::kDefeat) : t.text, "%d%s", total, run.deaths_partial ? "+" : "");
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", TrValue("Kratos " + std::to_string(*run.kratos_deaths) + ", Deimos " +
                                                    std::to_string(run.deimos_deaths.value_or(0)) + ", revives " +
                                                    std::to_string(run.revives.value_or(0)) +
                                                    (run.deaths_partial ? ". The game closed during the run: at least this many." : "."))
                                                .c_str());
                }
            } else {
                ImGui::TextColored(t.dim, "--");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr("Historical death data unavailable"));
            }
            ImGui::TableNextColumn();
            ImGui::TextColored(run.eligible && run.delivery != "rejected" ? t.good_dot : t.warn_dot, "%s", Tr(DeliveryLabel(run, local_->records)));
            if (ImGui::IsItemHovered()) {
                std::string why;
                for (const std::string& reason : run.reasons) why += std::string(why.empty() ? "" : "\n") + Tr(ReasonLabel(reason));
                if (run.outcome == "interrupted") why += std::string(why.empty() ? "" : "\n") + Tr("The game closed during the run");
                if (!run.delivery_reason.empty()) why += std::string(why.empty() ? "" : "\n") + TrValue(run.delivery_reason);
                if (!run.time_flags.empty()) why += std::string(why.empty() ? "" : "\n") + Tr("Its time does not rank");
                if (!why.empty()) ImGui::SetTooltip("%s", why.c_str());
            }
        }
        ImGui::EndTable();
    }
    PopTable();
    EndSideways(sideways);
    Dim(ui, Tr("Every run on this PC is kept here, ranked or not. Only clean runs recorded with Online Play and participation on "
               "are published."));
}

static std::string DeathsNote(const LocalRecords& r) {
    std::string note;
    if (r.kratos_deaths) {
        note = "Kratos deaths " + Optional(r.kratos_deaths) + ", Deimos deaths " + Optional(r.deimos_deaths) + ", counted in " +
               CountText(r.deaths_runs) + " of " + CountText(r.played) + " runs";
        if (r.deaths_runs < r.played) note += "; older runs did not record deaths";
        note += ".";
    }
    if (r.deaths_partial_runs) {
        note += std::string(note.empty() ? "" : " ") + CountText(r.deaths_partial_runs) +
                (r.deaths_partial_runs == 1 ? " interrupted run has" : " interrupted runs have") + " an incomplete count, not included.";
    }
    return note;
}

void LeaderboardPage::DrawEligibilitySummary(trg::Ui& ui, const LocalRecords& r) {
    const trg::Theme& t = ui.theme();
    const struct {
        const char* label;
        std::string value;
        ImVec4 color;
        const char* tip;
    } rows[] = {
        {"Eligible Runs", CountText(r.eligible) + " / " + CountText(r.played), IntegrityColor(t, IntegrityTone::kClean),
         "Runs on this PC that qualified to rank. Not the same as accepted by the server."},
        {"Ineligible Runs", CountText(r.ineligible()), r.ineligible() > 0 ? IntegrityColor(t, IntegrityTone::kIneligible) : t.dim,
         "Runs on this PC that cannot rank; each run below says why."},
        {"Pending Submissions", Optional(r.PendingDelivery(account_)), t.text,
         "Eligible results waiting in the delivery queue. A dash means the queue could not be read for this account. Runs recorded without publication consent are never submitted."}};
    if (!ImGui::BeginTable("##eligibility", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_NoSavedSettings)) return;
    ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthFixed, 90.0f * ui.scale());
    for (const auto& row : rows) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextColored(t.text, "%s", Tr(row.label));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr(row.tip));
        ImGui::TableNextColumn();
        const float width = ImGui::CalcTextSize(row.value.c_str()).x;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
        ImGui::TextColored(row.color, "%s", row.value.c_str());
    }
    ImGui::EndTable();
    if (r.accepted || r.rejected || r.local_only) {
        Dim(ui, TrValue("Delivery: " + CountText(r.accepted) + " accepted, " + CountText(r.rejected) + " rejected, " + CountText(r.local_only) +
                        " local only (no publication consent)."));
    }
    ui.Spacer(6);
}

void LeaderboardPage::DrawMyRecords(trg::Ui& ui, double now) {
    const bool competitive = access_ == Access::kReady && participating_;
    std::optional<MyRecords> mine;
    const AnswerCache::Entry* entry = nullptr;
    std::string key;
    if (competitive) {
        net::Json body = net::Json::Object();
        const std::string np = NpCommId();
        if (!np.empty()) body.set("np", np);
        key = "me|" + np;
        Want(key, "leaderboards.me", body);
        entry = cache_->Find(key);
        if (entry && entry->body) mine = ParseMyRecords(*entry->body);
    }
    const LocalRecords* r = local_ ? &local_->records : nullptr;
    if (r) {
        const IntegrityInfo info = DescribeIntegrity(local_->pit_integrity, local_->pit_preexisting);
        DrawIntegrityBadge(ui, local_->pit_integrity, local_->pit_preexisting, false);
        Dim(ui, Tr(info.detail));
        ui.Spacer(6);
    }
    const auto local = [&](int64_t LocalRecords::*field) { return r ? CountText(r->*field) : std::string("--"); };
    const std::optional<int64_t> local_deaths =
        r && r->kratos_deaths ? std::optional<int64_t>(*r->kratos_deaths + r->deimos_deaths.value_or(0)) : std::nullopt;
    const auto rank = [&](const std::optional<int64_t> MyRecords::*field) {
        return mine && mine.value().*field ? "#" + CountText(*(mine.value().*field)) : std::string("--");
    };
    DrawCards(ui, {{"Total Runs", local(&LocalRecords::played), MetricIcon::kRuns, StatAccent::kNone, "Runs recorded on this PC."},
                   {"Clears", local(&LocalRecords::cleared), MetricIcon::kClears, StatAccent::kClear, "Runs completed on this PC."},
                   {"Defeats", local(&LocalRecords::defeated), MetricIcon::kDefeats, StatAccent::kDefeat, "Runs lost on this PC."},
                   {"Deaths", Optional(local_deaths), MetricIcon::kDeaths, StatAccent::kDefeat,
                    "Each time a player died in The Pit on this PC; a co-op partner can revive. A dash means no run here observed deaths."},
                   {"Personal Best", mine ? Optional(mine->best_score) : "--", MetricIcon::kTrophy, StatAccent::kNone,
                    "Best eligible score the server accepted."},
                   {"Deepest Run", mine && mine->best_depth ? std::to_string(*mine->best_depth) + " / 21" : "--", MetricIcon::kRooms,
                    StatAccent::kNone, "Deepest eligible result the server accepted."},
                   {"Global Rank", rank(&MyRecords::score_rank), MetricIcon::kGlobe, StatAccent::kNone, "Your global score ranking."},
                   {"Friends Rank", rank(&MyRecords::friends_score_rank), MetricIcon::kFriends, StatAccent::kNone, "Your friends score ranking."}},
              4);
    Dim(ui, Tr("Runs, Clears, Defeats and Deaths are recorded on this PC. Personal Best, Deepest Run and the ranks are verified by the server."));
    if (r && (local_deaths || r->deaths_partial_runs)) Dim(ui, TrValue(DeathsNote(*r)));
    if (r) DrawEligibilitySummary(ui, *r);
    if (!competitive) {
        Dim(ui, Tr("Turn on Online Play and Leaderboard Participation to see your competitive records."));
    } else if (!mine) {
        DrawAnswerState(ui, key, entry, now);
    } else {
        if (mine->best_score) Dim(ui, TrValue("Best score with: " + ConfigLabel(mine->score_config)));
        for (const ModeRecord& mode : mine->modes) {
            if (!mode.runs) continue;
            Dim(ui, TrValue(std::string(Tr(ModeLabel(mode.mode))) + ": " + CountText(mode.runs) + " runs, " + CountText(mode.clears) +
                            " clears, best score " + Optional(mode.best_score)));
        }
        for (const auto& [agony, level] : mine->agonies) Dim(ui, TrValue(std::string(Tr(AgonyLabel(agony))) + ": level " + std::to_string(level) + " cleared"));
        for (const auto& [challenge, n] : mine->challenges) Dim(ui, TrValue(std::string(Tr(ChallengeLabel(challenge))) + ": " + CountText(n) + " completed"));
        for (const MyRecords::Duo& duo : mine->duos) {
            Dim(ui, TrValue("With " + duo.partner + ": " + CountText(duo.runs) + " runs, best score " + Optional(duo.best_score)));
        }
        if (mine->has_trophies) {
            Dim(ui, TrValue("Clean trophy unlocks: " + CountText(mine->trophies_total) +
                            (mine->has_collection ? ", shared collection " + CountText(mine->collection_count) + " / " +
                                                        CountText(mine->collection_total)
                                                  : std::string())));
        }
        if (!mine->notes.empty()) {
            ui.Spacer(4);
            Title(ui, "Results Not Ranked");
            for (const Note& note : mine->notes) Dim(ui, TrValue(std::string(Tr(NoteLabel(note.id))) + ": " + CountText(note.count)));
        }
    }
    ui.Spacer(8);
    DrawLocalRuns(ui);
}

} // namespace sos
