/* Loads the mods the player turned on in the launcher (docs/MODS.md). With none on, nothing here touches the game. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reads which mods are on, without loading them. Mods with saves of their own get a folder for them and for the
 * trophies, which replaces `save_dir`; one that changes the gameplay turns online play off for this run. Returns the room their stubs need beside the image. */
size_t runtime_mods_select(const char *user_dir, const char *build_key, char *save_dir, size_t save_dir_size);
/* Loads and starts them, before guest execution and while the image is writable. Returns how many are on, or a negative number
 * when one left the image changed and it must not run (`message` says which). */
int runtime_mods_start(uint8_t *image, uint64_t size, const char *build_key, uint8_t *stubs, size_t stubs_size,
                       char *message, size_t message_size);
/* The next message of a mod for the player, for the overlay: 1 when there is one. */
int runtime_mods_take_notice(char *out, size_t size);

#ifdef __cplusplus
}
#endif
