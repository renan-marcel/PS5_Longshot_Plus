/* Self-contained ZIP reader and Store/Deflate extractor for RomFS mods (host/mod_zip.h).
   Supports Store (method 0) and Deflate (method 8, RFC 1951) with streaming CRC32 verification. */
#include "mod_zip.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define zip_fseek64 _fseeki64
#define zip_ftell64 _ftelli64
#else
#include <sys/stat.h>
#include <unistd.h>
#define zip_fseek64 fseeko
#define zip_ftell64 ftello
#endif

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int ci_eq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    }
    return 1;
}

/* ---- CRC32 (IEEE 802.3) ---- */
static uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    static uint32_t table[256];
    static int ready = 0;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = 1;
    }
    crc ^= 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) crc = table[(crc ^ buf[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

/* ---- Portable UTF-8 directory creation ---- */
static int zip_mkdir_one(const char *path) {
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (wlen <= 0) return -1;
    wchar_t *wp = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wp) return -1;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wp, wlen);
    BOOL ok = CreateDirectoryW(wp, NULL);
    DWORD err = ok ? 0 : GetLastError();
    free(wp);
    return (ok || err == ERROR_ALREADY_EXISTS) ? 0 : -1;
#else
    if (mkdir(path, 0777) == 0 || errno == EEXIST) return 0;
    return -1;
#endif
}

static FILE *zip_fopen(const char *path, const char *mode) {
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    int mlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, mode, -1, NULL, 0);
    if (wlen <= 0 || mlen <= 0) return NULL;
    wchar_t *wp = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    wchar_t *wm = (wchar_t *)malloc((size_t)mlen * sizeof(wchar_t));
    if (!wp || !wm) { free(wp); free(wm); return NULL; }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wp, wlen);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, mode, -1, wm, mlen);
    FILE *f = _wfopen(wp, wm);
    free(wp);
    free(wm);
    return f;
#else
    return fopen(path, mode);
#endif
}

/* ---- RFC 1951 Streaming Deflate Decoder ---- */
typedef struct {
    FILE *in;
    uint64_t comp_rem;
    uint8_t inbuf[16384];
    size_t in_pos, in_len;
    uint32_t bit_buf;
    int bit_cnt;

    FILE *out;
    uint32_t crc;
    uint64_t out_total;
    uint64_t out_limit;
    uint8_t win[32768];
    size_t win_pos;
    int io_err;
} Inflate;

typedef struct {
    uint16_t counts[16];
    uint16_t symbols[320];
} HuffTable;

static int inf_fill(Inflate *z) {
    if (!z->comp_rem) return 0;
    size_t want = z->comp_rem < sizeof z->inbuf ? (size_t)z->comp_rem : sizeof z->inbuf;
    size_t got = fread(z->inbuf, 1, want, z->in);
    if (!got) return 0;
    z->in_pos = 0;
    z->in_len = got;
    z->comp_rem -= got;
    return 1;
}

static int inf_need_bits(Inflate *z, int n) {
    while (z->bit_cnt < n) {
        if (z->in_pos >= z->in_len && !inf_fill(z)) return 0;
        z->bit_buf |= (uint32_t)z->inbuf[z->in_pos++] << z->bit_cnt;
        z->bit_cnt += 8;
    }
    return 1;
}

static uint32_t inf_bits(Inflate *z, int n, int *ok) {
    if (!n) return 0;
    if (!inf_need_bits(z, n)) { *ok = 0; return 0; }
    uint32_t v = z->bit_buf & ((1u << n) - 1u);
    z->bit_buf >>= n;
    z->bit_cnt -= n;
    return v;
}

static void inf_align(Inflate *z) {
    int drop = z->bit_cnt & 7;
    z->bit_buf >>= drop;
    z->bit_cnt -= drop;
}

static int inf_flush_win(Inflate *z, size_t n) {
    if (!n) return 1;
    if (z->out_total + n > z->out_limit) return 0;
    z->crc = crc32_update(z->crc, z->win, n);
    if (fwrite(z->win, 1, n, z->out) != n) {
        z->io_err = 1;
        return 0;
    }
    z->out_total += n;
    return 1;
}

