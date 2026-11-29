#ifndef SOS_SKIP_DIALOGUE_H
#define SOS_SKIP_DIALOGUE_H

#include "sos_cheat_patch.h"

#define SOS_SKIP_DIALOGUE_STUB_BYTES (22u * SOS_CHEAT_STUB_SIZE)

typedef struct {
    unsigned dialogue_hooks, scene_hooks;
    const char *dialogue_status, *scene_status;
} SosSkipDialogueInstall;

SosSkipDialogueInstall sos_skip_dialogue_install(uint8_t *image, uint64_t size, const char *key,
                                                  uint8_t *stubs, size_t capacity, int enabled);
void sos_skip_dialogue_confirm(int down, int blocked, uint64_t source);

#endif
