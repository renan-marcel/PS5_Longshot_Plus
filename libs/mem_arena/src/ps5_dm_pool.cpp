#include "mem_arena/ps5_dm_pool.h"

#include "offsetAllocator.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#ifdef __PROSPERO__
#include <ps5platform/kernel.h>
#endif

namespace {

constexpr size_t DM_UNIT_BYTES = 64u * 1024u;
constexpr size_t DM_LARGE_THRESH = 2u * 1024u * 1024u;
constexpr size_t DM_SLAB_BYTES = 2u * 1024u * 1024u;
constexpr uint32_t DM_SLAB_UNITS = static_cast<uint32_t>(DM_SLAB_BYTES / DM_UNIT_BYTES);
constexpr uint32_t DM_SLAB_MAX_ALLOCS = 1024u;
constexpr uint64_t DM_LARGE_FLAG = 1ULL << 63;
constexpr size_t DM_MAX_SLAB_SLOTS = 8192u; /* 8192 * 2 MiB = 16 GiB (fits in 31-bit slab_idx) */

size_t align_up(size_t value, size_t align) noexcept {
    return (value + align - 1u) & ~(align - 1u);
}

#ifdef __PROSPERO__

int dm_backend_alloc(size_t bytes, size_t align, off_t* out_phys) noexcept {
    int64_t phys = 0;
    const int64_t total_dm = sceKernelGetDirectMemorySize();
    const int32_t rc = sceKernelAllocateDirectMemory(
        0, total_dm, bytes, align, PS5_KERNEL_DIRECT_TYPE_CPU, &phys);
    if (rc != 0) {
        return rc < 0 ? static_cast<int>(rc) : -ENOMEM;
    }
    *out_phys = static_cast<off_t>(phys);
    return 0;
}

int dm_backend_release(off_t phys, size_t bytes) noexcept {
    const int32_t rc = sceKernelReleaseDirectMemory(static_cast<int64_t>(phys), bytes);
    if (rc == 0) {
        return 0;
    }
    return rc < 0 ? static_cast<int>(rc) : -static_cast<int>(rc);
}

#else

struct MockKernelAlloc {
    off_t phys = 0;
    size_t bytes = 0;
};

std::mutex g_mock_mu;
off_t g_mock_next_phys = static_cast<off_t>(0x100000000ULL);
std::vector<MockKernelAlloc> g_mock_allocs;

int dm_backend_alloc(size_t bytes, size_t align, off_t* out_phys) noexcept {
    if (bytes == 0 || align == 0 || (align & (align - 1u)) != 0) {
        return -EINVAL;
    }
    std::lock_guard<std::mutex> lock(g_mock_mu);
    const uint64_t cur = static_cast<uint64_t>(g_mock_next_phys);
    const uint64_t aligned = (cur + align - 1u) & ~(static_cast<uint64_t>(align) - 1u);
    if (aligned > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) - bytes) {
        return -ENOMEM;
    }
    const off_t phys = static_cast<off_t>(aligned);
    g_mock_next_phys = static_cast<off_t>(aligned + bytes);
    g_mock_allocs.push_back({phys, bytes});
    *out_phys = phys;
    return 0;
}

int dm_backend_release(off_t phys, size_t bytes) noexcept {
    std::lock_guard<std::mutex> lock(g_mock_mu);
    for (size_t i = 0; i < g_mock_allocs.size(); ++i) {
        if (g_mock_allocs[i].phys == phys && g_mock_allocs[i].bytes == bytes) {
            g_mock_allocs[i] = g_mock_allocs.back();
            g_mock_allocs.pop_back();
            return 0;
        }
    }
    return -ENOENT;
}

#endif

struct Slab {
    off_t base_phys = 0;
    uint32_t used_units = 0;
    bool active = false;
    bool releasing = false;
    std::unique_ptr<OffsetAllocator::Allocator> allocator;
};

std::mutex g_mu;
Slab g_slabs[DM_MAX_SLAB_SLOTS];
size_t g_slabs_used = 0;
uint64_t g_released_slabs_bytes = 0;

uint64_t pack_small_handle(size_t slab_idx, uint32_t metadata) noexcept {
    return (static_cast<uint64_t>(slab_idx) << 32) | static_cast<uint64_t>(metadata);
}

} // namespace

