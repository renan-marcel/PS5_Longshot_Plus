/* Mods, in the layout emulators use, so RomFS mods made for them work as they are:
     <mods>/<name>/romfs/...          files that replace (or add to) the game's RomFS
     <mods>/<name>.zip                ZIP package holding romfs/... or <ModName>/romfs/...
   <mods> is the "mods" folder beside the executable (on PS5: /app0/mods -> /data/homebrew/PPSA99198/mods/), or
   HOS_MODS=<dir>. A mod may sit deeper, as emulators keep them (<mods>/contents/<title id>/<name>/romfs): any folder
   holding a romfs or exefs folder is a mod, and any .zip/.ZIP file up to 4 levels deep is a mod package.
   Without saved preferences, folders whose names (or ancestor folders) start with '-' or '_' are off, and new ZIPs
   start disabled. Saved preferences live in longshot_mods.ini in the writable settings folder and are loaded before
   indexing at startup. Active ZIPs are extracted atomically into a writable cache outside the discovery tree.
   When two enabled valid mods have the same file, the one whose relative path sorts last (case-insensitive, with
   deterministic strcmp tie-break) wins.
   Every enabled mod file is indexed once at the start (no disk lookups per open); nn_fs.c asks hos_mods_romfs for
   each rom: path and lists a folder's mod-only entries with the game's own (hos_mods_dir_extras).
   exefs patches (.pchtxt, .ips) are not applied: the code is compiled ahead of time from the original instructions.
   From Skybound's loader (NotRexed/SkyboundTotk a64-kit/hos/mods.c, MIT): its RomFS part. */
#include "hos.h"
#include "hos_paths.h"
#include "mods.h"
#include "mod_zip.h"
#include "options_path.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#ifdef _WIN32
#define MOD_SEP '\\'
#define MOD_SEP_S "\\"
#else
#include <unistd.h>
#define MOD_SEP '/'
#define MOD_SEP_S "/"
#endif

#ifndef HOS_MOD_PATH_MAX
#define HOS_MOD_PATH_MAX 1024
#endif

typedef struct { char *key; char *host; uint64_t size; int is_dir, logged; } Entry;   /* key: romfs path, lower case, '/' */
static Entry *table;
static size_t table_cap, table_n;

static uint64_t hash_str(const char *s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}
static void lower_slash(char *s) {
    for (; *s; s++) *s = *s == '\\' ? '/' : (char)tolower((unsigned char)*s);
}
static const char *last_sep(const char *s) {   /* (a host path: '\' on Windows, '/' from host/posix) */
    const char *b = strrchr(s, '\\'), *f = strrchr(s, '/');
    return b > f ? b : f;
}
static Entry *find(const char *key) {
    if (!table_cap) return NULL;
    for (size_t i = hash_str(key) & (table_cap - 1);; i = (i + 1) & (table_cap - 1)) {
        if (!table[i].key) return NULL;
        if (!strcmp(table[i].key, key)) return &table[i];
    }
}
static void put(const char *key, const char *host, uint64_t size, int is_dir) {
    if ((table_n + 1) * 2 > table_cap) {   /* (grow: rehash) */
        Entry *old = table;
        const size_t old_cap = table_cap;
        table_cap = table_cap ? table_cap * 2 : 1024;
        table = (Entry *)calloc(table_cap, sizeof *table);
        table_n = 0;
        for (size_t i = 0; i < old_cap; i++)
            if (old[i].key) {
                size_t j = hash_str(old[i].key) & (table_cap - 1);
                while (table[j].key) j = (j + 1) & (table_cap - 1);
                table[j] = old[i];
                table_n++;
            }
        free(old);
    }
    size_t i = hash_str(key) & (table_cap - 1);
    while (table[i].key && strcmp(table[i].key, key)) i = (i + 1) & (table_cap - 1);
    if (!table[i].key) table[i].key = _strdup(key), table_n++;
    else free(table[i].host);
    table[i].host = _strdup(host);
    table[i].size = size;
    table[i].is_dir = is_dir;
}

