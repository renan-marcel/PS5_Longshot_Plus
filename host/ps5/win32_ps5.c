#include "../../gpu/vk/zone_boost.h"
#include "mem_arena/ps5_dm_pool.h"
/* PS5: the Win32 calls host/posix/win32_posix.c leaves to the console (host/ps5/win32_ps5.h): memory, thread and fiber
   stacks, futexes, modules and the process's exit. Built into the PS5 executable only (ps5/build.py).

   Memory. The guest window [HOS_PS5_GUEST_LO, HOS_PS5_GUEST_HI) is reserved in 16 GiB pieces (the most the console was
   measured to grant at a hint: PS5_PayloadSDK platform/docs/PROBE.md, "Virtual space") and committed in 64 KiB units,
   one state byte each. A commit maps direct memory taken from blocks of 64 MiB or more (one allocation per block, not
   per unit: a run of units is one mapping), read-write for the CPU and the GPU: the Vulkan back end imports the game's
   pools from these pages (VK_EXT_external_memory_host), and RADV's import grants GPU access the same way, so a later
   protection change here must keep the GPU bits or the GPU faults on the pool. A committed unit is never committed
   again (that would be a protection change too) and never given back: discards zero in place (host/hos_main.c
   hos_posix_guest_discard). Anything VirtualAlloc reserves outside the window is the platform layer's ps5_vrange. */
#define _GNU_SOURCE
#include <windows.h>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <pthread.h>
#include <pthread_np.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/umtx.h>

#include <ps5platform/kernel.h>
#include <ps5platform/shm.h>
#include <ps5platform/heap.h>

#include "win32_ps5.h"
#include "zero_first.h"

#undef dlopen
#undef dlsym
#undef dlclose

int sceSystemServiceLoadExec(const char *path, const char *const *argv);
int sceKernelUsleep(unsigned microseconds);
int32_t sceKernelMprotect(const void *address, size_t bytes, int protection);

#define UNIT 0x10000ULL                       /* commit granularity: Windows' allocation granularity */
#define PIECE (16ULL << 30)                   /* reservation step */
#define BLOCK (64ULL << 20)                   /* smallest direct-memory block taken for guest pages */
#define GPU_RW 0x30                           /* the kernel's GPU read and write protection bits (RADV's own mappings) */
#define DIRECT_TYPE 12                        /* write-back, CPU and GPU coherent: RADV's and ProsperoEden's guest type */
#define GUEST_UNITS ((HOS_PS5_GUEST_HI - HOS_PS5_GUEST_LO) / UNIT)
#define LAZY_COMMIT (64ULL << 20)

static DWORD set_error(DWORD e) { SetLastError(e); return e; }
int sceKernelDebugOutText(int channel, const char *text);
/* A line straight to klog: standard error goes through the platform layer's pipe and thread, which a crash outruns */
void hos_ps5_klog_now(const char *fmt, ...) {
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n] = '\n', line[n + 1] = 0;
    sceKernelDebugOutText(0, line);
}
/* (host/ps5/trace_ps5.c: a line in /app0/longshot_trace.txt, on the disk when it returns) */
void hos_ps5_trace(const char *fmt, ...);
void hos_ps5_trace_start(void);

/* ---- the guest window ---------------------------------------------------------------------------------------- */
enum { U_RESERVED = 0, U_COMMITTED = 1 };
static uint8_t *unit_state;                   /* GUEST_UNITS bytes, made with the reservation */
static uint8_t *unit_ahead;                   /* (HOS_PS5_ZERO_SCAN) 1: backed by hos_ps5_commit_now, not by a touch */
static int64_t *unit_phys;                    /* a committed unit's direct memory (for its decommit) */
static uint64_t *unit_dm_handle;              /* (LONGSHOT_DM_OFFSET_ALLOCATOR) ps5_dm_pool handle per unit */
static int64_t *free_units;                   /* direct memory of decommitted units, taken first by the next commits */
static size_t free_count, free_cap;
static int window_reserved;
static pthread_mutex_t window_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t block_next, block_end;         /* direct memory of the current block not mapped yet */
static uint64_t committed_bytes;
static uint64_t reused_bytes, decommitted_bytes;   /* (window_lock: commits taken from free_units, and all given back to it) */
static size_t g_free_units_bytes;
static uint64_t g_released_dm_bytes;
static uint64_t g_trim_runs;

static int dm_offset_allocator_on(void) {
    static int cached = -1;
    if (cached == -1) {
        const char *e = getenv("LONGSHOT_DM_OFFSET_ALLOCATOR");
        cached = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
    }
    return cached;
}

static int free_units_keep_mb(void) {
    static int cached = -2;
    if (cached == -2) {
        const char *e = getenv("LONGSHOT_FREE_UNITS_KEEP_MB");
        if (e && *e) {
            char *end = NULL;
            long v = strtol(e, &end, 10);
            cached = (end != e && v >= 0) ? (int)v : -1;
        } else {
            cached = -1;
        }
    }
    return cached;
}

static size_t free_units_min_run_units(void) {
    static size_t cached = 0;
    if (!cached) {
        const char *e = getenv("LONGSHOT_FREE_UNITS_MIN_RUN_MB");
        long mb = 2;
        if (e && *e) {
            char *end = NULL;
            long v = strtol(e, &end, 10);
            if (end != e && v >= 0) mb = v;
        }
        cached = mb > 0 ? ((size_t)mb << 20) / UNIT : 1;
    }
    return cached;
}

static int in_window(uintptr_t lo, uintptr_t hi) { return lo >= HOS_PS5_GUEST_LO && hi <= HOS_PS5_GUEST_HI && lo < hi; }

static int reserve_window(void) {
    if (window_reserved) return 1;
    unit_state = calloc(GUEST_UNITS, 1);
    unit_phys = calloc(GUEST_UNITS, sizeof *unit_phys);
    if (!unit_state || !unit_phys) return 0;
    if (dm_offset_allocator_on()) {
        unit_dm_handle = calloc(GUEST_UNITS, sizeof *unit_dm_handle);
        if (!unit_dm_handle) return 0;
    }
    for (uintptr_t at = HOS_PS5_GUEST_LO; at < HOS_PS5_GUEST_HI; at += PIECE) {
        const int r = ps5_vrange_reserve_at((void *)at, PIECE);
        if (r) {
            fprintf(stderr, "[ps5] the guest window: %#llx+16 GiB not reserved (%#x)\n", (unsigned long long)at, (unsigned)r);
            for (uintptr_t back = HOS_PS5_GUEST_LO; back < at; back += PIECE) ps5_vrange_release((void *)back, PIECE);
            free(unit_state), unit_state = NULL;
            return 0;
        }
    }
    window_reserved = 1;
    fprintf(stderr, "[ps5] the guest window: %#llx..%#llx reserved\n", (unsigned long long)HOS_PS5_GUEST_LO,
            (unsigned long long)HOS_PS5_GUEST_HI);
    return 1;
}

/* n bytes of direct memory, contiguous in the current block or a new one of at least BLOCK; -1 when there is none */
static int64_t direct_take(uint64_t n, uint64_t *got) {
    if (block_next >= block_end) {
        uint64_t size = n > BLOCK ? (n + BLOCK - 1) & ~(BLOCK - 1) : BLOCK;
        if (size > (1ULL << 30)) size = 1ULL << 30;   /* (a large commit takes 1 GiB blocks, one after another) */
        int64_t at = 0;
        /* (fragmented: smaller, down to one unit. In Hyrule Castle Town 842 MiB were free in 203 pieces, the largest
           under a block: a commit of 37 MiB found "no direct memory left" and the game wrote to the page it did not get) */
        while (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), size, UNIT, DIRECT_TYPE, &at)) {
            if (size <= UNIT) return -1;
            size = (size / 2 + UNIT - 1) & ~(UNIT - 1);
        }
        block_next = at, block_end = at + (int64_t)size;
    }
    const uint64_t left = (uint64_t)(block_end - block_next);
    *got = n < left ? n : left;
    const int64_t at = block_next;
    block_next += (int64_t)*got;
    return at;
}

static double now_ms(void);
/* (zero_first.h: the kernel's two calls. A mapping of this thread's own has no GPU bits and no fixed place) */
static int guest_map(void **at, uint64_t size, int64_t phys, int fixed) {
    return sceKernelMapDirectMemory(at, size, PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | (fixed ? GPU_RW : 0),
                                    fixed ? PS5_KERNEL_MAP_FIXED : 0, phys, UNIT);
}
static int guest_unmap(void *at, uint64_t size) { return sceKernelMunmap(at, size); }
/* HOS_PS5_ZERO_FIRST=0: a unit's memory is zeroed after it is mapped where the game looks, as it was (zero_first.h says
   what that lost). Asked at every commit until it says 0: the first commits come before longshot_env.txt is read */
static int zero_first_on(void) {
    static int off;
    if (!off) {
        const char *e = getenv("HOS_PS5_ZERO_FIRST");
        if (e && !strcmp(e, "0")) off = 1;
    }
    return !off;
}
/* (a test) HOS_PS5_ZERO_WAIT_US=<microseconds>: that long passes before a unit's zeros are written, in either order. With
   the order as it was (HOS_PS5_ZERO_FIRST=0) it widens the time in which the game reaches the unit before its zeros, to
   see whether the stores lost there are what ends the game as a save loads; with the order on there is no such time */
static void zero_wait(void) {
    const char *e = getenv("HOS_PS5_ZERO_WAIT_US");
    const int us = e ? atoi(e) : 0;
    if (us <= 0) return;
    const double until = now_ms() + us / 1000.0;
    while (now_ms() < until) {}
}
static uint64_t commit_maps, commit_late, commit_say = 4096;   /* (mappings made; zeroed after they were mapped; the next count said) */
static double commit_ms_all;
/* Maps fresh zeroed memory over every reserved unit of [lo, hi); window_lock held */
static int commit_units(uintptr_t lo, uintptr_t hi) {
    const double commit_t0 = now_ms();
    uint64_t commit_bytes = 0;
    uint64_t u = (lo - HOS_PS5_GUEST_LO) / UNIT;
    const uint64_t end = (hi - HOS_PS5_GUEST_LO + UNIT - 1) / UNIT;
    while (u < end) {
        if (unit_state[u] == U_COMMITTED) { u++; continue; }
        uint64_t run = u;
        while (run < end && unit_state[run] != U_COMMITTED) run++;
        uint64_t need = (run - u) * UNIT;
        while (need) {
            uint64_t got = 0;
            int64_t phys = -1;
            uint64_t dm_handle = 0;
            if (dm_offset_allocator_on()) {
                dm_alloc_t da = {0, 0};
                const uint64_t large_thresh = 2ULL << 20;
                uint64_t ask = (need >= large_thresh) ? (need & ~(large_thresh - 1)) : UNIT;
                int rc = ps5_dm_pool_alloc(ask, &da);
                if (rc != 0 && ask > UNIT) {
                    ask = UNIT;
                    rc = ps5_dm_pool_alloc(ask, &da);
                }
                if (rc != 0) return 0;
                phys = (int64_t)da.phys_addr;
                dm_handle = da.handle;
                got = ask;
                if ((dm_handle & (1ULL << 63)) == 0)
                    __atomic_add_fetch(&reused_bytes, got, __ATOMIC_RELAXED);
            } else if (free_count) {   /* (decommitted units' memory, again: as many as lie one after another, in one mapping; a run
                                   was pushed lowest first, so it comes off the top highest first) */
                uint64_t k = 1;
                while (k < need / UNIT && k < free_count && free_units[free_count - 1 - k] == free_units[free_count - k] - (int64_t)UNIT) k++;
                free_count -= k;
                __atomic_store_n(&g_free_units_bytes, free_count * UNIT, __ATOMIC_RELAXED);
                phys = free_units[free_count], got = k * UNIT;
                __atomic_add_fetch(&reused_bytes, got, __ATOMIC_RELAXED);   /* (logs/memory.txt's "pool" line) */
            } else phys = direct_take(need, &got);
            if (phys < 0) return 0;   /* (commit_units_wait says so) */
            void *want = (void *)(HOS_PS5_GUEST_LO + u * UNIT);
            /* (zeroed before the game can reach it: the kernel hands direct memory out as it was left, PROBE.md, and a
               store another thread made between the mapping and the zeros was wiped: zero_first.h) */
            int r = 0;
            const int how = ps5_map_zeroed(want, got, phys, zero_first_on(), guest_map, guest_unmap, zero_wait, &r);
            commit_maps++, commit_late += how == 2;
            if (!how) {
                if (dm_offset_allocator_on())
                    ps5_dm_pool_free((dm_alloc_t){(off_t)phys, dm_handle}, got);
                hos_ps5_klog_now("[ps5] guest commit: mapping %#llx+%#llx failed (%#x)", (unsigned long long)(uintptr_t)want,
                                 (unsigned long long)got, (unsigned)r);
                return 0;
            }
            for (uint64_t k = 0; k < got / UNIT; k++) {
                unit_phys[u + k] = phys + (int64_t)(k * UNIT);
                if (unit_dm_handle) unit_dm_handle[u + k] = dm_handle;
                __atomic_store_n(&unit_state[u + k], U_COMMITTED, __ATOMIC_RELEASE);
            }
            committed_bytes += got;
            commit_bytes += got;
            u += got / UNIT, need -= got;
        }
    }
    if (now_ms() - commit_t0 >= 20)
        hos_ps5_klog_now("[ps5] guest commit: %llu MiB backed in %.0f ms", (unsigned long long)(commit_bytes >> 20), now_ms() - commit_t0);
    commit_ms_all += now_ms() - commit_t0;
    if (commit_maps >= commit_say) {   /* (what the commits cost so far, and how many were zeroed in the game's sight) */
        hos_ps5_klog_now("[ps5] guest commit: %llu mappings so far in %.0f ms, %llu of them zeroed after they were mapped",
                         (unsigned long long)commit_maps, commit_ms_all, (unsigned long long)commit_late);
        while (commit_say <= commit_maps) commit_say *= 2;
    }
    return 1;
}

