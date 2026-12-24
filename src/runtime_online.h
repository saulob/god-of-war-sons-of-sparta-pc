// The game process's online play: the SOS lobby identity, friends, invitations and the two-player Pit session.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
namespace sos::online {
struct Snapshot;
}

extern "C" {
#endif

// The C entry points called by the loader, the game runtime and the overlay (runtime.h declares the first five).
void runtime_online_configure(const char *settings_file, const char *user_dir, const char *build);
int runtime_online_active(void);
// The effective Online play setting, even while the service is still connecting or unreachable.
int runtime_online_play_enabled(void);
void runtime_online_leave(void);
int runtime_online_status(void);
uintptr_t runtime_online_resolve(const char *name);
// Once per game frame, shown or not: lobby link, presence, invitations and the peer path.
void runtime_online_pump(void);

// The host may invite only from an eligible Pit preparation screen.
int runtime_online_can_invite(void);
int runtime_online_remote_connected(void);
int runtime_online_host(void);
int runtime_online_seat(void);
int runtime_online_session_generation(void);
int runtime_online_peer_ping_ms(void);

// One invitation at a time, as the service's transaction requires.
int runtime_online_invite(const char *player);
int runtime_online_cancel_invite(void);
int runtime_online_accept_invite(const char *invite);
int runtime_online_decline_invite(const char *invite);
int runtime_online_leave_session(void);
int runtime_online_reopen_session(void);

// The last short notice for the overlay, then cleared; false when there is none.
int runtime_online_take_notice(char *out, unsigned size);
typedef enum {
    SOS_ONLINE_GUEST_NONE,
    SOS_ONLINE_GUEST_JOINING,
    SOS_ONLINE_GUEST_CONNECTING,
    SOS_ONLINE_GUEST_VIEWING,
    SOS_ONLINE_GUEST_LEAVING,   // an invitation was accepted and this PC's own game is going back to its title
} SosOnlineGuestPhase;

SosOnlineGuestPhase runtime_online_guest_phase(void);
// 1 when this PC's own game is past its title screen: accepting an invitation leaves it.
int runtime_online_local_game_in_progress(void);
// 1 while this PC shows the host's game instead of its own.
int runtime_online_viewing(void);
// 1 while this PC is a guest of another game: its own game must not write saves.
int runtime_online_saves_held(void);
// The overlay's online menu is open on this PC: a guest sends the host a released pad until it closes.
void runtime_online_set_local_menu(int open);
typedef enum {
    SOS_ONLINE_CHALLENGERS_NATIVE,
    SOS_ONLINE_CHALLENGERS_REMOTE_PENDING,
    SOS_ONLINE_CHALLENGERS_REMOTE_READY,
} SosOnlineChallengers;

SosOnlineChallengers runtime_online_challengers(void);

// Guest side, from the host's own state messages: -1 unknown, 0 elsewhere, 1 choosing challengers, 2 fighting.
int runtime_online_host_state(void);
// 1 while this guest watches the host's Select Challengers menu.
int runtime_online_guest_waiting(void);
// 1 from the first picture of the host's game until the host's first challenge starts or the session ends.
int runtime_online_guest_awaiting_challenge(char *host, unsigned size);
// Host side: the authenticated guest's name, once, when its controller is ready.
int runtime_online_take_guest_ready(char *name, unsigned size);

// Why a guest's session ended without the guest choosing it. The record stays until it is acknowledged.
typedef enum {
    SOS_ONLINE_DEPARTURE_NONE,
    SOS_ONLINE_DEPARTURE_LEFT,
    SOS_ONLINE_DEPARTURE_LOST,
    SOS_ONLINE_DEPARTURE_ENDED,
} SosOnlineDeparture;

SosOnlineDeparture runtime_online_departure(char *host, unsigned size, unsigned *id);
void runtime_online_acknowledge_departure(unsigned id);

// Host: queue a `pit.bind` ("bind") or `pit.close` ("close") of a native Pit run for the next pump. Any thread.
void runtime_online_pit_request(const char *op, const char *run, const char *outcome);
// Host, game thread: the game is leaving The Pit for good (main menu, or the Pit torn down). The remote controller is
// released before this returns and the session ends.
void runtime_online_pit_exit(void);
// Host, game thread: the run's presentation is over and the game is at the Pit entrance.
void runtime_online_pit_entrance(void);
// Host: 1 while the online guest's controller is the second native player.
int runtime_online_pit_guest(void);

// 1 while a guest is connected to the host's game stream (either side).
void runtime_online_set_gameplay_enabled(int enabled);
int runtime_online_gameplay_active(void);

#ifdef __cplusplus
}  // extern "C"

bool runtime_online_has_invites();
sos::online::Snapshot runtime_online_overlay_snapshot();
#endif