/* a mod's romfs folder, recursively: rel is the path inside the RomFS so far ("" at its root) */
static int index_romfs(const char *host_dir, const char *rel, int depth) {
    if (depth > 32) return 0;   /* (longshot: no RomFS is this deep) */
    if (!depth) {   /* (longshot) the romfs folder itself a link (to / in a mod's archive): the walk covered the whole disk */
        const DWORD at = GetFileAttributesA(host_dir);
        if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_REPARSE_POINT)) {
            hos_log("mods: %s is a link to a folder: left out", host_dir);
            return 0;
        }
    }
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", host_dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int files = 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char host[MAX_PATH], key[MAX_PATH];
        snprintf(host, sizeof host, "%s\\%s", host_dir, fd.cFileName);
        /* (longshot) a link to a folder is not followed (two links back up made the walk endless); links to files are
           (mod managers place files as links) */
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            hos_log("mods: %s is a link to a folder: left out", host);
            continue;
        }
        snprintf(key, sizeof key, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName);
        lower_slash(key);
        const int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        put(key, host, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow, is_dir);
        if (is_dir) {
            char sub_rel[MAX_PATH];
            snprintf(sub_rel, sizeof sub_rel, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName);
            files += index_romfs(host, sub_rel, depth + 1);
        } else {
            files++;
        }
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return files;
}

/* ---- Catalog, preferences, and ZIP cache ---- */

typedef struct {
    char id[512];           /* relative path to mods root using '/' */
    char path[HOS_MOD_PATH_MAX]; /* host path to mod folder or .zip file */
    char cache_romfs[HOS_MOD_PATH_MAX]; /* extracted romfs dir when active ZIP */
    char name[256];         /* display name */
    char reason[160];
    int is_zip;
    int status;             /* HOS_MOD_* */
    int default_off;        /* 1 if folder/ancestor starts with '-' or '_', or is a ZIP */
    int has_romfs;
    int has_exefs;
    int saved_enabled;
    int loaded_enabled;
    int file_count;
} ModItem;

typedef struct {
    char *id;
    int enabled;
} ModPref;

static SRWLOCK catalog_lock = SRWLOCK_INIT;
static char g_mods_root[HOS_MOD_PATH_MAX];
static char g_prefs_path[HOS_MOD_PATH_MAX];
static char g_cache_dir[HOS_MOD_PATH_MAX];
static char g_explicit_prefs[HOS_MOD_PATH_MAX];
static char g_explicit_cache[HOS_MOD_PATH_MAX];
static int g_root_resolved = 0;

static ModItem *g_mods = NULL;
static int g_nmods = 0, g_cap_mods = 0;

static ModPref *g_prefs = NULL;
static int g_nprefs = 0, g_cap_prefs = 0;

static char **g_loaded_ids = NULL;
static int g_nloaded = 0, g_cap_loaded = 0;

static int ends_with_zip(const char *name) {
    size_t n = strlen(name);
    if (n < 4) return 0;
    const char *ext = name + n - 4;
    return ext[0] == '.' && tolower((unsigned char)ext[1]) == 'z' &&
           tolower((unsigned char)ext[2]) == 'i' && tolower((unsigned char)ext[3]) == 'p';
}

static int ci_strcmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int mod_item_cmp(const void *a, const void *b) {
    const ModItem *ma = (const ModItem *)a;
    const ModItem *mb = (const ModItem *)b;
    int c = ci_strcmp(ma->id, mb->id);
    if (c != 0) return c;
    return strcmp(ma->id, mb->id); /* deterministic tie-break when differing only by case */
}

static void mkdir_one(const char *dir) {
    CreateDirectoryA(dir, NULL);
}

static void mkdir_parents(const char *path) {
    char tmp[HOS_MOD_PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
#ifdef _WIN32
            if (p - tmp == 2 && tmp[1] == ':') continue;
#endif
            char saved = *p;
            *p = 0;
            mkdir_one(tmp);
            *p = saved;
        }
    }
}

static void mkdir_p(const char *dir) {
    mkdir_parents(dir);
    mkdir_one(dir);
}

static void rm_tree(const char *dir) {
    DWORD at = GetFileAttributesA(dir);
    if (at == INVALID_FILE_ATTRIBUTES) return;
    if (!(at & FILE_ATTRIBUTE_DIRECTORY)) {
        DeleteFileA(dir);
        return;
    }
    if (at & FILE_ATTRIBUTE_REPARSE_POINT) {
        RemoveDirectoryA(dir);
        return;
    }
    char pat[HOS_MOD_PATH_MAX];
    if (snprintf(pat, sizeof pat, "%s" MOD_SEP_S "*", dir) >= (int)sizeof pat) return;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char sub[HOS_MOD_PATH_MAX];
            if (snprintf(sub, sizeof sub, "%s" MOD_SEP_S "%s", dir, fd.cFileName) >= (int)sizeof sub) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryA(sub);
                else rm_tree(sub);
            } else {
                DeleteFileA(sub);
            }
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryA(dir);
}