/* commit_units, waiting for memory when there is none: the game gives an area's pages back while it loads the next (leaving
   Hyrule Castle Town a worker's page found none with 85 MiB free, and the game was gone), the renderer's emptied blocks and
   the heap's free segments go back too. Tried again for up to 10 s before the caller is told no; window_lock held on
   entry and on return, not while waiting */
static int commit_units_wait(uintptr_t lo, uintptr_t hi) {
    for (int tries = 0;; tries++) {
        if (commit_units(lo, hi)) {
            if (tries) hos_ps5_klog_now("[ps5] guest commit: memory found after %d ms", tries * 20);
            return 1;
        }
        if (!tries || tries == 500)
            hos_ps5_klog_now("[ps5] guest commit: no direct memory left (%llu MiB committed)%s",
                             (unsigned long long)(committed_bytes >> 20), tries ? "" : ": waiting for some");
        if (tries == 500) return 0;
        pthread_mutex_unlock(&window_lock);
#ifdef PS5_HEAP_TRIM
        if (!tries) ps5_heap_trim();
#endif
        sceKernelUsleep(20000);
        pthread_mutex_lock(&window_lock);
    }
}

int hos_ps5_unit_backed(uintptr_t addr);

/* Guest memory the game gave back: each whole committed unit in [lo, hi) is unmapped and reserved again, its direct
   memory kept for the next commits; the parts of units only partly inside read as zero. Without it every scene the game
   loaded added memory it never returned: 7.1 GB of guest pages when Link's house loaded, and the next page found none.
   Pages a GPU import holds never come here (host/hos_mem.c keeps and zeroes those). */
_Thread_local const char *hos_ps5_decommit_why;
/* (longshot) HOS_PS5_DECOMMIT_WATCH=1: each give-back of whole units is asked of the renderer first (rx_guest_discard with no
   run handed back: the bytes a GPU import, or a pool of the game's the GPU reads, still holds in it), and a give-back of
   memory the GPU may still read goes into logs/decommit_watch.txt with its caller: unmapped under the GPU, a page the GPU
   reads faults, which stops it. =2: such units are zeroed and kept instead, as host/hos_mem.c does with what an import holds.
   The heap's give-back asks inside rx_guest_discard already, its locks held: not again (rx_guest_discard_active) */
void hos_ps5_logfile(const char *name, const char *line);   /* (host/ps5/ps5_logfile.c) */
int rx_guest_discard_active(void);
int64_t rx_guest_discard(uint64_t lo, uint64_t hi, void (*free_run)(void *ctx, uint64_t run_lo, uint64_t run_hi), void *ctx);
static int decommit_watch_mode(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *e = getenv("HOS_PS5_DECOMMIT_WATCH");
        mode = e && *e >= '1' && *e <= '2' ? *e - '0' : 0;
    }
    return mode;
}
static int decommit_watched(uintptr_t ulo, uintptr_t uhi) {   /* (1: keep the units, zeroed) */
    const char *why = hos_ps5_decommit_why ? hos_ps5_decommit_why : "unnamed";
    hos_ps5_decommit_why = NULL;
    const int mode = decommit_watch_mode();
    if (!mode || rx_guest_discard_active()) return 0;
    static uint64_t asked, held_n, held_bytes;
    const int64_t held = rx_guest_discard(ulo, uhi, NULL, NULL);
    const uint64_t n = __atomic_add_fetch(&asked, 1, __ATOMIC_RELAXED);
    if (held > 0) {
        const uint64_t k = __atomic_add_fetch(&held_n, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&held_bytes, (uint64_t)held, __ATOMIC_RELAXED);
        if (k <= 4000) {
            char line[256];
            snprintf(line, sizeof line, "t=%.1f %s: %#llx+%#llx, %lld KB of it a GPU import or pool holds%s", now_ms() / 1000.0,
                     why, (unsigned long long)ulo, (unsigned long long)(uhi - ulo), (long long)(held >> 10),
                     mode == 2 ? ": kept, zeroed" : ": given back");
            hos_ps5_logfile("decommit_watch.txt", line);
        }
    }
    if (n % 2000 == 0) {
        char line[160];
        snprintf(line, sizeof line, "t=%.1f %llu give-backs asked, %llu of them held by the GPU (%llu MB)", now_ms() / 1000.0,
                 (unsigned long long)n, (unsigned long long)__atomic_load_n(&held_n, __ATOMIC_RELAXED),
                 (unsigned long long)(__atomic_load_n(&held_bytes, __ATOMIC_RELAXED) >> 20));
        hos_ps5_logfile("decommit_watch.txt", line);
    }
    if (held <= 0 || mode != 2) return 0;
    for (uintptr_t at = ulo; at < uhi; at += UNIT)   /* (zeroed where backed: a unit not backed reads as zero already) */
        if (hos_ps5_unit_backed(at)) memset((void *)at, 0, UNIT);
    return 1;
}
int hos_ps5_decommit(void *addr, size_t size) {
    const uintptr_t lo = (uintptr_t)addr, hi = lo + size;
    if (!size || !window_reserved || !in_window(lo, hi)) return 0;
    const uintptr_t ulo = (lo + UNIT - 1) & ~(uintptr_t)(UNIT - 1), uhi = hi & ~(uintptr_t)(UNIT - 1);
    if (ulo >= uhi) {   /* (no whole unit) */
        hos_ps5_decommit_why = NULL;
        if (hos_ps5_unit_backed(lo) && hos_ps5_unit_backed(hi - 1)) memset(addr, 0, size);
        return 1;
    }
    if (decommit_watched(ulo, uhi)) {   /* (=2: the GPU may read them: zeroed, the parts of units only partly inside too) */
        if (lo < ulo && hos_ps5_unit_backed(lo)) memset(addr, 0, ulo - lo);
        if (uhi < hi && hos_ps5_unit_backed(uhi)) memset((void *)uhi, 0, hi - uhi);
        return 1;
    }
    if (lo < ulo && hos_ps5_unit_backed(lo)) memset(addr, 0, ulo - lo);
    if (uhi < hi && hos_ps5_unit_backed(uhi)) memset((void *)uhi, 0, hi - uhi);
    /* (a run of committed units at a time, not a unit: two system calls a 64 KiB unit under the window's lock were 1.3 s of
       45 while a scene was up, and the game stood still for 1.8 s whenever it gave a large region back) */
    const double t0 = now_ms();
    uint64_t units = 0;
    const int use_oa = dm_offset_allocator_on();
    pthread_mutex_lock(&window_lock);
    for (uintptr_t at = ulo; at < uhi;) {
        uint64_t u = (at - HOS_PS5_GUEST_LO) / UNIT;
        if (unit_state[u] != U_COMMITTED) { at += UNIT; continue; }
        uint64_t n = 1;
        while (at + n * UNIT < uhi && unit_state[u + n] == U_COMMITTED) n++;
        if (!use_oa && free_count + n > free_cap) {
            size_t cap = free_cap ? free_cap * 2 : 65536;
            while (cap < free_count + n) cap *= 2;
            int64_t *grown = realloc(free_units, cap * sizeof *grown);
            if (!grown) { memset((void *)at, 0, n * UNIT); at += n * UNIT; continue; }   /* (no room to keep them: zeroed and kept) */
            free_units = grown, free_cap = cap;
        }
        for (uint64_t k = 0; k < n; k++) __atomic_store_n(&unit_state[u + k], U_RESERVED, __ATOMIC_RELEASE);
        void *place = (void *)at;
        if (sceKernelMunmap(place, n * UNIT) != 0 ||
            sceKernelReserveVirtualRange(&place, n * UNIT, PS5_KERNEL_MAP_FIXED, UNIT) != 0 || place != (void *)at) {
            hos_ps5_klog_now("[ps5] guest decommit: %#llx+%#llx could not be reserved again", (unsigned long long)at,
                             (unsigned long long)(n * UNIT));
            at += n * UNIT;
            continue;   /* (their memory is lost to the game; the units read as reserved and are backed afresh if touched) */
        }
        if (use_oa) {
            for (uint64_t k = 0; k < n; k++)
                ps5_dm_pool_free((dm_alloc_t){(off_t)unit_phys[u + k], unit_dm_handle[u + k]}, UNIT);
        } else {
            for (uint64_t k = 0; k < n; k++) free_units[free_count++] = unit_phys[u + k];
            __atomic_store_n(&g_free_units_bytes, free_count * UNIT, __ATOMIC_RELAXED);
        }
        committed_bytes -= n * UNIT;
        __atomic_add_fetch(&decommitted_bytes, n * UNIT, __ATOMIC_RELAXED);
        units += n;
        at += n * UNIT;
    }
    size_t retained = free_count * UNIT;
    pthread_mutex_unlock(&window_lock);
    if (now_ms() - t0 >= 20) hos_ps5_klog_now("[ps5] guest decommit: %llu MiB given back in %.0f ms", (unsigned long long)(units * UNIT >> 20), now_ms() - t0);
    const int keep_mb = free_units_keep_mb();
    if (use_oa) {
        dm_pool_stats_t st;
        ps5_dm_pool_stats(&st);
        retained = st.small_slabs_bytes - st.small_used_bytes;
        const size_t keep_bytes = (keep_mb >= 0) ? ((size_t)keep_mb << 20) : (32ULL << 20);
        if (retained > keep_bytes + (16ULL << 20))
            hos_ps5_trim_free_units(keep_bytes);
    } else if (keep_mb >= 0) {
        const size_t keep_bytes = (size_t)keep_mb << 20;
        if (retained > keep_bytes + (16ULL << 20))
            hos_ps5_trim_free_units(keep_bytes);
    }
    return 1;
}

typedef struct {
    int64_t addr;
    size_t units;
    int release;
} DmRun;