static int inf_emit(Inflate *z, uint8_t b) {
    if (z->out_total + z->win_pos >= z->out_limit) return 0;
    z->win[z->win_pos++] = b;
    if (z->win_pos == sizeof z->win) {
        if (!inf_flush_win(z, sizeof z->win)) return 0;
        z->win_pos = 0;
    }
    return 1;
}

static int huff_build(HuffTable *t, const uint8_t *lens, int nsyms) {
    uint16_t offs[16];
    memset(t->counts, 0, sizeof t->counts);
    for (int i = 0; i < nsyms; i++) {
        if (lens[i] > 15) return 0;
        t->counts[lens[i]]++;
    }
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= t->counts[len];
        if (left < 0) return 0;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (uint16_t)(offs[len] + t->counts[len]);
    for (int sym = 0; sym < nsyms; sym++) {
        if (lens[sym]) t->symbols[offs[lens[sym]]++] = (uint16_t)sym;
    }
    return 1;
}

static int huff_decode(Inflate *z, const HuffTable *t, int *ok) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        if (!inf_need_bits(z, 1)) { *ok = 0; return -1; }
        code |= (int)(z->bit_buf & 1u);
        z->bit_buf >>= 1;
        z->bit_cnt--;
        int count = t->counts[len];
        if (code >= first && code - first < count) return t->symbols[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    *ok = 0;
    return -1;
}

static int inf_decode_block(Inflate *z, const HuffTable *lit, const HuffTable *dist) {
    static const uint16_t len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t len_extra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t dist_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    int ok = 1;
    for (;;) {
        int sym = huff_decode(z, lit, &ok);
        if (!ok || sym < 0) return 0;
        if (sym < 256) {
            if (!inf_emit(z, (uint8_t)sym)) return 0;
        } else if (sym == 256) {
            return 1;
        } else {
            int lidx = sym - 257;
            if (lidx >= 29) return 0;
            uint32_t length = len_base[lidx] + inf_bits(z, len_extra[lidx], &ok);
            if (!ok) return 0;
            int dsym = huff_decode(z, dist, &ok);
            if (!ok || dsym < 0 || dsym >= 30) return 0;
            uint32_t distance = dist_base[dsym] + inf_bits(z, dist_extra[dsym], &ok);
            if (!ok || distance == 0 || distance > 32768u || distance > z->out_total + z->win_pos) return 0;
            for (uint32_t i = 0; i < length; i++) {
                size_t src = (z->win_pos - distance) & 32767u;
                if (!inf_emit(z, z->win[src])) return 0;
            }
        }
    }
}