static void resolve_paths(void) {
    if (g_root_resolved) return;
    g_root_resolved = 1;

    const char *env_mods = getenv("HOS_MODS");
    if (env_mods && env_mods[0]) {
        snprintf(g_mods_root, sizeof g_mods_root, "%s", env_mods);
    } else {
        char exe[HOS_MOD_PATH_MAX] = "";
        hos_game_path_a(exe, sizeof exe);
        char *slash = (char *)last_sep(exe);
        if (slash) {
            snprintf(slash + 1, sizeof exe - (size_t)(slash + 1 - exe), "mods");
            snprintf(g_mods_root, sizeof g_mods_root, "%s", exe);
        }
    }

    const char *env_cfg = getenv("HOS_MODS_CONFIG");
    if (env_cfg && env_cfg[0]) {
        snprintf(g_prefs_path, sizeof g_prefs_path, "%s", env_cfg);
    } else if (g_explicit_prefs[0]) {
        snprintf(g_prefs_path, sizeof g_prefs_path, "%s", g_explicit_prefs);
    } else if (hos_options_file() && hos_options_file()[0]) {
        snprintf(g_prefs_path, sizeof g_prefs_path, "%s", hos_options_file());
        char *slash = (char *)last_sep(g_prefs_path);
        if (slash) snprintf(slash + 1, sizeof g_prefs_path - (size_t)(slash + 1 - g_prefs_path), "longshot_mods.ini");
    } else if (g_mods_root[0]) {
        char parent[HOS_MOD_PATH_MAX];
        snprintf(parent, sizeof parent, "%s", g_mods_root);
        size_t n = strlen(parent);
        while (n > 1 && (parent[n - 1] == '/' || parent[n - 1] == '\\')) parent[--n] = 0;
        char *slash = (char *)last_sep(parent);
        if (slash) {
            *slash = 0;
            snprintf(g_prefs_path, sizeof g_prefs_path, "%s" MOD_SEP_S "longshot_mods.ini", parent);
        }
    }

    const char *env_cache = getenv("HOS_MODS_CACHE");
    if (env_cache && env_cache[0]) {
        snprintf(g_cache_dir, sizeof g_cache_dir, "%s", env_cache);
    } else if (g_explicit_cache[0]) {
        snprintf(g_cache_dir, sizeof g_cache_dir, "%s", g_explicit_cache);
    } else if (g_mods_root[0]) {
        char parent[HOS_MOD_PATH_MAX];
        snprintf(parent, sizeof parent, "%s", g_mods_root);
        size_t n = strlen(parent);
        while (n > 1 && (parent[n - 1] == '/' || parent[n - 1] == '\\')) parent[--n] = 0;
        char *slash = (char *)last_sep(parent);
        if (slash) {
            *slash = 0;
            snprintf(g_cache_dir, sizeof g_cache_dir, "%s" MOD_SEP_S "mod_cache", parent);
        }
    }
}

void hos_mods_set_paths(const char *prefs_file, const char *cache_dir) {
    if (prefs_file && prefs_file[0]) snprintf(g_explicit_prefs, sizeof g_explicit_prefs, "%s", prefs_file);
    if (cache_dir && cache_dir[0]) snprintf(g_explicit_cache, sizeof g_explicit_cache, "%s", cache_dir);
}

/* ---- Preferences persistence (longshot_mods.ini) ---- */
static void prefs_clear(void) {
    for (int i = 0; i < g_nprefs; i++) free(g_prefs[i].id);
    free(g_prefs);
    g_prefs = NULL;
    g_nprefs = g_cap_prefs = 0;
}

static int prefs_find(const char *id) {
    for (int i = 0; i < g_nprefs; i++) {
        if (strcmp(g_prefs[i].id, id) == 0) return i;
    }
    return -1;
}

static void prefs_set_mem(const char *id, int enabled) {
    int idx = prefs_find(id);
    if (idx >= 0) {
        g_prefs[idx].enabled = enabled ? 1 : 0;
        return;
    }
    if (g_nprefs == g_cap_prefs) {
        g_cap_prefs = g_cap_prefs ? g_cap_prefs * 2 : 32;
        g_prefs = (ModPref *)realloc(g_prefs, sizeof *g_prefs * (size_t)g_cap_prefs);
    }
    g_prefs[g_nprefs].id = _strdup(id);
    g_prefs[g_nprefs].enabled = enabled ? 1 : 0;
    g_nprefs++;
}

static void prefs_load(void) {
    prefs_clear();
    if (!g_prefs_path[0]) return;
    FILE *f = fopen(g_prefs_path, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (!len || line[0] == '#') continue;
        if (strncmp(line, "mod=", 4) == 0) {
            const char *val = line + 4;
            const char *tab = strchr(val, '\t');
            if (!tab || tab == val) continue;
            int en = (val[0] == '1' && tab == val + 1) ? 1 : (val[0] == '0' && tab == val + 1) ? 0 : -1;
            if (en >= 0 && tab[1]) prefs_set_mem(tab + 1, en);
        }
    }
    fclose(f);
}