extern "C" int ps5_dm_pool_alloc(size_t bytes, dm_alloc_t* out) {
    if (!out || bytes == 0) {
        return -EINVAL;
    }
    out->phys_addr = 0;
    out->handle = 0;

    if (bytes >= DM_LARGE_THRESH) {
        if (bytes > std::numeric_limits<size_t>::max() - (DM_UNIT_BYTES - 1u)) {
            return -EINVAL;
        }
        const size_t aligned_bytes = align_up(bytes, DM_UNIT_BYTES);
        off_t phys = 0;
        const int rc = dm_backend_alloc(aligned_bytes, DM_LARGE_THRESH, &phys);
        if (rc != 0) {
            return rc;
        }
        out->phys_addr = phys;
        out->handle = DM_LARGE_FLAG;
        return 0;
    }

    const uint32_t units = static_cast<uint32_t>((bytes + DM_UNIT_BYTES - 1u) / DM_UNIT_BYTES);

    {
        std::lock_guard<std::mutex> lock(g_mu);
        uint32_t max_used_cap = DM_SLAB_UNITS;
        size_t last_tie_idx = 0;
        bool has_tie_cap = false;
        for (;;) {
            size_t best_idx = DM_MAX_SLAB_SLOTS;
            uint32_t best_used = 0;
            for (size_t i = 0; i < g_slabs_used; ++i) {
                const Slab& slab = g_slabs[i];
                if (!slab.active || !slab.allocator || (DM_SLAB_UNITS - slab.used_units) < units) {
                    continue;
                }
                if (slab.used_units > max_used_cap) {
                    continue;
                }
                if (has_tie_cap && slab.used_units == max_used_cap && i <= last_tie_idx) {
                    continue;
                }
                if (best_idx == DM_MAX_SLAB_SLOTS || slab.used_units > best_used) {
                    best_idx = i;
                    best_used = slab.used_units;
                }
            }
            if (best_idx == DM_MAX_SLAB_SLOTS) {
                break;
            }
            Slab& slab = g_slabs[best_idx];
            const OffsetAllocator::Allocation oa = slab.allocator->allocate(units);
            if (oa.offset != OffsetAllocator::Allocation::NO_SPACE) {
                slab.used_units += units;
                out->phys_addr = slab.base_phys +
                    static_cast<off_t>(oa.offset) * static_cast<off_t>(DM_UNIT_BYTES);
                out->handle = pack_small_handle(best_idx, oa.metadata);
                return 0;
            }
            max_used_cap = best_used;
            last_tie_idx = best_idx;
            has_tie_cap = true;
        }
    }

    // Allocate a new 32 MiB slab and its OffsetAllocator outside g_mu so kernel/new syscalls never hold g_mu.
    off_t slab_base = 0;
    const int rc = dm_backend_alloc(DM_SLAB_BYTES, DM_LARGE_THRESH, &slab_base);
    if (rc != 0) {
        return rc;
    }
    auto fresh_alloc = std::make_unique<OffsetAllocator::Allocator>(
        DM_SLAB_UNITS, DM_SLAB_MAX_ALLOCS);

    size_t slab_idx = DM_MAX_SLAB_SLOTS;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        for (size_t i = 0; i < g_slabs_used; ++i) {
            if (!g_slabs[i].active && !g_slabs[i].releasing) {
                slab_idx = i;
                break;
            }
        }
        if (slab_idx == DM_MAX_SLAB_SLOTS && g_slabs_used < DM_MAX_SLAB_SLOTS) {
            slab_idx = g_slabs_used++;
        }

        if (slab_idx < DM_MAX_SLAB_SLOTS) {
            Slab& slab = g_slabs[slab_idx];
            slab.base_phys = slab_base;
            slab.used_units = 0;
            slab.active = true;
            /* Swap pre-built allocator so neither new[] nor delete[] runs under g_mu. */
            std::swap(slab.allocator, fresh_alloc);

            const OffsetAllocator::Allocation oa = slab.allocator->allocate(units);
            if (oa.offset != OffsetAllocator::Allocation::NO_SPACE) {
                slab.used_units = units;
                out->phys_addr = slab.base_phys +
                    static_cast<off_t>(oa.offset) * static_cast<off_t>(DM_UNIT_BYTES);
                out->handle = pack_small_handle(slab_idx, oa.metadata);
                return 0;
            }
            slab.active = false;
        }
    }

    dm_backend_release(slab_base, DM_SLAB_BYTES);
    return -ENOMEM;
}

