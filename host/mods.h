/* RomFS mods loader, ZIP package cache, and menu catalog (host/mods.c). */
#ifndef HOS_MODS_H
#define HOS_MODS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HOS_MOD_OK = 0,
    HOS_MOD_INVALID = 1,
    HOS_MOD_INCOMPATIBLE = 2
};

typedef struct HosModInfo {
    char id[512];           /* relative path to mods root using '/', including .zip/.ZIP when a package */
    char name[256];         /* display name (package filename or relative path) */
    char reason[160];       /* short reason when status != HOS_MOD_OK */
    int is_zip;             /* 1 if .zip/.ZIP package, 0 if directory mod */
    int status;             /* HOS_MOD_* */
    int loaded_enabled;     /* 1 if active & indexed in the current session */
    int saved_enabled;      /* 1 if enabled in saved preferences for the next startup */
    int file_count;         /* RomFS file count (when known) */
} HosModInfo;

/* Startup discovery, extraction of active ZIPs, and RomFS indexing. */
void hos_mods_init(const char *image_path);

/* Effective mods root (HOS_MODS or <game_dir>/mods). */
const char *hos_mods_root(void);

/* Rescan the mods root to refresh the catalog (without modifying the active session's RomFS index). */
void hos_mods_refresh(void);

/* Catalog accessors for the Mods menu tab. */
int hos_mods_count(void);
int hos_mods_info(int index, HosModInfo *out);

/* Toggle a mod's saved preference and atomically persist it.
   Returns 1 on success, or 0 on failure (leaving the previous preference intact and writing err). */
int hos_mods_set_enabled(const char *id, int enabled, char *err, size_t err_cap);

/* RomFS lookup and directory extras (used by nn_fs.c and prompts.c). */
int hos_mods_romfs(const char *rel, char *out, size_t cap);
int hos_mods_file(const char *rel, char *out, size_t cap);
int hos_mods_dir_extras(const char *rel, const char *base_dir, void (*fn)(void *, const char *, int, uint64_t),
                        void *arg);

#ifdef __cplusplus
}
#endif

#endif