static int cmp_i64_asc(const void *a, const void *b) {
    const int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static int cmp_run_desc(const void *a, const void *b) {
    const DmRun *x = (const DmRun *)a, *y = (const DmRun *)b;
    if (x->units != y->units) return x->units > y->units ? -1 : 1;
    return (x->addr > y->addr) - (x->addr < y->addr);
}

size_t hos_ps5_trim_free_units(size_t keep_bytes) {
    if (dm_offset_allocator_on()) {
        const size_t keep_slabs = (keep_bytes > 0) ? 1u : 0u;
        const size_t released = ps5_dm_pool_trim(keep_slabs);
        if (released > 0) {
            __atomic_add_fetch(&g_released_dm_bytes, (uint64_t)released, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_trim_runs, (uint64_t)(released / (8ULL << 20)), __ATOMIC_RELAXED);
        }
        return released;
    }
    const int keep_mb = free_units_keep_mb();
    if (keep_mb < 0) return 0;
    if (keep_bytes == (size_t)-1) keep_bytes = (size_t)keep_mb << 20;
    /* Emergency drain (keep_bytes == 0) must also release <2 MiB runs so small fragments do not stay trapped. */
    const size_t min_run = (keep_bytes == 0) ? 1 : free_units_min_run_units();

    pthread_mutex_lock(&window_lock);
    const size_t retained_bytes = free_count * UNIT;
    if (retained_bytes <= keep_bytes || !free_count) {
        pthread_mutex_unlock(&window_lock);
        return 0;
    }

    qsort(free_units, free_count, sizeof *free_units, cmp_i64_asc);

    DmRun *runs = malloc(free_count * sizeof *runs);
    if (!runs) {
        pthread_mutex_unlock(&window_lock);
        return 0;
    }
    size_t nruns = 0;
    for (size_t i = 0; i < free_count; ) {
        size_t len = 1;
        while (i + len < free_count && free_units[i + len] == free_units[i + len - 1] + (int64_t)UNIT) len++;
        runs[nruns++] = (DmRun){free_units[i], len, 0};
        i += len;
    }

    /* Prioritize releasing largest contiguous runs >= min_run first until retained <= keep_bytes */
    qsort(runs, nruns, sizeof *runs, cmp_run_desc);
    size_t keep_units = keep_bytes / UNIT;
    size_t cur_units = free_count;
    size_t n_rel = 0;
    for (size_t r = 0; r < nruns && cur_units > keep_units; r++) {
        if (runs[r].units < min_run) break;
        runs[r].release = 1;
        cur_units -= runs[r].units;
        n_rel++;
    }

    /* Repack remaining runs: largest runs at index 0, smallest 64 KiB fragments at LIFO tail */
    size_t out_count = 0;
    for (size_t r = 0; r < nruns; r++) {
        if (runs[r].release) continue;
        for (size_t k = 0; k < runs[r].units; k++) {
            free_units[out_count++] = runs[r].addr + (int64_t)(k * UNIT);
        }
    }
    free_count = out_count;
    __atomic_store_n(&g_free_units_bytes, free_count * UNIT, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&window_lock);

    if (!n_rel) {
        free(runs);
        return 0;
    }

    size_t released_now = 0;
    for (size_t r = 0; r < nruns; r++) {
        if (!runs[r].release) continue;
        const size_t len = runs[r].units * UNIT;
        const int rc = sceKernelReleaseDirectMemory(runs[r].addr, len);
        if (rc != 0) {
            static int logged_fail;
            if (!__atomic_exchange_n(&logged_fail, 1, __ATOMIC_RELAXED))
                hos_ps5_klog_now("[PS5_TRIM] sceKernelReleaseDirectMemory failed rc=0x%x", (unsigned)rc);
            pthread_mutex_lock(&window_lock);
            for (size_t j = r; j < nruns; j++) {
                if (!runs[j].release) continue;
                const size_t u = runs[j].units;
                if (free_count + u > free_cap) {
                    size_t cap = free_cap ? free_cap * 2 : 65536;
                    while (cap < free_count + u) cap *= 2;
                    int64_t *grown = realloc(free_units, cap * sizeof *grown);
                    if (grown) { free_units = grown; free_cap = cap; }
                }
                if (free_count + u <= free_cap) {
                    for (size_t k = 0; k < u; k++) free_units[free_count++] = runs[j].addr + (int64_t)(k * UNIT);
                }
            }
            __atomic_store_n(&g_free_units_bytes, free_count * UNIT, __ATOMIC_RELAXED);
            pthread_mutex_unlock(&window_lock);
            break;
        }
        __atomic_add_fetch(&g_released_dm_bytes, (uint64_t)len, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_trim_runs, 1, __ATOMIC_RELAXED);
        released_now += len;
    }
    free(runs);
    return released_now;
}

void hos_ps5_free_units_stats(size_t *out_retained_bytes, uint64_t *out_released_bytes) {
    if (dm_offset_allocator_on()) {
        dm_pool_stats_t st;
        ps5_dm_pool_stats(&st);
        if (out_retained_bytes) *out_retained_bytes = st.small_slabs_bytes - st.small_used_bytes;
        if (out_released_bytes) *out_released_bytes = st.released_slabs_bytes;
        return;
    }
    if (out_retained_bytes) *out_retained_bytes = __atomic_load_n(&g_free_units_bytes, __ATOMIC_RELAXED);
    if (out_released_bytes) *out_released_bytes = __atomic_load_n(&g_released_dm_bytes, __ATOMIC_RELAXED);
}

static int prot_bits(DWORD protect) {
    switch (protect & 0xFF) {
    case PAGE_NOACCESS: return 0;
    case PAGE_READONLY: case PAGE_EXECUTE_READ: return PS5_KERNEL_PROT_CPU_READ;
    default: return PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE;
    }
}

/* ---- reservations outside the window: the platform layer's ranges, with their sizes for MEM_RELEASE ---- */
static struct { uintptr_t base; size_t size; } regions[256];
static pthread_mutex_t regions_lock = PTHREAD_MUTEX_INITIALIZER;

static void *reserve_elsewhere(void *addr, SIZE_T size) {
    void *base = NULL;
    const size_t n = (size + UNIT - 1) & ~(size_t)(UNIT - 1);
    if ((addr ? ps5_vrange_reserve_at(addr, n) : ps5_vrange_reserve(n, NULL, UNIT, &base)) != 0) return NULL;
    if (addr) base = addr;
    pthread_mutex_lock(&regions_lock);
    for (int i = 0; i < 256; i++)
        if (!regions[i].base) { regions[i].base = (uintptr_t)base, regions[i].size = n; break; }
    pthread_mutex_unlock(&regions_lock);
    return base;
}

void *VirtualAlloc(void *addr, SIZE_T size, DWORD type, DWORD protect) {
    const uintptr_t a = (uintptr_t)addr;
    if (type & MEM_RESET) {   /* (the contents are not wanted: they read as zero after this) */
        if (in_window(a, a + size)) hos_ps5_decommit_why = "VirtualAlloc MEM_RESET", hos_ps5_decommit(addr, size);
        return addr;
    }
    if (a == HOS_PS5_GUEST_LO && size == HOS_PS5_GUEST_HI - HOS_PS5_GUEST_LO && !(type & MEM_COMMIT)) {
        pthread_mutex_lock(&window_lock);
        const int ok = reserve_window();
        pthread_mutex_unlock(&window_lock);
        if (!ok) { set_error(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
        return addr;
    }
    if (addr && in_window(a, a + size)) {
        if (!(type & MEM_COMMIT)) return addr;   /* (reserved already) */
        /* A large commit (the heap's 6.9 GB at SetHeapSize, big address regions) stays reserved: its pages are backed as
           they are first touched (mkw_glue.c commit_on_touch), as Windows and Linux back untouched committed pages with
           nothing. Committed at once, the console ran out of direct memory with 9.2 GB of guest pages, most never used.
           What the kernel or the GPU must find backed is committed with hos_ps5_commit_now (ReadFile and WriteFile
           buffers, the renderer's imported pools). */
        if (size >= LAZY_COMMIT) return addr;
        pthread_mutex_lock(&window_lock);
        const int ok = window_reserved && commit_units_wait(a & ~(uintptr_t)(UNIT - 1), a + size);
        pthread_mutex_unlock(&window_lock);
        if (!ok) { set_error(ERROR_COMMITMENT_LIMIT); return NULL; }
        return addr;
    }
    void *base = addr;
    if (!addr || (type & MEM_RESERVE)) {
        base = reserve_elsewhere(addr, size);
        if (!base) { set_error(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    }
    if (type & MEM_COMMIT) {
        const int p = (prot_bits(protect) & PS5_KERNEL_PROT_CPU_WRITE) ? PS5_SHM_READ | PS5_SHM_WRITE : PS5_SHM_READ;
        if (ps5_vrange_commit(base, size, p) != 0) { set_error(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    }
    return base;
}

/* Whether a guest address's 64 KiB unit is backed (a signal handler's question: no lock) */
int hos_ps5_unit_backed(uintptr_t addr) {
    if (!window_reserved || !in_window(addr, addr + 1)) return 0;
    return __atomic_load_n(&unit_state[(addr - HOS_PS5_GUEST_LO) / UNIT], __ATOMIC_ACQUIRE) == U_COMMITTED;
}

/* Guest pages backed now, whatever their size (the lazy rule above is for the runtime's own commits) */
int hos_ps5_commit_now(void *addr, size_t size) {
    const uintptr_t a = (uintptr_t)addr;
    if (!size || !in_window(a, a + size)) return 1;
    pthread_mutex_lock(&window_lock);
    if (window_reserved && unit_ahead)   /* (HOS_PS5_ZERO_SCAN: the units backed here before the game touched them) */
        for (uint64_t u = (a - HOS_PS5_GUEST_LO) / UNIT; u < (a + size - HOS_PS5_GUEST_LO + UNIT - 1) / UNIT; u++)
            if (unit_state[u] != U_COMMITTED) unit_ahead[u] = 1;
    const int ok = window_reserved && commit_units_wait(a & ~(uintptr_t)(UNIT - 1), a + size);
    pthread_mutex_unlock(&window_lock);
    return ok;
}

BOOL VirtualFree(void *addr, SIZE_T size, DWORD type) {
    const uintptr_t a = (uintptr_t)addr;
    if (in_window(a, a + (size ? size : 1))) {
        if (type & MEM_DECOMMIT) hos_ps5_decommit_why = "VirtualFree MEM_DECOMMIT", hos_ps5_decommit(addr, size);
        return TRUE;
    }
    if (type & MEM_DECOMMIT) return ps5_vrange_decommit(addr, size) == 0;
    if (type & MEM_RELEASE) {
        pthread_mutex_lock(&regions_lock);
        for (int i = 0; i < 256; i++)
            if (regions[i].base == a) {
                ps5_vrange_release(addr, regions[i].size);
                regions[i].base = 0;
                pthread_mutex_unlock(&regions_lock);
                return TRUE;
            }
        pthread_mutex_unlock(&regions_lock);
    }
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* Whole 16 KiB kernel pages; guest pages keep their GPU bits (see the top of the file) */
BOOL VirtualProtect(void *addr, SIZE_T size, DWORD protect, DWORD *old) {
    const uintptr_t lo = (uintptr_t)addr & ~(uintptr_t)0x3FFF, hi = ((uintptr_t)addr + size + 0x3FFF) & ~(uintptr_t)0x3FFF;
    if (old) *old = PAGE_READWRITE;
    const int gpu = in_window(lo, hi) ? GPU_RW : 0;
    return sceKernelMprotect((void *)lo, hi - lo, prot_bits(protect) | gpu) == 0 ? TRUE : (set_error(ERROR_INVALID_PARAMETER), FALSE);
}

SIZE_T VirtualQuery(const void *addr, MEMORY_BASIC_INFORMATION *mbi, SIZE_T size) {
    if (size < sizeof *mbi) return 0;
    memset(mbi, 0, sizeof *mbi);
    const uintptr_t a = (uintptr_t)addr;
    mbi->BaseAddress = (void *)(a & ~(uintptr_t)0xFFF);
    mbi->Type = 0x20000;
    if (window_reserved && in_window(a, a + 1)) {
        const uint64_t u = (a - HOS_PS5_GUEST_LO) / UNIT;
        const uint8_t s = __atomic_load_n(&unit_state[u], __ATOMIC_ACQUIRE);
        uint64_t end = u + 1;
        while (end < GUEST_UNITS && __atomic_load_n(&unit_state[end], __ATOMIC_RELAXED) == s) end++;
        mbi->AllocationBase = (void *)HOS_PS5_GUEST_LO;
        mbi->RegionSize = HOS_PS5_GUEST_LO + end * UNIT - (uintptr_t)mbi->BaseAddress;
        mbi->State = s == U_COMMITTED ? MEM_COMMIT : MEM_RESERVE;
        mbi->Protect = mbi->AllocationProtect = s == U_COMMITTED ? PAGE_READWRITE : PAGE_NOACCESS;
        return sizeof *mbi;
    }
    /* shortcut: outside the window every address reads as committed; ask the kernel (sceKernelQueryMemoryProtection)
       when a caller needs more */
    mbi->AllocationBase = mbi->BaseAddress;
    mbi->RegionSize = 0x1000;
    mbi->State = MEM_COMMIT, mbi->Protect = mbi->AllocationProtect = PAGE_READWRITE;
    return sizeof *mbi;
}

/* ---- stacks: direct memory with an unmapped guard page below (libkernel's come from flexible memory) ---------- */
static volatile int64_t stack_bytes, stack_count;   /* (the meter's: what the stacks have backed, and how many) */

/* Stacks grow as they are used. A stack reserves its whole size (and a guard unit below it) but backs only its top
   STACK_FIRST at first; a fault in the reserved part below what is backed (mc_err: page not present) backs down to the
   faulting unit and the access is retried (hos_ps5_stack_fault, from win32_posix.c's signal handler). The handler runs
   on a small alternate stack of the thread's own (hos_ps5_signal_stack): the faulting thread has no stack left to run
   it on. Each stack was 8 or 16 MiB backed whole: 1.7 GB for 96 threads that touch a fraction of it. */
#define STACK_FIRST (256u << 10)
#define STACK_SLOTS 1024
typedef struct { uintptr_t low, high, backed; } StackRange;   /* (usable [low, high), backed from `backed` up) */
static StackRange stacks[STACK_SLOTS];
static pthread_mutex_t stacks_lock = PTHREAD_MUTEX_INITIALIZER;

void *hos_ps5_stack_alloc(size_t *size) {
    const size_t n = (*size + UNIT - 1) & ~(size_t)(UNIT - 1);
    void *base = NULL;
    if (ps5_vrange_reserve(n + UNIT, NULL, UNIT, &base) != 0) return NULL;
    const uintptr_t low = (uintptr_t)base + UNIT, high = low + n;
    const size_t first = n < STACK_FIRST ? n : STACK_FIRST;
    if (ps5_vrange_commit((void *)(high - first), first, PS5_SHM_READ | PS5_SHM_WRITE) != 0) {
        ps5_vrange_release(base, n + UNIT);
        return NULL;
    }
    pthread_mutex_lock(&stacks_lock);
    int slot = -1;
    for (int i = 0; i < STACK_SLOTS && slot < 0; i++)
        if (!stacks[i].high) slot = i;
    if (slot >= 0) __atomic_store_n(&stacks[slot].low, low, __ATOMIC_RELAXED), stacks[slot].backed = high - first,
                   __atomic_store_n(&stacks[slot].high, high, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&stacks_lock);
    if (slot < 0) {   /* (no slot: backed whole, as before) */
        if (ps5_vrange_commit((void *)low, n, PS5_SHM_READ | PS5_SHM_WRITE) != 0) {
            ps5_vrange_release(base, n + UNIT);
            return NULL;
        }
        __atomic_add_fetch(&stack_bytes, (int64_t)(n - first), __ATOMIC_RELAXED);
    }
    *size = n;
    __atomic_add_fetch(&stack_bytes, (int64_t)first, __ATOMIC_RELAXED);
    __atomic_add_fetch(&stack_count, 1, __ATOMIC_RELAXED);
    return (void *)low;   /* (the unit below stays reserved: the guard) */
}
void hos_ps5_stack_free(void *stack, size_t size) {
    const uintptr_t low = (uintptr_t)stack;
    pthread_mutex_lock(&stacks_lock);
    for (int i = 0; i < STACK_SLOTS; i++)
        if (stacks[i].high && stacks[i].low == low) {
            __atomic_sub_fetch(&stack_bytes, (int64_t)(stacks[i].high - stacks[i].backed), __ATOMIC_RELAXED);
            stacks[i].high = 0;
            goto found;
        }
    __atomic_sub_fetch(&stack_bytes, (int64_t)size, __ATOMIC_RELAXED);
found:
    pthread_mutex_unlock(&stacks_lock);
    __atomic_sub_fetch(&stack_count, 1, __ATOMIC_RELAXED);
    ps5_vrange_release((char *)stack - UNIT, size + UNIT);
}
/* A page-not-present fault at addr: 1 when it is in a stack's reserved part, now backed down to it (retry the access) */
int hos_ps5_stack_fault(uintptr_t addr) {
    for (int i = 0; i < STACK_SLOTS; i++) {
        StackRange *r = &stacks[i];
        const uintptr_t high = __atomic_load_n(&r->high, __ATOMIC_ACQUIRE);
        if (!high || addr < r->low || addr >= high) continue;
        pthread_mutex_lock(&stacks_lock);
        int ok = 1;
        if (addr < r->backed) {
            const uintptr_t from = (addr & ~(uintptr_t)(UNIT - 1)) > r->low + UNIT ? (addr & ~(uintptr_t)(UNIT - 1)) - UNIT : r->low;
            ok = ps5_vrange_commit((void *)from, r->backed - from, PS5_SHM_READ | PS5_SHM_WRITE) == 0;
            if (ok) __atomic_add_fetch(&stack_bytes, (int64_t)(r->backed - from), __ATOMIC_RELAXED), r->backed = from;
        }
        pthread_mutex_unlock(&stacks_lock);
        return ok;
    }
    return 0;
}
/* The calling thread's alternate signal stack (64 KiB of direct memory), so a stack fault can be handled */
void hos_ps5_signal_stack(void) {
    stack_t cur;
    if (sigaltstack(NULL, &cur) == 0 && !(cur.ss_flags & SS_DISABLE)) return;
    void *base = NULL;
    if (ps5_vrange_reserve(64u << 10, NULL, UNIT, &base) != 0) return;
    if (ps5_vrange_commit(base, 64u << 10, PS5_SHM_READ | PS5_SHM_WRITE) != 0) return;
    stack_t ss = {.ss_sp = base, .ss_size = 64u << 10, .ss_flags = 0};
    sigaltstack(&ss, NULL);
}

/* Threads on those stacks. A Win32 thread here is detached; its stack can only go once it has ended, so it is made
   joinable and handed at its end to a reaper thread that joins it and frees the stack. Guest threads ask for 64 MiB,
   every byte of which the console commits: they get HOS_PS5_STACK_MB (16) at most. */
typedef struct Reap {
    struct Reap *next;
    pthread_t th;
    void *stack;
    size_t size;
    void *(*fn)(void *);
    void *arg;
} Reap;
static Reap *reap_list;
static pthread_mutex_t reap_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t reap_wake = PTHREAD_COND_INITIALIZER;
static pthread_once_t reaper_once = PTHREAD_ONCE_INIT;

static void *reaper_main(void *unused) {
    (void)unused;
    pthread_mutex_lock(&reap_lock);
    for (;;) {
        while (!reap_list) pthread_cond_wait(&reap_wake, &reap_lock);
        Reap *r = reap_list;
        reap_list = r->next;
        pthread_mutex_unlock(&reap_lock);
        pthread_join(r->th, NULL);
        hos_ps5_stack_free(r->stack, r->size);
        free(r);
        pthread_mutex_lock(&reap_lock);
    }
    return NULL;
}
static void reaper_start(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, reaper_main, NULL) == 0) pthread_detach(t);
}

void hos_ps5_sample_register(void);
static void *thread_trampoline(void *p) {
    Reap *r = (Reap *)p;
    hos_ps5_signal_stack();
    hos_ps5_sample_register();
    void *result = r->fn(r->arg);
    pthread_mutex_lock(&reap_lock);   /* (joined once this function has returned: the stack is not freed under it) */
    r->next = reap_list, reap_list = r;
    pthread_cond_signal(&reap_wake);
    pthread_mutex_unlock(&reap_lock);
    return result;
}

static size_t stack_cap(void) {
    static size_t cap;
    if (!cap) {
        const char *e = getenv("HOS_PS5_STACK_MB");
        cap = (size_t)(e && atoi(e) > 0 ? atoi(e) : 16) << 20;
    }
    return cap;
}

int hos_ps5_thread_start(pthread_t *th, size_t stack, void *(*fn)(void *), void *arg) {
    pthread_once(&reaper_once, reaper_start);
    size_t size = stack < stack_cap() ? stack : stack_cap();
    Reap *r = (Reap *)calloc(1, sizeof *r);
    if (!r) return ENOMEM;
    r->stack = hos_ps5_stack_alloc(&size);
    if (!r->stack) { free(r); return ENOMEM; }
    r->size = size, r->fn = fn, r->arg = arg;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstack(&a, r->stack, size);
    const int e = pthread_create(&r->th, &a, thread_trampoline, r);
    pthread_attr_destroy(&a);
    if (e) {
        hos_ps5_stack_free(r->stack, size);
        free(r);
        return e;
    }
    *th = r->th;
    return 0;
}

/* ---- futexes and thread ids ---- */
long hos_ps5_futex(volatile uint32_t *word, int op, uint32_t value, const struct timespec *relative) {
    if (op == FUTEX_WAKE_PRIVATE) return _umtx_op((void *)word, UMTX_OP_WAKE_PRIVATE, value, NULL, NULL);
    struct timespec t = relative ? *relative : (struct timespec){0};
    /* (a timespec in uaddr2 with its size in uaddr is a relative timeout; FreeBSD answers ETIMEDOUT as Linux does) */
    return _umtx_op((void *)word, UMTX_OP_WAIT_UINT_PRIVATE, value, relative ? (void *)(uintptr_t)sizeof t : NULL,
                    relative ? &t : NULL);
}
pid_t hos_ps5_tid(void) { return (pid_t)pthread_getthreadid_np(); }

/* ---- modules: the libraries the Linux build loads are linked in ---- */
#define MOD_VK ((void *)(uintptr_t)0x48530001)
#define MOD_VULKAN ((void *)(uintptr_t)0x48530002)
#define MOD_SELF ((void *)(uintptr_t)0x48530003)

void *mkwvk_init(const void *host);                                      /* (gpu/vk/vk_main.cpp) */
void mkwvk_close_asked(void);
void *vk_icdGetInstanceProcAddr(void *instance, const char *name);      /* (RADV, linked in) */
extern volatile uint8_t hos_posix_keys[256] __attribute__((weak));       /* (host/posix/display_sdl.c) */
extern volatile int hos_posix_window[4] __attribute__((weak));
int hos_posix_post_message(unsigned msg, uintptr_t wp, intptr_t lp) __attribute__((weak));
int hos_posix_guest_discard(void *p, size_t n) __attribute__((weak));   /* (host/hos_main.c) */
int hos_posix_guest_memfd(void) __attribute__((weak));

void *hos_ps5_dlopen(const char *path, int mode) {
    (void)mode;
    if (!path) return MOD_SELF;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!strncasecmp(base, "longshot_vk.", 12) || !strncasecmp(base, "hookshot_vk.", 12)) return MOD_VK;
    if (!strncasecmp(base, "libvulkan.so", 12) || !strcasecmp(base, "vulkan-1.dll")) return MOD_VULKAN;
    return NULL;   /* (SDL, X11, Wayland ...: not on the console; host/ps5/hos_sdl_ps5.c stands in for SDL) */
}

void *hos_ps5_dlsym(void *module, const char *name) {
    if (!name) return NULL;
    if (module == MOD_VK) {
        if (!strcmp(name, "mkwvk_init")) return (void *)mkwvk_init;
        if (!strcmp(name, "mkwvk_close_asked")) return (void *)mkwvk_close_asked;
        return NULL;
    }
    if (module == MOD_VULKAN) return !strcmp(name, "vkGetInstanceProcAddr") ? (void *)vk_icdGetInstanceProcAddr : NULL;
    /* (RTLD_DEFAULT, or the executable: what the Linux build finds across its .so boundary) */
    if (!strcmp(name, "hos_posix_keys")) return (void *)hos_posix_keys;
    if (!strcmp(name, "hos_posix_window")) return (void *)hos_posix_window;
    if (!strcmp(name, "hos_posix_post_message")) return (void *)hos_posix_post_message;
    if (!strcmp(name, "hos_posix_guest_discard")) return (void *)hos_posix_guest_discard;
    if (!strcmp(name, "hos_posix_guest_memfd")) return NULL;   /* (no dma-bufs: pools are host-pointer imports) */
    return NULL;
}

int hos_ps5_dlclose(void *module) { (void)module; return 0; }

uintptr_t hos_ps5_exe_base(void) {
    extern char __executable_start[] __attribute__((weak));
    return (uintptr_t)__executable_start;
}

/* ---- the end: the shell closes the title (exit() and _exit are a crash report) ---- */
void hos_ps5_mic_end(void);   /* (host/ps5/hos_sdl_ps5.c: the microphone's port closed, its thread ended; HOS_PS5_MIC=1) */
void hos_ps5_exit(int code) {
    fprintf(stderr, "[ps5] exit %d: asking the shell to close the title\n", code);
    hos_ps5_trace("exit %d: the title asked the console to close it", code);
    hos_ps5_mic_end();   /* (300 ms at most; nothing when the microphone was never opened) */
    fflush(NULL);
    (void)sceSystemServiceLoadExec("exit", NULL);
    for (;;) sceKernelUsleep(100000);
}

/* ---- a start of its own: the title started again in place of this one (the shader preparation's launch, vk_main.cpp). Through
   the shell's LoadExec of the title's own executable (a new process: what this one held is the console's again), with
   /app0/restarted.txt beside it for the start it makes (host/hos_main.c takes it, so a run's switches that asked for a restart do
   not ask again). Should the shell refuse, the player is told to start it again and the title closes ---- */
#include <unistd.h>
static void notify_player(const char *text);
void hos_ps5_restart(const char *why) {
    fprintf(stderr, "[ps5] restart: %s: the title starts again\n", why);
    hos_ps5_mic_end();   /* (the microphone's port given back first: the start it makes opens its own) */
    fflush(NULL);
    /* (the start it makes knows itself by this file, which host/hos_main.c deletes: LoadExec's arguments do not reach it) */
    FILE *m = fopen("/app0/restarted.txt", "w");
    if (m) fputs(why, m), fclose(m);
    static const char *const args[] = {"--restarted", NULL};
    const int r = sceSystemServiceLoadExec("/app0/eboot.bin", args);
    if (r == 0)   /* (taken: the shell ends this process and starts the new one, asynchronously) */
        for (;;) sceKernelUsleep(100000);
    unlink("/app0/restarted.txt");
    fprintf(stderr, "[ps5] restart: LoadExec of /app0/eboot.bin answered %#x: closing instead\n", (unsigned)r);
    notify_player("Longshot is ready. Start it again to play.");
    hos_ps5_exit(0);
}

/* ---- what host/posix/prof.c and the C library give the Linux build ---- */
/* shortcut: no sampling profiler on the console (prof.c reads Linux's perf events); HOS_PROFILE does nothing here */
void hos_prof_start(void) {}

/* timegm: the console's libc has none. UTC fields to seconds since 1970, days counted as civil-from-days does
   (Howard Hinnant's algorithm), any year, months normalised. shortcut: belongs in PS5_PayloadSDK's platform layer */
time_t timegm(struct tm *t) {
    long long y = t->tm_year + 1900LL, m = t->tm_mon;
    y += m / 12, m %= 12;
    if (m < 0) m += 12, y--;
    y -= m < 2;
    const long long era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const long long doy = (153 * (m + (m > 1 ? -2 : 10)) + 2) / 5 + t->tm_mday - 1;
    const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = era * 146097 + doe - 719468;
    return (time_t)(days * 86400 + t->tm_hour * 3600LL + t->tm_min * 60LL + t->tm_sec);
}

/* ---- three calls only libraries a title does not load export (null at run time: ps5/tools/link.sh refuses them) ---- */
int isatty(int fd) { (void)fd; return 0; }   /* (no terminal on the console: standard error goes to klog) */
void hos_ps5_sample_name(pthread_t thread, const char *name);
int pthread_setname_np(pthread_t thread, const char *name) {
    pthread_set_name_np(thread, name);
    hos_ps5_sample_name(thread, name);
    return 0;
}
/* fnmatch for the Win32 FindFirstFile patterns win32_posix.c passes: '*' and '?', FNM_CASEFOLD (the only flag used) */
int fnmatch(const char *pattern, const char *s, int flags) {
    const int fold = (flags & 0x10) != 0;   /* (FNM_CASEFOLD) */
    const char *star = NULL, *resume = NULL;
    while (*s) {
        const char a = fold && *pattern >= 'A' && *pattern <= 'Z' ? (char)(*pattern + 32) : *pattern;
        const char b = fold && *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
        if (*pattern == '*') { star = ++pattern, resume = s; continue; }
        if (*pattern && (*pattern == '?' || a == b)) { pattern++, s++; continue; }
        if (!star) return 1;
        pattern = star, s = ++resume;
    }
    while (*pattern == '*') pattern++;
    return *pattern ? 1 : 0;
}

/* ---- a test run's clean stop: ps5/tools/run.py puts /app0/quit-run.txt in the title folder when its measurement is done;
   the title deletes it and leaves through the shell, as a player's quit would (never a kill: PS5_Vulkan's rule) ---- */
#include <unistd.h>
int hos_ps5_restarted;   /* (host/hos_main.c: this start is the one a restart made, --restarted) */
static void *quit_watch(void *unused) {
    (void)unused;
    /* (HOS_PS5_TEST_RESTART=<seconds>: a restart that many seconds in, once (not again in the start it makes)) */
    int restart_at = 0;
    for (int ticks = 0;; ticks++) {
        if (ticks == 4) {   /* (read 2 s in: this thread starts before longshot_env.txt and the run's switches are set) */
            const char *t = getenv("HOS_PS5_TEST_RESTART");
            restart_at = t && !hos_ps5_restarted ? atoi(t) : 0;
        }
        if (restart_at > 0 && ticks == restart_at * 2) hos_ps5_restart("HOS_PS5_TEST_RESTART");
        sceKernelUsleep(500000);
        if (access("/app0/quit-run.txt", F_OK) == 0) {
            unlink("/app0/quit-run.txt");
            fprintf(stderr, "[ps5] quit-run.txt: the run is over\n");
            hos_ps5_exit(0);
        }
    }
    return NULL;
}
#ifdef PS5_HEAP_TRIM
/* The heap's free memory goes back to the title's pool every 10 s (the platform heap gives its pieces back only whole, and
   only when asked or every few thousand frees): what a burst of shader compiles took is the game's again soon after.
   Not more often: every 2 s, an area loading mapped and unmapped the same memory again and again (23 fps for 27). */
static void *heap_trim_loop(void *unused) {
    (void)unused;
    for (;;) {
        sceKernelUsleep(10000000);
        ps5_heap_trim();
    }
    return NULL;
}
#endif
void hos_ps5_quit_watch(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, quit_watch, NULL) == 0) pthread_detach(t);
#ifdef PS5_HEAP_TRIM
    if (pthread_create(&t, NULL, heap_trim_loop, NULL) == 0) pthread_detach(t);
#endif
}

/* ---- HOS_PS5_TIMING=1: how long the waits the runtime builds on take on the console (each asked for the time named) ---- */
#include <sched.h>
static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
/* The console's CPUs as the title sees them, one line at the start: which logical processors the title may run on, which
   share a core, and which share a level 3 cache (the pins below and GetLogicalProcessorInformation go by it). Read on each
   processor in turn (CPUID 0x8000001e: the core; 0x8000001d, cache 3: how many share it). */
#include <cpuid.h>
uint64_t hos_ps5_l3_mask[2];   /* (the two halves of the title's processors by level 3 cache; 0: not read) */
void hos_ps5_cpu_topology(void) {
    uint64_t was = 0;
    const int got = scePthreadGetaffinity(pthread_self(), &was);
    if (got != 0 || !was) {
        fprintf(stderr, "[ps5] cpus: the thread's affinity could not be read (%#x)\n", (unsigned)got);
        return;
    }
    char line[512];
    int n = 0, first_l3 = -1;
    for (int i = 0; i < 64; i++) {
        if (!(was >> i & 1)) continue;
        if (scePthreadSetaffinity(pthread_self(), 1ull << i) != 0) continue;
        sched_yield();
        unsigned a, b, c, d, share = 0;
        __cpuid_count(0x8000001e, 0, a, b, c, d);
        const unsigned apic = a, core = b & 0xff;
        __cpuid_count(0x8000001d, 3, a, b, c, d);
        if ((a & 0x1f) && ((a >> 5) & 7) == 3) share = ((a >> 14) & 0xfff) + 1;
        int l3 = (int)apic;
        for (unsigned s = share; s > 1; s >>= 1) l3 >>= 1;   /* (the processors of one cache: the APIC id less its low bits) */
        if (first_l3 < 0) first_l3 = l3;
        if (share) hos_ps5_l3_mask[l3 != first_l3] |= 1ull << i;
        if (n < (int)sizeof line - 32) n += snprintf(line + n, sizeof line - n, " %d:c%u/L%d", i, core, l3);
    }
    scePthreadSetaffinity(pthread_self(), was);
    fprintf(stderr, "[ps5] cpus: allowed %#llx; processor:core/L3%s; L3 halves %#llx %#llx\n", (unsigned long long)was, line,
            (unsigned long long)hos_ps5_l3_mask[0], (unsigned long long)hos_ps5_l3_mask[1]);
}

/* (HOS_PS5_TIMING=1) A file written in the title's folder, and what the other threads feel of it: one that only
   computes and one that opens another file there, while 24 MB are written, closed and renamed as the renderer saves its
   pipeline cache in play. Each step's time, and the longest pause each of the two threads saw. */
static volatile int file_probe_stop;
static double file_probe_gap[2];
static void *file_probe_cpu(void *unused) {
    (void)unused;
    double last = now_ms();
    while (!file_probe_stop) {
        const double t = now_ms();
        if (t - last > file_probe_gap[0]) file_probe_gap[0] = t - last;
        last = t;
    }
    return NULL;
}
static void *file_probe_open(void *unused) {
    (void)unused;
    while (!file_probe_stop) {
        const double t = now_ms();
        FILE *f = fopen("/app0/param.json", "rb");
        if (f) fclose(f);
        if (now_ms() - t > file_probe_gap[1]) file_probe_gap[1] = now_ms() - t;
        struct timespec ms = {0, 1000000};
        nanosleep(&ms, NULL);
    }
    return NULL;
}
/* QueryPerformanceCounter's clock (host/posix/windows.h): the time stamp counter's rate as the system gives it, or
   measured against CLOCK_MONOTONIC over 20 ms where it gives none; set before main, and at the first read otherwise. */
uint64_t hos_ps5_tsc0, hos_ps5_tsc_mult;
int64_t hos_ps5_ns0;
__attribute__((constructor)) void hos_ps5_clock_init(void) {
    uint64_t sceKernelGetTscFrequency(void);
    if (hos_ps5_tsc_mult) return;
    struct timespec t;
    uint64_t hz = sceKernelGetTscFrequency();
    if (hz < 100000000ull) {
        clock_gettime(CLOCK_MONOTONIC, &t);
        const int64_t a = (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
        const uint64_t ta = __builtin_ia32_rdtsc();
        usleep(20000);
        clock_gettime(CLOCK_MONOTONIC, &t);
        hz = (uint64_t)((__builtin_ia32_rdtsc() - ta) * 1e9 / (double)((int64_t)t.tv_sec * 1000000000LL + t.tv_nsec - a));
    }
    clock_gettime(CLOCK_MONOTONIC, &t);
    hos_ps5_tsc0 = __builtin_ia32_rdtsc();
    hos_ps5_ns0 = (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
    __atomic_store_n(&hos_ps5_tsc_mult, (uint64_t)(((unsigned __int128)1000000000ull << 32) / hz), __ATOMIC_RELEASE);
    fprintf(stderr, "[ps5] clock: the time stamp counter at %llu Hz\n", (unsigned long long)hz);
}

/* clock_gettime for the whole title: the monotonic clocks from the time stamp counter, as QueryPerformanceCounter above.
   The kernel's is a system call here, about 3.4 us each on a PS5 Pro, and the renderer and the driver read the clock
   per draw and per query: in Kokiri Forest (3,180 draws a frame) the replay thread spent 23% of its time in it, half
   under std::chrono::steady_clock::now in temporal_note_skinned_draw (four reads a skinned draw, 250 of them a
   frame) and half under RADV's vkGetQueryPoolResults (os_time_get_absolute_timeout, once a query read). Defined in the
   executable, it is the one libc++ and the driver, linked in, call. The other clocks, and the first reads before the
   counter's rate is known, are the kernel's (sceKernelClockGettime, the same function under its other name).
   HOS_PS5_FAST_CLOCK=0: the kernel's for all, for an A/B. */
int sceKernelClockGettime(int id, struct timespec *ts);
static int ps5_fast_clock = 1;
void hos_ps5_clock_env(void) {
    const char *e = getenv("HOS_PS5_FAST_CLOCK");
    if (e && *e == '0') __atomic_store_n(&ps5_fast_clock, 0, __ATOMIC_RELEASE);
    fprintf(stderr, "[ps5] clock: clock_gettime's monotonic clocks %s (HOS_PS5_FAST_CLOCK)\n",
            ps5_fast_clock ? "from the time stamp counter" : "from the kernel");
}
int clock_gettime(clockid_t id, struct timespec *ts) {
    const uint64_t mult = __atomic_load_n(&hos_ps5_tsc_mult, __ATOMIC_ACQUIRE);
    if (mult && ts && (id == CLOCK_MONOTONIC || id == CLOCK_MONOTONIC_PRECISE || id == CLOCK_MONOTONIC_FAST) &&
        __atomic_load_n(&ps5_fast_clock, __ATOMIC_RELAXED)) {
        const int64_t ns = hos_ps5_ns0 + (int64_t)(((unsigned __int128)(__builtin_ia32_rdtsc() - hos_ps5_tsc0) * mult) >> 32);
        ts->tv_sec = ns / 1000000000LL;
        ts->tv_nsec = ns % 1000000000LL;
        return 0;
    }
    if (sceKernelClockGettime((int)id, ts) != 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

static void file_probe_at(const char *dir) {
    char path[256], tmp[256];
    snprintf(path, sizeof path, "%s/probe-file.bin", dir);
    snprintf(tmp, sizeof tmp, "%s/probe-file.bin.tmp", dir);
    const size_t n = 24u << 20;
    char *data = malloc(n);
    if (!data) return;
    memset(data, 0x5a, n);
    file_probe_stop = 0, file_probe_gap[0] = file_probe_gap[1] = 0;
    pthread_t a, b;
    pthread_create(&a, NULL, file_probe_cpu, NULL);
    pthread_create(&b, NULL, file_probe_open, NULL);
    const double t0 = now_ms();
    FILE *f = fopen(tmp, "wb");
    const double t1 = now_ms();
    if (f) fwrite(data, 1, n, f);
    const double t2 = now_ms();
    if (f) fclose(f);
    const double t3 = now_ms();
    rename(tmp, path);
    const double t4 = now_ms();
    unlink(path);
    const double t5 = now_ms();
    file_probe_stop = 1;
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    free(data);
    fprintf(stderr, "[ps5] timing: 24 MB to %s: open %.1f ms, write %.1f, close %.1f, rename %.1f, unlink %.1f; meanwhile a "
            "computing thread paused %.1f ms at most, one opening a file in /app0 %.1f ms\n", dir, t1 - t0, t2 - t1, t3 - t2,
            t4 - t3, t5 - t4, file_probe_gap[0], file_probe_gap[1]);
}
/* (HOS_PS5_TIMING=2) A file grown to 2 GiB in pieces of 24 MB, each piece timed: whether a write at the end of a large file
   costs more than one at the end of a small one (the program cache is one file of several GB, written at its end). */
static void file_probe_grow(void) {
    const size_t n = 24u << 20;
    char *data = malloc(n);
    if (!data) return;
    memset(data, 0x5a, n);
    FILE *f = fopen("/app0/probe-grow.bin", "wb");
    if (!f) { free(data); return; }
    setvbuf(f, NULL, _IONBF, 0);
    char line[1024];
    int at = 0;
    for (int i = 0; i < 86; i++) {
        const double t0 = now_ms();
        fwrite(data, 1, n, f);
        if (i % 6 == 0 && at < (int)sizeof line - 24) at += snprintf(line + at, sizeof line - at, " %d MB: %.0f ms;", i * 24, now_ms() - t0);
        if (i % 6 == 0) fprintf(stderr, "[ps5] timing: (growing) at %d MB a piece of 24 MB took %.0f ms\n", i * 24, now_ms() - t0);
    }
    const double t0 = now_ms();
    fclose(f);
    const double t1 = now_ms();
    unlink("/app0/probe-grow.bin");
    free(data);
    fprintf(stderr, "[ps5] timing: 24 MB written at the end of a file of%s close %.0f ms, unlink %.0f ms\n", line, t1 - t0, now_ms() - t1);
}
static void hos_ps5_file_probe(void) {
    if (getenv("HOS_PS5_TIMING") && *getenv("HOS_PS5_TIMING") == '2') file_probe_grow();
    file_probe_at("/app0");
    file_probe_at("/data/homebrew/PPSA99024");
    mkdir("/data/hookshot", 0777);
    file_probe_at("/data/hookshot");
}

void hos_ps5_timing_probe(void) {
    const char *e = getenv("HOS_PS5_TIMING");
    if (!e || (*e != '1' && *e != '2')) return;
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_condattr_t ca;
    pthread_cond_t cv;
    pthread_condattr_init(&ca);
    const int clock_set = pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&cv, &ca);
    struct timespec at;
    clock_gettime(CLOCK_MONOTONIC, &at);
    at.tv_nsec += 10000000;
    if (at.tv_nsec >= 1000000000) at.tv_sec++, at.tv_nsec -= 1000000000;
    pthread_mutex_lock(&mu);
    double t0 = now_ms();
    const int r = pthread_cond_timedwait(&cv, &mu, &at);
    const double cond_ms = now_ms() - t0;
    pthread_mutex_unlock(&mu);
    volatile uint32_t word = 0;
    struct timespec ten = {0, 10000000};
    t0 = now_ms();
    const long fr = hos_ps5_futex(&word, FUTEX_WAIT_PRIVATE, 0, &ten);
    const double futex_ms = now_ms() - t0;
    t0 = now_ms();
    for (int i = 0; i < 10; i++) Sleep(1);
    const double sleep_ms = (now_ms() - t0) / 10;
    struct timespec one = {0, 1000000};
    t0 = now_ms();
    for (int i = 0; i < 10; i++) nanosleep(&one, NULL);
    const double nano_ms = (now_ms() - t0) / 10;
    t0 = now_ms();
    for (int i = 0; i < 1000; i++) sched_yield();
    const double yield_us = (now_ms() - t0);
    {   /* (the log: hookshot_log.txt is unbuffered, a write a line) */
        FILE *f = fopen("/app0/probe-write.txt", "w");
        if (f) {
            setvbuf(f, NULL, _IONBF, 0);
            double worst = 0;
            const double w0 = now_ms();
            for (int i = 0; i < 200; i++) {
                const double s0 = now_ms();
                fputs("[hos probe] a line of about the length the runtime logs, eighty characters or so....\n", f);
                fflush(f);
                if (now_ms() - s0 > worst) worst = now_ms() - s0;
            }
            fprintf(stderr, "[ps5] timing: 200 unbuffered log lines to /app0 took %.1f ms (longest %.2f ms)\n", now_ms() - w0, worst);
            fclose(f);
            unlink("/app0/probe-write.txt");
        }
    }
    {   /* (the VSync thread's sleep: host/hos_thread.c sleep_ns, a waitable timer, 60 times 16.7 ms) */
        HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        double worst = 0;
        const double v0 = now_ms();
        for (int i = 0; i < 60; i++) {
            LARGE_INTEGER due;
            due.QuadPart = -166666;
            const double s0 = now_ms();
            SetWaitableTimerEx(timer, &due, 0, NULL, NULL, NULL, 0);
            WaitForSingleObject(timer, INFINITE);
            if (now_ms() - s0 > worst) worst = now_ms() - s0;
        }
        fprintf(stderr, "[ps5] timing: 60 waitable-timer sleeps of 16.7 ms took %.1f ms (longest %.1f ms)\n", now_ms() - v0, worst);
    }
    hos_ps5_file_probe();
    fprintf(stderr, "[ps5] timing: cond 10 ms (monotonic clock set %d) took %.2f ms (result %d); futex 10 ms took %.2f ms "
            "(result %ld); Sleep(1) %.2f ms; nanosleep 1 ms %.2f ms; sched_yield %.2f us\n", clock_set, cond_ms, r, futex_ms,
            fr, sleep_ms, nano_ms, yield_us);
}


/* ---- HOS_PS5_SAMPLE=<start>,<seconds>: a sampling profiler. From <start> seconds after launch, for <seconds>, every
   thread started through CreateThread is interrupted (SIGUSR1) every 2 ms in turn, and the chain of calls it was in is
   counted: the instruction, then up to 10 return addresses found through the frame pointers (everything here is built
   with them; a sample in a system library starts from the word at its stack pointer, as its system-call wrappers are
   leaf functions). /app0/ps5_samples.txt gets one line per thread and chain: "<count> <thread> <eboot offset>..."
   (ps5/tools/samples.py names them). No allocation and no thread-local storage in the handler. ---- */
#include <signal.h>
#include <ucontext.h>
#include <ps5platform/context.h>   /* (the console's machine context: mc_rip where the fork's header puts it) */
#define SAMPLE_THREADS 256
#define SAMPLE_SLOTS 2048
#define SAMPLE_DEPTH 11
typedef struct { uint64_t hash; uint32_t count; uint8_t n; uintptr_t at[SAMPLE_DEPTH]; } SampleChain;
typedef struct { pthread_t th; char name[32]; volatile int used; SampleChain chain[SAMPLE_SLOTS]; uint32_t other; } SampleThread;
static SampleThread *sample_threads;
static volatile int sample_n;
static volatile int sample_on;

void hos_ps5_sample_register(void) {
    static _Thread_local int registered;   /* (once a thread: the renderer's own threads come by SetThreadPriority) */
    if (!sample_threads || registered) return;
    registered = 1;
    const int i = __atomic_fetch_add(&sample_n, 1, __ATOMIC_ACQ_REL);
    if (i >= SAMPLE_THREADS) return;
    sample_threads[i].th = pthread_self();
    snprintf(sample_threads[i].name, sizeof sample_threads[i].name, "thread%d", i);
    __atomic_store_n(&sample_threads[i].used, 1, __ATOMIC_RELEASE);
}
void hos_ps5_sample_name(pthread_t thread, const char *name) {
    if (!sample_threads) return;
    for (int i = 0; i < sample_n && i < SAMPLE_THREADS; i++)
        if (sample_threads[i].used && pthread_equal(sample_threads[i].th, thread)) {
            snprintf(sample_threads[i].name, sizeof sample_threads[i].name, "%s", name);
            for (char *c = sample_threads[i].name; *c; c++) if (*c == ' ') *c = '_';
        }
}
static void sample_handler(int sig, siginfo_t *si, void *uctx) {
    (void)sig, (void)si;
    if (!sample_on) return;
    const pthread_t me = pthread_self();
    const ucontext_t *uc = (const ucontext_t *)uctx;
    const uintptr_t base = hos_ps5_exe_base();
    uintptr_t at[SAMPLE_DEPTH];
    int n = 0;
    uintptr_t rip = (uintptr_t)uc->uc_mcontext.mc_rip - base;
    at[n++] = rip;
    const uintptr_t lo = (uintptr_t)uc->uc_mcontext.mc_rsp, hi = lo + (16u << 20);
    if (rip >= 0x7f0000000ull) at[n++] = *(const uintptr_t *)lo - base;   /* (a system-call wrapper's caller) */
    uintptr_t fp = (uintptr_t)uc->uc_mcontext.mc_rbp;
    while (n < SAMPLE_DEPTH && fp >= lo && fp < hi && !(fp & 7)) {
        at[n++] = ((const uintptr_t *)fp)[1] - base;
        const uintptr_t next = ((const uintptr_t *)fp)[0];
        if (next <= fp) break;
        fp = next;
    }
    uint64_t h = 1469598103934665603ull;
    for (int k = 0; k < n; k++) h = (h ^ at[k]) * 1099511628211ull;
    for (int i = 0; i < sample_n && i < SAMPLE_THREADS; i++) {
        SampleThread *t = &sample_threads[i];
        if (!t->used || !pthread_equal(t->th, me)) continue;
        uint32_t slot = (uint32_t)(h >> 40) & (SAMPLE_SLOTS - 1);
        for (int probe = 0; probe < 64; probe++, slot = (slot + 1) & (SAMPLE_SLOTS - 1)) {
            SampleChain *c = &t->chain[slot];
            if (c->count && c->hash != h) continue;
            if (!c->count) {
                c->hash = h, c->n = (uint8_t)n;
                for (int k = 0; k < n; k++) c->at[k] = at[k];
            }
            c->count++;
            return;
        }
        t->other++;
        return;
    }
}
static void *sampler_main(void *arg) {
    const int start = (int)(intptr_t)arg >> 16, seconds = (int)(intptr_t)arg & 0xffff;
    sceKernelUsleep((unsigned)start * 1000000u);
    sample_on = 1;
    fprintf(stderr, "[ps5] sampling %d threads for %d s\n", sample_n, seconds);
    const double end = now_ms() + seconds * 1000.0;
    while (now_ms() < end) {
        for (int i = 0; i < sample_n && i < SAMPLE_THREADS; i++)
            if (sample_threads[i].used) pthread_kill(sample_threads[i].th, SIGUSR1);
        sceKernelUsleep(2000);
    }
    sample_on = 0;
    sceKernelUsleep(50000);
    FILE *f = fopen("/app0/ps5_samples.txt", "w");
    if (!f) return NULL;
    for (int i = 0; i < sample_n && i < SAMPLE_THREADS; i++) {
        SampleThread *t = &sample_threads[i];
        for (int k = 0; k < SAMPLE_SLOTS; k++) {
            const SampleChain *c = &t->chain[k];
            if (!c->count) continue;
            fprintf(f, "%u %s", c->count, t->name);
            for (int d = 0; d < c->n; d++) fprintf(f, " 0x%lx", (unsigned long)c->at[d]);
            fputc('\n', f);
        }
        if (t->other) fprintf(f, "%u %s other\n", t->other, t->name);
    }
    fclose(f);
    fprintf(stderr, "[ps5] samples written to /app0/ps5_samples.txt\n");
    return NULL;
}
void hos_ps5_sample_start(void) {
    const char *e = getenv("HOS_PS5_SAMPLE");
    int start = 0, seconds = 0;
    if (!e || sscanf(e, "%d,%d", &start, &seconds) != 2 || seconds <= 0) return;
    sample_threads = calloc(SAMPLE_THREADS, sizeof *sample_threads);
    if (!sample_threads) return;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = sample_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    pthread_t t;
    if (pthread_create(&t, NULL, sampler_main, (void *)(intptr_t)(start << 16 | (seconds & 0xffff))) == 0) pthread_detach(t);
}

/* ---- SRW locks (host/posix/windows.h): one word, zero when free. Bit 31 a writer holds it, bit 30 a thread sleeps on
   it, bits 0-29 the readers holding it. A thread that cannot take it spins a little, then sets the sleeper bit and waits
   on the word; a release that finds the bit clears it and wakes every sleeper, which try again. Readers do not come in
   while a sleeper is marked, so a waiting writer is not starved by a stream of readers. ---- */
#define SRW_W 0x80000000u
#define SRW_S 0x40000000u
#define SRW_R 0x3fffffffu
#define SRW_SPINS 100
static void srw_sleep(volatile uint32_t *w, uint32_t seen) {
    if (!(seen & SRW_S) && !__atomic_compare_exchange_n(w, &seen, seen | SRW_S, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    hos_ps5_futex(w, FUTEX_WAIT_PRIVATE, seen | SRW_S, NULL);
}
static void srw_wake(volatile uint32_t *w) {
    __atomic_fetch_and(w, ~SRW_S, __ATOMIC_RELAXED);
    hos_ps5_futex(w, FUTEX_WAKE_PRIVATE, 0x7fffffff, NULL);
}
int hos_srw_try_lock(SRWLOCK *l) {
    uint32_t s = __atomic_load_n(&l->w, __ATOMIC_RELAXED);
    while (!(s & (SRW_W | SRW_R)))
        if (__atomic_compare_exchange_n(&l->w, &s, s | SRW_W, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    return 0;
}
void hos_srw_lock(SRWLOCK *l) {
    for (int spin = 0;; spin++) {
        uint32_t s = __atomic_load_n(&l->w, __ATOMIC_RELAXED);
        if (!(s & (SRW_W | SRW_R))) {
            if (__atomic_compare_exchange_n(&l->w, &s, s | SRW_W, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
            continue;
        }
        if (spin < SRW_SPINS) __builtin_ia32_pause();
        else srw_sleep(&l->w, s);
    }
}
void hos_srw_unlock(SRWLOCK *l) {
    if (__atomic_fetch_and(&l->w, ~SRW_W, __ATOMIC_RELEASE) & SRW_S) srw_wake(&l->w);
}
int hos_srw_try_lock_shared(SRWLOCK *l) {
    uint32_t s = __atomic_load_n(&l->w, __ATOMIC_RELAXED);
    while (!(s & (SRW_W | SRW_S)))
        if (__atomic_compare_exchange_n(&l->w, &s, s + 1, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    return 0;
}
void hos_srw_lock_shared(SRWLOCK *l) {
    for (int spin = 0;; spin++) {
        uint32_t s = __atomic_load_n(&l->w, __ATOMIC_RELAXED);
        if (!(s & (SRW_W | SRW_S))) {
            if (__atomic_compare_exchange_n(&l->w, &s, s + 1, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
            continue;
        }
        if (spin < SRW_SPINS) __builtin_ia32_pause();
        else srw_sleep(&l->w, s);
    }
}
void hos_srw_unlock_shared(SRWLOCK *l) {
    const uint32_t s = __atomic_sub_fetch(&l->w, 1, __ATOMIC_RELEASE);
    if (!(s & SRW_R) && (s & SRW_S)) srw_wake(&l->w);
}
void hos_srw_release(SRWLOCK *l) {
    if (__atomic_load_n(&l->w, __ATOMIC_RELAXED) & SRW_W) hos_srw_unlock(l);
    else hos_srw_unlock_shared(l);
}

/* The title's free direct memory in all, whatever its pieces' sizes: every allocated range walked (~240 of them in play). */
static uint64_t direct_room_now(uint64_t *pieces) {
    struct { int64_t start, end; int type; } q;
    int sceKernelDirectMemoryQuery(int64_t offset, int flags, void *info, size_t size);
    const int64_t total = (int64_t)sceKernelGetDirectMemorySize();
    uint64_t held = 0, n = 0;
    int64_t off = 0, last_end = 0;
    while (off < total && sceKernelDirectMemoryQuery(off, 1, &q, sizeof q) == 0 && q.end > q.start) {
        if (q.start > last_end) n++;
        held += (uint64_t)(q.end - q.start), last_end = q.end, off = q.end;
    }
    if (last_end < total) n++;
    if (pieces) *pieces = n;
    return (uint64_t)total - held;
}
/* The same for the renderer, which asks at every texture it makes (gpu/vk/vk_texture.cpp): counted at most every 50 ms. */
uint64_t hos_ps5_direct_room(void) {
    static int64_t at;
    static uint64_t room;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const int64_t was = __atomic_load_n(&at, __ATOMIC_RELAXED);
    if (!was || now.QuadPart - was > 50000000LL) {
        __atomic_store_n(&room, direct_room_now(NULL), __ATOMIC_RELAXED);
        __atomic_store_n(&at, now.QuadPart, __ATOMIC_RELAXED);
    }
    return __atomic_load_n(&room, __ATOMIC_RELAXED);
}

/* ---- the memory floor: the title closes itself before the console runs out of direct memory ----
   A title that takes the last of its direct memory does not always just crash: on a base PS5 (12 GiB for the title) entering
   Castle Town took the whole console down twice (firmware 12.60, issue #4, measured by morpheus302). So a thread watches what is
   free in all and, below HOS_PS5_MEM_FLOOR_MB (192 MiB; 0 turns the watch off), says why on the console and in klog and asks
   the shell to close the title, the way a player's quit does. It does not make room: it only keeps the console up. Read every
   250 ms, every 25 ms once less than 1 GiB is left (a burst of render targets takes a gigabyte in a few frames there). */
struct ps5_notification { uint8_t reserved[45]; char message[3075]; };   /* (what the shell's notification request takes) */
int sceKernelSendNotificationRequest(int device, struct ps5_notification *request, size_t size, int blocking);
static void notify_player(const char *text) {   /* (a notification on the console's screen, which outlives the title) */
    static struct ps5_notification note;
    snprintf(note.message, sizeof note.message, "%s", text);
    (void)sceKernelSendNotificationRequest(0, &note, sizeof note, 0);
}
void hos_ps5_notify(const char *text) { notify_player(text); }   /* (host/ps5/migrate_id.c) */
static uint64_t floor_bytes(void) {
    const char *e = getenv("HOS_PS5_MEM_FLOOR_MB");
    return (e && *e ? strtoull(e, NULL, 10) : 192) << 20;
}
static const char *const trace_paths[2] = {"/data/homebrew/PPSA99198/logs/crash_trace.txt",
                                           "/data/longshot/PPSA99198/logs/crash_trace.txt"};
static void ps5_write_crash_trace(const char *reason, uint64_t room_mb) {
    char buf[512];
    uint64_t pkey = __atomic_load_n(&g_last_draw_key, __ATOMIC_RELAXED);
    int is_comp = __atomic_load_n(&g_last_draw_is_compute, __ATOMIC_RELAXED) ? 1 : 0;
    uint64_t gfx_key = __atomic_load_n(&g_last_gfx_key, __ATOMIC_RELAXED);
    uint64_t gfx_s0 = __atomic_load_n(&g_last_gfx_stage0, __ATOMIC_RELAXED);
    uint64_t gfx_s1 = __atomic_load_n(&g_last_gfx_stage1, __ATOMIC_RELAXED);
    uint64_t cs_key = __atomic_load_n(&g_last_cs_key, __ATOMIC_RELAXED);
    int64_t pres = __atomic_load_n(&g_last_present_seen, __ATOMIC_RELAXED);
    int n = snprintf(buf, sizeof buf,
        "[PS5-TRACE] %s | present=%lld | free_mem=%llu MiB | zone_boost=%d | last_gfx=%016llx (s0=%016llx, s1=%016llx) | last_cs=%016llx | is_compute=%d | prog_key=%016llx\n",
        reason, (long long)pres, (unsigned long long)room_mb, zone_boost_active(),
        (unsigned long long)gfx_key, (unsigned long long)gfx_s0, (unsigned long long)gfx_s1,
        (unsigned long long)cs_key, is_comp, (unsigned long long)pkey);
    if (n > 0) {
        int fd = open(trace_paths[0], O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0666);
        if (fd < 0) fd = open(trace_paths[1], O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0666);
        if (fd >= 0) {
            (void)write(fd, buf, (size_t)n);
            close(fd);
        }
        hos_ps5_klog_now("%s", buf);
    }
}
/* (longshot) The crash trace's file, for the Debug tab's GPU freeze shader row (gpu/vk/vk_menu.cpp, gpu/vk/gpu_skip.h): the
   first of the two places that has one, else the first */
const char *hos_ps5_trace_path(void) {
    return access(trace_paths[0], F_OK) == 0 || access(trace_paths[1], F_OK) != 0 ? trace_paths[0] : trace_paths[1];
}
/* (longshot) A line of the shader probe (gpu/vk/vk_draw.cpp probe_dispatch) into the crash trace, as [PS5-PROBE] <line>:
   synchronous, so it is there even when the GPU stops right after */
void hos_ps5_trace_note(const char *line) {
    int fd = open(trace_paths[0], O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0666);
    if (fd < 0) fd = open(trace_paths[1], O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0666);
    if (fd < 0) return;
    (void)write(fd, "[PS5-PROBE] ", 12);
    (void)write(fd, line, strlen(line));
    (void)write(fd, "\n", 1);
    close(fd);
}

/* (longshot) The report a break leaves in bug-reports/ (host/ps5/ps5_bug_report.c), with what the title knows now: once per
   run for each kind ("crash", "freeze"), in the title folder the crash trace is in */
#include "ps5_bug_report.h"
void hos_ps5_bug_report(const char *kind, const char *reason, const char *detail) {
    static int crash_done, freeze_done;
    int *done = kind && !strcmp(kind, "freeze") ? &freeze_done : &crash_done;
    if (__atomic_exchange_n(done, 1, __ATOMIC_ACQ_REL)) return;
    static char title[256], facts[2048], made[1024];
    const char *trace = hos_ps5_trace_path();
    const char *cut = strstr(trace, "/logs/crash_trace.txt");
    snprintf(title, sizeof title, "%.*s", cut ? (int)(cut - trace) : (int)strlen(trace), trace);
    const char *hos_version(void);
    const char *asset_prefetch_scene_now(void);
    int hos_longshot_env_read(void);   /* (host/hos_main.c) */
    const char *scene = asset_prefetch_scene_now();
    const uint64_t pkey = __atomic_load_n(&g_last_draw_key, __ATOMIC_RELAXED);
    const int is_comp = __atomic_load_n(&g_last_draw_is_compute, __ATOMIC_RELAXED);
    snprintf(facts, sizeof facts,
             "Version: %s\nScene: %s\nFree memory: %llu MiB (the last the watchdog saw)\nFrames shown: %lld\n"
             "Last graphics program: %016llx (stages %016llx, %016llx)\nLast compute program: %016llx\n"
             "Last program drawn: %016llx (%s)\nMemory floor: %llu MiB (the title closes itself under it)\n"
             "longshot_env.txt: %s\n", hos_version(), scene && scene[0] ? scene : "not known yet",
             (unsigned long long)__atomic_load_n(&g_ps5_free_mem_mb, __ATOMIC_RELAXED),
             (long long)__atomic_load_n(&g_last_present_seen, __ATOMIC_RELAXED),
             (unsigned long long)__atomic_load_n(&g_last_gfx_key, __ATOMIC_RELAXED),
             (unsigned long long)__atomic_load_n(&g_last_gfx_stage0, __ATOMIC_RELAXED),
             (unsigned long long)__atomic_load_n(&g_last_gfx_stage1, __ATOMIC_RELAXED),
             (unsigned long long)__atomic_load_n(&g_last_cs_key, __ATOMIC_RELAXED),
             (unsigned long long)pkey, is_comp ? "compute" : "graphics",
             (unsigned long long)(floor_bytes() >> 20),
             hos_longshot_env_read() ? "read" : "not found (the PS5 profile's safe values were used)");
    if (hos_ps5_bug_report_write(title, kind ? kind : "crash", reason, detail, facts, made, sizeof made))
        hos_ps5_klog_now("[ps5] the break's report: %s", made);
}

static void ps5_crash_sig_handler(int sig) {
    char msg[64];
    snprintf(msg, sizeof msg, "SIGNAL_%d", sig);
    ps5_write_crash_trace(msg, __atomic_load_n(&g_ps5_free_mem_mb, __ATOMIC_RELAXED));
    hos_ps5_bug_report("crash", msg, sig == SIGSEGV || sig == SIGBUS ? "a memory fault" : sig == SIGILL ?
                       "an illegal instruction" : sig == SIGABRT ? "an abort" : NULL);
    _exit(128 + sig);
}

void hos_log(const char *fmt, ...);   /* (host/hos_thread.c: the log, kept for a break's report) */

/* (longshot) logs/memory.txt (host/ps5/memory_line.h): the console's memory and the renderer's at each zone change, 5 s after
   it, every minute and just before a floor exit, written from this watch thread */
#include "memory_line.h"
#include "ps5_logfile.h"
#include "asset_prefetch.h"
static int mem_zone_changed;
static void mem_on_zone(const char *old_zone, const char *new_zone) {   /* (the prefetch's zone change: host/ps5/asset_prefetch.c) */
    (void)old_zone, (void)new_zone;
    __atomic_store_n(&mem_zone_changed, 1, __ATOMIC_RELEASE);
}
static void mem_write(const char *why, uint64_t room, uint64_t started_ms) {
    int64_t at = 0;
    size_t largest = 0;
    sceKernelAvailableDirectMemorySize(0, sceKernelGetDirectMemorySize(), 0x10000, &at, &largest);
    AssetPrefetchStats ps;
    memset(&ps, 0, sizeof ps);
    asset_prefetch_stats(&ps);
    char renderer[512] = "";
    extern void rx_vk_memory_stats(char *out, size_t n) __attribute__((weak));
    if (rx_vk_memory_stats) rx_vk_memory_stats(renderer, sizeof renderer);
    const uint64_t now = zone_now_ms();
    char line[1024];
    memory_line(line, sizeof line, (double)(now - started_ms) / 1000.0, why, asset_prefetch_scene_now(), asset_prefetch_zone_now(),
                room >> 20, (uint64_t)largest >> 20, __atomic_load_n(&committed_bytes, __ATOMIC_RELAXED) >> 20, ps.held_bytes >> 20,
                __atomic_load_n(&g_zone_boost_until_ms, __ATOMIC_RELAXED) > now, renderer);
    hos_ps5_logfile("memory.txt", line);
    {   /* (every line, the switch on or off: what an A/B of HOS_PS5_HEAP_GIVE_BACK compares) the game's pages taken again from
           what was given back, all that was given back, and the frames */
        void hos_vi_pace(int64_t *frames, int64_t *slow, double *worst_ms);   /* (host/nn_vi.c) */
        int64_t frames = 0, slow = 0;
        double worst = 0;
        hos_vi_pace(&frames, &slow, &worst);
        const uint64_t reused = __atomic_load_n(&reused_bytes, __ATOMIC_RELAXED),   /* (no wait for window_lock: a floor exit's) */
                       given = __atomic_load_n(&decommitted_bytes, __ATOMIC_RELAXED);
        size_t retained_dm = 0;
        uint64_t released_dm = 0;
        hos_ps5_free_units_stats(&retained_dm, &released_dm);
        const uint64_t trim_runs = __atomic_load_n(&g_trim_runs, __ATOMIC_RELAXED);
        if (dm_offset_allocator_on()) {
            dm_pool_stats_t dm_st;
            ps5_dm_pool_stats(&dm_st);
            snprintf(line, sizeof line, "pool reused_mb=%llu decommitted_mb=%llu free_units_mb=%zu released_dm_mb=%llu trim_runs=%llu dm_slabs=%zu dm_slabs_mb=%zu dm_slabs_used_mb=%zu dm_released_slabs_mb=%llu frames=%lld slow_frames=%lld worst_ms=%.1f",
                     (unsigned long long)(reused >> 20), (unsigned long long)(given >> 20),
                     retained_dm >> 20, (unsigned long long)(released_dm >> 20), (unsigned long long)trim_runs,
                     dm_st.small_slabs_count, dm_st.small_slabs_bytes >> 20, dm_st.small_used_bytes >> 20,
                     (unsigned long long)(dm_st.released_slabs_bytes >> 20),
                     (long long)frames, (long long)slow, worst);
        } else {
            snprintf(line, sizeof line, "pool reused_mb=%llu decommitted_mb=%llu free_units_mb=%zu released_dm_mb=%llu trim_runs=%llu frames=%lld slow_frames=%lld worst_ms=%.1f",
                     (unsigned long long)(reused >> 20), (unsigned long long)(given >> 20),
                     retained_dm >> 20, (unsigned long long)(released_dm >> 20), (unsigned long long)trim_runs,
                     (long long)frames, (long long)slow, worst);
        }
        hos_ps5_logfile("memory.txt", line);
        int hos_oot_heap_line(char *out, size_t cap), hos_oot_heap_top(char *out, size_t cap, int k);   /* (host/oot_heap_give_back.c) */
        if (hos_oot_heap_line(line, sizeof line) > 0) hos_ps5_logfile("memory.txt", line);
        if ((!strcmp(why, "after") || !strcmp(why, "floor")) && hos_oot_heap_top(line, sizeof line, 12) > 5)
            hos_ps5_logfile("memory.txt", line);
    }
    extern int rx_vk_tags_wanted __attribute__((weak));   /* (gpu/vk/vk_texture.cpp: the renderer counts on its own thread) */
    if (!strcmp(why, "after") && &rx_vk_tags_wanted) __atomic_store_n(&rx_vk_tags_wanted, 1, __ATOMIC_RELEASE);
}

static void *memory_floor_watch(void *unused) {
    (void)unused;
    const uint64_t floor = floor_bytes();
    uint64_t low = UINT64_MAX;
    signal(SIGSEGV, ps5_crash_sig_handler);
    signal(SIGABRT, ps5_crash_sig_handler);
    signal(SIGBUS, ps5_crash_sig_handler);
    signal(SIGILL, ps5_crash_sig_handler);
    int64_t last_seen_p = 0;
    uint64_t last_progress_ms = zone_now_ms();
    int hang_logged = 0;
    ps5_write_crash_trace("BOOT_WATCHDOG_ACTIVE", 0);
    MemSched sched = MEM_SCHED_INIT;
    const uint64_t started_ms = zone_now_ms();
    for (;;) {
        uint64_t pieces = 0;
        uint64_t room = direct_room_now(&pieces);
        if (free_units_keep_mb() >= 0 && (room >> 20) < 900) {
            size_t retained = 0;
            hos_ps5_free_units_stats(&retained, NULL);
            if (retained > 0 && hos_ps5_trim_free_units(0) > 0)
                room = direct_room_now(&pieces);
        }
        {   /* (logs/memory.txt, on its schedule) */
            const char *why = mem_sched_due(&sched, zone_now_ms(), __atomic_exchange_n(&mem_zone_changed, 0, __ATOMIC_ACQ_REL));
            if (why) mem_write(why, room, started_ms);
        }
        if (room < (1ull << 30) && room >> 28 < low >> 28)
            hos_log("[ps5] memory floor: %llu MiB of direct memory free in %llu pieces (the title closes under %llu)",
                    (unsigned long long)(room >> 20), (unsigned long long)pieces, (unsigned long long)(floor >> 20));
        if (room < low) low = room;
        int64_t cur_p = __atomic_load_n(&g_last_present_seen, __ATOMIC_RELAXED);
        uint64_t now_t = zone_now_ms();
        if (cur_p != last_seen_p) {
            last_seen_p = cur_p;
            last_progress_ms = now_t;
            hang_logged = 0;
        } else if (cur_p > 30 && hang_logged >= 1 && hang_logged <= 2 &&
                   (now_t - last_progress_ms) >= (hang_logged == 1 ? 6000ULL : 15000ULL)) {
            /* (longshot) the markers read again 6 and 15 s into the freeze: the same marker, the GPU stopped (a fault, a loop
               that never ends); a later one, the GPU still working through something very long (a draw or dispatch with a
               count far past what it should be) */
            extern uint64_t rx_vk_gpu_running_program(char *line, size_t cap) __attribute__((weak));
            static char again[256 + 24];
            snprintf(again, 24, "[PS5-MARKERS +%2us]  ", hang_logged == 1 ? 6u : 15u);
            const size_t at = strlen(again);
            if (rx_vk_gpu_running_program) rx_vk_gpu_running_program(again + at, sizeof again - at);
            if (again[at]) {
                hos_ps5_trace_note(again);
                hos_log("[ps5] GPU freeze, later: %s", again);
            }
            hang_logged++;
        } else if (cur_p > 30 && !hang_logged && (now_t - last_progress_ms) >= 2000ULL) {
            hang_logged = 1;
            ps5_write_crash_trace("GPU_FREEZE_2S", room >> 20);
            {   /* (the Debug tab's GPU freeze shader on: the program it stopped on left out from now on, gpu/vk/vk_menu.cpp) */
                extern int rx_vk_gpu_freeze_caught(uint64_t key) __attribute__((weak));
                extern uint64_t rx_vk_gpu_running_program(char *line, size_t cap) __attribute__((weak));
                /* (with the buffer markers, RX_VK_CHECKPOINTS=1: the program the GPU runs, not the one the CPU recorded
                   last, which is often a frame ahead: gpu/vk/vk_draw.cpp) */
                static char marks[256 + 16];
                const uint64_t running = rx_vk_gpu_running_program ? rx_vk_gpu_running_program(marks + 16, sizeof marks - 16) : 0;
                if (marks[16]) {
                    memcpy(marks, "[PS5-MARKERS]   ", 16);
                    hos_ps5_trace_note(marks);
                    hos_log("[ps5] GPU freeze: %s", marks + 16);
                }
                const uint64_t key = running ? running : __atomic_load_n(&g_last_draw_key, __ATOMIC_RELAXED);
                if (rx_vk_gpu_freeze_caught && rx_vk_gpu_freeze_caught(key))
                    hos_log("[ps5] GPU freeze: program %016llx left out from now on (the Debug tab's GPU freeze shader is on)",
                            (unsigned long long)key);
            }
            hos_ps5_bug_report("freeze", "GPU_FREEZE_2S", "no frame for 2 s (the GPU stopped, or the game waits on it)");
            /* (and what the last watched dispatch was given, when the probe watches a program: RX_VK_PROBE_PROG, or the
               program of the last freeze; gpu/vk/vk_draw.cpp probe_dispatch) */
            static char probe[ZONE_PROBE_LINE + 32];
            memcpy(probe, "last before the freeze: ", 24);
            if (zone_probe_take(probe + 24, sizeof probe - 24)) hos_ps5_trace_note(probe);
        }
        zone_boost_update_mem(room >> 20, floor >> 20);
        if (room < floor) {
            int64_t at = 0;
            size_t largest = 0;
            sceKernelAvailableDirectMemorySize(0, sceKernelGetDirectMemorySize(), 0x10000, &at, &largest);
            struct ps5_heap_stats heap = {0};
            ps5_heap_stats(&heap);
            extern uint64_t radv_ps5_allocated_bytes;
            hos_log("[ps5] memory floor: %llu MiB free (largest piece %llu MiB, %llu pieces) is under the floor of %llu MiB: "
                    "closing the title before the console runs out (direct memory %llu MiB: guest pages %llu MiB, heap %llu MiB, "
                    "the driver's buffers %llu MiB)",
                    (unsigned long long)(room >> 20), (unsigned long long)(largest >> 20), (unsigned long long)pieces,
                    (unsigned long long)(floor >> 20), (unsigned long long)(sceKernelGetDirectMemorySize() >> 20),
                    (unsigned long long)(committed_bytes >> 20), (unsigned long long)(heap.mapped_bytes >> 20),
                    (unsigned long long)(__atomic_load_n(&radv_ps5_allocated_bytes, __ATOMIC_RELAXED) >> 20));
            hos_ps5_trace("memory floor: %llu MiB of direct memory free (largest piece %llu MiB, %llu pieces), under the floor "
                          "of %llu MiB: the title closes itself (guest pages %llu MiB, heap %llu MiB, the driver's buffers %llu MiB)",
                          (unsigned long long)(room >> 20), (unsigned long long)(largest >> 20), (unsigned long long)pieces,
                          (unsigned long long)(floor >> 20), (unsigned long long)(committed_bytes >> 20),
                          (unsigned long long)(heap.mapped_bytes >> 20),
                          (unsigned long long)(__atomic_load_n(&radv_ps5_allocated_bytes, __ATOMIC_RELAXED) >> 20));
            /* (after the breakdown: the report's log.txt then has it) */
            hos_ps5_bug_report("crash", "MEMORY_FLOOR_EXIT", "the title closed itself: the console was running out of memory");
            {   /* (what the first start's pipeline build has under way, if it is building: gpu/vk/vk_draw.cpp) */
                extern void rx_vk_inflight(char *out, size_t n) __attribute__((weak));
                char inflight[1024];
                if (rx_vk_inflight) {
                    rx_vk_inflight(inflight, sizeof inflight);
                    if (inflight[0]) hos_log("[ps5] memory floor: pipelines being built:%s", inflight);
                }
            }
            {   /* (the start-up's shader preparation under way, gpu/vk/vk_main.cpp: no setting of the player's to blame, and the
                   next start goes on from what was kept) */
                extern int rx_vk_preparing(void) __attribute__((weak));
                if (rx_vk_preparing && rx_vk_preparing())
                    notify_player("Longshot ran out of memory while preparing the game's graphics and was closed to keep the "
                                  "console safe. Start it again: it goes on from where it stopped.");
                else
                    notify_player("Longshot ran out of memory and was closed to keep the console safe. Lower the resolution or "
                                  "turn off frame generation in the menu, then load your last save.");
            }
            mem_write("floor", room, started_ms);
            hos_ps5_exit(3);
        }
        sceKernelUsleep(room < (1ull << 30) ? 25000 : 250000);
    }
    return NULL;
}
/* (host/hos_main.c: after longshot_env.txt is read, which may set the floor) */
void hos_ps5_memory_floor_start(void) {
    asset_prefetch_on_zone(mem_on_zone);
    hos_ps5_trace_start();   /* (its own switch, HOS_PS5_TRACE; before the floor's: the trace is there with the floor off too) */
    if (!floor_bytes()) {
        fprintf(stderr, "[ps5] memory floor: off (HOS_PS5_MEM_FLOOR_MB=0)\n");
        return;
    }
    fprintf(stderr, "[ps5] memory floor: the title closes itself under %llu MiB of free direct memory\n",
            (unsigned long long)(floor_bytes() >> 20));
    pthread_t t;
    if (pthread_create(&t, NULL, memory_floor_watch, NULL) == 0) pthread_detach(t);
}

/* HOS_PS5_ZERO_SCAN=1: how much of the game's backed memory holds nothing but zeros, by 64 KiB unit (pages it never wrote, or
   cleared: what a first-touch commit would not have backed). Read 64 MiB at a time under the window's lock, so no unit goes
   away under the read; units the game has made unreadable are left out */
static uint64_t zero_units_now(uint64_t *ahead) {
    uint64_t zero = 0;
    *ahead = 0;
    for (uint64_t u = 0; u < GUEST_UNITS; u += 1024) {
        pthread_mutex_lock(&window_lock);
        for (uint64_t k = u; k < u + 1024 && k < GUEST_UNITS; k++) {
            if (unit_state[k] != U_COMMITTED) continue;
            void *at = (void *)(HOS_PS5_GUEST_LO + k * UNIT), *start = NULL, *end = NULL;
            uint32_t prot = 0;
            if (sceKernelQueryMemoryProtection(at, &start, &end, &prot) != 0 || !(prot & PS5_KERNEL_PROT_CPU_READ) ||
                (uintptr_t)end < (uintptr_t)at + UNIT)
                continue;
            const uint64_t *p = at;
            size_t i = 0;
            while (i < UNIT / 8 && !p[i]) i++;
            zero += i == UNIT / 8;
            if (i == UNIT / 8 && unit_ahead && unit_ahead[k]) (*ahead)++;
        }
        pthread_mutex_unlock(&window_lock);
    }
    *ahead *= UNIT;
    return zero * UNIT;
}

/* ---- HOS_PS5_CPU=1: the whole process's CPU use every 5 s (every thread, the ones the sampler cannot see too) ---- */
#include <sys/resource.h>
static void *cpu_meter(void *unused) {
    (void)unused;
    if (getenv("HOS_PS5_ZERO_SCAN")) {
        uint8_t *marks = calloc(GUEST_UNITS, 1);
        pthread_mutex_lock(&window_lock);
        unit_ahead = marks;
        pthread_mutex_unlock(&window_lock);
    }
    struct rusage before;
    getrusage(RUSAGE_SELF, &before);
    double t0 = now_ms();
    for (;;) {
        sceKernelUsleep(5000000);
        struct rusage now;
        getrusage(RUSAGE_SELF, &now);
        const double t = now_ms();
        const double user = (now.ru_utime.tv_sec - before.ru_utime.tv_sec) * 1e3 + (now.ru_utime.tv_usec - before.ru_utime.tv_usec) / 1e3;
        const double sys = (now.ru_stime.tv_sec - before.ru_stime.tv_sec) * 1e3 + (now.ru_stime.tv_usec - before.ru_stime.tv_usec) / 1e3;
        int64_t at = 0;
        size_t largest = 0;
        sceKernelAvailableDirectMemorySize(0, sceKernelGetDirectMemorySize(), 0x10000, &at, &largest);
        struct ps5_heap_stats heap = {0};
        ps5_heap_stats(&heap);
        {   /* (who holds the title's direct memory: what is taken, what is free in how many pieces, and what the guest window
               keeps without using it (the units a decommit left, the rest of its current block)) */
            uint64_t pieces = 0;
            const uint64_t room = direct_room_now(&pieces), total = sceKernelGetDirectMemorySize();
            uint64_t kept = 0, ahead = 0;
            if (dm_offset_allocator_on()) {
                dm_pool_stats_t dm_st;
                ps5_dm_pool_stats(&dm_st);
                kept = dm_st.small_slabs_bytes - dm_st.small_used_bytes;
            } else {
                pthread_mutex_lock(&window_lock);
                kept = (uint64_t)free_count * UNIT;
                ahead = (uint64_t)(block_end - block_next);
                pthread_mutex_unlock(&window_lock);
            }
            if (getenv("HOS_PS5_ZERO_SCAN")) {
                const double z0 = now_ms();
                uint64_t ahead = 0;
                const uint64_t zero = zero_units_now(&ahead);
                fprintf(stderr, "[ps5] guest pages: %llu MiB of %llu backed hold only zeros, %llu MiB of those backed for the "
                        "GPU or a file read before the game touched them (read in %.0f ms)\n", (unsigned long long)(zero >> 20),
                        (unsigned long long)(committed_bytes >> 20), (unsigned long long)(ahead >> 20), now_ms() - z0);
            }
            extern uint64_t radv_ps5_allocated_bytes;   /* (the driver's buffers, all of them: its winsys counts them) */
            fprintf(stderr, "[ps5] direct memory: %llu MiB taken, %llu free in %llu pieces; the driver's buffers %llu MiB; the guest "
                    "window keeps %llu MiB of decommitted units and %llu MiB of its block unused\n",
                    (unsigned long long)((total - room) >> 20), (unsigned long long)(room >> 20), (unsigned long long)pieces,
                    (unsigned long long)(__atomic_load_n(&radv_ps5_allocated_bytes, __ATOMIC_RELAXED) >> 20),
                    (unsigned long long)(kept >> 20), (unsigned long long)(ahead >> 20));
            /* (a driver built with its buffers counted by purpose and size, for diagnosis: PS5_Mesa's radv_ps5_bo.c) */
            extern uint64_t radv_ps5_account_bytes[6][3] __attribute__((weak)), radv_ps5_account_count[6][3] __attribute__((weak));
            if (radv_ps5_account_bytes) {
                static const char *const rows[6] = {"application", "queries", "descriptor pools", "uploads and fences",
                                                    "shader code and scratch", "command streams"};
                char line[640];
                int n = 0;
                for (int r = 0; r < 6; r++)
                    n += snprintf(line + n, sizeof line - n, "; %s %llu MiB (%llu+%llu+%llu in %llu+%llu+%llu)", rows[r],
                                  (unsigned long long)((radv_ps5_account_bytes[r][0] + radv_ps5_account_bytes[r][1] +
                                                        radv_ps5_account_bytes[r][2]) >> 20),
                                  (unsigned long long)(radv_ps5_account_bytes[r][0] >> 20),
                                  (unsigned long long)(radv_ps5_account_bytes[r][1] >> 20),
                                  (unsigned long long)(radv_ps5_account_bytes[r][2] >> 20),
                                  (unsigned long long)radv_ps5_account_count[r][0], (unsigned long long)radv_ps5_account_count[r][1],
                                  (unsigned long long)radv_ps5_account_count[r][2]);
                fprintf(stderr, "[ps5] driver buffers by purpose (under 1 MiB + under 16 + larger)%s\n", line);
            }
        }
#ifdef PS5_HEAP_TRIM   /* (a platform heap that counts what its arenas hold in blocks handed out: PS5_PayloadSDK 55a2de0) */
        fprintf(stderr, "[ps5] heap: %llu MiB mapped in %u segments, %llu MiB of it in blocks in use, %u arenas\n",
                (unsigned long long)(heap.mapped_bytes >> 20), heap.segments, (unsigned long long)(heap.in_use_bytes >> 20), heap.arenas);
#endif
        fprintf(stderr, "[ps5] cpu: %.0f%% of one core (user %.0f%%, system %.0f%%) over %.1f s; guest pages %llu MiB; heap %llu MiB "
                "(peak %llu); stacks %lld MiB in %lld; direct memory %lld MiB, largest free piece %llu MiB\n",
                100 * (user + sys) / (t - t0), 100 * user / (t - t0), 100 * sys / (t - t0), (t - t0) / 1e3,
                (unsigned long long)(committed_bytes >> 20), (unsigned long long)(heap.mapped_bytes >> 20),
                (unsigned long long)(heap.peak_bytes >> 20), (long long)(stack_bytes >> 20), (long long)stack_count,
                (long long)(sceKernelGetDirectMemorySize() >> 20), (unsigned long long)(largest >> 20));
        before = now, t0 = t;
    }
    return NULL;
}
void hos_ps5_cpu_meter(void) {
    const char *e = getenv("HOS_PS5_CPU");
    if (!e || *e != '1') return;
    pthread_t t;
    if (pthread_create(&t, NULL, cpu_meter, NULL) == 0) pthread_detach(t);
}