static int inflate_stream(FILE *in, uint64_t comp_size, FILE *out, uint64_t expected_uncomp, uint32_t expected_crc,
                          int *io_err) {
    Inflate *z = (Inflate *)calloc(1, sizeof *z);
    if (!z) return 0;
    z->in = in;
    z->comp_rem = comp_size;
    z->out = out;
    z->out_limit = expected_uncomp;

    int ok = 1;
    int last = 0;
    while (!last) {
        last = (int)inf_bits(z, 1, &ok);
        uint32_t btype = inf_bits(z, 2, &ok);
        if (!ok) { ok = 0; break; }
        if (btype == 0) {
            inf_align(z);
            uint8_t hdr[4];
            for (int i = 0; i < 4; i++) hdr[i] = (uint8_t)inf_bits(z, 8, &ok);
            if (!ok) { ok = 0; break; }
            uint16_t len = rd16(hdr), nlen = rd16(hdr + 2);
            if ((unsigned)len + nlen != 0xffffu) { ok = 0; break; }
            for (uint16_t i = 0; i < len; i++) {
                uint8_t b = (uint8_t)inf_bits(z, 8, &ok);
                if (!ok || !inf_emit(z, b)) { ok = 0; break; }
            }
            if (!ok) break;
        } else if (btype == 1) {
            uint8_t ll[288], dl[32];
            for (int i = 0; i <= 143; i++) ll[i] = 8;
            for (int i = 144; i <= 255; i++) ll[i] = 9;
            for (int i = 256; i <= 279; i++) ll[i] = 7;
            for (int i = 280; i <= 287; i++) ll[i] = 8;
            memset(dl, 5, sizeof dl);
            HuffTable lit, dist;
            if (!huff_build(&lit, ll, 288) || !huff_build(&dist, dl, 32) || !inf_decode_block(z, &lit, &dist)) {
                ok = 0;
                break;
            }
        } else if (btype == 2) {
            static const uint8_t cl_order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            int hlit = (int)inf_bits(z, 5, &ok) + 257;
            int hdist = (int)inf_bits(z, 5, &ok) + 1;
            int hclen = (int)inf_bits(z, 4, &ok) + 4;
            if (!ok || hlit > 286) { ok = 0; break; }
            uint8_t cl_lens[19];
            memset(cl_lens, 0, sizeof cl_lens);
            for (int i = 0; i < hclen; i++) cl_lens[cl_order[i]] = (uint8_t)inf_bits(z, 3, &ok);
            if (!ok) { ok = 0; break; }
            HuffTable cl_tab;
            if (!huff_build(&cl_tab, cl_lens, 19)) { ok = 0; break; }
            uint8_t lens[320];
            int total = hlit + hdist;
            int idx = 0;
            while (idx < total) {
                int sym = huff_decode(z, &cl_tab, &ok);
                if (!ok || sym < 0) { ok = 0; break; }
                if (sym < 16) {
                    lens[idx++] = (uint8_t)sym;
                } else {
                    int rep = 0;
                    uint8_t val = 0;
                    if (sym == 16) {
                        if (idx == 0) { ok = 0; break; }
                        val = lens[idx - 1];
                        rep = 3 + (int)inf_bits(z, 2, &ok);
                    } else if (sym == 17) {
                        rep = 3 + (int)inf_bits(z, 3, &ok);
                    } else {
                        rep = 11 + (int)inf_bits(z, 7, &ok);
                    }
                    if (!ok || idx + rep > total) { ok = 0; break; }
                    while (rep--) lens[idx++] = val;
                }
            }
            if (!ok) break;
            HuffTable lit, dist;
            if (!lens[256] || !huff_build(&lit, lens, hlit) || !huff_build(&dist, lens + hlit, hdist) ||
                !inf_decode_block(z, &lit, &dist)) {
                ok = 0;
                break;
            }
        } else {
            ok = 0;
            break;
        }
    }

    if (ok && z->win_pos > 0 && !inf_flush_win(z, z->win_pos)) ok = 0;
    if (ok && (z->comp_rem || z->in_pos != z->in_len || z->out_total != expected_uncomp || z->crc != expected_crc)) ok = 0;
    if (io_err) *io_err = z->io_err;
    free(z);
    return ok;
}

/* ZIP metadata is bounded separately from the streamed file data. */
#define ZIP_PATH_MAX 1024
#define ZIP_CENTRAL_MAX (16u * 1024u * 1024u)
#define ZIP_ARCHIVE_MAX (3ull * 1024ull * 1024ull * 1024ull)
#define ZIP_BLOCK 32768

typedef struct {
    char *path;
    uint32_t compressed, size, crc;
    uint64_t offset;
    unsigned method, dir;
} ZipEntry;

typedef struct {
    uint64_t offset, size;
    unsigned count;
} ZipDirectory;

static int fail(ModZipInfo *info, int status, const char *reason) {
    info->status = status;
    snprintf(info->reason, sizeof info->reason, "%s", reason);
    return status;
}

static uint64_t fingerprint_bytes(uint64_t h, const uint8_t *buf, size_t size) {
    for (size_t i = 0; i < size; i++) h = (h ^ buf[i]) * 0x100000001b3ull;
    return h;
}

int mod_zip_fingerprint(const char *path, uint64_t *out) {
    FILE *f = zip_fopen(path, "rb");
    if (!f) return 0;
    uint8_t buf[ZIP_BLOCK];
    uint64_t hash = 0xcbf29ce484222325ull, total = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) && (total += n) <= ZIP_ARCHIVE_MAX)
        hash = fingerprint_bytes(hash, buf, n);
    const int ok = feof(f) && !ferror(f) && total <= ZIP_ARCHIVE_MAX;
    fclose(f);
    if (ok) *out = hash;
    return ok;
}