static int prefs_save_atomic(char *err, size_t err_cap) {
    if (!g_prefs_path[0]) {
        if (err && err_cap) snprintf(err, err_cap, "No writable settings path");
        return 0;
    }
    mkdir_parents(g_prefs_path);
    char tmp[HOS_MOD_PATH_MAX];
    if (snprintf(tmp, sizeof tmp, "%s.new", g_prefs_path) >= (int)sizeof tmp) {
        if (err && err_cap) snprintf(err, err_cap, "Settings path too long");
        return 0;
    }
    FILE *f = fopen(tmp, "w");
    if (!f) {
        if (err && err_cap) snprintf(err, err_cap, "Cannot write settings (%s)", strerror(errno));
        return 0;
    }
    int write_ok = 1;
    if (fprintf(f, "# Longshot mod preferences\n") < 0) write_ok = 0;
    for (int i = 0; i < g_nprefs && write_ok; i++) {
        if (fprintf(f, "mod=%d\t%s\n", g_prefs[i].enabled ? 1 : 0, g_prefs[i].id) < 0) write_ok = 0;
    }
    if (fflush(f) != 0) write_ok = 0;
    if (fclose(f) != 0) write_ok = 0;
    if (!write_ok) {
        DeleteFileA(tmp);
        if (err && err_cap) snprintf(err, err_cap, "Failed writing settings (%s)", strerror(errno));
        return 0;
    }
#ifdef _WIN32
    if (!MoveFileExA(tmp, g_prefs_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD e = GetLastError();
        DeleteFileA(tmp);
        if (err && err_cap) snprintf(err, err_cap, "Failed saving settings (error %lu)", (unsigned long)e);
        return 0;
    }
#else
    if (rename(tmp, g_prefs_path) != 0) {
        int e = errno;
        unlink(tmp);
        if (err && err_cap) snprintf(err, err_cap, "Failed saving settings (%s)", strerror(e));
        return 0;
    }
#endif
    return 1;
}

static int is_loaded_id(const char *id) {
    for (int i = 0; i < g_nloaded; i++) {
        if (strcmp(g_loaded_ids[i], id) == 0) return 1;
    }
    return 0;
}

static void record_loaded_id(const char *id) {
    if (g_nloaded == g_cap_loaded) {
        g_cap_loaded = g_cap_loaded ? g_cap_loaded * 2 : 16;
        g_loaded_ids = (char **)realloc(g_loaded_ids, sizeof *g_loaded_ids * (size_t)g_cap_loaded);
    }
    g_loaded_ids[g_nloaded++] = _strdup(id);
}

/* ---- Discovery (folders + .zip/.ZIP up to depth 4) ---- */
static void add_mod_item(ModItem **arr, int *n, int *cap, const ModItem *item) {
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *arr = (ModItem *)realloc(*arr, sizeof **arr * (size_t)(*cap));
    }
    (*arr)[(*n)++] = *item;
}