extern "C" void ps5_dm_pool_free(dm_alloc_t alloc, size_t bytes) {
    if (bytes == 0) {
        return;
    }

    if ((alloc.handle & DM_LARGE_FLAG) != 0) {
        if (bytes > std::numeric_limits<size_t>::max() - (DM_UNIT_BYTES - 1u)) {
            return;
        }
        const size_t aligned_bytes = align_up(bytes, DM_UNIT_BYTES);
        dm_backend_release(alloc.phys_addr, aligned_bytes);
        return;
    }

    const size_t slab_idx = static_cast<size_t>((alloc.handle >> 32) & 0x7FFFFFFFULL);
    const uint32_t metadata = static_cast<uint32_t>(alloc.handle & 0xFFFFFFFFULL);
    const uint32_t units = static_cast<uint32_t>((bytes + DM_UNIT_BYTES - 1u) / DM_UNIT_BYTES);

    std::lock_guard<std::mutex> lock(g_mu);
    if (slab_idx >= g_slabs_used) {
        return;
    }
    Slab& slab = g_slabs[slab_idx];
    if (!slab.active || !slab.allocator || alloc.phys_addr < slab.base_phys) {
        return;
    }
    const off_t rel = alloc.phys_addr - slab.base_phys;
    if (rel % static_cast<off_t>(DM_UNIT_BYTES) != 0) {
        return;
    }
    const off_t offset_off = rel / static_cast<off_t>(DM_UNIT_BYTES);
    if (offset_off < 0 || static_cast<uint64_t>(offset_off) >= DM_SLAB_UNITS) {
        return;
    }

    OffsetAllocator::Allocation oa{};
    oa.offset = static_cast<uint32_t>(offset_off);
    oa.metadata = metadata;
    slab.allocator->free(oa);
    slab.used_units = (slab.used_units >= units) ? (slab.used_units - units) : 0;
}

extern "C" size_t ps5_dm_pool_trim(size_t keep_empty_slabs) {
    size_t released_bytes = 0;
    size_t scan_start = 0;
    size_t empty_seen = 0;

    for (;;) {
        size_t release_idx = DM_MAX_SLAB_SLOTS;
        off_t release_phys = 0;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            for (size_t i = scan_start; i < g_slabs_used; ++i) {
                Slab& slab = g_slabs[i];
                if (slab.active && slab.used_units == 0) {
                    if (empty_seen < keep_empty_slabs) {
                        ++empty_seen;
                    } else {
                        slab.active = false;
                        slab.releasing = true;
                        release_idx = i;
                        release_phys = slab.base_phys;
                        scan_start = i + 1;
                        break;
                    }
                }
            }
        }
        if (release_idx == DM_MAX_SLAB_SLOTS) {
            break;
        }
        if (dm_backend_release(release_phys, DM_SLAB_BYTES) == 0) {
            released_bytes += DM_SLAB_BYTES;
            std::lock_guard<std::mutex> lock(g_mu);
            g_slabs[release_idx].releasing = false;
            g_released_slabs_bytes += DM_SLAB_BYTES;
        } else {
            // Re-activate on failure so the slab remains tracked rather than leaking.
            std::lock_guard<std::mutex> lock(g_mu);
            g_slabs[release_idx].releasing = false;
            g_slabs[release_idx].active = true;
            break;
        }
    }

    return released_bytes;
}

extern "C" void ps5_dm_pool_stats(dm_pool_stats_t* out) {
    if (!out) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mu);
    size_t active_count = 0;
    size_t used_units = 0;
    for (size_t i = 0; i < g_slabs_used; ++i) {
        const Slab& slab = g_slabs[i];
        if (slab.active) {
            ++active_count;
            used_units += slab.used_units;
        }
    }
    out->small_slabs_count = active_count;
    out->small_slabs_bytes = active_count * DM_SLAB_BYTES;
    out->small_used_bytes = used_units * DM_UNIT_BYTES;
    out->released_slabs_bytes = g_released_slabs_bytes;
}
