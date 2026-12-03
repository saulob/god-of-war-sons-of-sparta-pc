#include "online_page.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <string_view>

#include "imgui.h"
#include "imgui_internal.h"
#include "leaderboard_page.h"
#include "localization/ui_text.h"
#include "online/connection_test.h"
#include "online_settings.h"
#include "page_margin.h"
#include "settings.h"

namespace sos {
namespace {

const char* kOnlineHelp =
    "Lets friends meet in The Pit over the internet. Players meet in the online service; the game itself runs directly "
    "between your PCs, or through the service's relay when they cannot reach each other.";
const char* kOfflineHelp = "The game runs offline: the launcher and the game make no online connections.";
const char* kParticipationHelp =
    "Off hides your Leaderboard records and publishes nothing new; Online play and the Pit work as before.";
const char* kRoomsHelp = "The Pit sessions are invitation-only; there are no public rooms.";
const char* kNameHelp = "What other players see: up to 16 letters, digits, - or _.";
const char* kFriendCodeHelp = "Share this code so another player can add you.";
const char* kTestHelp = "Checks that you can reach the online service and that other players can reach you. Takes a few "
                        "seconds.";
const char* kUnreachable = "Cannot reach the online service right now. Run the Connection test for details.";
const char* kLobbyHiddenHelp =
    "Enable this option to let other Sons of Sparta players see your Online name and send you a friend request.";
const char* kLobbyShownHelp = "Other Sons of Sparta players can see your Online name and send you a friend request.";
const char* kLobbyEmpty = "No players are currently visible in the Lobby.";
constexpr float kLobbyListMinHeight = 180.0f;

bool OnWindows() {
#if defined(_WIN32)
    return true;
#else
    return false;
#endif
}

ImVec4 StateColor(const trg::Theme& t, ConnectionState state) {
    switch (state) {
    case ConnectionState::kConnected: return t.good_dot;
    case ConnectionState::kLimited:
    case ConnectionState::kConnecting: return t.accent;
    case ConnectionState::kNotReady: return t.warn_dot;
    case ConnectionState::kOffline: break;
    }
    return t.dim;
}

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

void BeginCard(const ImVec4& background, const ImVec4& border, float border_width, ImGuiChildFlags flags = 0,
               float height = 0.0f) {
    const float s = ImGui::GetFontSize() / trg::layout::kTextBody;
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, border_width * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 10.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::BeginChild("##card", ImVec2(-FLT_MIN, height),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding |
                          (height > 0.0f ? ImGuiChildFlags_None : ImGuiChildFlags_AutoResizeY) | flags);
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

bool AcceptButton(trg::Ui& ui, const char* id) {
    const trg::Theme& t = ui.theme();
    ImGui::PushStyleColor(ImGuiCol_Button, t.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.accent_hot);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.accent);
    ImGui::PushStyleColor(ImGuiCol_Text, t.on_accent);
    const float mark = ImGui::GetFontSize() * 0.8f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::Button(id);
    const ImVec2 pad = ImGui::GetStyle().FramePadding;
    ImGui::RenderCheckMark(ImGui::GetWindowDrawList(), ImVec2(at.x + pad.x, at.y + pad.y + ImGui::GetFontSize() * 0.1f),
                           ImGui::GetColorU32(t.on_accent), mark);
    ImGui::PopStyleColor(4);
    return clicked;
}

void FriendRow(trg::Ui& ui, const OnlinePlayer& player, const std::string& local_build) {
    const FriendStatus status = FriendStatusOf(player, local_build);
    ui.RowLeft(player.name.c_str());
    ImGui::PushFont(nullptr, trg::layout::kTextHelp);
    std::string status_text = status.text;
    const std::string presence = FriendPresence(player);
    if (status_text.rfind(presence, 0) == 0) status_text.replace(0, presence.size(), Tr(presence));
    ImGui::TextColored(ui.theme().dim, "%s", status_text.c_str());
    if (status.incompatible) {
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(ui.theme().dim, " \xC2\xB7 ");
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(ui.theme().warn_dot, "%s", Tr("Incompatible"));
    }
    ImGui::PopFont();
    ui.RowControl();
}

}  // namespace

OnlinePage::OnlinePage(std::filesystem::path user_dir) : user_dir_(std::move(user_dir)), client_(user_dir_) {}
OnlinePage::~OnlinePage() = default;

void OnlinePage::Tick(LauncherSettings& settings, const std::string& build, double now) {
    build_ = build;
    PersistChoices(settings);
    const OnlineConfig config = EffectiveOnlineConfig(settings);
    const bool on = config.enabled;
    if (on != was_on_) {
        was_on_ = on;
        tab_ = OnlineTab::kSettings;
        std::printf("[DEBUG_SAULO] Online session opt-in=%d UDP port=%u\n", on, online::ConnectionTestPort(config.udp_port));
    }
    online_on_ = on;
    client_.Update(on, config, "sons-of-sparta-pc", build, now);
    RecordFinishedTest(settings);
    if (test_requested_) {
        test_requested_ = false;
        if (on && client_.TestConnection()) {
            tested_config_ = config;
            const bool cleared = ClearConnectionTest(settings);
            std::printf("[DEBUG_SAULO] Connection test invalidated: user requested another test%s\n",
                        cleared ? "" : " (could not write settings)");
            if (!cleared) {
                settings.Set(kConnectionTestPortKey, "0");
                settings.Set(kConnectionTestResultKey, "");
                settings.Set(kConnectionTestConfigKey, "");
            }
        }
    }
    const std::string text = settings.Get(kConnectionTestResultKey, "");
    if (text != last_test_text_) {
        last_test_text_ = text;
        if (online::DecodeConnectionFacts(text, last_test_, last_test_at_)) {
            std::printf("[DEBUG_SAULO] Connection test result loaded port=%u\n", last_test_.udp_port);
        }
    }
    const char* reason = ConnectionTestInvalidation(settings, config);
    has_last_test_ = !reason || (!text.empty() && last_test_.udp_port == 0);
    const std::string diagnostic = reason ? reason : on ? "reused" : "";
    if (diagnostic != last_test_diagnostic_) {
        last_test_diagnostic_ = diagnostic;
        if (!reason && on) {
            std::printf("[DEBUG_SAULO] Connection test result reused port=%u\n", last_test_.udp_port);
        } else if (reason && !text.empty()) {
            std::printf("[DEBUG_SAULO] Connection test result invalidated: %s\n", reason);
        }
    }
}

bool OnlinePage::TakePlayRequest(std::string* pending_join) {
    if (!play_requested_) return false;
    play_requested_ = false;
    if (pending_join) *pending_join = "online_join.ini";
    return true;
}

bool OnlinePage::PlayNeedsTest(const trg::SettingsStore& settings) const {
    const OnlineConfig config = EffectiveOnlineConfig(settings);
    return ConnectionTestNeeded(settings, config, test_requested_ || client_.state().testing);
}

ConnectionStatus OnlinePage::Status() const {
    return ConnectionStatusOf(online_on_, client_.state().link, has_last_test_ ? &last_test_ : nullptr,
                              client_.state().testing);
}

void OnlinePage::RecordFinishedTest(LauncherSettings& settings) {
    const OnlineClient::State& state = client_.state();
    if (state.tests_finished <= recorded_tests_) return;
    recorded_tests_ = state.tests_finished;
    if (!state.test || !tested_config_) return;
    const uint16_t port = state.test->facts.udp_port;
    const std::string result = online::EncodeConnectionFacts(state.test->facts, int64_t(std::time(nullptr)));
    if (RecordConnectionTest(settings, *tested_config_, port, result)) {
        std::printf("[DEBUG_SAULO] Connection test result saved port=%u\n", port);
    } else {
        std::printf("Connection test: could not save that it finished\n");
    }
    tested_config_.reset();
}

void OnlinePage::AcceptInvite(const SquadInvitation& invitation) {
    std::error_code ec;
    std::filesystem::create_directories(user_dir_, ec);
    std::ofstream out(user_dir_ / "online_join.ini", std::ios::binary | std::ios::trunc);
    out << PendingJoinText(invitation.session, invitation.invitation, int64_t(std::time(nullptr)));
    out.close();
    if (!out) {
        std::printf("Online: could not save the invitation for the game\n");
        return;
    }
    std::printf("Online: invitation accepted; starting the game\n");
    play_requested_ = true;
}

void OnlinePage::PersistChoices(LauncherSettings& settings) {
    std::string pending;
    for (const auto& [key, value] : settings.Unsaved({kOnlineEnabledKey, kLeaderboardParticipationKey, kLeaderboardsNoticeKey})) {
        pending += key + "=" + value + ";";
    }
    if (pending.empty()) {
        unsaved_choices_.clear();
        return;
    }
    if (pending == unsaved_choices_) return;
    if (PersistOnlineChoices(settings)) {
        unsaved_choices_.clear();
        std::printf("Online: saved %s\n", pending.c_str());
    } else {
        unsaved_choices_ = pending;
        std::printf("Online: could not save %s\n", pending.c_str());
    }
}

void OnlinePage::Draw(trg::Ui& ui) {
    const OnlinePlaySwitch online = ResolveOnlinePlay(ui.settings().GetBool(kOnlineEnabledKey, false));
    const OnlineClient::State& state = client_.state();
    const bool lobby_visible = ui.settings().GetBool(kOnlineLobbyVisibleKey, false);
    KeepClearOfScrollbar(std::floor(trg::layout::kContentPadding * ui.scale()));
    for (const OnlineSection section :
         OnlinePageSections(online.on, tab_, state.incoming.size(), lobby_visible, state.invitations.size())) {
        switch (section) {
        case OnlineSection::kOnlinePlay: DrawOnlinePlay(ui, online); break;
        case OnlineSection::kTabs: DrawTabs(ui, state.incoming.size() + state.invitations.size()); break;
        case OnlineSection::kInvitations: DrawInvitations(ui); break;
        case OnlineSection::kStatusLine: DrawStatusLine(ui); break;
        case OnlineSection::kFriendRequests: DrawFriendRequests(ui); break;
        case OnlineSection::kOnlineName:
            ui.InputText("Online name", kNameHelp, kOnlineNameKey, "Player");
            break;
        case OnlineSection::kFriendCode: DrawFriendCode(ui); break;
        case OnlineSection::kConnectionTest: DrawConnectionTest(ui); break;
        case OnlineSection::kFriends: DrawFriends(ui); break;
        case OnlineSection::kPublicRooms: DrawPublicRooms(ui); break;
        case OnlineSection::kLobbyVisibility: DrawLobbyVisibility(ui); break;
        case OnlineSection::kLobbyPlayers: DrawLobbyPlayers(ui); break;
        }
    }
    ui.EndRows();
}

void OnlinePage::DrawOnlinePlay(trg::Ui& ui, const OnlinePlaySwitch& online) {
    if (!online.locked) {
        ui.Toggle("Online play", online.on ? kOnlineHelp : kOfflineHelp, kOnlineEnabledKey, false);
    } else {
        ui.Info("Online play", online.on ? "On" : "Off");
    }
    if (!unsaved_choices_.empty()) {
        ImGui::TextColored(ui.theme().warn_dot, "%s", Tr("Could not save this choice; it applies until the launcher closes."));
    }
    if (!online.on) return;
    ui.Toggle("Leaderboard Participation", kParticipationHelp, kLeaderboardParticipationKey, true);
    const bool participating = ui.settings().GetBool(kLeaderboardParticipationKey, true);
    // The lobby learns a change at once; the next sign-in carries it too.
    if (sent_participation_ != participating && client_.state().link == OnlineLink::kUp && client_.state().leaderboards >= 1) {
        if (client_.Call("leaderboards.participation", participating ? "\"visible\":true" : "\"visible\":false")) {
            sent_participation_ = participating;
        }
    }
    if (participating && !LeaderboardsConfirmed(ui.settings())) {
        ui.EndRows();
        if (DrawLeaderboardsNotice(ui)) ui.settings().SetInt(kLeaderboardsNoticeKey, kLeaderboardsNoticeVersion);
    }
}

void OnlinePage::DrawTabs(trg::Ui& ui, size_t friend_requests) {
    ui.EndRows();
    ui.Spacer(4);
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const float left = ImGui::GetCursorScreenPos().x;
    const float width = ImGui::GetContentRegionAvail().x;
    float bottom = 0.0f;
    ImVec2 selected_min, selected_max;
    ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f * s, 7.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.frame_hot);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.frame_active);
    for (const OnlineTab tab : kOnlineTabs) {
        const bool selected = tab == tab_;
        std::string label = Tr(OnlineTabLabel(tab));
        if (tab == OnlineTab::kFriends && friend_requests > 0) label += " (" + std::to_string(friend_requests) + ")";
        if (tab != kOnlineTabs[0]) ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushID(static_cast<int>(tab));
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? t.accent : t.dim);
        if (ImGui::Button(label.c_str())) tab_ = tab;
        ImGui::PopStyleColor();
        ImGui::PopID();
        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        bottom = max.y;
        if (selected) {
            selected_min = min;
            selected_max = max;
        }
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float base = std::floor(bottom) - 1.0f;
    draw->AddRectFilled(ImVec2(left, base), ImVec2(left + width, base + 1.0f), trg::Col(t.border_row));
    const float thick = std::max(2.0f, std::round(2.0f * s));
    draw->AddRectFilled(ImVec2(selected_min.x, std::floor(bottom) - thick), ImVec2(selected_max.x, std::floor(bottom)),
                        trg::Col(t.accent));
    ui.Spacer(4);
}

