#include "../gpu/shim/dcp_overlay_generic.cpp"
#include "../gpu/shim/dcp_trophy_overlay.cpp"

#include <deque>
#include <thread>

#include <cstring>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE
std::mutex Vulkan::Scheduler::submit_mutex;

#ifndef SOS_OVERLAY_REAL_VULKAN
bool ImGui_ImplVulkan_LoadFunctions(uint32_t, PFN_vkVoidFunction (*)(const char*, void*), void*) { std::abort(); }
bool ImGui_ImplVulkan_Init(ImGui_ImplVulkan_InitInfo*) { std::abort(); }
void ImGui_ImplVulkan_NewFrame() { std::abort(); }
void ImGui_ImplVulkan_RenderDrawData(ImDrawData*, VkCommandBuffer, VkPipeline) { std::abort(); }
#endif
bool ImGui_ImplOpenGL3_Init(const char*) { std::abort(); }
void ImGui_ImplOpenGL3_NewFrame() { std::abort(); }
void ImGui_ImplOpenGL3_RenderDrawData(ImDrawData*) { std::abort(); }
bool InitImGuiGles3() { std::abort(); }
void ImGuiGles3NewFrame() { std::abort(); }
void ImGuiGles3RenderDrawData(ImDrawData*) { std::abort(); }

namespace {
SosPitOnlineState pit_state = SOS_PIT_INACTIVE;
sos::online::Snapshot service_snapshot;
std::string pending_notice;
std::string pending_mod_notice;
std::string invited_friend, accepted_invitation;
std::vector<std::string> declined_invitations, accepted_invitations;
int pad_kind = SOS_PAD_XBOX;
int checks, failures, invite_presses;
int invite_result = 1;
int left_sessions;
bool seat_occupied;
bool decline_removes_invite = true;
bool host_waiting;
bool local_game_in_progress;
bool challenge_started;
int local_menu_open;
std::string ready_name;
SosOnlineDeparture departure_kind_stub = SOS_ONLINE_DEPARTURE_NONE;
std::string departure_host_stub;
unsigned departure_id_stub;
std::vector<unsigned> acknowledged;
SosOnlineGuestPhase guest_phase = SOS_ONLINE_GUEST_NONE;

void Check(bool ok, const char* description) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("[fail] %s\n", description);
    }
}

SDL_Event Key(SDL_Scancode code, SDL_Keycode key, bool down = true, bool repeat = false) {
    SDL_Event event{};
    event.key.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = code;
    event.key.key = key;
    event.key.repeat = repeat;
    return event;
}

SDL_Event Pad(uint8_t button, bool down = true) {
    SDL_Event event{};
    event.gbutton.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
    event.gbutton.button = button;
    return event;
}

SDL_Event MouseMove(float x, float y) {
    SDL_Event event{};
    event.motion.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.x = x;
    event.motion.y = y;
    return event;
}

SDL_Event MouseButton(bool down) {
    SDL_Event event{};
    event.button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.button = SDL_BUTTON_LEFT;
    return event;
}
} // namespace

namespace DcpSettings {
Values& Get() {
    static Values values;
    return values;
}
std::string UserFolder() { return {}; }
} // namespace DcpSettings

namespace {
std::vector<std::string> host_encoders = {"libx264"};
} // namespace

namespace DcpStreamCodec {
std::vector<std::string> EncoderCandidates() { return host_encoders; }
} // namespace DcpStreamCodec

namespace {
std::deque<TrophyRuntimeNotice> raw_notices;
int chimes;
float last_gain = -1.0f;
void CountChime(float gain) {
    ++chimes;
    last_gain = gain;
}
} // namespace

extern "C" int trophy_runtime_take_notice(TrophyRuntimeNotice* out) {
    if (raw_notices.empty()) return 0;
    *out = raw_notices.front();
    raw_notices.pop_front();
    return 1;
}

extern "C" {
void sos_startup_milestone(const char*, ...) {}
void sos_startup_event(const char*, ...) {}
SosPitOnlineState sos_pit_online_state() { return pit_state; }
int sos_pad_kind_current() { return pad_kind; }
int runtime_online_can_invite() { return pit_state == SOS_PIT_SELECTING && !seat_occupied; }
int runtime_online_gameplay_active() { return pit_state == SOS_PIT_PLAYING; }
int runtime_online_viewing() { return guest_phase == SOS_ONLINE_GUEST_VIEWING; }
void runtime_online_set_local_menu(int open) { local_menu_open = open; }
int runtime_online_invite(const char* player) {
    invited_friend = player;
    ++invite_presses;
    return invite_result;
}
int runtime_online_accept_invite(const char* invite) {
    accepted_invitation = invite;
    accepted_invitations.push_back(invite);
    guest_phase = SOS_ONLINE_GUEST_JOINING;
    service_snapshot.invites.clear();
    return 1;
}
int runtime_online_decline_invite(const char* invite) {
    declined_invitations.push_back(invite);
    if (decline_removes_invite) service_snapshot.invites.clear();
    return 1;
}
SosOnlineGuestPhase runtime_online_guest_phase() { return guest_phase; }
int runtime_online_local_game_in_progress() { return local_game_in_progress; }
int runtime_online_leave_session() {
    ++left_sessions;
    guest_phase = SOS_ONLINE_GUEST_NONE;
    host_waiting = false;
    return 1;
}
int runtime_online_guest_waiting() { return guest_phase == SOS_ONLINE_GUEST_VIEWING && host_waiting; }
int runtime_online_guest_awaiting_challenge(char* out, unsigned size) {
    if (guest_phase != SOS_ONLINE_GUEST_VIEWING || challenge_started) return 0;
    if (out && size) std::snprintf(out, size, "SauloA");
    return 1;
}
int runtime_online_take_guest_ready(char* out, unsigned size) {
    if (ready_name.empty()) return 0;
    std::snprintf(out, size, "%s", ready_name.c_str());
    ready_name.clear();
    return 1;
}
SosOnlineDeparture runtime_online_departure(char* host, unsigned size, unsigned* id) {
    if (departure_kind_stub == SOS_ONLINE_DEPARTURE_NONE) return SOS_ONLINE_DEPARTURE_NONE;
    if (host && size) std::snprintf(host, size, "%s", departure_host_stub.c_str());
    if (id) *id = departure_id_stub;
    return departure_kind_stub;
}
void runtime_online_acknowledge_departure(unsigned id) {
    acknowledged.push_back(id);
    if (id == departure_id_stub) departure_kind_stub = SOS_ONLINE_DEPARTURE_NONE;
}
void runtime_pad_suppress(uint32_t, unsigned) {}
void runtime_online_pump() {}
int runtime_online_take_notice(char* out, unsigned size) {
    if (pending_notice.empty()) return 0;
    std::snprintf(out, size, "%s", pending_notice.c_str());
    pending_notice.clear();
    return 1;
}
int runtime_mods_take_notice(char* out, std::size_t size) {
    if (pending_mod_notice.empty()) return 0;
    std::snprintf(out, size, "%s", pending_mod_notice.c_str());
    pending_mod_notice.clear();
    return 1;
}
}