/* Reject device names and other Windows aliases even when a package is opened on a console. */
static int device_name(const char *part, size_t n) {
    static const char *const names[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", "CLOCK$"};
    const char *dot = memchr(part, '.', n);
    if (dot) n = (size_t)(dot - part);
    while (n && part[n - 1] == ' ') n--;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (n == strlen(names[i]) && ci_eq_n(part, names[i], n)) return 1;
    if (n < 4 || (!ci_eq_n(part, "COM", 3) && !ci_eq_n(part, "LPT", 3))) return 0;
    return (n == 4 && part[3] >= '0' && part[3] <= '9') ||
           (n == 5 && (uint8_t)part[3] == 0xc2 &&
            ((uint8_t)part[4] == 0xb9 || (uint8_t)part[4] == 0xb2 || (uint8_t)part[4] == 0xb3));
}

static int safe_part(const char *part, size_t n) {
    return n && n <= 255 && part[n - 1] != '.' && part[n - 1] != ' ' && !device_name(part, n);
}

static int normalize_name(const uint8_t *name, size_t n, char out[ZIP_PATH_MAX], unsigned *dir) {
    if (!n || n >= ZIP_PATH_MAX) return 0;
    size_t part = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned c = name[i];
        if (c < 32 || c == 127 || strchr(":*?\"<>|", (int)c)) return 0;
        if (c == '\\') c = '/';
        if (c == '/') {
            if (!safe_part(out + part, i - part)) return 0;
            part = i + 1;
        }
        out[i] = (char)c;
    }
    *dir = part == n;
    if (!*dir && !safe_part(out + part, n - part)) return 0;
    out[n - *dir] = 0;
    return 1;
}

static int directory_entry(unsigned creator, uint32_t attr, unsigned *dir) {
    if (attr & 0x0400u) return 0;   /* DOS reparse point */
    unsigned type = (attr >> 16) & 0170000u;
    if (type == 0120000u) return 0;   /* symbolic link */
    if (creator == 3 || creator == 19) {
        if (type && type != 0100000u && type != 0040000u) return 0;
        if (type == 0100000u && *dir) return 0;
    }
    if (type == 0040000u || (attr & 0x10u)) *dir = 1;
    return 1;
}

static int locate_directory(FILE *file, uint64_t size, ZipDirectory *cd, ModZipInfo *info) {
    const size_t tail = size < 65557 ? (size_t)size : 65557;
    uint8_t *buf = malloc(tail ? tail : 1);
    if (!buf) return fail(info, MOD_ZIP_ERR_IO, "Out of memory");
    int status = MOD_ZIP_ERR_CORRUPT;
    if (!zip_fseek64(file, (int64_t)(size - tail), SEEK_SET) && fread(buf, 1, tail, file) == tail) {
        for (int i = (int)tail - 22; i >= 0; i--) {
            const uint8_t *e = buf + i;
            if (rd32(e) != 0x06054b50u || (size_t)i + 22 + rd16(e + 20) != tail) continue;
            cd->offset = rd32(e + 16);
            cd->size = rd32(e + 12);
            cd->count = rd16(e + 10);
            if (rd16(e + 4) || rd16(e + 6) || rd16(e + 8) != cd->count ||
                cd->count == UINT16_MAX || cd->size == UINT32_MAX || cd->offset == UINT32_MAX)
                status = MOD_ZIP_ERR_UNSUPPORTED;
            else if (cd->offset + cd->size == size - tail + (unsigned)i)
                status = MOD_ZIP_OK;
            break;
        }
    }
    free(buf);
    if (status == MOD_ZIP_ERR_UNSUPPORTED) return fail(info, status, "ZIP64 or split archive");
    if (status != MOD_ZIP_OK) return fail(info, status, "Corrupt ZIP central directory");
    if (cd->count > MOD_ZIP_MAX_ENTRIES || cd->size > ZIP_CENTRAL_MAX)
        return fail(info, MOD_ZIP_ERR_LIMIT, "ZIP directory exceeds limits");
    return MOD_ZIP_OK;
}