void OnlinePage::DrawFriendRequests(trg::Ui& ui) {
    const std::vector<OnlinePlayer> incoming = client_.state().incoming;
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ui.Heading(FriendSectionTitle(Tr("Incoming requests"), incoming.size()).c_str());
    ui.Spacer(4);
    for (const OnlinePlayer& sender : incoming) {
        ImGui::PushID(("request" + sender.account).c_str());
        BeginCard(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f), ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.55f), 1.0f);
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(Tr("New friend request"));
        ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, t.dim);
        ImGui::TextUnformatted((sender.name + Tr(" wants to be your friend")).c_str());
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 2.0f * s));
        if (AcceptButton(ui, Tr("     Accept"))) client_.Accept(sender.account);
        ImGui::SameLine();
        if (ImGui::Button(Tr("Decline"))) client_.Decline(sender.account);
        EndCard();
        ImGui::PopID();
        ui.Spacer(4);
    }
}

void OnlinePage::DrawInvitations(trg::Ui& ui) {
    const std::vector<SquadInvitation> invitations = client_.state().invitations;
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ui.Spacer(4);
    for (const SquadInvitation& invitation : invitations) {
        ImGui::PushID(("invite" + invitation.invitation).c_str());
        BeginCard(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f), ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.55f), 1.0f);
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted((invitation.name + Tr(" invited you to The Pit")).c_str());
        ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, t.dim);
        ImGui::TextUnformatted(TrValue(SquadInvitationText(invitation, build_)).c_str());
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 2.0f * s));
        const bool can_accept = CanAcceptInvitation(invitation, build_);
        ImGui::BeginDisabled(!can_accept);
        if (AcceptButton(ui, Tr("     Accept and play"))) AcceptInvite(invitation);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(Tr("Decline"))) {
            client_.DeclineInvitation(invitation.invitation);
            std::error_code ec;
            std::filesystem::remove(user_dir_ / "online_join.ini", ec);
            play_requested_ = false;
        }
        EndCard();
        ImGui::PopID();
        ui.Spacer(4);
    }
}