static void scan_mods_dir(const char *dir, const char *rel, int depth, int parent_off,
                          ModItem **out_arr, int *out_n, int *out_cap) {
    if (depth > 0) {
        char probe[HOS_MOD_PATH_MAX];
        snprintf(probe, sizeof probe, "%s" MOD_SEP_S "romfs", dir);
        const DWORD ra = GetFileAttributesA(probe);
        const int has_romfs = ra != INVALID_FILE_ATTRIBUTES && (ra & FILE_ATTRIBUTE_DIRECTORY);
        snprintf(probe, sizeof probe, "%s" MOD_SEP_S "exefs", dir);
        const DWORD ea = GetFileAttributesA(probe);
        const int has_exefs = ea != INVALID_FILE_ATTRIBUTES && (ea & FILE_ATTRIBUTE_DIRECTORY);
        if (has_romfs || has_exefs) {
            ModItem m;
            memset(&m, 0, sizeof m);
            snprintf(m.id, sizeof m.id, "%s", rel);
            snprintf(m.path, sizeof m.path, "%s", dir);
            snprintf(m.name, sizeof m.name, "%s", rel);
            m.is_zip = 0;
            m.has_romfs = has_romfs;
            m.has_exefs = has_exefs;
            m.default_off = parent_off;
            if (!has_romfs && has_exefs) {
                m.status = HOS_MOD_INCOMPATIBLE;
                snprintf(m.reason, sizeof m.reason, "ExeFS only (not supported)");
            } else {
                m.status = HOS_MOD_OK;
            }
            add_mod_item(out_arr, out_n, out_cap, &m);
            return;
        }
    }
    if (depth >= 4) return;

    char pat[HOS_MOD_PATH_MAX];
    if (snprintf(pat, sizeof pat, "%s" MOD_SEP_S "*", dir) >= (int)sizeof pat) return;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char sub[HOS_MOD_PATH_MAX], sub_rel[512];
        if (snprintf(sub, sizeof sub, "%s" MOD_SEP_S "%s", dir, fd.cFileName) >= (int)sizeof sub) continue;
        if (snprintf(sub_rel, sizeof sub_rel, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName) >= (int)sizeof sub_rel) continue;
        const int own_off = parent_off || fd.cFileName[0] == '-' || fd.cFileName[0] == '_';
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            scan_mods_dir(sub, sub_rel, depth + 1, own_off, out_arr, out_n, out_cap);
        } else if (ends_with_zip(fd.cFileName)) {
            ModItem m;
            memset(&m, 0, sizeof m);
            snprintf(m.id, sizeof m.id, "%s", sub_rel);
            snprintf(m.path, sizeof m.path, "%s", sub);
            snprintf(m.name, sizeof m.name, "%s", fd.cFileName);
            m.is_zip = 1;
            m.default_off = 1; /* new ZIPs start disabled */
            ModZipInfo zi;
            int zrc = mod_zip_inspect(sub, &zi);
            m.file_count = zi.file_count;
            if (zrc == MOD_ZIP_OK) {
                m.status = HOS_MOD_OK;
                m.has_romfs = 1;
            } else if (zrc == MOD_ZIP_ERR_EXEFS_ONLY || zrc == MOD_ZIP_ERR_NO_ROMFS) {
                m.status = HOS_MOD_INCOMPATIBLE;
                snprintf(m.reason, sizeof m.reason, "%s", zi.reason);
            } else {
                m.status = HOS_MOD_INVALID;
                snprintf(m.reason, sizeof m.reason, "%s", zi.reason);
            }
            add_mod_item(out_arr, out_n, out_cap, &m);
        }
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

static void apply_prefs_and_loaded(ModItem *arr, int n) {
    for (int i = 0; i < n; i++) {
        int pidx = prefs_find(arr[i].id);
        arr[i].saved_enabled = (pidx >= 0) ? g_prefs[pidx].enabled : !arr[i].default_off;
        arr[i].loaded_enabled = is_loaded_id(arr[i].id);
    }
}

/* ---- ZIP cache management ---- */
static void cache_slot_name(const char *id, char out[32]) {
    uint64_t h = hash_str(id);
    snprintf(out, 32, "%016llx", (unsigned long long)h);
}

static int zip_stat_meta(const char *zip_path, uint64_t *out_size, int64_t *out_mtime) {
    struct stat st;
    if (stat(zip_path, &st) != 0) return 0;
    *out_size = (uint64_t)st.st_size;
    *out_mtime = (int64_t)st.st_mtime;
    return 1;
}

static int cache_is_ready(const char *slot_dir, const char *id, uint64_t zip_size, int64_t zip_mtime, uint64_t fingerprint) {
    char ready_path[HOS_MOD_PATH_MAX], romfs_dir[HOS_MOD_PATH_MAX];
    if (snprintf(ready_path, sizeof ready_path, "%s" MOD_SEP_S ".ready", slot_dir) >= (int)sizeof ready_path) return 0;
    if (snprintf(romfs_dir, sizeof romfs_dir, "%s" MOD_SEP_S "romfs", slot_dir) >= (int)sizeof romfs_dir) return 0;
    DWORD at = GetFileAttributesA(romfs_dir);
    if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    FILE *f = fopen(ready_path, "r");
    if (!f) return 0;
    char fid[512] = "";
    unsigned long long fsz = 0;
    long long fmt = 0;
    unsigned long long ffp = 0;
    char line[600];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (strncmp(line, "id=", 3) == 0) snprintf(fid, sizeof fid, "%s", line + 3);
        else if (strncmp(line, "size=", 5) == 0) fsz = strtoull(line + 5, NULL, 10);
        else if (strncmp(line, "mtime=", 6) == 0) fmt = strtoll(line + 6, NULL, 10);
        else if (strncmp(line, "fingerprint=", 12) == 0) ffp = strtoull(line + 12, NULL, 16);
    }
    fclose(f);
    return strcmp(fid, id) == 0 && (uint64_t)fsz == zip_size && (int64_t)fmt == zip_mtime && ffp == fingerprint;
}