static int local_entry(FILE *file, const uint8_t *e, uint64_t directory, uint64_t *data) {
    const uint64_t pos = rd32(e + 42);
    const unsigned n = rd16(e + 28), flags = rd16(e + 8);
    uint8_t header[30], name[ZIP_PATH_MAX];
    if (pos + sizeof header > directory || zip_fseek64(file, (int64_t)pos, SEEK_SET) ||
        fread(header, 1, sizeof header, file) != sizeof header || rd32(header) != 0x04034b50u ||
        rd16(header + 6) != flags || rd16(header + 8) != rd16(e + 10) || rd16(header + 26) != n)
        return 0;
    *data = pos + sizeof header + n + rd16(header + 28);
    if (*data + rd32(e + 20) > directory || n > sizeof name ||
        fread(name, 1, n, file) != n || memcmp(name, e + 46, n)) return 0;
    if (!(flags & 8))
        return rd32(header + 14) == rd32(e + 16) && rd32(header + 18) == rd32(e + 20) &&
               rd32(header + 22) == rd32(e + 24);

    /* Streamed ZIPs put CRC and sizes in a descriptor after the compressed bytes. */
    uint64_t end = *data + rd32(e + 20);
    uint8_t descriptor[16];
    if (end + 12 > directory || zip_fseek64(file, (int64_t)end, SEEK_SET) ||
        fread(descriptor, 1, 12, file) != 12) return 0;
    if (!memcmp(descriptor, e + 16, 12)) return 1;
    return rd32(descriptor) == 0x08074b50u && end + 16 <= directory &&
           fread(descriptor + 12, 1, 4, file) == 4 && !memcmp(descriptor + 4, e + 16, 12);
}

static int part_is(const char *part, size_t n, const char *name) {
    return n == strlen(name) && ci_eq_n(part, name, n);
}

static size_t romfs_root(const char *path, int *exefs) {
    const char *slash = strchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : strlen(path);
    if (part_is(path, n, "romfs")) return n;
    if (part_is(path, n, "exefs")) *exefs = 1;
    if (!slash || part_is(path, n, "__MACOSX")) return 0;
    const char *second = slash + 1;
    slash = strchr(second, '/');
    n = slash ? (size_t)(slash - second) : strlen(second);
    if (part_is(second, n, "exefs")) *exefs = 1;
    return part_is(second, n, "romfs") ? (size_t)(second - path) + n : 0;
}

/* Sort with components separated by a byte smaller than any name byte. This groups a
   directory and all its children, even when its spelling differs only in case. */
static int path_cmp(const void *a, const void *b) {
    const unsigned char *p = (const unsigned char *)((const ZipEntry *)a)->path;
    const unsigned char *q = (const unsigned char *)((const ZipEntry *)b)->path;
    for (;;) {
        int c = *p == '/' ? 1 : tolower(*p);
        int d = *q == '/' ? 1 : tolower(*q);
        if (c != d || !c) return c - d;
        p++, q++;
    }
}

static int path_collision(const ZipEntry *a, const ZipEntry *b) {
    const char *p = a->path, *q = b->path;
    int any_case_diff = 0;
    for (; *p && *q && tolower((uint8_t)*p) == tolower((uint8_t)*q); p++, q++) {
        if (*p != *q) any_case_diff = 1;
        if (*p == '/' && any_case_diff) return 1;
    }
    if (!*p && !*q) return 1;
    if (!*p && *q == '/') return !a->dir || any_case_diff;
    return 0;
}