void OnlinePage::DrawFriendCode(trg::Ui& ui) {
    const OnlineClient::State& state = client_.state();
    ui.RowEmphasized("Your friend code", kFriendCodeHelp);
    ImGui::AlignTextToFramePadding();
    if (state.friend_code.empty()) {
        ImGui::TextDisabled("%s", Tr(state.link == OnlineLink::kUnreachable ? "Not available right now" : "Connecting..."));
        return;
    }
    ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
    ImGui::TextUnformatted(state.friend_code.c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    if (ImGui::Button(Tr("Copy"), ImVec2(-FLT_MIN, 0))) {
        ImGui::SetClipboardText(state.friend_code.c_str());
        ui.SetStatus("Friend code copied.");
    }
}

bool OnlinePage::DrawRequiredTestRow(trg::Ui& ui, const ConnectionTestLook& look, const char* button, bool focus) {
    ui.RowLeft("Connection test", kTestHelp);
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextColored(ui.theme().accent, "%s", Tr(look.required_text));
    ImGui::PopFont();
    ui.RowControl();
    ImGui::PushID("Connection test");
    if (focus) ImGui::SetKeyboardFocusHere();
    const bool clicked = look.primary_button ? ui.AccentButton(button) : ImGui::Button(button, ImVec2(-FLT_MIN, 0));
    ImGui::PopID();
    return clicked;
}

void OnlinePage::DrawConnectionTest(trg::Ui& ui) {
    const bool testing = client_.state().testing;
    const ConnectionTestLook look = ConnectionTestLookOf(PlayNeedsTest(ui.settings()));
    const char* button = Tr(testing ? "Testing..." : "Run test");
    const bool point = look.panel && pointed_;
    pointed_ = false;
    bool run = false;
    if (look.panel) {
        const trg::Theme& t = ui.theme();
        ui.EndRows();
        if (point) {
            pointed_at_ = ImGui::GetTime();
            ImGui::SetScrollHereY(0.3f);
        }
        const float emphasis = ConnectionTestEmphasis(ImGui::GetTime() - pointed_at_);
        const ImVec4 background = Mix(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f),
                                      ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.96f), 0.06f + 0.12f * emphasis);
        const ImVec4 border = Mix(ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.85f),
                                  ImVec4(t.accent_hot.x, t.accent_hot.y, t.accent_hot.z, 1.0f), emphasis);
        ui.Spacer(4);
        ImGui::PushID("connection-test");
        BeginCard(background, border, 1.5f + 1.5f * emphasis, ImGuiChildFlags_NavFlattened);
        run = DrawRequiredTestRow(ui, look, button, point);
        ui.EndRows();
        if (testing) {
            if (const char* note = ConnectionTestRunningNote(OnWindows())) ui.Help(Tr(note));
        }
        EndCard();
        ImGui::PopID();
        ui.Spacer(4);
    } else {
        run = ui.ButtonRow("Connection test", kTestHelp, button);
    }
    if (run && !testing) test_requested_ = true;
    ui.EndRows();
    DrawStatusRows(ui, Status());
    ui.Spacer();
}