static int prepare_zip_cache(ModItem *m) {
    if (!g_cache_dir[0]) {
        m->status = HOS_MOD_INVALID;
        snprintf(m->reason, sizeof m->reason, "No writable cache directory");
        return 0;
    }
    uint64_t zip_size = 0;
    int64_t zip_mtime = 0;
    if (!zip_stat_meta(m->path, &zip_size, &zip_mtime)) {
        m->status = HOS_MOD_INVALID;
        snprintf(m->reason, sizeof m->reason, "Cannot stat ZIP file");
        return 0;
    }
    uint64_t fingerprint = 0;
    if (!mod_zip_fingerprint(m->path, &fingerprint)) {
        m->status = HOS_MOD_INVALID;
        snprintf(m->reason, sizeof m->reason, "Cannot fingerprint ZIP file");
        return 0;
    }
    char slot[32];
    cache_slot_name(m->id, slot);
    char slot_dir[HOS_MOD_PATH_MAX], tmp_dir[HOS_MOD_PATH_MAX], old_dir[HOS_MOD_PATH_MAX];
    if (snprintf(slot_dir, sizeof slot_dir, "%s" MOD_SEP_S "%s", g_cache_dir, slot) >= (int)sizeof slot_dir ||
        snprintf(tmp_dir, sizeof tmp_dir, "%s" MOD_SEP_S "%s.tmp", g_cache_dir, slot) >= (int)sizeof tmp_dir ||
        snprintf(old_dir, sizeof old_dir, "%s" MOD_SEP_S "%s.old", g_cache_dir, slot) >= (int)sizeof old_dir) {
        m->status = HOS_MOD_INVALID;
        snprintf(m->reason, sizeof m->reason, "Cache path too long");
        return 0;
    }

    if (cache_is_ready(slot_dir, m->id, zip_size, zip_mtime, fingerprint)) {
        snprintf(m->cache_romfs, sizeof m->cache_romfs, "%s" MOD_SEP_S "romfs", slot_dir);
        return 1;
    }

    mkdir_p(g_cache_dir);
    rm_tree(tmp_dir);
    rm_tree(old_dir);

    char tmp_romfs[HOS_MOD_PATH_MAX];
    snprintf(tmp_romfs, sizeof tmp_romfs, "%s" MOD_SEP_S "romfs", tmp_dir);
    mkdir_p(tmp_romfs);
    ModZipInfo zi;
    if (mod_zip_extract(m->path, tmp_romfs, &zi) != MOD_ZIP_OK) {
        rm_tree(tmp_dir);
        m->status = (zi.status == MOD_ZIP_ERR_EXEFS_ONLY || zi.status == MOD_ZIP_ERR_NO_ROMFS)
                        ? HOS_MOD_INCOMPATIBLE : HOS_MOD_INVALID;
        snprintf(m->reason, sizeof m->reason, "%s", zi.reason);
        return 0;
    }

    char tmp_ready[HOS_MOD_PATH_MAX];
    snprintf(tmp_ready, sizeof tmp_ready, "%s" MOD_SEP_S ".ready", tmp_dir);
    FILE *rf = fopen(tmp_ready, "w");
    int wok = 0;
    if (rf) {
        wok = fprintf(rf, "id=%s\nsize=%llu\nmtime=%lld\nfingerprint=%016llx\nfiles=%d\n", m->id,
                      (unsigned long long)zip_size, (long long)zip_mtime,
                      (unsigned long long)fingerprint, zi.file_count) > 0;
        if (fflush(rf) != 0) wok = 0;
        if (fclose(rf) != 0) wok = 0;
    }
    if (!wok) {
        rm_tree(tmp_dir);
        m->status = HOS_MOD_INVALID;
        snprintf(m->reason, sizeof m->reason, "Cannot write cache stamp (out of space?)");
        return 0;
    }

    if (GetFileAttributesA(slot_dir) != INVALID_FILE_ATTRIBUTES) {
        if (!MoveFileA(slot_dir, old_dir)) rm_tree(slot_dir);
    }
    if (!MoveFileA(tmp_dir, slot_dir)) {
        rm_tree(tmp_dir);
        if (GetFileAttributesA(old_dir) != INVALID_FILE_ATTRIBUTES) MoveFileA(old_dir, slot_dir);
        m->status = HOS_MOD_INVALID;
        snprintf(m->reason, sizeof m->reason, "Cannot publish mod cache");
        return 0;
    }
    rm_tree(old_dir);
    snprintf(m->cache_romfs, sizeof m->cache_romfs, "%s" MOD_SEP_S "romfs", slot_dir);
    m->file_count = zi.file_count;
    return 1;
}