static int parse_entries(FILE *file, const ZipDirectory *cd, const uint8_t *buf, ZipEntry *entries,
                         unsigned *used, ModZipInfo *info) {
    char root[ZIP_PATH_MAX] = "";
    int exefs = 0;
    size_t pos = 0, root_len = 0;
    for (unsigned i = 0; i < cd->count; i++) {
        if (pos + 46 > cd->size || rd32(buf + pos) != 0x02014b50u)
            return fail(info, MOD_ZIP_ERR_CORRUPT, "Corrupt ZIP entry header");
        const uint8_t *e = buf + pos;
        const unsigned name_len = rd16(e + 28);
        pos += 46u + name_len + rd16(e + 30) + rd16(e + 32);
        if (pos > cd->size) return fail(info, MOD_ZIP_ERR_CORRUPT, "Truncated ZIP entry");
        if (rd16(e + 34) || rd32(e + 20) == UINT32_MAX || rd32(e + 24) == UINT32_MAX || rd32(e + 42) == UINT32_MAX)
            return fail(info, MOD_ZIP_ERR_UNSUPPORTED, "ZIP64 or split archive");
        char name[ZIP_PATH_MAX];
        unsigned dir;
        if (!normalize_name(e + 46, name_len, name, &dir) || !directory_entry(e[5], rd32(e + 38), &dir))
            return fail(info, MOD_ZIP_ERR_PATH, "Unsafe path, link or special file");
        uint64_t offset;
        if (!local_entry(file, e, cd->offset, &offset))
            return fail(info, MOD_ZIP_ERR_CORRUPT, "Invalid ZIP local header or sizes");

        const size_t n = romfs_root(name, &exefs);
        if (!n || (!name[n] && !dir)) continue;
        if (root_len && (root_len != n || memcmp(root, name, n)))
            return fail(info, MOD_ZIP_ERR_MULTI_ROOT, "Multiple RomFS roots");
        if (!root_len) {
            memcpy(root, name, n);
            root_len = n;
        }
        if (!name[n]) continue;
        const char *path = name + n + 1;
        unsigned depth = 0;
        for (const char *p = path; *p; p++) depth += *p == '/';
        if (depth + dir > MOD_ZIP_MAX_DEPTH)
            return fail(info, MOD_ZIP_ERR_LIMIT, "RomFS directories exceed depth limit");

        const unsigned flags = rd16(e + 8), method = rd16(e + 10);
        const uint32_t compressed = rd32(e + 20), size = rd32(e + 24), crc = rd32(e + 16);
        if (flags & ~(2u | 4u | 8u | 0x800u) || (method != 0 && method != 8))
            return fail(info, MOD_ZIP_ERR_UNSUPPORTED, "Unsupported ZIP compression or encryption");
        if ((method == 0 && compressed != size) || (dir && (size || crc)))
            return fail(info, MOD_ZIP_ERR_CORRUPT, "Invalid ZIP entry size");
        if (size > MOD_ZIP_MAX_FILE_BYTES || info->total_bytes + size > MOD_ZIP_MAX_TOTAL_BYTES)
            return fail(info, MOD_ZIP_ERR_LIMIT, "RomFS extraction size exceeds limit");
        char *copy = strdup(path);
        if (!copy) return fail(info, MOD_ZIP_ERR_IO, "Out of memory");
        entries[(*used)++] = (ZipEntry){copy, compressed, size, crc, offset, method, dir};
        info->file_count += !dir;
        info->total_bytes += size;
    }
    if (pos != cd->size) return fail(info, MOD_ZIP_ERR_CORRUPT, "Corrupt ZIP directory size");
    if (!info->file_count)
        return fail(info, exefs ? MOD_ZIP_ERR_EXEFS_ONLY : MOD_ZIP_ERR_NO_ROMFS,
                    exefs ? "ExeFS only (not supported)" : "No files in RomFS");
    qsort(entries, *used, sizeof *entries, path_cmp);
    for (unsigned i = 1; i < *used; i++) {
        if (path_collision(&entries[i - 1], &entries[i]))
            return fail(info, MOD_ZIP_ERR_PATH, "Colliding RomFS paths");
    }
    return MOD_ZIP_OK;
}

static int store_stream(FILE *in, const ZipEntry *entry, FILE *out, uint8_t *buf, int *write_error) {
    uint32_t crc = 0;
    for (uint32_t left = entry->size; left;) {
        size_t n = left < ZIP_BLOCK ? left : ZIP_BLOCK;
        if (fread(buf, 1, n, in) != n) return 0;
        crc = crc32_update(crc, buf, n);
        if (fwrite(buf, 1, n, out) != n) return *write_error = 1, 0;
        left -= (uint32_t)n;
    }
    return crc == entry->crc;
}