void OnlinePage::DrawStatusLine(trg::Ui& ui) {
    const ConnectionStatus status = Status();
    const trg::Theme& t = ui.theme();
    const float size = ImGui::GetFontSize();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + size * 0.3f, at.y + size * 0.55f), size * 0.3f,
                                                ImGui::GetColorU32(StateColor(t, status.state)));
    ImGui::Dummy(ImVec2(size * 0.6f, size));
    ImGui::SameLine();
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextColored(StateColor(t, status.state), "%s", Tr(ConnectionStateText(status.state)));
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(t.dim, "%s", TrValue(status.headline).c_str());
    ImGui::PopTextWrapPos();
    ui.Spacer(4);
}

void OnlinePage::DrawStatusRows(trg::Ui& ui, const ConnectionStatus& status) {
    using Mark = online::ConnectionReport::Mark;
    const trg::Theme& t = ui.theme();
    const std::string title = std::string(Tr("Connection status")) + ": " + Tr(ConnectionStateText(status.state));
    ui.Heading(title.c_str());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(StateColor(t, status.state), "%s", TrValue(status.headline).c_str());
    ImGui::PopTextWrapPos();
    if (status.tested) {
        ImGui::PushFont(nullptr, trg::layout::kTextHelp);
        ImGui::TextColored(t.dim, "%s", TrValue(TestedAgoText(int64_t(std::time(nullptr)) - last_test_at_)).c_str());
        ImGui::PopFont();
    }
    ui.Spacer(4);
    const float label_width = ImGui::CalcTextSize(Tr("Router")).x * 1.6f;
    const float status_width =
        std::max(ImGui::CalcTextSize(Tr("Connecting")).x, ImGui::CalcTextSize(Tr("Not tested")).x) +
        ImGui::GetStyle().ItemSpacing.x * 2.0f;
    for (const ConnectionStatusRow& row : status.rows) {
        const bool measured = std::string(row.status) != "Not tested";
        const ImVec4 color = !measured                ? t.dim
                             : row.mark == Mark::kOk   ? t.good_dot
                             : row.mark == Mark::kNote ? t.accent
                                                       : t.warn_dot;
        const float left = ImGui::GetCursorPosX();
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(Tr(row.label.c_str()));
        ImGui::PopFont();
        ImGui::SameLine(left + label_width);
        ImGui::TextColored(color, "%s", Tr(row.status));
        ImGui::SameLine(left + label_width + status_width);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(t.dim, "%s", TrValue(row.text).c_str());
        ImGui::PopTextWrapPos();
    }
}

