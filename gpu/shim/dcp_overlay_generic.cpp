// SPDX-License-Identifier: GPL-2.0-or-later
// Sons of Sparta's overlay: the Cheats menu, the frame counter, the start-up and background shader-cache notes and
// short notices, drawn by the presenter into the swapchain image.
#include "dcp_overlay.h"
#include "../../launcher/localization/ui_text.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include "dcp_overlay_box.h"
#include "dcp_present.h"
#include "dcp_startup_overlay.h"
#include "dcp_settings.h"
#include "dcp_stream_codec.h"
#include "dcp_trophy_overlay.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_vulkan.h"
#include "runtime_cheats.h"
extern "C" void runtime_pad_suppress(uint32_t buttons, unsigned milliseconds);
#include "runtime_online.h"
#include "runtime_mods.h"
#include "online/online_service.h"
#include "sos_pad_kind.h"
#include "sos_pit_online.h"
#include "sos_accent.h"
#include "sos_cheat_menu.h"
#include "sos_keys.h"
#include "sos_online_menu.h"
#ifdef _WIN32
#include "dcp_renderer.h"
#include "imgui_impl_gles3.h"
#endif
#include "video_core/renderer_vulkan/vk_compat_device.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#ifdef __ANDROID__
#include "android_locale.h"
#endif

namespace DcpOverlay {

namespace {

std::mutex imgui_mutex;
std::atomic<bool> initialized{false};
std::atomic<bool> loading{false};
std::atomic<u32> loading_done{0}, loading_total{0};
std::atomic<u32> background_done{0}, background_total{0};
std::string notice_text;
std::atomic<std::chrono::steady_clock::rep> notice_until{0};

// The caller holds imgui_mutex.
void SetNotice(const std::string& text, std::chrono::seconds shown = std::chrono::seconds(2)) {
    notice_text = text;
    notice_until = (std::chrono::steady_clock::now() + shown).time_since_epoch().count();
}

float base_scale = 1.0f;
ImGuiStyle unscaled_style;
std::chrono::steady_clock::time_point last_present{}, last_game_frame{};
float frame_ms_avg = 0.0f;
float last_interval_ms = 0.0f;
std::atomic<u64> presented_frames{0};
// The Cheats menu: open, or closing and still holding the game's input until what the menu received is released.
std::atomic<bool> cheat_open{false};
sos::cheats::CloseGate menu_close;
std::bitset<ImGuiKey_NamedKey_COUNT> menu_pressed;
bool cheat_focused = false;
sos::cheats::MenuList cheat_list;
sos::cheats::PadNav cheat_pad;
sos::cheats::PadState pad_state;
namespace menu = sos::online_menu;

enum class OnlineDialog { None, Picker, Incoming, Joining, Session, Departure };

std::atomic<bool> online_open{false};
OnlineDialog online_dialog = OnlineDialog::None;
bool viewer_menu_requested;
bool online_focused = false;
bool online_key_close = false;
bool session_confirm_leave = false;
bool pad_in_use = false;
int online_revealed = -1;
menu::RowList online_rows;
std::string online_inviting;
std::string online_error;
std::string incoming_id;
int online_outcome_seen = 0;
menu::InviteTracker invite_tracker;
menu::DepartureNotice departure_notice;
SosOnlineDeparture departure_kind = SOS_ONLINE_DEPARTURE_NONE;
std::string departure_host;
std::string guest_ready_name;
std::atomic<std::chrono::steady_clock::rep> guest_ready_until{0};
menu::Rect content_region;
std::vector<sos::trophies::notice::Rect> frame_panels;
struct ModalLayout {
    float width = 0, widest = 0, available = 0;
    size_t hint_lines = 0;
    std::vector<menu::Rect> rows;
    menu::Rect close_hint;
} last_modal;
menu::Rect last_banner;
sos::cheats::CloseGate online_close;
sos::cheats::PadNav online_pad;
sos::cheats::PadState online_pad_state;
std::bitset<ImGuiKey_NamedKey_COUNT> online_pressed;
// The configured combination, per controller. The game never sees the pair (runtime_pad.c), so it works with no
// keyboard and no guide button, such as on a Steam Deck under Steam Input.
struct PadCombo {
    uint32_t held = 0;
    sos::menu::Chord chord{3};
};
std::map<SDL_JoystickID, PadCombo> pad_combos;
constexpr std::chrono::seconds kGuestReadyShown{8};

struct Panel {
    DcpOverlayBox::Box box;
    float size;
};

// The screen's safe area (cutout and rounded corners), in pixels of a view of safe_view's size.
std::mutex safe_mutex;
DcpOverlayBox::Insets safe_insets{};
ImVec2 safe_view{};

Panel PlacePanel(const char* text, int corner, const Panel* after = nullptr) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float size =
        ImGui::GetFontSize() * DcpSettings::Get().overlay_scale / 100.0f * DcpOverlayBox::kSizing.panel_scale;
    const ImVec2 text_size = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    DcpOverlayBox::Insets insets;
    {
        std::scoped_lock lock{safe_mutex};
        insets = DcpOverlayBox::ScaleInsets(safe_insets, safe_view.x, safe_view.y, viewport->Size.x, viewport->Size.y);
    }
    const DcpOverlayBox::Rect work = DcpOverlayBox::Inset(
        {viewport->WorkPos.x, viewport->WorkPos.y, viewport->WorkPos.x + viewport->WorkSize.x,
         viewport->WorkPos.y + viewport->WorkSize.y},
        insets, size * DcpOverlayBox::kSizing.corner_margin);
    return {after ? DcpOverlayBox::StackAfter(after->box, corner, text_size.x, text_size.y, size, work)
                  : DcpOverlayBox::Place(corner, text_size.x, text_size.y, size, work), size};
}

void DrawPanel(const Panel& panel, const char* text) {
    constexpr ImU32 panel_color = IM_COL32(20, 12, 10, 200);
    constexpr ImU32 border_color = IM_COL32(sos::kAccentRed, sos::kAccentGreen, sos::kAccentBlue, 255);
    constexpr ImU32 text_color = IM_COL32(255, 255, 255, 255);
    const DcpOverlayBox::Rect& r = panel.box.rect;
    frame_panels.push_back({r.x0, r.y0, r.x1, r.y1});
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), panel_color, panel.box.rounding);
    draw->AddRect(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), border_color, panel.box.rounding, 0,
                  DcpOverlayBox::kBorderThickness);
    draw->AddText(ImGui::GetFont(), panel.size, ImVec2(r.x0 + panel.box.pad_x, r.y0 + panel.box.pad_y), text_color,
                  text);
}

std::string FrameCounterText() {
    char text[64];
    std::snprintf(text, sizeof(text), "%.0f FPS  %.1f ms", frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f,
                  frame_ms_avg);
    return text;
}

bool NoticeShown() {
    return std::chrono::steady_clock::now().time_since_epoch().count() < notice_until.load();
}

void LoadingScreen() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x * 0.4f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.0f);
    ImGui::Begin("##loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    const u32 done = loading_done, total = loading_total;
    ImGui::SetWindowFontScale(1.6f);
    ImGui::TextUnformatted(sos::Tr(total ? "Loading shader cache..." : "Preparing graphics..."));
    ImGui::SetWindowFontScale(1.0f);
    if (total) {
        char count[64];
        std::snprintf(count, sizeof(count), "%u / %u (%u%%)", done, total, u32(u64(done) * 100 / total));
        ImGui::ProgressBar(float(done) / float(total), ImVec2(-1.0f, 0.0f), count);
    }
    ImGui::TextDisabled("%s", sos::Tr("The first start after an update takes longer."));
    ImGui::End();
}