bool runtime_online_has_invites() { return !service_snapshot.invites.empty(); }
sos::online::Snapshot runtime_online_overlay_snapshot() { return service_snapshot; }

namespace DcpOverlay {
namespace {

int frame_width = 1280, frame_height = 720;

int Frame() {
    BuildFrame(unsigned(frame_width), unsigned(frame_height), [] {});
    return ImGui::GetDrawData()->TotalVtxCount;
}

void Frames(int count) {
    for (int i = 0; i < count; ++i) Frame();
}

bool Press(const SDL_Event& event) {
    const bool consumed = HandleEvent(event);
    Frame();
    return consumed;
}

bool Tap(SDL_Scancode code, SDL_Keycode key) {
    const bool down = Press(Key(code, key));
    const bool up = Press(Key(code, key, false));
    Frames(2);
    return down && up;
}

bool PadTap(uint8_t button) {
    const bool down = Press(Pad(button));
    const bool up = Press(Pad(button, false));
    Frames(2);
    return down && up;
}

// Draws the frame and says whether anything drew the stock Dear ImGui button colour.
bool DrewDefaultButtonColour() {
    Frame();
    const ImDrawData* data = ImGui::GetDrawData();
    for (int list = 0; list < data->CmdListsCount; ++list) {
        const ImDrawList* draw = data->CmdLists[list];
        for (const ImDrawVert& vertex : draw->VtxBuffer) {
            const ImU32 rgb = vertex.col & 0x00ffffffu;
            if (rgb == (IM_COL32(66, 150, 250, 0) & 0x00ffffffu) || rgb == (IM_COL32(15, 135, 250, 0) & 0x00ffffffu)) return true;
        }
    }
    return false;
}

sos::online::Friend MakeFriend(const std::string& player, const std::string& name, bool online = true) {
    sos::online::Friend entry;
    entry.player = player;
    entry.name = name;
    entry.online = online;
    entry.compatible = true;
    entry.state = online ? sos::online::FriendState::kOnline : sos::online::FriendState::kOffline;
    entry.platform = "Windows";
    entry.version = "0.1.2";
    return entry;
}

sos::online::Invite MakeInvite(const std::string& id, const std::string& host) {
    sos::online::Invite invite;
    invite.id = id;
    invite.host_name = host;
    return invite;
}

void ResetOnlineState() {
    if (online_open) CloseOnlinePopup();
    service_snapshot.invites.clear();
    service_snapshot.friends.clear();
    service_snapshot.invited.clear();
    guest_phase = SOS_ONLINE_GUEST_NONE;
    host_waiting = false;
    local_game_in_progress = false;
    challenge_started = false;
    seat_occupied = false;
    pit_state = SOS_PIT_INACTIVE;
    departure_kind_stub = SOS_ONLINE_DEPARTURE_NONE;
    guest_ready_until = 0;
    content_region = {};
    Frames(3);
}

float CentreX(const menu::Rect& r) { return (r.x0 + r.x1) * 0.5f; }

void PlacementTests() {
    ResetOnlineState();
    pit_state = SOS_PIT_SELECTING;
    service_snapshot.connection = sos::online::Connection::kOnline;
    struct Case {
        int width, height;
        menu::Rect content;
    };
    const Case cases[] = {
        {1280, 720, {}},
        {1920, 1080, {}},
        {2560, 1440, {}},
        {2560, 1080, {320, 0, 2240, 1080}},
        {1920, 1200, {0, 60, 1920, 1140}},
    };
    for (const Case& test : cases) {
        frame_width = test.width;
        frame_height = test.height;
        content_region = test.content;
        Frames(2);
        const menu::Rect window{0, 0, float(test.width), float(test.height)};
        const menu::Rect area = menu::ContentRect(window, test.content);
        const menu::Rect hint = last_banner;
        Check(!hint.empty() && std::abs(CentreX(hint) - CentreX(area)) < 1.5f,
              "the Invite Friend hint is centred over the game's picture");
        Check(hint.x0 >= area.x0 && hint.x1 <= area.x1 && hint.y0 >= area.y0,
              "the hint stays inside the picture, never on the letterbox bars");
        Check(hint.y1 <= area.y0 + area.height() * menu::kChallengersTitleTop,
              "the hint ends above the native Select Challengers title");
        Check(hint.y1 > area.y0 && hint.y0 > area.y0, "the hint does not leave the top of the picture");
    }
    frame_width = 1280;
    frame_height = 720;
    content_region = {};

    for (const auto kind : {SOS_PAD_XBOX, SOS_PAD_PLAYSTATION5}) {
        pad_kind = kind;
        Frames(2);
        const std::string text = menu::InviteHintText(InviteGlyph(), KeyLabel(DcpSettings::Get().online_menu_key));
        Check(text == (kind == SOS_PAD_XBOX ? "Y  Invite Friend  (F9)" : "Triangle  Invite Friend  (F9)"),
              "the hint names the configured controller's button");
    }
    pad_kind = SOS_PAD_XBOX;

    seat_occupied = true;
    Frames(2);
    last_banner = {};
    Frame();
    Check(last_banner.empty(), "the hint is hidden while an invitation is pending or the seat is occupied");
    seat_occupied = false;
    Frame();
    Check(!last_banner.empty(), "the hint returns when the native menu is eligible again");

    ready_name = "SauloB";
    LogPresent();
    seat_occupied = true;
    last_banner = {};
    Frame();
    Check(!last_banner.empty() && guest_ready_name == "SauloB" && GuestReadyShown(),
          "the host's guidance appears where the hint was, with the authenticated guest's name");
    pit_state = SOS_PIT_PLAYING;
    last_banner = {};
    Frame();
    Check(last_banner.empty(), "the host's guidance does not outlive the Select Challengers menu");
    guest_ready_until = 0;
    ResetOnlineState();
}

void PickerTests() {
    ResetOnlineState();
    pit_state = SOS_PIT_SELECTING;
    service_snapshot.connection = sos::online::Connection::kOnline;
    const SDL_Event f9 = Key(SDL_SCANCODE_F9, SDLK_F9);
    const SDL_Event north = Pad(SDL_GAMEPAD_BUTTON_NORTH);
    service_snapshot.friends = {MakeFriend("AAAA-0001", "Friend"), MakeFriend("AAAA-0002", "Second"),
                                MakeFriend("AAAA-0003", "Away", false)};
    Check(HandleEvent(f9) && CapturesInput() && online_dialog == OnlineDialog::Picker, "F9 opens the picker");
    Frames(2);
    Check(online_rows.count() == 3 && online_rows.selected() == 0, "every friend is a row and the first is selected");
    Check(FriendLine(service_snapshot.friends[0]) == "Friend  -  Online  -  Windows  -  v0.1.2",
          "a friend row shows name, status, platform and version");
    Check(FriendLine(service_snapshot.friends[2]) == "Away  -  Offline", "an offline friend shows only its state");
    Check(!DrewDefaultButtonColour(), "the picker draws no default Dear ImGui button colours");
    Check(last_modal.width > 0 && last_modal.width <= last_modal.available * 0.92f + 0.5f, "the popup fits the picture");
    Check(last_modal.widest + ImGui::GetFontSize() * 2.0f <= last_modal.width, "the popup is as wide as its text needs");
    Check(last_modal.rows.size() == 3 && last_modal.close_hint.width() > 0, "rows and a clickable Close hint are laid out");
    Check(HandleEvent(f9) && (Frames(3), !online_open) && invite_presses == 0,
          "F9 closes the picker at once without creating a session");
    Check(!CapturesInput(), "the closed picker no longer captures input");

    Check(HandleEvent(north) && online_dialog == OnlineDialog::Picker, "Xbox Y opens the picker");
    Check(HandleEvent(Pad(SDL_GAMEPAD_BUTTON_NORTH, false)), "the invite button release is consumed");
    Frames(2);
    Check(PadTap(SDL_GAMEPAD_BUTTON_DPAD_DOWN) && online_rows.selected() == 1, "D-pad Down moves to the next friend");
    Check(PadTap(SDL_GAMEPAD_BUTTON_DPAD_DOWN) && online_rows.selected() == 1,
          "an offline friend cannot be selected");
    Check(PadTap(SDL_GAMEPAD_BUTTON_DPAD_UP) && online_rows.selected() == 0, "D-pad Up moves back");
    Check(PadTap(SDL_GAMEPAD_BUTTON_EAST) && !online_open && invite_presses == 0,
          "Xbox B closes the picker without an invitation");

    Check(HandleEvent(f9), "the picker reopens from Invite Friend");
    Frames(2);
    Check(Tap(SDL_SCANCODE_DOWN, SDLK_DOWN) && online_rows.selected() == 1, "keyboard Down selects the second friend");
    Check(Tap(SDL_SCANCODE_UP, SDLK_UP) && online_rows.selected() == 0, "keyboard Up selects the first friend");
    host_encoders.clear();
    Check(Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN)) && (Frame(), invite_presses == 0) && online_inviting.empty() &&
              online_error.find("cannot host") != std::string::npos && online_open,
          "a build without a video encoder (Android) does not invite and says it can only join");
    Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, false));
    host_encoders = {"libx264"};
    online_error.clear();
    Check(Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN)), "Enter is consumed by the picker");
    Frame();
    Check(invite_presses == 1 && invited_friend == "AAAA-0001" && online_inviting == "AAAA-0001",
          "Enter invites the selected friend once");
    Check(Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, true, true)) && invite_presses == 1,
          "a held Enter does not send a second invitation");
    Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, false));
    Check(Press(Pad(SDL_GAMEPAD_BUTTON_SOUTH)) && Press(Pad(SDL_GAMEPAD_BUTTON_SOUTH, false)) && invite_presses == 1,
          "confirming again while the server answers sends nothing");
    service_snapshot.invite_outcome.generation = 1;
    Frames(2);
    Check(online_inviting.empty() && !online_error.empty() && online_open, "a refused invitation reports an error and stays open");
    Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, false));
    Check(Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN)) && (Frame(), invite_presses == 2) && online_inviting == "AAAA-0001",
          "the friend can be invited again after a refusal");
    Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, false));
    service_snapshot.invited.push_back({"sent-1", "AAAA-0001", "Friend", 0});
    Frames(2);
    Check(!online_open && !CapturesInput(), "server confirmation closes the picker");
    service_snapshot.invited.clear();

    Check(HandleEvent(f9), "the picker opens again");
    Frames(2);
    Check(Tap(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE) && !online_open && invite_presses == 2, "Escape closes the picker without inviting");
    pit_state = SOS_PIT_PLAYING;
    Frames(2);
    Check(!HandleEvent(f9) && !HandleEvent(north), "active Pit combat does not open the picker");
    pit_state = SOS_PIT_SELECTING;

    HandleEvent(f9);
    Frames(3);
    const menu::Rect first = last_modal.rows[0];
    const menu::Rect second = last_modal.rows[1];
    HandleEvent(MouseMove(CentreX(second), (second.y0 + second.y1) * 0.5f));
    Frames(2);
    HandleEvent(MouseMove(CentreX(second) + 2.0f, (second.y0 + second.y1) * 0.5f + 1.0f));
    Frames(2);
    Check(online_rows.selected() == 1, "hovering a friend selects it");
    HandleEvent(MouseMove(CentreX(first), (first.y0 + first.y1) * 0.5f));
    Frames(2);
    HandleEvent(MouseButton(true));
    Frames(2);
    Check(invite_presses == 2, "pressing the mouse button alone invites nobody");
    HandleEvent(MouseButton(false));
    Frames(2);
    Check(invite_presses == 3 && invited_friend == "AAAA-0001", "clicking a friend row invites that friend");
    service_snapshot.invited.push_back({"sent-2", "AAAA-0001", "Friend", 0});
    Frames(3);

    HandleEvent(f9);
    Frames(3);
    const menu::Rect close = last_modal.close_hint;
    HandleEvent(MouseMove(CentreX(close), (close.y0 + close.y1) * 0.5f));
    Frames(2);
    HandleEvent(MouseMove(CentreX(close) + 1.0f, (close.y0 + close.y1) * 0.5f));
    Frames(2);
    HandleEvent(MouseButton(true));
    Frames(2);
    HandleEvent(MouseButton(false));
    Frames(4);
    Check(!online_open, "clicking the Close hint closes the picker");
    service_snapshot.invited.clear();
    HandleEvent(MouseMove(5.0f, 5.0f));
    Frame();
    ResetOnlineState();
}

