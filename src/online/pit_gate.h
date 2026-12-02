#pragma once

namespace sos::online {

struct InviteGate {
    bool visible = false;
    const char* reason = "none";
};

inline InviteGate InviteGateFor(bool configured, bool enabled, bool service, bool pit, bool playing, bool second_local,
                                bool joining, bool invite_pending, int seat, bool room, bool room_open, int players) {
    if (!configured || !enabled) return {false, "online_off"};
    if (!service) return {false, "service_unavailable"};
    if (!pit) return {false, "not_pit_preparation"};
    if (playing) return {false, "pit_combat"};
    if (second_local) return {false, "second_controller"};
    if (joining) return {false, "joining"};
    if (invite_pending) return {false, "invite_pending"};
    if (seat > 0) return {false, "guest"};
    if (room && !(room_open && players <= 1)) return {false, "session_full"};
    return {true, room ? "visible" : "host_no_session"};
}

}  // namespace sos::online