void BackgroundLoading() {
    const u32 done = background_done, total = std::max(background_total.load(), 1u);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + pad, viewport->WorkPos.y + viewport->WorkSize.y - pad),
                            ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.35f);
    ImGui::Begin("##background_loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextDisabled(sos::Tr("Loading shader cache %u%%"), u32(u64(done) * 100 / total));
    ImGui::End();
}

ImVec4 Accent() {
    return ImVec4(sos::kAccentRed / 255.0f, sos::kAccentGreen / 255.0f, sos::kAccentBlue / 255.0f, 1.0f);
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_W: return ImGuiKey_W;
    case SDLK_S: return ImGuiKey_S;
    default: return ImGuiKey_None;
    }
}

uint32_t PadBitOf(u8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return sos::menu::kPadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return sos::menu::kPadDown;
    case SDL_GAMEPAD_BUTTON_SOUTH: return sos::menu::kPadActivate;
    case SDL_GAMEPAD_BUTTON_EAST: return sos::menu::kPadClose;
    default: return 0;
    }
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// The keys and buttons that went down while the menu was open, until they come up again.
void TrackMenuKeys() {
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; ++key) {
        const size_t index = size_t(key - ImGuiKey_NamedKey_BEGIN);
        if (ImGui::IsKeyPressed(ImGuiKey(key), false)) {
            menu_pressed.set(index);
        } else if (!ImGui::IsKeyDown(ImGuiKey(key))) {
            menu_pressed.reset(index);
        }
    }
}

struct RowText {
    const char* state;
    bool lit;
};

RowText CheatRowText(const sos::cheats::MenuRow& row) {
    using sos::cheats::RowKind;
    using sos::cheats::RowState;
    if (runtime_cheats_online_locked() && row.kind != RowKind::Heading) return {nullptr, false};
    switch (row.kind) {
    case RowKind::Heading: return {nullptr, false};
    case RowKind::Toggle: {
        const auto state = RowState(runtime_cheat_toggle_state(int(row.toggle)));
        return {sos::cheats::StateText(state, "On"), state == RowState::On};
    }
    case RowKind::Multiplier: {
        const auto state = RowState(runtime_cheat_multiplier_state(int(row.multiplier)));
        const char* value = sos::cheats::ChoiceLabel(row.multiplier, runtime_cheat_multiplier_value(int(row.multiplier)));
        return {sos::cheats::StateText(state, value), state == RowState::On};
    }
    case RowKind::Action: {
        if (const char* notice = runtime_cheat_action_notice(int(row.action))) {
            return {notice, true};
        }
        const auto state = RowState(runtime_cheat_action_state(int(row.action)));
        return {state == RowState::Unavailable ? sos::cheats::kUnavailable
                : state == RowState::Pending   ? sos::cheats::kBusy
                                               : "",
                false};
    }
    }
    return {nullptr, false};
}

// True when the row was clicked.
bool DrawCheatRow(const sos::cheats::MenuRow& row, int index, bool selected, float row_height, const ImVec4& accent,
                  const ImVec4& focus, const ImVec4& dim) {
    ImGui::PushID(index);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (row.kind == sos::cheats::RowKind::Heading) {
        ImGui::Dummy(ImVec2(0.0f, row_height));
        const ImVec2 min = ImGui::GetItemRectMin();
        draw->AddText(ImVec2(min.x, min.y + (row_height - ImGui::GetFontSize()) * 0.5f), ImGui::GetColorU32(accent), row.label);
        ImGui::PopID();
        return false;
    }
    const bool pressed = ImGui::Selectable("##row", false, ImGuiSelectableFlags_None, ImVec2(0.0f, row_height));
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    if (selected) {
        draw->AddRectFilled(min, max, ImGui::GetColorU32(focus), 3.0f);
    }
    const float pad = ImGui::GetFontSize() * 0.4f;
    const float y = min.y + (row_height - ImGui::GetFontSize()) * 0.5f;
    draw->AddText(ImVec2(min.x + pad, y), ImGui::GetColorU32(ImGuiCol_Text), row.label);
    const RowText text = CheatRowText(row);
    if (text.state != nullptr && *text.state != '\0') {
        draw->AddText(ImVec2(max.x - pad - ImGui::CalcTextSize(text.state).x, y), ImGui::GetColorU32(text.lit ? accent : dim),
                      text.state);
    }
    ImGui::PopID();
    return pressed;
}

void CloseCheatMenu() {
    cheat_open = false;
    menu_close = {};
    menu_pressed.reset();
    cheat_pad = {};
    cheat_focused = false;
    ImGui::GetIO().ClearInputKeys();
}

void OpenCheatMenu() {
    cheat_open = true;
    menu_close = {};
    menu_pressed.reset();
    cheat_pad = {};
    cheat_focused = false;
    cheat_list.Open();
}

void CheatKeyboardInput() {
    const auto pressed = [](ImGuiKey key, bool repeat) { return ImGui::IsKeyPressed(key, repeat); };
    if (pressed(ImGuiKey_UpArrow, true) || pressed(ImGuiKey_W, true)) {
        cheat_list.Step(-1);
    }
    if (pressed(ImGuiKey_DownArrow, true) || pressed(ImGuiKey_S, true)) {
        cheat_list.Step(1);
    }
    if (pressed(ImGuiKey_Enter, false) || pressed(ImGuiKey_KeypadEnter, false) || pressed(ImGuiKey_Space, false)) {
        sos::cheats::ActivateRow(sos::cheats::kMenuRows[size_t(cheat_list.selected)]);
    }
}

std::string KeyLabel(int scancode) {
    if (scancode == SDL_SCANCODE_RETURN) {
        return "Enter";
    }
    const char* name = SDL_GetScancodeName(static_cast<SDL_Scancode>(scancode));
    return name && *name ? name : "";
}

const SosPadChord& OnlineCombo() { return *sos_online_chord(DcpSettings::Get().online_chord); }

// The online menu's key, or the entry of the on-screen Game menu on a phone.
std::string OnlineMenuLabel() {
#ifdef __ANDROID__
    return sos::Tr("Game menu");
#else
    return KeyLabel(DcpSettings::Get().online_menu_key);
#endif
}

// "F9 or L3 + R3", as configured.
std::string OnlineShortcutText() {
    std::string text = OnlineMenuLabel();
    if (OnlineCombo().first >= 0) text += std::string(sos::Tr(" or ")) + OnlineCombo().label;
    return text;
}

// Empty once the host's challenge has started: until then the guest keeps seeing how to reach its own menu.
std::string GuestHintText() {
    char host[128] = {};
    if (!runtime_online_guest_awaiting_challenge(host, sizeof(host))) return {};
    char text[320];
    std::snprintf(text, sizeof(text), sos::Tr("%s's game. %s opens the online menu."), host, OnlineShortcutText().c_str());
    return text;
}

sos::cheats::Box FpsBox() {
    const DcpOverlayBox::Rect r = PlacePanel(FrameCounterText().c_str(), DcpSettings::Get().overlay_corner).box.rect;
    return {r.x0, r.y0, r.x1, r.y1};
}