void OnlinePage::DrawPublicRooms(trg::Ui& ui) {
    ui.Heading(Tr("Public rooms"));
    ui.Help(kRoomsHelp);
    ui.EndRows();
}

void OnlinePage::DrawFriends(trg::Ui& ui) {
    const OnlineClient::State state = client_.state();
    if (state.link == OnlineLink::kUnreachable) {
        ui.Help(kUnreachable);
    } else if (!state.notice.empty()) {
        ui.Help(TrValue(state.notice).c_str());
    }
    ui.Row("Add a friend", "Their friend code, for example ABCD-EFGH.");
    const char* send = Tr("Send request");
    const float send_width = ImGui::CalcTextSize(send).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - send_width - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##add_code", "XXXX-XXXX", add_code_, sizeof(add_code_), ImGuiInputTextFlags_CharsUppercase);
    ImGui::SameLine();
    if (ImGui::Button(send) && add_code_[0]) {
        client_.AddFriend(add_code_);
        add_code_[0] = 0;
    }
    if (!state.outgoing.empty()) {
        ui.EndRows();
        ui.Heading(FriendSectionTitle(Tr("Outgoing requests"), state.outgoing.size()).c_str());
    }
    for (const OnlinePlayer& r : state.outgoing) {
        ui.Row(r.name.c_str(), "Not a friend yet: your request is waiting for an answer.");
        ImGui::PushID(("out" + r.account).c_str());
        if (ImGui::Button(Tr("Cancel request"), ImVec2(-FLT_MIN, 0))) client_.Decline(r.account);
        ImGui::PopID();
    }
    ui.EndRows();
    ui.Heading(FriendSectionTitle(Tr("Friends"), state.friends.size()).c_str());
    for (const OnlinePlayer& f : state.friends) {
        FriendRow(ui, f, build_);
        ImGui::PushID(("f" + f.account).c_str());
        if (ImGui::Button(Tr("Remove"), ImVec2(-FLT_MIN, 0))) client_.Remove(f.account);
        ImGui::PopID();
    }
    if (state.fetched && state.friends.empty()) {
        ui.EndRows();
        ui.Help("No friends yet. Share your friend code, or add a friend's code above.");
        ui.Help(kFriendsOnlyByRequest);
    }
    ui.EndRows();
}