void LayoutTests() {
    ResetOnlineState();
    pit_state = SOS_PIT_SELECTING;
    service_snapshot.connection = sos::online::Connection::kOnline;
    service_snapshot.friends = {MakeFriend("AAAA-0001", "A very long supported player name"),
                                MakeFriend("AAAA-0002", "Short")};
    service_snapshot.friends[0].platform = "Steam Deck";
    service_snapshot.friends[0].version = "0.1.2-preview";
    const int sizes[][2] = {{1280, 720}, {1920, 1080}, {2560, 1440}, {640, 360}};
    for (const auto& size : sizes) {
        frame_width = size[0];
        frame_height = size[1];
        HandleEvent(Key(SDL_SCANCODE_F9, SDLK_F9));
        Frames(3);
        const float em = 18.0f * base_scale;
        Check(last_modal.width <= last_modal.available * 0.92f + 0.5f, "the popup never exceeds its share of the picture");
        Check(last_modal.width + 0.5f >= std::min(last_modal.widest + em * 3.0f, last_modal.available * 0.92f),
              "the popup width follows the measured text, not a fixed pixel size");
        Check(last_modal.hint_lines >= 1 && last_modal.hint_lines <= 3, "the footer wraps its hints instead of clipping");
        CloseOnlinePopup();
        Frames(2);
    }
    frame_width = 1280;
    frame_height = 720;
    ResetOnlineState();
}

