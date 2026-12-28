/* What a mod's library sees of the port (docs/MODS.md). C only, no dependencies: copy this file into the mod.
 *
 * A mod is a folder mods\<id>\ next to the game with a mod.json and a library that exports sos_mod_start. The game calls it
 * once, on the main thread, after the game image is loaded and before any of the game's code runs. The image is still
 * writable then, so this is the only moment to place hooks. */
#ifndef SOS_MOD_API_H
#define SOS_MOD_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Goes up only when an older mod would no longer work. New fields are added at the end of SosModHost without raising it: a mod
 * that uses one checks struct_size first. */
#define SOS_MOD_API_VERSION 1

/* Valid until the process ends. Every function may be called from any thread, hooks included: none of them waits. */
typedef struct SosModHost {
    uint32_t api_version;
    uint32_t struct_size;
    const char *mod_id;
    const char *port_version;
    const char *build_key;    /* "CUSA57767-1.00" or "CUSA57767-1.01" */
    uint8_t *image;           /* the game's code and data, writable during sos_mod_start only */
    uint64_t image_size;
    uint8_t *stubs;           /* "stub_bytes" of mod.json, zeroed, 16-byte aligned, within reach of a rel32 jump from the image; */
    uint64_t stubs_size;      /* executable and read-only once sos_mod_start has returned */
    const char *mod_dir;      /* the mod's folder, UTF-8 */
    const char *save_dir;     /* the folder that holds this run's saves, UTF-8 */
    /* The value of an option of mod.json: what the player chose, or its default. NULL for a key that mod.json does not have. */
    const char *(*option)(const struct SosModHost *host, const char *key);
    /* A line in the run log. */
    void (*log)(const struct SosModHost *host, const char *text);
    /* A message for the player, on the screen for a few seconds. */
    void (*notice)(const struct SosModHost *host, const char *text);
    /* The save in play is no longer clean, exactly as after using a cheat. With a "gameplay": true mod on, every save
     * that is written is marked anyway. */
    void (*mark_modified)(const struct SosModHost *host);
} SosModHost;

/* Returns a positive number when the mod is on, usually its number of hooks; 0 when it stays off and the image is unchanged;
 * a negative number when the image was changed and could not be put back, and the game must not run. `message` gets one line for
 * the log: what is on, or why not. It must not let a C++ exception out. */
typedef int (*SosModStart)(const SosModHost *host, char *message, size_t message_size);

#define SOS_MOD_START_NAME "sos_mod_start"
#ifdef _WIN32
#define SOS_MOD_EXPORT __declspec(dllexport)
#else
#define SOS_MOD_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
}
#endif
#endif
