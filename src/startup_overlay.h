#ifndef SOS_STARTUP_OVERLAY_H
#define SOS_STARTUP_OVERLAY_H

#ifdef __cplusplus
extern "C" {
#endif

enum SosStartupOverlayState { SOS_OVERLAY_OFF, SOS_OVERLAY_SKIPPING, SOS_OVERLAY_LOADING, SOS_OVERLAY_READY, SOS_OVERLAY_DONE };
void sos_startup_overlay_begin(int enabled);
void sos_startup_overlay_scene(void);
void sos_startup_overlay_ready(void);
void sos_startup_overlay_cancel(void);
int sos_startup_overlay_state(void);
const char *sos_startup_overlay_text(int state);
int sos_startup_overlay_stack_fps(int fps_shown, int fps_corner);
void sos_startup_overlay_drawn(void);
void sos_startup_overlay_presented(int success, int title_frame);

#ifdef __cplusplus
}
#endif
#endif