void IncomingTests() {
    ResetOnlineState();
    service_snapshot.connection = sos::online::Connection::kOnline;
    const size_t declines = declined_invitations.size(), accepts = accepted_invitations.size();
    service_snapshot.invites.push_back(MakeInvite("inv-1", "SauloA"));
    Frames(2);
    Check(online_open && online_dialog == OnlineDialog::Incoming && CapturesInput(), "an incoming invitation opens its dialog");
    Check(online_rows.count() == 2 && online_rows.selected() == 0, "Accept and Decline are two rows and Accept is selected");
    Check(!DrewDefaultButtonColour(), "the invitation draws no default Dear ImGui button colours");
    Check(Tap(SDL_SCANCODE_DOWN, SDLK_DOWN) && online_rows.selected() == 1, "Down selects Decline");
    Check(Tap(SDL_SCANCODE_UP, SDLK_UP) && online_rows.selected() == 0, "Up selects Accept");
    Check(Tap(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE), "Escape is consumed by the invitation");
    Frames(3);
    Check(declined_invitations.size() == declines + 1 && declined_invitations.back() == "inv-1" &&
              accepted_invitations.size() == accepts,
          "Escape declines the invitation once and never accepts it");
    Check(!online_open && !CapturesInput(), "the invitation closes at once");

    decline_removes_invite = false;
    service_snapshot.invites = {MakeInvite("inv-2", "SauloA")};
    Frames(2);
    Check(online_dialog == OnlineDialog::Incoming, "a new invitation opens its dialog");
    Check(Tap(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE), "Escape closes the second invitation");
    Frames(10);
    Check(!online_open && declined_invitations.size() == declines + 2, "a declined invitation still pending is not reopened");
    decline_removes_invite = true;
    service_snapshot.invites.clear();
    Frames(2);

    service_snapshot.invites = {MakeInvite("inv-3", "SauloA")};
    Frames(2);
    Check(PadTap(SDL_GAMEPAD_BUTTON_DPAD_DOWN) && online_rows.selected() == 1, "D-pad Down selects Decline");
    Check(PadTap(SDL_GAMEPAD_BUTTON_SOUTH), "the controller confirm is consumed");
    Check(declined_invitations.back() == "inv-3" && accepted_invitations.size() == accepts, "Cross or A on Decline declines once");
    Frames(2);

    service_snapshot.invites = {MakeInvite("inv-4", "SauloA")};
    Frames(2);
    Check(Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN)), "Enter is consumed by the invitation");
    Check(accepted_invitations.size() == accepts + 1 && accepted_invitations.back() == "inv-4",
          "Enter on Accept accepts exactly once");
    Check(Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, true, true)) && accepted_invitations.size() == accepts + 1,
          "a held Enter does not accept twice");
    Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, false));
    Frames(2);
    Check(online_dialog == OnlineDialog::Joining && online_open, "accepting leads to the joining dialog");
    Check(left_sessions == 0, "the Enter that accepted does not also cancel the joining dialog");

    guest_phase = SOS_ONLINE_GUEST_CONNECTING;
    Frames(2);
    Check(online_dialog == OnlineDialog::Joining && CapturesInput(), "the connecting dialog persists until the host's picture arrives");
    Check(Tap(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE), "Escape is consumed while connecting");
    Frames(3);
    Check(left_sessions == 1 && !online_open && !CapturesInput(), "cancelling leaves the session and releases input");
    ResetOnlineState();

    service_snapshot.invites = {MakeInvite("inv-5", "SauloA")};
    Frames(2);
    const menu::Rect decline_row = last_modal.rows[1];
    HandleEvent(MouseMove(CentreX(decline_row), (decline_row.y0 + decline_row.y1) * 0.5f));
    Frames(2);
    HandleEvent(MouseMove(CentreX(decline_row) + 1.0f, (decline_row.y0 + decline_row.y1) * 0.5f));
    Frames(2);
    Check(online_rows.selected() == 1, "hovering Decline selects it");
    HandleEvent(MouseButton(true));
    Frames(2);
    HandleEvent(MouseButton(false));
    Frames(3);
    Check(declined_invitations.back() == "inv-5" && !online_open, "a mouse click on Decline declines");
    HandleEvent(MouseMove(5.0f, 5.0f));
    Frame();

    service_snapshot.invites = {MakeInvite("inv-6", "SauloA")};
    pit_state = SOS_PIT_PLAYING;
    Check(!Visible(), "an incoming invitation waits for active combat to finish");
    pit_state = SOS_PIT_INACTIVE;
    Frames(2);
    Check(online_dialog == OnlineDialog::Incoming, "the pending invitation opens afterward");
    ResetOnlineState();
}

void LeavingTitleTests() {
    ResetOnlineState();
    service_snapshot.connection = sos::online::Connection::kOnline;
    service_snapshot.invites = {MakeInvite("inv-7", "SauloA")};
    Frames(2);
    Modal modal = BuildModal(service_snapshot, {});
    Check(modal.notes.empty() && modal.warning.empty(), "an invitation at the title warns about nothing");
    local_game_in_progress = true;
    modal = BuildModal(service_snapshot, {});
    Check(modal.notes.size() == 1 && modal.notes[0] == "Accepting returns your game to the title screen." &&
              modal.warning == "Unsaved progress will be lost.",
          "an invitation during a game warns before it is accepted");

    const int left = left_sessions;
    service_snapshot.invites.clear();
    guest_phase = SOS_ONLINE_GUEST_LEAVING;
    Frames(3);
    Check(online_open && online_dialog == OnlineDialog::Joining && CapturesInput(),
          "leaving the local game keeps the joining dialog");
    Check(BuildModal(service_snapshot, {}).subtitle == "Returning to the title screen...",
          "the dialog says the game is returning to its title");
    local_game_in_progress = false;
    Check(BuildModal(service_snapshot, {}).subtitle == "Joining The Pit...", "at the title it says it is joining");
    Check(Tap(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE), "Escape is consumed while leaving");
    Frames(3);
    Check(left_sessions == left + 1 && !online_open && !CapturesInput(), "the entry can be cancelled before any room exists");
    ResetOnlineState();
}

