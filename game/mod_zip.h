/* Self-contained ZIP reader and Store/Deflate extractor for RomFS mods (host/mods.c).
   Portable C11 (Windows, Linux, PS5): no external zlib dependency. */
#ifndef HOS_MOD_ZIP_H
#define HOS_MOD_ZIP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MOD_ZIP_OK = 0,
    MOD_ZIP_ERR_IO = 1,
    MOD_ZIP_ERR_CORRUPT = 2,
    MOD_ZIP_ERR_NO_ROMFS = 3,
    MOD_ZIP_ERR_EXEFS_ONLY = 4,
    MOD_ZIP_ERR_MULTI_ROOT = 5,
    MOD_ZIP_ERR_UNSUPPORTED = 6,
    MOD_ZIP_ERR_LIMIT = 7,
    MOD_ZIP_ERR_PATH = 8,
    MOD_ZIP_ERR_CRC = 9
};

enum {
    MOD_ZIP_MAX_ENTRIES = 16384,
    MOD_ZIP_MAX_FILE_BYTES = 512u * 1024u * 1024u,          /* 512 MiB per file */
    MOD_ZIP_MAX_DEPTH = 32
};
#define MOD_ZIP_MAX_TOTAL_BYTES (2ull * 1024ull * 1024ull * 1024ull)   /* 2 GiB total uncompressed (past an enum's int) */

typedef struct {
    int status;             /* MOD_ZIP_* */
    int file_count;         /* regular files under the RomFS root */
    uint64_t total_bytes;   /* total uncompressed bytes of RomFS files */
    uint64_t central_stamp; /* identifies metadata changes during catalog refresh */
    char reason[160];       /* short human-readable error if status != MOD_ZIP_OK */
} ModZipInfo;

/* Inspect a ZIP archive without extracting: validates structure, paths, collisions, limits, and RomFS layout.
   Returns MOD_ZIP_OK on success (and populates *info). */
int mod_zip_fingerprint(const char *zip_path, uint64_t *out);
int mod_zip_inspect(const char *zip_path, ModZipInfo *info);

/* Extract the validated RomFS contents of zip_path into an existing, private, empty staging directory.
   Verifies Local File Headers, sizes, and CRC32 for every file.
   Returns MOD_ZIP_OK on success, or an error code with info->reason populated. */
int mod_zip_extract(const char *zip_path, const char *dest_romfs_dir, ModZipInfo *info);

#ifdef __cplusplus
}
#endif

#endif