void CheatMenu() {
    TrackMenuKeys();
    const sos::cheats::NavStep step = cheat_pad.Poll(pad_state.Take(), ImGui::GetTime());
    if (menu_close.requested()) {
        if (menu_close.Step(menu_pressed.any() || cheat_pad.Held() != 0, ImGui::GetTime())) {
            CloseCheatMenu();
        }
        return;
    }
    CheatKeyboardInput();
    sos::cheats::ApplyPadStep(step, cheat_list, menu_close);
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec4 accent = Accent();
    const ImVec4 dim(0.70f, 0.66f, 0.62f, 1.0f);
    const ImVec4 focus(accent.x, accent.y, accent.z, 0.40f);
    const float em = ImGui::GetFontSize();
    const float margin = em * 0.8f;
    const float row_height = em * 1.6f;
    const float width = em * 20.0f;
    const float right = io.DisplaySize.x - margin;
    const bool fps_shown = DcpSettings::Get().show_fps && frame_ms_avg > 0.0f;
    const float top = std::max(sos::cheats::MenuTop(margin, fps_shown, fps_shown ? FpsBox() : sos::cheats::Box{},
                                                    right - width, right, io.DisplaySize.y),
                               io.DisplaySize.y * DcpOverlayBox::kSizing.menu_top);
    ImGui::SetNextWindowPos(ImVec2(right, top), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, std::max(io.DisplaySize.y - top - margin, em)));
    if (!cheat_focused) {
        cheat_focused = true;
        ImGui::SetNextWindowFocus();
    }
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.05f, 0.04f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_Border, accent);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, focus);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, focus);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                                       ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("##sos_cheat_menu", nullptr, flags)) {
        ImGui::TextColored(accent, "%s", sos::cheats::kMenuTitle);
        ImGui::Separator();
        const ImGuiStyle& style = ImGui::GetStyle();
        const size_t count = sos::cheats::kMenuRows.size();
        const float body = count * row_height + (count - 1) * style.ItemSpacing.y;
        const float footer = 3.0f * (em + style.ItemSpacing.y) + 2.0f * style.WindowPadding.y;
        const float room = std::max(io.DisplaySize.y - top - margin - footer - em, row_height);
        ImGui::BeginChild("##cheat_rows", ImVec2(0.0f, std::min(body, room)), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav);
        const bool reveal = cheat_list.TakeReveal();
        int clicked = -1;
        for (size_t i = 0; i < count; ++i) {
            const bool selected = int(i) == cheat_list.selected;
            if (DrawCheatRow(sos::cheats::kMenuRows[i], int(i), selected, row_height, accent, focus, dim)) {
                clicked = int(i);
            }
            if (selected && reveal && !ImGui::IsItemVisible()) {
                ImGui::SetScrollHereY(0.5f);
            }
        }
        ImGui::EndChild();
        if (clicked >= 0) {
            cheat_list.Click(clicked);
            sos::cheats::ActivateRow(sos::cheats::kMenuRows[size_t(clicked)]);
        }
        ImGui::Separator();
        const std::string close_hint = sos::cheats::MenuCloseHint(KeyLabel(DcpSettings::Get().menu_key));
        ImGui::TextColored(dim, "%s", close_hint.c_str());
        ImGui::TextColored(dim, "%s", sos::cheats::kMenuNote);
    }
    ImGui::End();
    ImGui::PopStyleVar(1);
    ImGui::PopStyleColor(4);
}

void PressCheatMenuKey(bool repeat) {
    switch (sos::cheats::MenuKeyPress(repeat, runtime_cheats_online_locked() != 0, cheat_open, loading)) {
    case sos::cheats::MenuKeyAction::Open: OpenCheatMenu(); break;
    case sos::cheats::MenuKeyAction::Close: menu_close.Request(); break;
    case sos::cheats::MenuKeyAction::OnlineHint: SetNotice(sos::Tr(sos::cheats::kOnlineLockoutText)); break;
    case sos::cheats::MenuKeyAction::None: break;
    }
}


const char* InviteGlyph() {
    switch (sos_pad_kind_current()) {
    case SOS_PAD_XBOX: return "Y";
    case SOS_PAD_PLAYSTATION4:
    case SOS_PAD_PLAYSTATION5: return "Triangle";
    default: return "Y / Triangle";
    }
}

menu::Device CurrentDevice() {
    if (!pad_in_use) return menu::Device::Keyboard;
    const int kind = sos_pad_kind_current();
    return kind == SOS_PAD_PLAYSTATION4 || kind == SOS_PAD_PLAYSTATION5 ? menu::Device::PlayStation : menu::Device::Xbox;
}

std::string FriendLine(const sos::online::Friend& friend_entry) {
    std::string line = friend_entry.name.empty() ? friend_entry.player : friend_entry.name;
    const auto part = [&line](const std::string& text) {
        if (text.empty()) return;
        line += "  -  ";
        line += text;
    };
    if (!friend_entry.online) {
        part(sos::Tr("Offline"));
        return line;
    }
    switch (friend_entry.state) {
    case sos::online::FriendState::kHosting: part(sos::Tr("Hosting")); break;
    case sos::online::FriendState::kConnecting: part(sos::Tr("Connecting")); break;
    case sos::online::FriendState::kInGame: part(sos::Tr("In game")); break;
    default: part(sos::Tr("Online")); break;
    }
    part(friend_entry.platform);
    if (!friend_entry.version.empty()) part("v" + friend_entry.version);
    if (!friend_entry.compatible) part(sos::Tr("Incompatible"));
    return line;
}

bool FriendEligible(const sos::online::Friend& friend_entry) {
    return friend_entry.online && friend_entry.compatible && friend_entry.state == sos::online::FriendState::kOnline;
}

bool Invited(const sos::online::Snapshot& snapshot, const std::string& player) {
    for (const sos::online::SentInvite& sent : snapshot.invited) {
        if (sent.player == player) return true;
    }
    if (!snapshot.room) return false;
    for (const sos::online::Seat& seat : snapshot.room->seats) {
        if (seat.state != sos::online::SeatState::kEmpty && seat.player == player) return true;
    }
    return false;
}

std::string FriendName(const sos::online::Snapshot& snapshot, const std::string& player) {
    for (const sos::online::Friend& friend_entry : snapshot.friends) {
        if (friend_entry.player == player) return friend_entry.name;
    }
    return player;
}

const sos::online::Invite* FindInvite(const sos::online::Snapshot& snapshot, const std::string& id) {
    for (const sos::online::Invite& invite : snapshot.invites) {
        if (invite.id == id) return &invite;
    }
    return nullptr;
}

std::vector<sos::online::Friend> PickerFriends(const sos::online::Snapshot& snapshot) {
    std::vector<sos::online::Friend> friends = snapshot.friends;
    std::stable_sort(friends.begin(), friends.end(), [](const auto& a, const auto& b) {
        return FriendEligible(a) && !FriendEligible(b);
    });
    return friends;
}

bool FriendActionable(const sos::online::Snapshot& snapshot, const sos::online::Friend& friend_entry) {
    return FriendEligible(friend_entry) && online_inviting.empty() && !Invited(snapshot, friend_entry.player);
}

void BeginDialog(OnlineDialog dialog) {
    online_dialog = dialog;
    online_open = true;
    online_focused = false;
    online_key_close = false;
    online_error.clear();
    online_close = {};
    online_pad = {};
    online_pad_state = {};
    online_pressed.reset();
    online_rows = {};
    online_revealed = -1;
    runtime_pad_suppress(0x1000u | 0x2000u | 0x4000u, 250);
}

void CloseOnlinePopup() {
    viewer_menu_requested = false;
    session_confirm_leave = false;
    online_open = false;
    online_dialog = OnlineDialog::None;
    online_focused = false;
    online_key_close = false;
    online_inviting.clear();
    incoming_id.clear();
    online_error.clear();
    online_close = {};
    online_pad = {};
    online_pressed.reset();
    online_rows = {};
    runtime_pad_suppress(0x1000u | 0x2000u | 0x4000u, 250);
    ImGui::GetIO().ClearInputKeys();
}