void GuestSessionMenuTests() {
    ResetOnlineState();
    const int base = left_sessions;
    service_snapshot.connection = sos::online::Connection::kOnline;
    service_snapshot.room = sos::online::RoomView{};
    service_snapshot.room->seats.resize(2);
    service_snapshot.room->seats[0].name = "SauloA";
    service_snapshot.room->host_name = "SauloA";
    guest_phase = SOS_ONLINE_GUEST_VIEWING;
    host_waiting = true;
    Frames(3);
    Check(!online_open && !CapturesInput() && local_menu_open == 0,
          "a guest sees the host's own menus in the stream: no panel opens by itself, even in Select Challengers");

    Check(HandleEvent(Key(SDL_SCANCODE_F9, SDLK_F9)), "F9 opens the guest's online menu");
    Frames(2);
    Modal shown = BuildModal(service_snapshot, {});
    Check(online_open && online_dialog == OnlineDialog::Session && shown.title == "ONLINE SESSION", "the menu is ONLINE SESSION");
    Check(shown.rows.size() == 2 && shown.rows[0].label == "Continue Playing" && shown.rows[1].label == "Disconnect",
          "Continue Playing and Disconnect are its rows");
    Check(local_menu_open == 1, "while the menu is open the host's player 2 gets a released pad");
    Check(!DrewDefaultButtonColour(), "the menu draws no default Dear ImGui button colours");
    Check(Tap(SDL_SCANCODE_RETURN, SDLK_RETURN), "Enter on Continue Playing is consumed");
    Frames(3);
    Check(!online_open && left_sessions == base && guest_phase == SOS_ONLINE_GUEST_VIEWING && local_menu_open == 0,
          "Continue Playing closes the menu, keeps the session and gives player 2 back");

    Check(PadTap(SDL_GAMEPAD_BUTTON_GUIDE), "the guide button opens the menu and is consumed");
    Frames(2);
    Check(online_open && online_dialog == OnlineDialog::Session, "the guide button reaches the same menu");
    Check(PadTap(SDL_GAMEPAD_BUTTON_EAST) && !online_open && left_sessions == base, "Xbox B closes the menu without leaving");
    Frames(2);

    {   // L3 + R3 reaches the same menu without a keyboard or a guide button (Steam Deck under Steam Input).
        const auto stick = [](uint8_t button, bool down, SDL_JoystickID which) {
            SDL_Event event = Pad(button, down);
            event.gbutton.which = which;
            return event;
        };
        Check(!Press(stick(SDL_GAMEPAD_BUTTON_LEFT_STICK, true, 7)) && !online_open, "L3 alone opens nothing and is not consumed");
        Check(Press(stick(SDL_GAMEPAD_BUTTON_RIGHT_STICK, true, 7)), "R3 completing the pair is consumed");
        Frames(2);
        Check(online_open && online_dialog == OnlineDialog::Session, "L3 + R3 opens the guest's online menu");
        Press(stick(SDL_GAMEPAD_BUTTON_LEFT_STICK, false, 7));
        Press(stick(SDL_GAMEPAD_BUTTON_RIGHT_STICK, false, 7));
        Frames(2);
        Check(online_open && online_dialog == OnlineDialog::Session, "letting the pair go leaves the menu open");
        Press(stick(SDL_GAMEPAD_BUTTON_LEFT_STICK, true, 7));
        Press(stick(SDL_GAMEPAD_BUTTON_RIGHT_STICK, true, 7));
        Frames(3);
        Check(!online_open && left_sessions == base, "a second L3 + R3 closes the menu without leaving");
        Press(stick(SDL_GAMEPAD_BUTTON_LEFT_STICK, false, 7));
        Press(stick(SDL_GAMEPAD_BUTTON_RIGHT_STICK, false, 7));
        Frames(2);
        Press(stick(SDL_GAMEPAD_BUTTON_LEFT_STICK, true, 1));
        Press(stick(SDL_GAMEPAD_BUTTON_RIGHT_STICK, true, 2));
        Frames(2);
        Check(!online_open, "L3 on one controller and R3 on another is no pair");
        Press(stick(SDL_GAMEPAD_BUTTON_LEFT_STICK, false, 1));
        Press(stick(SDL_GAMEPAD_BUTTON_RIGHT_STICK, false, 2));
        const bool start = PadTap(SDL_GAMEPAD_BUTTON_START);
        const bool back = PadTap(SDL_GAMEPAD_BUTTON_BACK);
        Check(!start && !back && !online_open, "Start and Back are not consumed and open nothing");
        Frames(2);
    }

    HandleEvent(Key(SDL_SCANCODE_F9, SDLK_F9));
    Frames(2);
    Tap(SDL_SCANCODE_DOWN, SDLK_DOWN);
    Check(online_rows.selected() == 1, "Down selects Disconnect");
    Tap(SDL_SCANCODE_RETURN, SDLK_RETURN);
    Frames(2);
    shown = BuildModal(service_snapshot, {});
    Check(online_open && shown.rows.size() == 2 && shown.rows[0].label == "Disconnect" && left_sessions == base,
          "Disconnect asks for a confirmation first");
    Check(Tap(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE), "Escape cancels the confirmation");
    Frames(3);
    Check(!online_open && left_sessions == base && guest_phase == SOS_ONLINE_GUEST_VIEWING, "cancelling keeps the session");

    HandleEvent(Key(SDL_SCANCODE_F9, SDLK_F9));
    Frames(2);
    Tap(SDL_SCANCODE_DOWN, SDLK_DOWN);
    Tap(SDL_SCANCODE_RETURN, SDLK_RETURN);
    Frames(2);
    Check(Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN)), "Enter on the confirmed Disconnect is consumed");
    Frames(2);
    Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, false));
    Frames(3);
    Check(left_sessions == base + 1 && guest_phase == SOS_ONLINE_GUEST_NONE && !CapturesInput() && local_menu_open == 0,
          "Disconnect leaves the session and gives the guest its own game back");
    Check(departure_kind_stub == SOS_ONLINE_DEPARTURE_NONE && !departure_notice.visible(), "leaving on purpose reports no host disconnection");
    Check(!PadTap(SDL_GAMEPAD_BUTTON_GUIDE) && !online_open, "outside a session the guide button belongs to nobody here");
    ResetOnlineState();
}

void StyleScaleTests() {
    ResetOnlineState();
    bool exact = true;
    for (int cycle = 0; cycle < 8; ++cycle) {
        for (const int height : {720, 1080, 1620, 2430}) {
            frame_width = height * 16 / 9;
            frame_height = height;
            Frame();
            ImGuiStyle expected;
            expected.ScaleAllSizes(std::max(float(height) / 1080.0f, 0.75f));
            const ImGuiStyle& style = ImGui::GetStyle();
            exact = exact && style.WindowBorderHoverPadding == expected.WindowBorderHoverPadding &&
                    style.WindowPadding.x == expected.WindowPadding.x && style.FramePadding.y == expected.FramePadding.y &&
                    style.ItemSpacing.x == expected.ItemSpacing.x && style.ScrollbarSize == expected.ScrollbarSize;
        }
    }
    Check(exact, "the style sizes depend only on the current size, however often it changed (100, 150 and 225 percent)");
    frame_width = 1280;
    frame_height = 720;
}