void OnlinePage::DrawLobbyVisibility(trg::Ui& ui) {
    const bool visible = ui.settings().GetBool(kOnlineLobbyVisibleKey, false);
    ui.Toggle("Show me in Lobby", visible ? kLobbyShownHelp : kLobbyHiddenHelp, kOnlineLobbyVisibleKey, false, "Off", "On");
    ui.EndRows();
}

void OnlinePage::DrawLobbyPlayer(trg::Ui& ui, const LobbyPlayer& player) {
    const LobbyAction action = LobbyActionOf(player.relation);
    ui.RowLeft(player.name.c_str());
    ImGui::PushFont(nullptr, trg::layout::kTextHelp);
    ImGui::TextColored(ui.theme().dim, "%s", Tr(LobbyVersionLabel(player)).c_str());
    ImGui::PopFont();
    ui.RowControl();
    ImGui::PushID(player.player.c_str());
    if (!action.enabled) {
        ImGui::BeginDisabled();
        ImGui::Button(Tr(action.text), ImVec2(-FLT_MIN, 0));
        ImGui::EndDisabled();
    } else if (action.decline) {
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float half = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
        if (ui.AccentButton(action.text, ImVec2(half, 0))) client_.RequestFromLobby(player.player);
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button(Tr("Decline"), ImVec2(half, 0))) client_.DeclineFromLobby(player.player);
    } else if (ImGui::Button(Tr(action.text), ImVec2(-FLT_MIN, 0))) {
        client_.RequestFromLobby(player.player);
    }
    ImGui::PopID();
}