bool OpenOnlinePopup() {
    if (cheat_open || online_open || !runtime_online_can_invite()) return false;
    BeginDialog(OnlineDialog::Picker);
    std::printf("[ONLINE] invite picker opened\n");
    return true;
}

float TitleShare() {
    static const float share = [] {
        const char* text = std::getenv("SOS_ONLINE_HINT_Y");
        const float percent = text ? float(std::atof(text)) : 0.0f;
        return percent >= 5.0f && percent <= 60.0f ? percent / 100.0f : menu::kChallengersTitleTop;
    }();
    return share;
}

menu::Rect WindowRect() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    return {viewport->WorkPos.x, viewport->WorkPos.y, viewport->WorkPos.x + viewport->WorkSize.x,
            viewport->WorkPos.y + viewport->WorkSize.y};
}

ImVec4 Dim() { return ImVec4(0.74f, 0.67f, 0.57f, 1.0f); }

void DrawBanner(const std::string& text) {
    const menu::Rect area = menu::ContentRect(WindowRect(), content_region);
    const float em = ImGui::GetFontSize();
    const ImVec2 size = ImGui::CalcTextSize(text.c_str());
    const menu::Box box = menu::HintAboveTitle(area, size.x, size.y, em, TitleShare());
    const menu::Rect& r = box.rect;
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), IM_COL32(18, 11, 8, 214), 4.0f);
    draw->AddRect(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), IM_COL32(sos::kAccentRed, sos::kAccentGreen, sos::kAccentBlue, 220),
                  4.0f, 0, 1.5f);
    draw->AddText(ImVec2(r.x0 + box.pad_x, r.y0 + box.pad_y), ImGui::GetColorU32(Accent()), text.c_str());
    last_banner = r;
    frame_panels.push_back({r.x0, r.y0, r.x1, r.y1});
}

struct ModalRow {
    std::string label, detail;
    bool enabled = true;
};

struct Modal {
    std::string title, subtitle, warning;
    std::vector<std::string> notes;
    std::vector<ModalRow> rows;
    std::vector<menu::Hint> hints;
    int close_hint = -1;
    bool corner = false;
};

// Draws one dialog with the shared row style and returns what the pointer did this frame.
menu::Frame DrawModal(const Modal& modal, int selected) {
    menu::Frame out;
    const menu::Rect area = menu::ContentRect(WindowRect(), content_region);
    const ImGuiIO& io = ImGui::GetIO();
    const float em = ImGui::GetFontSize();
    constexpr float kTitleScale = 1.15f;
    const float row_height = em * 1.7f;
    const float gap = em * 2.0f;
    const auto text_width = [](const std::string& text) { return ImGui::CalcTextSize(text.c_str()).x; };

    float widest = std::max({text_width(modal.title) * kTitleScale, text_width(modal.subtitle), text_width(modal.warning)});
    for (const std::string& note : modal.notes) widest = std::max(widest, text_width(note));
    for (const ModalRow& row : modal.rows) {
        widest = std::max(widest, text_width(row.label) + (row.detail.empty() ? 0.0f : gap + text_width(row.detail)));
    }
    for (const menu::Hint& hint : modal.hints) widest = std::max(widest, text_width(hint.Text()));
    const float width = menu::PanelWidth(widest, em, area.width());

    const ImVec2 anchor = modal.corner ? ImVec2(area.x1 - em * 1.2f, area.y1 - em * 1.2f)
                                       : ImVec2((area.x0 + area.x1) * 0.5f, (area.y0 + area.y1) * 0.5f);
    ImGui::SetNextWindowPos(anchor, ImGuiCond_Always, modal.corner ? ImVec2(1.0f, 1.0f) : ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, std::max(area.height() * 0.92f, em * 6.0f)));
    if (!online_focused) {
        online_focused = true;
        ImGui::SetNextWindowFocus();
    }
    const ImVec4 accent = Accent();
    const ImVec4 dim = Dim();
    const ImVec4 clear(0.0f, 0.0f, 0.0f, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.07f, 0.045f, 0.03f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, accent);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.94f, 0.90f, 0.82f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Header, clear);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, clear);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, clear);
    ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(accent.x, accent.y, accent.z, 0.35f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.0f, em * 0.8f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.5f, em * 0.3f));
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize;
    size_t hint_lines = 0;
    std::vector<menu::Rect> row_rects;
    menu::Rect close_rect;
    if (ImGui::Begin("##sos_online_modal", nullptr, flags)) {
        ImGui::SetWindowFontScale(kTitleScale);
        ImGui::TextColored(accent, "%s", modal.title.c_str());
        ImGui::SetWindowFontScale(1.0f);
        const auto body = [&](const std::string& text, const ImVec4& color) {
            if (text.empty()) return;
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextWrapped("%s", text.c_str());
            ImGui::PopStyleColor();
        };
        body(modal.subtitle, dim);
        for (const std::string& note : modal.notes) body(note, dim);
        body(modal.warning, ImVec4(0.90f, 0.55f, 0.35f, 1.0f));
        ImGui::Separator();

        const bool moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
        const float spacing = ImGui::GetStyle().ItemSpacing.y;
        const float rows_height = float(modal.rows.size()) * (row_height + spacing);
        const float room = std::max(area.height() * 0.5f, row_height * 2.0f);
        const bool scrolls = rows_height > room;
        if (scrolls) ImGui::BeginChild("##sos_online_rows", ImVec2(0.0f, room), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav);
        for (size_t i = 0; i < modal.rows.size(); ++i) {
            const ModalRow& row = modal.rows[i];
            const bool is_selected = int(i) == selected && row.enabled;
            ImGui::PushID(int(i));
            const bool clicked = ImGui::Selectable("##row", false, row.enabled ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled,
                                                   ImVec2(0.0f, row_height));
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            row_rects.push_back({min.x, min.y, max.x, max.y});
            if (row.enabled && ImGui::IsItemHovered() && moved) out.hover = int(i);
            if (clicked) out.click = int(i);
            if (is_selected && online_revealed != selected) {
                online_revealed = selected;
                if (scrolls && !ImGui::IsItemVisible()) ImGui::SetScrollHereY(0.5f);
            }
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const float y = min.y + (row_height - ImGui::GetFontSize()) * 0.5f;
            if (is_selected) {
                draw->AddRectFilled(min, max, ImGui::GetColorU32(ImVec4(accent.x, accent.y, accent.z, 0.38f)), 3.0f);
                draw->AddRectFilled(min, ImVec2(min.x + em * 0.18f, max.y), ImGui::GetColorU32(accent), 3.0f);
                draw->AddText(ImVec2(min.x + em * 0.45f, y), ImGui::GetColorU32(accent), ">");
            }
            const ImVec4 label_color = !row.enabled ? ImVec4(dim.x, dim.y, dim.z, 0.55f)
                                       : is_selected ? ImVec4(1.0f, 0.96f, 0.86f, 1.0f)
                                                     : ImVec4(0.94f, 0.90f, 0.82f, 1.0f);
            draw->AddText(ImVec2(min.x + em * 1.2f, y), ImGui::GetColorU32(label_color), row.label.c_str());
            if (!row.detail.empty()) {
                draw->AddText(ImVec2(max.x - em * 0.6f - text_width(row.detail), y), ImGui::GetColorU32(dim), row.detail.c_str());
            }
            draw->AddLine(ImVec2(min.x, max.y + spacing * 0.5f), ImVec2(max.x, max.y + spacing * 0.5f),
                          ImGui::GetColorU32(ImVec4(accent.x, accent.y, accent.z, 0.16f)));
            ImGui::PopID();
        }
        if (scrolls) ImGui::EndChild();

        ImGui::Separator();
        const float available = ImGui::GetContentRegionAvail().x;
        const auto lines = menu::WrapHints(modal.hints, available, gap, text_width);
        hint_lines = lines.size();
        for (const auto& line : lines) {
            const ImVec2 cursor = ImGui::GetCursorScreenPos();
            float x = cursor.x;
            for (const size_t index : line) {
                const std::string text = modal.hints[index].Text();
                const float w = text_width(text);
                const bool clickable = int(index) == modal.close_hint;
                if (clickable) close_rect = {x, cursor.y, x + w, cursor.y + em};
                const bool hovered = clickable && ImGui::IsMouseHoveringRect(ImVec2(x, cursor.y), ImVec2(x + w, cursor.y + em));
                ImGui::GetWindowDrawList()->AddText(ImVec2(x, cursor.y), ImGui::GetColorU32(hovered ? accent : dim), text.c_str());
                if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) out.close = true;
                x += w + gap;
            }
            ImGui::Dummy(ImVec2(available, em));
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(7);
    last_modal = {width, widest, area.width(), hint_lines, std::move(row_rects), close_rect};
    return out;
}