void GuestHintAndShortcutTests() {
    ResetOnlineState();
    guest_phase = SOS_ONLINE_GUEST_VIEWING;
    const std::string defaults = "SauloA's game. F9 or L3 + R3 opens the online menu.";
    const std::pair<int, int> sizes[] = {{1280, 720}, {1920, 1080}, {2880, 1620}, {4320, 2430}};
    for (const auto& [width, height] : sizes) {
        frame_width = width;
        frame_height = height;
        Frames(2);
        Check(GuestHintText() == defaults && OnlineActive() && frame_panels.size() == 1 && frame_panels[0].x0 >= 0 &&
                  frame_panels[0].y0 >= 0 && frame_panels[0].x1 <= float(width) && frame_panels[0].y1 <= float(height),
              "the guest's menu hint is drawn inside the window at every size");
    }
    frame_width = 1280;
    frame_height = 720;
    Frames(600);
    Check(frame_panels.size() == 1 && GuestHintText() == defaults, "the hint has no display timeout");
    challenge_started = true;
    Frames(2);
    Check(GuestHintText().empty() && frame_panels.empty(), "the host's challenge starting removes the hint");
    challenge_started = false;
    Frames(2);
    guest_phase = SOS_ONLINE_GUEST_NONE;
    Frames(2);
    Check(GuestHintText().empty() && frame_panels.empty(), "the session ending removes the hint");

    guest_phase = SOS_ONLINE_GUEST_VIEWING;
    const auto button = [](uint8_t which_button, bool down) {
        SDL_Event event = Pad(which_button, down);
        event.gbutton.which = 7;
        return event;
    };
    DcpSettings::Get().online_menu_key = SDL_SCANCODE_F7;
    DcpSettings::Get().online_chord = sos_online_chord_from_name("back+r3");
    Frames(2);
    Check(GuestHintText() == "SauloA's game. F7 or View / Back + R3 opens the online menu.", "the hint names the configured shortcuts");
    Check(!Press(Key(SDL_SCANCODE_F9, SDLK_F9)) && !online_open, "the old key no longer opens the menu");
    Check(Press(Key(SDL_SCANCODE_F7, SDLK_F7)), "the configured key is consumed");
    Frames(2);
    Check(online_open && online_dialog == OnlineDialog::Session, "the configured key opens the menu");
    Tap(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE);
    Frames(3);
    Press(button(SDL_GAMEPAD_BUTTON_LEFT_STICK, true));
    Press(button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, true));
    Frames(2);
    Check(!online_open, "the default pair no longer opens the menu");
    Press(button(SDL_GAMEPAD_BUTTON_LEFT_STICK, false));
    Press(button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, false));
    Check(!Press(button(SDL_GAMEPAD_BUTTON_BACK, true)) && !online_open, "one button of the pair is not consumed");
    Check(Press(button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, true)), "the configured pair is consumed");
    Frames(2);
    Check(online_open && online_dialog == OnlineDialog::Session, "the configured pair opens the menu");
    Press(button(SDL_GAMEPAD_BUTTON_BACK, false));
    Press(button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, false));
    Tap(SDL_SCANCODE_ESCAPE, SDLK_ESCAPE);
    Frames(3);

    DcpSettings::Get().online_chord = sos_online_chord_from_name("off");
    Check(GuestHintText() == "SauloA's game. F7 opens the online menu.", "with the pair off the hint names the key alone");
    Press(button(SDL_GAMEPAD_BUTTON_BACK, true));
    Press(button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, true));
    Frames(2);
    Check(!online_open, "with the pair off no combination opens the menu");
    Press(button(SDL_GAMEPAD_BUTTON_BACK, false));
    Press(button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, false));
    DcpSettings::Get().online_menu_key = SDL_SCANCODE_F9;
    DcpSettings::Get().online_chord = 0;
    ResetOnlineState();
}

void DepartureTests() {
    ResetOnlineState();
    service_snapshot.connection = sos::online::Connection::kOnline;
    guest_phase = SOS_ONLINE_GUEST_VIEWING;
    host_waiting = true;
    Frames(2);
    departure_kind_stub = SOS_ONLINE_DEPARTURE_LEFT;
    departure_host_stub = "SauloA";
    departure_id_stub = 1;
    guest_phase = SOS_ONLINE_GUEST_NONE;
    host_waiting = false;
    Frames(2);
    Check(online_open && online_dialog == OnlineDialog::Departure && CapturesInput(),
          "the host's disconnection is announced once the guest is back in its own menu");
    Check(departure_host == "SauloA" && departure_kind == SOS_ONLINE_DEPARTURE_LEFT, "the host's name and reason are kept");
    const menu::DepartureText left = menu::DepartureLines(menu::DepartureKind::Left, "SauloA");
    Check(left.title == "SESSION ENDED" && left.line1 == "SauloA left the session" &&
              left.line2 == "Your own game is back, and you can accept a new invitation",
          "a host that left is described as having left");
    Check(BuildModal(service_snapshot, {}).title == "SESSION ENDED", "a normal end is never shown as a disconnection");
    Check(menu::DepartureLines(menu::DepartureKind::Lost, "SauloA").line1.find("left") == std::string::npos,
          "a lost connection does not claim the host left");
    Check(!DrewDefaultButtonColour() && last_modal.rows.size() == 1, "the notice has a single OK row and no default buttons");
    Frames(30);
    Check(online_open && acknowledged.empty(), "the notice stays until it is acknowledged");
    Check(Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN)), "Enter is consumed by the notice");
    Press(Key(SDL_SCANCODE_RETURN, SDLK_RETURN, false));
    Frames(4);
    Check(!online_open && acknowledged.size() == 1 && acknowledged[0] == 1 && !CapturesInput(), "OK acknowledges the notice and releases input");
    Frames(20);
    Check(!online_open, "an acknowledged notice never reopens");

    service_snapshot.invites = {MakeInvite("inv-after", "SauloA")};
    Frames(2);
    Check(online_dialog == OnlineDialog::Incoming, "a later invitation is not blocked by the earlier notice");
    ResetOnlineState();

    departure_kind_stub = SOS_ONLINE_DEPARTURE_LOST;
    departure_host_stub = "SauloA";
    departure_id_stub = 2;
    Frames(2);
    Check(online_dialog == OnlineDialog::Departure, "a later disconnection is announced again");
    Check(BuildModal(service_snapshot, {}).title == "HOST DISCONNECTED", "a lost host is shown as disconnected");
    const menu::Rect ok = last_modal.rows[0];
    HandleEvent(MouseMove(CentreX(ok), (ok.y0 + ok.y1) * 0.5f));
    Frames(2);
    HandleEvent(MouseMove(CentreX(ok) + 1.0f, (ok.y0 + ok.y1) * 0.5f));
    Frames(2);
    HandleEvent(MouseButton(true));
    Frames(2);
    HandleEvent(MouseButton(false));
    Frames(4);
    Check(!online_open && acknowledged.back() == 2, "a mouse click on OK acknowledges");
    HandleEvent(MouseMove(5.0f, 5.0f));
    Frame();

    departure_kind_stub = SOS_ONLINE_DEPARTURE_ENDED;
    departure_id_stub = 3;
    Frames(2);
    Check(PadTap(SDL_GAMEPAD_BUTTON_SOUTH) && !online_open && acknowledged.back() == 3, "controller confirm acknowledges");
    ResetOnlineState();
}

} // namespace

void ResetTrophyOverlay() {
    DcpTrophyOverlay::queue = {};
    DcpTrophyOverlay::has_current = false;
    DcpTrophyOverlay::icon_pending = false;
    DcpTrophyOverlay::visible = false;
    raw_notices.clear();
    chimes = 0;
}

