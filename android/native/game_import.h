/* SPDX-License-Identifier: GPL-2.0-or-later
 * The installed game the Android package uses: the desktop launcher's layout, prepared on the device by the
 * installer (install_session.h) in the app's private game folder. Boot-side calls are in game_boot.h. */
#ifndef SOS_ANDROID_GAME_IMPORT_H
#define SOS_ANDROID_GAME_IMPORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Layout under the app's private game folder, as the desktop launcher's:
 *   prepared/<build>/   the prepared game tree (app0) with its preparation marker
 *   image/<build>/      the boot image: boot.bin, content.bin, image.json
 *   user/               settings, saves and trophies */
#define DCP_GAME_IMAGE_DIR "image"
#define DCP_GAME_PREPARED_DIR "prepared"
#define DCP_GAME_USER_DIR "user"

typedef struct {
    uint64_t image_size, entry, segment_count, reloc_count, import_count, capabilities, module_count, binding_count;
} DcpBootHeader;

/* Reads boot.bin's header ("SOSBOOT1") with the loader's limits (src/loader.c). 0 on success, else `error` says why. */
int dcp_boot_header_read(const char *boot_bin, DcpBootHeader *out, char *error, size_t error_size);

typedef enum {
    DCP_GAME_MISSING,     /* no complete build installed */
    DCP_GAME_INVALID,     /* files present but damaged or inconsistent */
    DCP_GAME_UNSUPPORTED, /* not a supported build */
    DCP_GAME_OTHER_BUILD, /* kept for the Dragon ABI; SoS reports every supported build as DCP_GAME_TARGET */
    DCP_GAME_TARGET,      /* CUSA57767 1.00 or 1.01, verified */
    DCP_GAME_STORAGE_UNAVAILABLE, /* the volume holding the installation is absent or not this installation */
} DcpGameState;

/* Checks the active installed build with the desktop readiness check (launcher/game_files.cpp) and reads its boot.bin
 * header. Writes a report ending with the Android runtime status. */
DcpGameState dcp_game_check(const char *game_dir, char *report, size_t report_size);

/* The folder of the active build's boot image. 0 on success. */
int dcp_game_active_image(const char *game_dir, char *out, size_t out_size);

typedef struct {
    char app0[4096];
    char image_dir[4096];
    char build_label[128];
    char title_id[32];
    char savedata_dir[32];
    int is_target;
} DcpActiveGame;

/* Active installed build's prepared/image paths and param.sfo identity. 0 on success. */
int dcp_game_active_info(const char *game_dir, DcpActiveGame *out);

typedef struct {
    char boot[1024];
    char app0[1024];
    char image_dir[1024];
    char user_dir[1024];
    char title_id[16];
    char version[16];
    char build_label[64];
} DcpGamePaths;

/* The loader's arguments for the active installed build: image_dir/boot.bin, app0, game_dir/user, "CUSA57767", "1.01",
 * "CUSA57767 1.01 USA". 0 on success; -1 when no complete build is installed or a path does not fit. */
int dcp_game_paths(const char *game_dir, DcpGamePaths *out);

/* Implemented in game_boot.c: the loader's import check on the active build, without running the game. */
int dcp_game_load_check(const char *game_dir, char *report, size_t report_size);

#ifdef __cplusplus
}
#endif
#endif