menu::Frame GatherInput() {
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; ++key) {
        const size_t index = size_t(key - ImGuiKey_NamedKey_BEGIN);
        if (ImGui::IsKeyPressed(ImGuiKey(key), false)) online_pressed.set(index);
        else if (!ImGui::IsKeyDown(ImGuiKey(key))) online_pressed.reset(index);
    }
    const sos::cheats::NavStep step = online_pad.Poll(online_pad_state.Take(), ImGui::GetTime());
    menu::Frame frame;
    frame.move = step.move;
    frame.activate = step.activate;
    frame.close = step.close || online_key_close;
    online_key_close = false;
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) || ImGui::IsKeyPressed(ImGuiKey_W, false)) frame.move = -1;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false) || ImGui::IsKeyPressed(ImGuiKey_S, false)) frame.move = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
        ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        frame.activate = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) frame.close = true;
    return frame;
}

void TryInvite(const sos::online::Snapshot& snapshot, const sos::online::Friend& friend_entry) {
    if (!FriendActionable(snapshot, friend_entry)) return;
    // Hosting streams the host's game; a build without a video encoder (the Android package) can only join.
    if (DcpStreamCodec::EncoderCandidates().empty()) {
        online_error = sos::Tr("This build cannot host: it has no video encoder. Join a friend's session instead.");
        return;
    }
    online_outcome_seen = snapshot.invite_outcome.generation;
    if (runtime_online_invite(friend_entry.player.c_str())) {
        online_inviting = friend_entry.player;
        online_error.clear();
    } else {
        online_error = sos::Tr("That friend cannot be invited right now.");
    }
}

std::string HostName(const sos::online::Snapshot& snapshot) {
    if (snapshot.room && !snapshot.room->seats.empty() && !snapshot.room->seats[0].name.empty()) {
        return snapshot.room->seats[0].name;
    }
    return snapshot.room && !snapshot.room->host_name.empty() ? snapshot.room->host_name : sos::Tr("the host");
}

Modal BuildModal(const sos::online::Snapshot& snapshot, const std::vector<sos::online::Friend>& friends) {
    const menu::Device device = CurrentDevice();
    Modal modal;
    switch (online_dialog) {
    case OnlineDialog::Picker: {
        modal.title = sos::Tr("INVITE FRIEND");
        modal.hints = menu::FooterHints(device, sos::Tr("Invite"), sos::Tr("Close"));
        modal.close_hint = 2;
        if (snapshot.connection != sos::online::Connection::kOnline) {
            modal.subtitle = snapshot.connection == sos::online::Connection::kChecking
                                 ? sos::Tr("Connecting to the online service...")
                                 : sos::Tr("The online service is unavailable.");
            break;
        }
        modal.subtitle = online_inviting.empty() ? sos::Tr("Select a friend to challenge The Pit together")
                                                 : sos::Tr("Waiting for ") + FriendName(snapshot, online_inviting) + "...";
        modal.warning = online_error;
        if (friends.empty()) {
            modal.notes.push_back(sos::Tr("No friends to invite. Add them on the launcher's Online page."));
        }
        for (const sos::online::Friend& entry : friends) {
            modal.rows.push_back({FriendLine(entry), "", FriendActionable(snapshot, entry)});
        }
        break;
    }
    case OnlineDialog::Incoming: {
        const sos::online::Invite* invite = FindInvite(snapshot, incoming_id);
        modal.title = sos::Tr("PIT INVITATION");
        modal.subtitle = sos::TrValue((invite ? invite->host_name : std::string()) + " invited you to The Pit");
        if (runtime_online_local_game_in_progress()) {
            modal.notes.push_back(sos::Tr("Accepting returns your game to the title screen."));
            modal.warning = sos::Tr("Unsaved progress will be lost.");
        }
        modal.rows = {{sos::Tr("Accept"), "", true}, {sos::Tr("Decline"), "", true}};
        modal.hints = menu::FooterHints(device, sos::Tr("Choose"), sos::Tr("Decline"));
        modal.close_hint = 2;
        break;
    }
    case OnlineDialog::Joining: {
        const bool connecting = runtime_online_guest_phase() == SOS_ONLINE_GUEST_CONNECTING;
        modal.title = sos::Tr("THE PIT");
        const bool leaving = runtime_online_guest_phase() == SOS_ONLINE_GUEST_LEAVING && runtime_online_local_game_in_progress();
        modal.subtitle = connecting ? sos::Tr("Connecting to the host's game...")
                         : leaving  ? sos::Tr("Returning to the title screen...")
                                    : sos::Tr("Joining The Pit...");
        if (snapshot.room && !snapshot.room->host_name.empty()) modal.notes.push_back(snapshot.room->host_name);
        modal.rows = {{sos::Tr("Cancel"), "", true}};
        modal.hints = {{menu::CloseName(device), sos::Tr("Cancel")}};
        modal.close_hint = 0;
        break;
    }
    case OnlineDialog::Session: {
        modal.title = sos::Tr("ONLINE SESSION");
        if (session_confirm_leave) {
            modal.subtitle = sos::TrValue("Disconnect from " + HostName(snapshot) + "'s game?");
            modal.rows = {{sos::Tr("Disconnect"), "", true}, {sos::Tr("Cancel"), "", true}};
            modal.hints = menu::FooterHints(device, sos::Tr("Choose"), sos::Tr("Cancel"));
        } else {
            modal.subtitle = sos::TrValue("Playing in " + HostName(snapshot) + "'s game");
            modal.rows = {{sos::Tr("Continue Playing"), "", true}, {sos::Tr("Disconnect"), "", true}};
            modal.hints = menu::FooterHints(device, sos::Tr("Choose"), sos::Tr("Back"));
        }
        modal.close_hint = 2;
        break;
    }
    case OnlineDialog::Departure: {
        const menu::DepartureKind kind = departure_kind == SOS_ONLINE_DEPARTURE_LEFT   ? menu::DepartureKind::Left
                                         : departure_kind == SOS_ONLINE_DEPARTURE_LOST ? menu::DepartureKind::Lost
                                                                                       : menu::DepartureKind::Ended;
        const menu::DepartureText text = menu::DepartureLines(kind, departure_host);
        modal.title = sos::Tr(text.title);
        modal.subtitle = sos::TrValue(text.line1);
        modal.notes.push_back(sos::Tr(text.line2));
        modal.rows = {{sos::Tr("OK"), "", true}};
        modal.hints = {{menu::ConfirmName(device), sos::Tr("OK")}};
        break;
    }
    case OnlineDialog::None: break;
    }
    return modal;
}