/* hos_main.c, once the image is loaded (image_path: kept for exefs patches, which are not applied here) */
void hos_mods_init(const char *image_path) {
    (void)image_path;
    resolve_paths();
    prefs_load();
    if (!g_mods_root[0] || GetFileAttributesA(g_mods_root) == INVALID_FILE_ATTRIBUTES) return;

    ModItem *arr = NULL;
    int n = 0, cap = 0;
    scan_mods_dir(g_mods_root, "", 0, 0, &arr, &n, &cap);
    if (!n) {
        hos_log("mods: none in %s (a mod: <name>\\romfs or <name>.zip)", g_mods_root);
        return;
    }
    qsort(arr, (size_t)n, sizeof *arr, mod_item_cmp);
    apply_prefs_and_loaded(arr, n);

    int active = 0;
    for (int i = 0; i < n; i++) {
        ModItem *m = &arr[i];
        if (m->status != HOS_MOD_OK) {
            hos_log("mods: %s: %s (%s)", m->id, m->status == HOS_MOD_INCOMPATIBLE ? "incompatible" : "invalid", m->reason);
            continue;
        }
        if (!m->saved_enabled) {
            hos_log("mods: %s is off", m->id);
            continue;
        }
        const char *romfs_dir = NULL;
        if (m->is_zip) {
            if (!prepare_zip_cache(m)) {
                hos_log("mods: %s: invalid (%s)", m->id, m->reason);
                continue;
            }
            romfs_dir = m->cache_romfs;
        } else {
            static char fdir[HOS_MOD_PATH_MAX];
            snprintf(fdir, sizeof fdir, "%s" MOD_SEP_S "romfs", m->path);
            romfs_dir = fdir;
            if (m->has_exefs)
                hos_log("mods: %s: exefs patches are left out (the code is compiled ahead of time)", m->id);
        }
        const int files = index_romfs(romfs_dir, "", 0);
        m->file_count = files;
        m->loaded_enabled = 1;
        record_loaded_id(m->id);
        active++;
        hos_log("mods: %s: %d RomFS files", m->id, files);
    }
    hos_log("mods: %d active of %d mods from %s: %zu RomFS entries", active, n, g_mods_root, table_n);

    AcquireSRWLockExclusive(&catalog_lock);
    free(g_mods);
    g_mods = arr;
    g_nmods = n;
    g_cap_mods = cap;
    ReleaseSRWLockExclusive(&catalog_lock);
}

const char *hos_mods_root(void) {
    resolve_paths();
    return g_mods_root;
}

void hos_mods_refresh(void) {
    resolve_paths();
    ModItem *arr = NULL;
    int n = 0, cap = 0;
    if (g_mods_root[0] && GetFileAttributesA(g_mods_root) != INVALID_FILE_ATTRIBUTES) {
        scan_mods_dir(g_mods_root, "", 0, 0, &arr, &n, &cap);
        if (n > 1) qsort(arr, (size_t)n, sizeof *arr, mod_item_cmp);
    }
    AcquireSRWLockExclusive(&catalog_lock);
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < g_nmods; j++) {
            if (!strcmp(arr[i].id, g_mods[j].id) && g_mods[j].status != HOS_MOD_OK &&
                g_mods[j].saved_enabled) {
                arr[i].status = g_mods[j].status;
                snprintf(arr[i].reason, sizeof arr[i].reason, "%s", g_mods[j].reason);
                break;
            }
        }
    }
    apply_prefs_and_loaded(arr, n);
    free(g_mods);
    g_mods = arr;
    g_nmods = n;
    g_cap_mods = cap;
    ReleaseSRWLockExclusive(&catalog_lock);
}

int hos_mods_count(void) {
    AcquireSRWLockShared(&catalog_lock);
    int n = g_nmods;
    ReleaseSRWLockShared(&catalog_lock);
    return n;
}

int hos_mods_info(int index, HosModInfo *out) {
    if (!out) return 0;
    AcquireSRWLockShared(&catalog_lock);
    int ok = (index >= 0 && index < g_nmods);
    if (ok) {
        const ModItem *m = &g_mods[index];
        memset(out, 0, sizeof *out);
        snprintf(out->id, sizeof out->id, "%s", m->id);
        snprintf(out->name, sizeof out->name, "%s", m->name);
        snprintf(out->reason, sizeof out->reason, "%s", m->reason);
        out->is_zip = m->is_zip;
        out->status = m->status;
        out->loaded_enabled = m->loaded_enabled;
        out->saved_enabled = m->saved_enabled;
        out->file_count = m->file_count;
    }
    ReleaseSRWLockShared(&catalog_lock);
    return ok;
}