static int extract_entry(FILE *in, const ZipEntry *entry, const char *dest, uint8_t *buf, ModZipInfo *info) {
    char path[ZIP_PATH_MAX - 3];   /* allow the index to append "\\*" and a terminator */
    const size_t start = strlen(dest) + 1;
    if (snprintf(path, sizeof path, "%s/%s", dest, entry->path) >= (int)sizeof path)
        return fail(info, MOD_ZIP_ERR_PATH, "Cache path too long");
    for (char *p = path + start; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (zip_mkdir_one(path)) return fail(info, MOD_ZIP_ERR_IO, "Cannot create cache directory");
        *p = '/';
    }
    if (zip_fseek64(in, (int64_t)entry->offset, SEEK_SET))
        return fail(info, MOD_ZIP_ERR_IO, "Cannot read ZIP entry");
    FILE *out = entry->dir ? NULL : zip_fopen(path, "wbx");
    if (!entry->dir && !out) return fail(info, MOD_ZIP_ERR_IO, "Cannot create cache file");
    int write_error = 0;
    const int valid = entry->method == 0 ? store_stream(in, entry, out, buf, &write_error) :
                      inflate_stream(in, entry->compressed, out, entry->size, entry->crc, &write_error);
    if (out && fclose(out)) write_error = 1;
    if (write_error || (entry->dir && zip_mkdir_one(path)))
        return fail(info, MOD_ZIP_ERR_IO, "Cannot write mod cache");
    return valid ? MOD_ZIP_OK : fail(info, MOD_ZIP_ERR_CRC, "CRC or decompression error");
}

static int zip_read(const char *path, const char *dest, ModZipInfo *info) {
    memset(info, 0, sizeof *info);
    FILE *file = zip_fopen(path, "rb");
    if (!file) return fail(info, MOD_ZIP_ERR_IO, "Cannot open ZIP");
    int64_t size = zip_fseek64(file, 0, SEEK_END) ? -1 : zip_ftell64(file);
    ZipDirectory cd = {0};
    if (size < 0) fail(info, MOD_ZIP_ERR_IO, "Cannot seek ZIP");
    else if ((uint64_t)size > ZIP_ARCHIVE_MAX) fail(info, MOD_ZIP_ERR_LIMIT, "ZIP archive exceeds size limit");
    else locate_directory(file, (uint64_t)size, &cd, info);
    if (info->status != MOD_ZIP_OK) {
        fclose(file);
        return info->status;
    }

    unsigned used = 0;
    uint8_t *central = malloc(cd.size ? (size_t)cd.size : 1);
    ZipEntry *entries = calloc(cd.count ? cd.count : 1, sizeof *entries);
    if (!central || !entries) fail(info, MOD_ZIP_ERR_IO, "Out of memory");
    else if (zip_fseek64(file, (int64_t)cd.offset, SEEK_SET) || fread(central, 1, (size_t)cd.size, file) != cd.size)
        fail(info, MOD_ZIP_ERR_IO, "Cannot read ZIP directory");
    else {
        info->central_stamp = fingerprint_bytes(0xcbf29ce484222325ull, central, (size_t)cd.size);
        parse_entries(file, &cd, central, entries, &used, info);
    }
    free(central);
    if (!info->status && dest) {
        uint8_t *buf = malloc(ZIP_BLOCK);
        if (!buf) fail(info, MOD_ZIP_ERR_IO, "Out of memory");
        else for (unsigned i = 0; i < used; i++)
            if (extract_entry(file, &entries[i], dest, buf, info) != MOD_ZIP_OK) break;
        free(buf);
    }
    for (unsigned i = 0; i < used; i++) free(entries[i].path);
    free(entries);
    fclose(file);
    return info->status;
}

int mod_zip_inspect(const char *path, ModZipInfo *info) { return zip_read(path, NULL, info); }
int mod_zip_extract(const char *path, const char *dest, ModZipInfo *info) { return zip_read(path, dest, info); }