void AnswerInvite(const sos::online::Snapshot& snapshot, bool accept) {
    const sos::online::Invite* invite = FindInvite(snapshot, incoming_id);
    const std::string id = incoming_id;
    if (!invite || !invite_tracker.Answer(id)) {
        online_close.Request();
        return;
    }
    if (accept) {
        if (runtime_online_accept_invite(id.c_str())) {
            BeginDialog(OnlineDialog::Joining);
            return;
        }
    } else {
        runtime_online_decline_invite(id.c_str());
    }
    online_close.Request();
}

void Dispatch(const menu::Result& result, const sos::online::Snapshot& snapshot,
              const std::vector<sos::online::Friend>& friends) {
    if (result.command == menu::Command::None) return;
    const bool close = result.command == menu::Command::Close;
    switch (online_dialog) {
    case OnlineDialog::Picker:
        if (close) online_close.Request();
        else if (result.row >= 0 && result.row < int(friends.size())) TryInvite(snapshot, friends[size_t(result.row)]);
        break;
    case OnlineDialog::Incoming: AnswerInvite(snapshot, !close && result.row == 0); break;
    case OnlineDialog::Joining:
        runtime_online_leave_session();
        online_close.Request();
        break;
    case OnlineDialog::Session:
        if (!session_confirm_leave && !close && result.row == 1) {
            session_confirm_leave = true;
            online_rows = {};
            break;
        }
        if (session_confirm_leave && !close && result.row == 0) runtime_online_leave_session();
        online_close.Request();
        break;
    case OnlineDialog::Departure:
        runtime_online_acknowledge_departure(departure_notice.id());
        departure_notice.Acknowledge();
        online_close.Request();
        break;
    case OnlineDialog::None: break;
    }
}

void OnlinePopup(const sos::online::Snapshot& snapshot) {
    const menu::Frame keys = GatherInput();
    if (online_close.requested()) {
        if (online_close.Step(online_pressed.any() || online_pad.Held() != 0, ImGui::GetTime())) CloseOnlinePopup();
        return;
    }
    if (online_dialog == OnlineDialog::Picker && !online_inviting.empty()) {
        if (Invited(snapshot, online_inviting)) {
            CloseOnlinePopup();
            return;
        }
        if (snapshot.invite_outcome.generation != online_outcome_seen) {
            online_error = sos::TrValue(FriendName(snapshot, online_inviting) + " cannot be invited");
            online_inviting.clear();
        }
    }
    const std::vector<sos::online::Friend> friends =
        online_dialog == OnlineDialog::Picker ? PickerFriends(snapshot) : std::vector<sos::online::Friend>();
    const Modal modal = BuildModal(snapshot, friends);
    std::vector<bool> enabled;
    for (const ModalRow& row : modal.rows) enabled.push_back(row.enabled);
    online_rows.Set(std::move(enabled));
    menu::Result result = online_rows.Apply(keys);
    const menu::Frame pointer = DrawModal(modal, online_rows.selected());
    if (result.command == menu::Command::None) result = online_rows.Apply(pointer);
    Dispatch(result, snapshot, friends);
}

bool IncomingInviteVisible() {
    return runtime_online_has_invites() && !loading && !StartupOverlayVisible() && !cheat_open &&
           sos_pit_online_state() != SOS_PIT_PLAYING && !runtime_online_gameplay_active() && !runtime_online_viewing();
}

bool GuestReadyShown() {
    return std::chrono::steady_clock::now().time_since_epoch().count() < guest_ready_until.load();
}

bool DeparturePending() {
    unsigned id = 0;
    return runtime_online_departure(nullptr, 0, &id) != SOS_ONLINE_DEPARTURE_NONE && departure_notice.Unacknowledged(id);
}

bool JoiningPhase(SosOnlineGuestPhase phase) {
    return phase == SOS_ONLINE_GUEST_LEAVING || phase == SOS_ONLINE_GUEST_JOINING || phase == SOS_ONLINE_GUEST_CONNECTING;
}

void ValidateOnlineDialog(SosOnlineGuestPhase phase) {
    if (!online_open) return;
    const bool joining = JoiningPhase(phase);
    bool valid = true;
    switch (online_dialog) {
    case OnlineDialog::Picker: valid = phase == SOS_ONLINE_GUEST_NONE && sos_pit_online_state() == SOS_PIT_SELECTING; break;
    case OnlineDialog::Incoming:
        valid = phase == SOS_ONLINE_GUEST_NONE && FindInvite(runtime_online_overlay_snapshot(), incoming_id) != nullptr;
        break;
    case OnlineDialog::Joining: valid = joining; break;
    case OnlineDialog::Session:
        valid = phase == SOS_ONLINE_GUEST_VIEWING && viewer_menu_requested;
        break;
    case OnlineDialog::Departure: valid = phase == SOS_ONLINE_GUEST_NONE; break;
    case OnlineDialog::None: valid = false; break;
    }
    if (!valid || (joining && online_dialog != OnlineDialog::Joining)) CloseOnlinePopup();
}

void OpenWantedDialog(SosOnlineGuestPhase phase) {
    if (JoiningPhase(phase)) {
        BeginDialog(OnlineDialog::Joining);
        return;
    }
    // A guest sees the host's own menus in the stream; its online menu opens only when asked for.
    if (phase == SOS_ONLINE_GUEST_VIEWING) return;
    if (departure_notice.visible()) {
        BeginDialog(OnlineDialog::Departure);
        return;
    }
    if (!IncomingInviteVisible()) return;
    std::vector<std::string> ids;
    for (const sos::online::Invite& invite : runtime_online_overlay_snapshot().invites) ids.push_back(invite.id);
    incoming_id = invite_tracker.NextToPresent(ids);
    if (incoming_id.empty()) return;
    BeginDialog(OnlineDialog::Incoming);
    std::printf("[ONLINE] invite prompt opened\n");
}

void OnlineBanners() {
    std::string text;
    if (!online_open && GuestReadyShown() && sos_pit_online_state() == SOS_PIT_SELECTING) {
        text = sos::TrValue(guest_ready_name + " connected. Select Two Challengers to begin");
    } else if (!online_open && runtime_online_can_invite()) {
        text = menu::InviteHintText(InviteGlyph(), OnlineMenuLabel(), sos::Tr("Invite Friend"));
    }
    if (!text.empty() && (!online_open || online_dialog == OnlineDialog::Session)) DrawBanner(text);
}

void OnlineFrame() {
    const SosOnlineGuestPhase phase = runtime_online_guest_phase();
    char host[128] = {};
    unsigned id = 0;
    const SosOnlineDeparture kind = runtime_online_departure(host, sizeof(host), &id);
    if (kind != SOS_ONLINE_DEPARTURE_NONE && departure_notice.Unacknowledged(id)) {
        if (id != departure_notice.id()) {
            departure_kind = kind;
            departure_host = host;
        }
        departure_notice.Observe(id);
    }
    ValidateOnlineDialog(phase);
    if (!online_open && !loading && !StartupOverlayVisible() && !cheat_open) OpenWantedDialog(phase);
    if (online_open) OnlinePopup(runtime_online_overlay_snapshot());
    runtime_online_set_local_menu(online_open ? 1 : 0);
    OnlineBanners();
}