int hos_mods_set_enabled(const char *id, int enabled, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    AcquireSRWLockExclusive(&catalog_lock);
    int index = -1;
    for (int i = 0; id && i < g_nmods; i++) if (!strcmp(g_mods[i].id, id)) { index = i; break; }
    if (index < 0) {
        ReleaseSRWLockExclusive(&catalog_lock);
        if (err && err_cap) snprintf(err, err_cap, "Mod no longer in list");
        return 0;
    }
    ModItem *m = &g_mods[index];
    if (m->status != HOS_MOD_OK && enabled) {
        if (err && err_cap) snprintf(err, err_cap, "%s", m->reason[0] ? m->reason : "Invalid mod");
        ReleaseSRWLockExclusive(&catalog_lock);
        return 0;
    }
    const int prev_pref_idx = prefs_find(m->id);
    const int had_prev = prev_pref_idx >= 0;
    const int prev_val = had_prev ? g_prefs[prev_pref_idx].enabled : m->saved_enabled;
    const int want = enabled ? 1 : 0;

    prefs_set_mem(m->id, want);
    if (!prefs_save_atomic(err, err_cap)) {
        if (had_prev) prefs_set_mem(m->id, prev_val);
        else if (g_nprefs > 0 && strcmp(g_prefs[g_nprefs - 1].id, m->id) == 0) {
            free(g_prefs[--g_nprefs].id);
        }
        ReleaseSRWLockExclusive(&catalog_lock);
        return 0;
    }
    m->saved_enabled = want;
    ReleaseSRWLockExclusive(&catalog_lock);
    return 1;
}

/* nn_fs.c: the mod file for a RomFS path ("UI/x.zs", no mount, no leading slash), or 0 */
int hos_mods_romfs(const char *rel, char *out, size_t cap) {
    char key[MAX_PATH];
    snprintf(key, sizeof key, "%s", rel);
    lower_slash(key);
    int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap);   /* prompts.c: the button prompts */
    int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap);   /* texts.c: the texts' PC wording */
    Entry *e = table_n ? find(key) : NULL;
    if (!e || e->is_dir) return hos_prompts_romfs(key, NULL, out, cap) || hos_texts_romfs(key, NULL, out, cap);
    const int merged = hos_prompts_romfs(key, e->host, out, cap);   /* (the size table: the prompts' entries merged in) */
    if (!merged) snprintf(out, cap, "%s", e->host);
    static volatile LONG logged;
    if (!e->logged && InterlockedIncrement(&logged) <= 200)
        hos_log("mods: %s <- %s%s", rel, e->host, merged ? " (with the button prompts' sizes merged in)" : "");
    e->logged = 1;
    return 1;
}

/* prompts.c: the mod file for this exact RomFS path, before the prompts' replacements */
int hos_mods_file(const char *rel, char *out, size_t cap) {
    char key[MAX_PATH];
    snprintf(key, sizeof key, "%s", rel);
    lower_slash(key);
    const Entry *e = table_n ? find(key) : NULL;
    if (!e || e->is_dir) return 0;
    snprintf(out, cap, "%s", e->host);
    return 1;
}

/* nn_fs.c, listing a RomFS folder: fn(arg, name, is_dir, size) for each mod entry directly in it that the game's own
   folder (base_dir, a host path; may not exist) does not have. Returns how many. */
int hos_mods_dir_extras(const char *rel, const char *base_dir, void (*fn)(void *, const char *, int, uint64_t),
                        void *arg) {
    if (!table_n) return 0;
    char prefix[MAX_PATH];
    snprintf(prefix, sizeof prefix, "%s", rel);
    lower_slash(prefix);
    size_t pn = strlen(prefix);
    while (pn && prefix[pn - 1] == '/') prefix[--pn] = 0;
    int n = 0;
    for (size_t i = 0; i < table_cap; i++) {
        const Entry *e = &table[i];
        if (!e->key) continue;
        const char *k = e->key;
        if (pn && (strncmp(k, prefix, pn) || k[pn] != '/')) continue;
        const char *name = pn ? k + pn + 1 : k;
        if (!*name || strchr(name, '/')) continue;   /* (deeper) */
        const char *real = last_sep(e->host);   /* (the name as the mod spells it) */
        real = real ? real + 1 : e->host;
        char base[MAX_PATH];
        snprintf(base, sizeof base, "%s\\%s", base_dir, real);
        if (GetFileAttributesA(base) != INVALID_FILE_ATTRIBUTES) continue;
        fn(arg, real, e->is_dir, e->size);
        n++;
    }
    return n;
}