void OnlinePage::DrawLobbyHeader(trg::Ui& ui, const OnlineClient::State& state) {
    const std::string title = std::string(Tr("Players in Lobby")) + " (" + std::to_string(state.lobby.size()) + ")";
    ui.Heading(title.c_str());
    const float title_height = ImGui::GetItemRectSize().y;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* idle = Tr("Refresh lobby");
    const char* busy = Tr("Refreshing...");
    const float button_width =
        std::max(ImGui::CalcTextSize(idle).x, ImGui::CalcTextSize(busy).x) + style.FramePadding.x * 2.0f;
    float left = right - button_width;
    ImGui::SameLine();
    const float line = ImGui::GetCursorPosY();
    if (state.lobby_fetched) {
        const double now = ImGui::GetTime();
        const int minutes = static_cast<int>((now - state.lobby_updated_at) / 60.0);
        if (minutes != updated_minutes_) {
            updated_minutes_ = minutes;
            updated_text_ = TrValue(LobbyUpdatedText(minutes));
        }
        ImGui::PushFont(nullptr, trg::layout::kTextHelp);
        const ImVec2 text = ImGui::CalcTextSize(updated_text_.c_str());
        left -= text.x + style.ItemSpacing.x;
        ImGui::SameLine(left);
        ImGui::SetCursorPosY(line + (title_height - text.y) * 0.5f);
        ImGui::TextColored(ui.theme().dim, "%s", updated_text_.c_str());
        ImGui::PopFont();
    }
    const bool refreshing = client_.LobbyRefreshing();
    ImGui::SameLine(right - button_width);
    ImGui::SetCursorPosY(line + (title_height - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::BeginDisabled(refreshing || state.link != OnlineLink::kUp);
    if (ImGui::Button((std::string(refreshing ? busy : idle) + "###refresh_lobby").c_str(), ImVec2(button_width, 0))) {
        client_.RefreshLobby(ImGui::GetTime());
        client_.RefreshRooms(ImGui::GetTime());
    }
    ImGui::EndDisabled();
}

void OnlinePage::DrawLobbyList(trg::Ui& ui, const OnlineClient::State& state) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ui.Spacer(4);
    const float height = std::max(ImGui::GetContentRegionAvail().y - 2.0f * s, kLobbyListMinHeight * s);
    ImGui::PushID("lobby-list");
    BeginCard(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f), t.border_panel, 1.0f, ImGuiChildFlags_NavFlattened, height);
    if (!state.lobby_fetched) {
        if (state.link != OnlineLink::kUnreachable && state.lobby_problem.empty()) ui.Help("Connecting...");
    } else if (state.lobby.empty()) {
        ui.Help(kLobbyEmpty);
    } else {
        for (const LobbyPlayer& player : state.lobby) DrawLobbyPlayer(ui, player);
        ui.EndRows();
        if (state.lobby_total > state.lobby.size()) {
            ui.Help(TrValue(std::to_string(state.lobby_total - state.lobby.size()) + " more players are not shown.").c_str());
        }
    }
    EndCard();
    ImGui::PopID();
}

void OnlinePage::DrawLobbyPlayers(trg::Ui& ui) {
    client_.WatchLobby(ImGui::GetTime());
    const OnlineClient::State state = client_.state();
    DrawLobbyHeader(ui, state);
    if (state.link == OnlineLink::kUnreachable) {
        ui.Help(kUnreachable);
    } else if (!state.lobby_problem.empty()) {
        ui.Help(state.lobby_problem.c_str());
    } else if (!state.notice.empty()) {
        ui.Help(TrValue(state.notice).c_str());
    }
    DrawLobbyList(ui, state);
}

}  // namespace sos