bool OnlineActive() {
    const SosOnlineGuestPhase phase = runtime_online_guest_phase();
    return online_open || runtime_online_can_invite() ||
           (phase != SOS_ONLINE_GUEST_NONE && phase != SOS_ONLINE_GUEST_VIEWING) || DeparturePending() ||
           IncomingInviteVisible() || GuestReadyShown() || runtime_online_guest_awaiting_challenge(nullptr, 0);
}

// The online menu key and combination, the controller's invite button and, for a guest, the guide button: opens the
// picker or the guest's menu, or closes the one that is open.
bool OnlineShortcutPressed() {
    if (cheat_open) return false;
    if (online_open) {
        if (online_dialog == OnlineDialog::Picker || online_dialog == OnlineDialog::Session) online_key_close = true;
        return true;
    }
    if (runtime_online_guest_phase() == SOS_ONLINE_GUEST_VIEWING) {
        viewer_menu_requested = true;
        BeginDialog(OnlineDialog::Session);
        return true;
    }
    return OpenOnlinePopup();
}

void CreateImGuiContext() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendPlatformName = "dcp";
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    ImGui::StyleColorsDark();
    unscaled_style = ImGui::GetStyle();
    ImFontConfig font_config;
    font_config.SizePixels = 18.0f;
    io.Fonts->AddFontDefault(&font_config);
}

sos::trophies::notice::Rect NotificationArea() {
    const menu::Rect area = menu::ContentRect(WindowRect(), content_region);
    return {area.x0, area.y0, area.x1, area.y1};
}

// The panels and windows the notification steps around.
std::vector<sos::trophies::notice::Rect> NotificationAvoid() {
    std::vector<sos::trophies::notice::Rect> rects = frame_panels;
    for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && !window->Hidden && !(window->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Tooltip))) {
            rects.push_back({window->Pos.x, window->Pos.y, window->Pos.x + window->Size.x, window->Pos.y + window->Size.y});
        }
    }
    return rects;
}

// ScaleAllSizes truncates, so applying it to an already scaled style erodes the sizes down to zero.
void ApplyScale(float scale) {
    ImGuiStyle style = unscaled_style;
    style.FontSizeBase = ImGui::GetStyle().FontSizeBase;
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    ImGui::GetStyle() = style;
    base_scale = scale;
}

bool BeginPresent() {
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    last_interval_ms = ms;
    DcpTrophyOverlay::Poll();
    runtime_cheats_frame();
    return Visible();
}

void BuildFrame(u32 width, u32 height, void (*new_frame)()) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(width), float(height));
    io.DeltaTime = last_interval_ms > 0.0f && last_interval_ms < 1000.0f ? last_interval_ms / 1000.0f : 1.0f / 60.0f;
    const float scale = std::max(float(height) / 1080.0f, 0.75f) * DcpOverlayBox::kSizing.ui_scale;
    if (std::abs(scale - base_scale) > 0.01f) ApplyScale(scale);
    DcpTrophyOverlay::PrepareTextures();
    frame_panels.clear();
    new_frame();
    ImGui::NewFrame();
    if (loading) {
        LoadingScreen();
    }
    if (DcpSettings::Get().show_fps && frame_ms_avg > 0.0f) {
        const std::string label = FrameCounterText();
        DrawPanel(PlacePanel(label.c_str(), DcpSettings::Get().overlay_corner), label.c_str());
    }
    const bool startup_visible = StartupOverlayVisible();
    Panel startup{};
    if (startup_visible) {
        const bool stack = sos_startup_overlay_stack_fps(DcpSettings::Get().show_fps && frame_ms_avg > 0.0f, DcpSettings::Get().overlay_corner);
        const Panel fps = stack ? PlacePanel(FrameCounterText().c_str(), 0) : Panel{};
        char label[64];
        std::snprintf(label, sizeof(label), "%s    ", sos::Tr(sos_startup_overlay_text(sos_startup_overlay_state())));
        startup = PlacePanel(label, 0, stack ? &fps : nullptr);
        DrawPanel(startup, label);
        DrawStartupActivity(startup.box, startup.size);
    }
    if (background_total && !loading) {
        BackgroundLoading();
    }
    const int notice_corner = DcpOverlayBox::NoticeCorner(DcpSettings::Get().overlay_corner);
    const Panel* above = startup_visible && notice_corner == 0 ? &startup : nullptr;
    Panel hint{};
    if (const std::string text = GuestHintText(); !text.empty()) {
        hint = PlacePanel(text.c_str(), notice_corner, above);
        DrawPanel(hint, text.c_str());
        above = &hint;
    }
    if (NoticeShown()) {
        DrawPanel(PlacePanel(notice_text.c_str(), notice_corner, above), notice_text.c_str());
    }
    OnlineFrame();
    if (cheat_open) {
        CheatMenu();
    }
    if (DcpTrophyOverlay::Visible()) {
        DcpTrophyOverlay::Draw(NotificationArea(), NotificationAvoid());
    }
    ImGui::Render();
}

} // namespace

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    CreateImGuiContext();
    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.EffectiveApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(*static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));
    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.EffectiveApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    info.DescriptorPoolSize = 16;
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    // ImGui creates its pipeline outside the dispatcher, so the render pass fallback hands it the pass.
    const Vulkan::Compat::Runtime* compat = Vulkan::Compat::Active();
    const vk::RenderPass render_pass =
        compat ? compat->CompatibleRenderPass(std::span{&format, 1}, vk::Format::eUndefined) : vk::RenderPass{};
    info.UseDynamicRendering = !render_pass;
    if (render_pass) {
        info.PipelineInfoMain.RenderPass = render_pass;
    } else {
        info.PipelineInfoMain.PipelineRenderingCreateInfo = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
            .colorAttachmentCount = 1,
            .pColorAttachmentFormats = &color_format,
        };
    }
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
}