TrophyRuntimeNotice RawNotice(int id, int grade, const char* name) {
    TrophyRuntimeNotice raw{};
    raw.id = id;
    raw.grade = grade;
    std::snprintf(raw.name, sizeof(raw.name), "%s", name);
    std::snprintf(raw.np_comm_id, sizeof(raw.np_comm_id), "NPWR58134_00");
    return raw;
}

// A new display size starts from the unscaled style, as a fresh window would; Dear ImGui truncates scaled sizes.
void ShowAt(int width, int height, const menu::Rect& content = {}) {
    ImGui::GetStyle() = ImGuiStyle();
    base_scale = 1.0f;
    frame_width = width;
    frame_height = height;
    content_region = content;
    Frames(2);
}

bool Overlaps(const sos::trophies::notice::Rect& card, const std::vector<sos::trophies::notice::Rect>& others) {
    for (const auto& other : others) {
        if (card.Overlaps(other)) return true;
    }
    return false;
}

void TrophyNoticeTests() {
    namespace notice = sos::trophies::notice;
    DcpTrophyOverlay::SetChimeOutput(CountChime);
    auto& settings = DcpSettings::Get();
    settings.trophy_notifications = true;
    settings.trophy_sound = true;
    settings.trophy_volume = 70;
    settings.trophy_position = int(notice::Position::kTopRight);
    settings.trophy_duration = 5;
    settings.trophy_size = 100;
    settings.show_fps = false;
    frame_width = 1920;
    frame_height = 1080;
    content_region = {};
    ResetOnlineState();
    ResetTrophyOverlay();

    Frames(2);
    Check(!DcpTrophyOverlay::Visible() && !Visible() && Frame() == 0, "no trophy, no notification and no overlay draw");

    settings.trophy_notifications = false;
    raw_notices.push_back(RawNotice(4, 4, "Not Shown"));
    DcpTrophyOverlay::Poll();
    Check(raw_notices.empty() && chimes == 0 && !DcpTrophyOverlay::Visible(),
          "with notifications Off a trophy is taken and neither drawn nor heard");
    settings.trophy_notifications = true;
    DcpTrophyOverlay::Poll();
    Check(chimes == 0 && !DcpTrophyOverlay::Visible(), "a trophy earned while Off is not shown when notifications come back");

    raw_notices.push_back(RawNotice(5, 2, "Gold Thing"));
    for (int i = 0; i < 20; ++i) DcpTrophyOverlay::Poll();
    Check(chimes == 1 && std::abs(last_gain - 0.70f) < 0.001f && DcpTrophyOverlay::Visible() && Visible(),
          "a new trophy shows once and plays its chime exactly once at the saved volume");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    DcpTrophyOverlay::Poll();
    const int drawn = Frame();
    const notice::Rect area{0, 0, 1920, 1080};
    const notice::Rect shown = DcpTrophyOverlay::card.layout.card;
    Check(drawn > 0, "the notification draws");
    Check(DcpTrophyOverlay::card.grade == sos::trophies::Grade::kGold && DcpTrophyOverlay::card.name == "Gold Thing",
          "the card is Gold and named");
    Check(shown.x0 >= area.x0 && shown.x1 <= area.x1 && shown.y0 >= area.y0 && shown.y1 <= area.y1 &&
              shown.x1 > area.x1 - 60.0f && shown.y0 < 60.0f,
          "the card is in the top right corner of the picture");
    Check(!HandleEvent(Key(SDL_SCANCODE_RETURN, SDLK_RETURN)) && !HandleEvent(Pad(SDL_GAMEPAD_BUTTON_SOUTH)) && !CapturesInput(),
          "the notification takes no input and pauses nothing");

    raw_notices.push_back(RawNotice(5, 2, "Gold Thing"));
    DcpTrophyOverlay::Poll();
    Check(raw_notices.empty() && chimes == 1 && DcpTrophyOverlay::queue.Pending() == 0,
          "the same trophy is never shown twice in a session");

    struct View {
        int width, height;
        notice::Rect content;
    };
    const View views[] = {{1920, 1080, {0, 0, 1920, 1080}}, {2560, 1080, {320, 0, 2240, 1080}},
                          {1920, 1200, {0, 60, 1920, 1140}}, {1280, 720, {0, 0, 1280, 720}}};
    for (const View& view : views) {
        ShowAt(view.width, view.height, {view.content.x0, view.content.y0, view.content.x1, view.content.y1});
        const notice::Rect card = DcpTrophyOverlay::card.layout.card;
        Check(card.x0 >= view.content.x0 && card.x1 <= view.content.x1 && card.y0 >= view.content.y0 &&
                  card.y1 <= view.content.y1 && card.x1 > view.content.x1 - 60.0f * view.content.Height() / 1080.0f,
              "the card stays on the game's picture, never on the letterbox or ultrawide bars");
    }
    float reference = 0.0f;
    for (const int height : {1080, 1620, 2430}) {
        ShowAt(height * 16 / 9, height);
        const notice::Rect card = DcpTrophyOverlay::card.layout.card;
        const float ratio = card.Width() / float(height);
        reference = reference == 0.0f ? ratio : reference;
        Check(std::abs(ratio - reference) < 0.002f, "the card keeps its size relative to the picture at 100%, 150% and 225% display scaling");
    }

    ShowAt(1920, 1080);
    settings.trophy_position = int(notice::Position::kBottomLeft);
    Frames(2);
    const notice::Rect bottom_left = DcpTrophyOverlay::card.layout.card;
    Check(bottom_left.x0 < 60.0f && bottom_left.y1 > 1020.0f, "the saved position moves the card at once");
    settings.trophy_position = int(notice::Position::kTopRight);

    settings.show_fps = true;
    frame_ms_avg = 16.6f;
    sos_startup_overlay_begin(1);
    Frames(2);
    Check(!frame_panels.empty() && !Overlaps(DcpTrophyOverlay::card.layout.card, frame_panels),
          "the card steps around the frame counter and the start-up panel");
    settings.trophy_position = int(notice::Position::kTopLeft);
    Frames(2);
    Check(!Overlaps(DcpTrophyOverlay::card.layout.card, frame_panels), "it also steps around them in the top left corner");
    sos_startup_overlay_cancel();
    settings.show_fps = false;
    settings.trophy_position = int(notice::Position::kTopRight);

    pit_state = SOS_PIT_SELECTING;
    service_snapshot.connection = sos::online::Connection::kOnline;
    Check(HandleEvent(Key(SDL_SCANCODE_F9, SDLK_F9)) && CapturesInput(), "the Online picker opens over the notification");
    Frames(3);
    const std::vector<notice::Rect> avoid = NotificationAvoid();
    Check(avoid.size() > frame_panels.size() && !Overlaps(DcpTrophyOverlay::card.layout.card, avoid),
          "the card steps around the Online dialog");
    CloseOnlinePopup();
    ResetOnlineState();

    ResetTrophyOverlay();
    settings.trophy_sound = false;
    raw_notices.push_back(RawNotice(6, 3, "Silver Thing"));
    DcpTrophyOverlay::Poll();
    Check(chimes == 0 && DcpTrophyOverlay::Visible(), "the sound can be Off while the notification stays");
    ResetTrophyOverlay();
    settings.trophy_sound = true;
    settings.trophy_volume = 0;
    raw_notices.push_back(RawNotice(7, 4, "Bronze Thing"));
    DcpTrophyOverlay::Poll();
    Check(chimes == 1 && last_gain == 0.0f && DcpTrophyOverlay::Visible(), "volume zero asks for a silent chime and still shows the notification");
    settings.trophy_volume = 70;

    ResetTrophyOverlay();
    raw_notices.push_back(RawNotice(8, 0, "Hidden Name"));
    DcpTrophyOverlay::Poll();
    Frame();
    Check(DcpTrophyOverlay::card.grade_label.empty() && DcpTrophyOverlay::card.name == "Trophy 8",
          "a trophy whose list is unreadable shows its number and no grade");

    ResetTrophyOverlay();
    raw_notices.push_back(RawNotice(9, 1, "Platinum Thing"));
    raw_notices.push_back(RawNotice(10, 3, "Silver Thing"));
    DcpTrophyOverlay::Poll();
    Check(DcpTrophyOverlay::current.id == 9 && DcpTrophyOverlay::queue.Pending() == 1 && chimes == 1 &&
              DcpTrophyOverlay::current.grade == sos::trophies::Grade::kPlatinum,
          "trophies earned together are shown one after the other, the first one first");

    ResetTrophyOverlay();
    DcpTrophyOverlay::PrepareTextures();
    DcpTrophyOverlay::SetChimeOutput(nullptr);
    Check(!DcpTrophyOverlay::Visible(), "the notification can be torn down with nothing on screen");
    settings.trophy_notifications = true;
}

