#ifndef SOS_STARTUP_OVERLAY_H
#define SOS_STARTUP_OVERLAY_H

#ifdef __cplusplus
extern "C" {
#endif

/* With the intro on: GAME until the first video frame, INTRO while it plays, LOADING from the main menu scene on.
 * Nothing is drawn over a video, even once the scene loads under it. */
enum SosStartupOverlayState {
    SOS_OVERLAY_OFF, SOS_OVERLAY_GAME, SOS_OVERLAY_INTRO, SOS_OVERLAY_SKIPPING, SOS_OVERLAY_LOADING, SOS_OVERLAY_READY, SOS_OVERLAY_DONE
};
void sos_startup_overlay_begin(int skip_intro);
/* The title menu will be reported; without it the load ends with the intro, since nothing would end it. */
void sos_startup_overlay_follow_title(void);
void sos_startup_overlay_title_menu(void);
void sos_startup_overlay_video(void);
void sos_startup_overlay_video_ended(void);
int sos_startup_overlay_loading(void);
int sos_startup_overlay_visible(void);
void sos_startup_overlay_scene(void);
void sos_startup_overlay_ready(void);
void sos_startup_overlay_cancel(void);
/* The game is being closed; logged while it is still loading. */
void sos_startup_overlay_closed(void);
int sos_startup_overlay_state(void);
const char *sos_startup_overlay_text(int state);
int sos_startup_overlay_stack_fps(int fps_shown, int fps_corner);
void sos_startup_overlay_drawn(void);
void sos_startup_overlay_presented(int success, int title_frame);

#ifdef __cplusplus
}
#endif
#endif