void InitOpenGL() {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    CreateImGuiContext();
#ifdef _WIN32
    const bool started = DcpRenderer::Active() == DcpRenderer::Backend::Direct3D11
                             ? InitImGuiGles3()
                             : ImGui_ImplOpenGL3_Init("#version 330 core");
#else
    const bool started = ImGui_ImplOpenGL3_Init("#version 330 core");
#endif
    if (!started) {
        std::printf("Overlay: ImGui OpenGL backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
}

// The Cheats menu key opens and closes the menu. While it is open it takes the keyboard, mouse and controller events;
// the window mode key and every other window shortcut still reach the window.
bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) {
        return false;
    }
    ImGuiIO& io = ImGui::GetIO();
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        if (event.key.scancode == DcpSettings::Get().menu_key) {
            if (down) {
                PressCheatMenuKey(event.key.repeat);
            }
            return true;
        }
        if (down) pad_in_use = false;
        if (event.key.scancode == DcpSettings::Get().online_menu_key && down && !event.key.repeat && OnlineShortcutPressed())
            return true;
        if (online_open && event.key.scancode == DcpSettings::Get().window_mode_key) return false;
        if (online_open) {
            if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) io.AddKeyEvent(key, down);
            return true;
        }
        if (!cheat_open || event.key.scancode == DcpSettings::Get().window_mode_key) {
            return false;
        }
        if (event.key.key == SDLK_ESCAPE && down && !event.key.repeat) {
            menu_close.Request();
        }
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (down) pad_in_use = true;
        if (const SosPadChord& combo = OnlineCombo();
            event.gbutton.button == combo.first || event.gbutton.button == combo.second) {
            PadCombo& state = pad_combos[event.gbutton.which];
            const uint32_t bit = event.gbutton.button == combo.first ? 1u : 2u;
            state.held = down ? (state.held | bit) : (state.held & ~bit);
            if (state.chord.Poll(state.held) && OnlineShortcutPressed()) return true;
        }
        if (event.gbutton.button == SDL_GAMEPAD_BUTTON_NORTH && down && !online_open && OpenOnlinePopup()) {
            return true;
        }
        // The guide button is no game button, so a guest's own menu never takes one from player 2.
        if (event.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE && runtime_online_viewing()) {
            if (down) OnlineShortcutPressed();
            return true;
        }
        if (const uint32_t bit = PadBitOf(event.gbutton.button)) {
            if (cheat_open) pad_state.Button(event.gbutton.which, bit, down);
            if (online_open) online_pad_state.Button(event.gbutton.which, bit, down);
        }
        return cheat_open || online_open;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            if (cheat_open) pad_state.StickY(event.gaxis.which, event.gaxis.value);
            if (online_open) online_pad_state.StickY(event.gaxis.which, event.gaxis.value);
        }
        return cheat_open || online_open;
    case SDL_EVENT_GAMEPAD_REMOVED:
        pad_state.Remove(event.gdevice.which);
        online_pad_state.Remove(event.gdevice.which);
        pad_combos.erase(event.gdevice.which);
        return false;
    case SDL_EVENT_MOUSE_MOTION: {
        if (!cheat_open && !online_open) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (!cheat_open && !online_open) {
            return false;
        }
        if (event.button.button == SDL_BUTTON_LEFT) {
            io.AddMouseButtonEvent(0, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        if (!cheat_open && !online_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    case SDL_EVENT_TEXT_INPUT: return cheat_open || online_open;
    default: return false;
    }
}

void SetLoading(bool active, u32 done, u32 total) {
    loading_done = done;
    loading_total = total;
    loading = active;
}

void SetBackgroundLoading(u32 done, u32 total) {
    background_done = done;
    background_total = total;
}

void ShowNotice(const std::string& text) {
    std::scoped_lock lock{imgui_mutex};
    SetNotice(text);
}

bool Visible() {
    return initialized && (loading || background_total || cheat_open || OnlineActive() || DcpSettings::Get().show_fps ||
                           NoticeShown() || StartupOverlayVisible() || DcpTrophyOverlay::Visible());
}

void LogPresent() {
    DcpTrophyOverlay::Poll();
    runtime_online_pump();
    char online_notice[192];
    if (runtime_online_take_notice(online_notice, sizeof(online_notice))) {
        std::scoped_lock lock{imgui_mutex};
        SetNotice(sos::TrValue(online_notice), std::chrono::seconds(3));
    }
    if (runtime_mods_take_notice(online_notice, sizeof(online_notice))) {
        std::scoped_lock lock{imgui_mutex};
        SetNotice(online_notice, std::chrono::seconds(8));
    }
    char guest_name[96];
    if (runtime_online_take_guest_ready(guest_name, sizeof(guest_name))) {
        std::scoped_lock lock{imgui_mutex};
        guest_ready_name = guest_name;
        guest_ready_until = (std::chrono::steady_clock::now() + kGuestReadyShown).time_since_epoch().count();
    }
    presented_frames.fetch_add(1, std::memory_order_relaxed);
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_game_frame).count();
    last_game_frame = now;
    if (ms > 0.0f && ms < 1000.0f) {
        frame_ms_avg = frame_ms_avg == 0.0f ? ms : frame_ms_avg * 0.95f + ms * 0.05f;
    }
}
u64 PresentedFrames() { return presented_frames.load(std::memory_order_relaxed); }

// imgui_mutex held, after ImGui::Render: turns the display-oriented draw data into the pre-rotated image's space.
static void OrientDrawData(ImDrawData* data, vk::Extent2D extent, vk::Extent2D display, u32 pre_transform) {
    if (pre_transform == DcpPresent::kTransformIdentity || !DcpPresent::IsPlainRotation(pre_transform)) {
        return;
    }
    const DcpPresent::Size size{display.width, display.height};
    const auto orient = [&](float x, float y) { return DcpPresent::OrientPoint({x, y}, size, pre_transform); };
    for (ImDrawList* list : data->CmdLists) {
        for (ImDrawVert& vertex : list->VtxBuffer) {
            const DcpPresent::PointF p = orient(vertex.pos.x, vertex.pos.y);
            vertex.pos = ImVec2(p.x, p.y);
        }
        for (ImDrawCmd& cmd : list->CmdBuffer) {
            const DcpPresent::PointF a = orient(cmd.ClipRect.x, cmd.ClipRect.y);
            const DcpPresent::PointF b = orient(cmd.ClipRect.z, cmd.ClipRect.w);
            cmd.ClipRect = ImVec4(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
        }
    }
    data->DisplayPos = ImVec2(0.0f, 0.0f);
    data->DisplaySize = ImVec2(float(extent.width), float(extent.height));
}

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent, vk::Extent2D display,
            u32 pre_transform) {
    if (!BeginPresent()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    BuildFrame(display.width, display.height, ImGui_ImplVulkan_NewFrame);
    OrientDrawData(ImGui::GetDrawData(), extent, display, pre_transform);
    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
}

void RenderOpenGL(u32 width, u32 height) {
    if (!BeginPresent()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
#ifdef _WIN32
    if (DcpRenderer::Active() == DcpRenderer::Backend::Direct3D11) {
        BuildFrame(width, height, ImGuiGles3NewFrame);
        ImGuiGles3RenderDrawData(ImGui::GetDrawData());
        return;
    }
#endif
    BuildFrame(width, height, ImGui_ImplOpenGL3_NewFrame);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

void SetDisplayScale(float) {}
void ApplyUiLanguage(const std::string& saved) {
    std::string language, country;
#ifdef __ANDROID__
    SosSystemLocale(language, country);
#else
    int count = 0;
    SDL_Locale** locales = SDL_GetPreferredLocales(&count);
    if (locales && count > 0) {
        language = locales[0]->language ? locales[0]->language : "";
        country = locales[0]->country ? locales[0]->country : "";
    }
    SDL_free(locales);
#endif
    sos::SetUiLanguage(saved, language, country);
    std::printf("Port language: %s (%s, system %s-%s)\n", sos::UiPortuguese() ? "pt-BR" : "en",
                saved.empty() ? sos::kUiLanguageDefault : saved.c_str(), language.c_str(), country.c_str());
}
void SetSafeArea(float left, float top, float right, float bottom, float view_width, float view_height) {
    std::scoped_lock lock{safe_mutex};
    safe_insets = {std::max(left, 0.0f), std::max(top, 0.0f), std::max(right, 0.0f), std::max(bottom, 0.0f)};
    safe_view = ImVec2(view_width, view_height);
}
bool CapturesInput() { return cheat_open || online_open; }

void SetContentRegion(float x0, float y0, float x1, float y1) {
    content_region = {x0, y0, x1, y1};
}
void SetChoiceInput(uint32_t (*)()) {}
void PollChoiceInput() {}
void SetTextEntry(bool, const std::string&, const std::string&) {}
void BeginChoice(const std::string&, const std::vector<std::string>&, std::vector<DcpPng::Image>, int) {}
int PollChoice() { return -2; }

} // namespace DcpOverlay