int RunOnlineOverlayTests() {
    CreateImGuiContext();
    initialized = true;
    ImGui::GetIO().Fonts->Build();
    ImGui::GetIO().Fonts->SetTexID(1);
    const auto frame = [] { return Frame(); };
    runtime_cheats_set_online(1);
    const auto* build = sos_cheat_build("CUSA57767-1.01");
    char message[96]{};
    runtime_cheats_install_build(nullptr, 0, build, nullptr, 0, nullptr, message, sizeof(message));
    runtime_cheats_start_text("cheat_god_mode=1\n");
    Check(std::strstr(message, "skipped for Online Play") && !runtime_cheats_available(),
          "the normal Online startup skips native cheat preparation");

    for (const auto connection : {sos::online::Connection::kChecking, sos::online::Connection::kOnline,
                                  sos::online::Connection::kError}) {
        service_snapshot.connection = connection;
        Check(!Visible() && frame() == 0, "idle Online state contributes no overlay draw calls");
    }
    const auto before = std::chrono::steady_clock::now();
    Check(HandleEvent(Key(SDL_SCANCODE_F10, SDLK_F10)), "SDL F10 is consumed with the native cheat hooks disabled");
    const auto expires = std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(notice_until.load()));
    Check(notice_text == sos::cheats::kOnlineLockoutText && Visible() && frame() > 0 && !CapturesInput(),
          "F10 draws the lockout notice without opening the cheat menu");
    Check(expires >= before + std::chrono::seconds(2) &&
              expires <= std::chrono::steady_clock::now() + std::chrono::seconds(2),
          "the notice stays visible for two seconds");
    Check(HandleEvent(Key(SDL_SCANCODE_F10, SDLK_F10, true, true)) && notice_until == expires.time_since_epoch().count(),
          "holding F10 does not renew the notice");
    notice_until = 0;
    Check(!Visible(), "an expired Online lockout notice does not keep the overlay active");
    DcpSettings::Get().menu_key = SDL_SCANCODE_F8;
    Check(!HandleEvent(Key(SDL_SCANCODE_F10, SDLK_F10)) && HandleEvent(Key(SDL_SCANCODE_F8, SDLK_F8)) &&
              notice_text == sos::cheats::kOnlineLockoutText && Visible(),
          "the configured SDL hotkey still reaches the lockout handler");
    notice_until = 0;

    pending_notice = "Invitation expired";
    LogPresent();
    Check(Visible() && notice_text == "Invitation expired" && frame() > 0,
          "a temporary invitation notice draws from an otherwise hidden overlay");
    notice_until = 0;

    pending_mod_notice = "Found: 50 Blood Orbs";
    LogPresent();
    Check(Visible() && notice_text == "Found: 50 Blood Orbs" && frame() > 0 && pending_mod_notice.empty(),
          "a mod's message draws from an otherwise hidden overlay");
    Check(notice_until > (std::chrono::steady_clock::now() + std::chrono::seconds(6)).time_since_epoch().count(),
          "a mod's message stays long enough to read");
    notice_until = 0;

    sos_startup_overlay_begin(1);
    const int startup_vertices = frame();
    Check(Visible() && startup_vertices > 0, "the Skip Intro startup overlay still draws");
    Check(HandleEvent(Key(SDL_SCANCODE_F8, SDLK_F8)) && frame() > startup_vertices,
          "the lockout notice and startup overlay can draw in the same frame");
    sos_startup_overlay_cancel();
    notice_until = 0;

    const SDL_Event f9 = Key(SDL_SCANCODE_F9, SDLK_F9);
    const SDL_Event north = Pad(SDL_GAMEPAD_BUTTON_NORTH);
    Check(!HandleEvent(f9) && !HandleEvent(north) && !Visible(), "campaign input leaves the picker closed");
    pit_state = SOS_PIT_SELECTING;
    service_snapshot.connection = sos::online::Connection::kOnline;
    Check(service_snapshot.friends.empty() && Visible() && frame() > 0,
          "the native preparation state draws the hint with an empty friends list");
    Check(HandleEvent(f9) && CapturesInput(), "F9 opens the picker with an empty friends list");
    Frames(2);
    Check(frame() > 0 && online_rows.count() == 0, "the empty picker renders through Dear ImGui");
    CloseOnlinePopup();

    cheat_open = true;
    Check(CapturesInput(), "the open F10 menu holds the game input neutral");
    cheat_open = false;
    Check(!CapturesInput(), "a closed F10 menu captures no input");
    DcpSettings::Get().show_fps = true;
    Check(Visible(), "the overlay is visible while the frame counter is on");
    DcpSettings::Get().show_fps = false;

    PlacementTests();
    PickerTests();
    LayoutTests();
    IncomingTests();
    LeavingTitleTests();
    GuestSessionMenuTests();
    StyleScaleTests();
    GuestHintAndShortcutTests();
    DepartureTests();
    TrophyNoticeTests();

    initialized = false;
    ImGui::DestroyContext();
    std::printf("Online overlay: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
} // namespace DcpOverlay

#ifndef SOS_ONLINE_OVERLAY_NO_MAIN
int main() { return DcpOverlay::RunOnlineOverlayTests(); }
#endif
