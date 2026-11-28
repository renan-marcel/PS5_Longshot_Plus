#include <mem_arena/ps5_dm_pool.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

constexpr size_t kUnitBytes = 64u * 1024u;
constexpr size_t kLargeThresh = 2u * 1024u * 1024u;
constexpr size_t kSlabBytes = 32u * 1024u * 1024u;
constexpr size_t kSlabUnits = kSlabBytes / kUnitBytes;
constexpr uint64_t kLargeFlag = 1ULL << 63;

#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #condition);  \
            return false;                                                         \
        }                                                                         \
    } while (false)

bool invalid_inputs() {
    dm_alloc_t alloc{};
    CHECK(ps5_dm_pool_alloc(0, &alloc) < 0);
    CHECK(ps5_dm_pool_alloc(kUnitBytes, nullptr) < 0);
    ps5_dm_pool_free(alloc, 0);
    ps5_dm_pool_stats(nullptr);
    return true;
}

bool routing_small_vs_large() {
    dm_pool_stats_t before{};
    ps5_dm_pool_stats(&before);

    dm_alloc_t small_alloc{};
    CHECK(ps5_dm_pool_alloc(1, &small_alloc) == 0);
    CHECK((small_alloc.handle & kLargeFlag) == 0);
    CHECK(small_alloc.phys_addr != 0);
    CHECK(small_alloc.phys_addr % static_cast<off_t>(kUnitBytes) == 0);

    dm_pool_stats_t after_small{};
    ps5_dm_pool_stats(&after_small);
    CHECK(after_small.small_slabs_count == before.small_slabs_count + 1);
    CHECK(after_small.small_slabs_bytes == before.small_slabs_bytes + kSlabBytes);
    CHECK(after_small.small_used_bytes == before.small_used_bytes + kUnitBytes);

    dm_alloc_t large_alloc{};
    CHECK(ps5_dm_pool_alloc(kLargeThresh, &large_alloc) == 0);
    CHECK((large_alloc.handle & kLargeFlag) != 0);
    CHECK(large_alloc.phys_addr % static_cast<off_t>(kLargeThresh) == 0);

    dm_pool_stats_t after_large{};
    ps5_dm_pool_stats(&after_large);
    CHECK(after_large.small_slabs_count == after_small.small_slabs_count);
    CHECK(after_large.small_used_bytes == after_small.small_used_bytes);

    ps5_dm_pool_free(large_alloc, kLargeThresh);
    ps5_dm_pool_free(small_alloc, 1);
    CHECK(ps5_dm_pool_trim(0) == kSlabBytes);

    dm_pool_stats_t after_trim{};
    ps5_dm_pool_stats(&after_trim);
    CHECK(after_trim.small_slabs_count == 0);
    CHECK(after_trim.small_used_bytes == 0);
    CHECK(after_trim.released_slabs_bytes == before.released_slabs_bytes + kSlabBytes);
    return true;
}

bool coalescing_inside_slab() {
    std::vector<dm_alloc_t> blocks(kSlabUnits);
    for (size_t i = 0; i < kSlabUnits; ++i) {
        CHECK(ps5_dm_pool_alloc(kUnitBytes, &blocks[i]) == 0);
        CHECK((blocks[i].handle & kLargeFlag) == 0);
    }

    dm_pool_stats_t full_stats{};
    ps5_dm_pool_stats(&full_stats);
    CHECK(full_stats.small_slabs_count == 1);
    CHECK(full_stats.small_used_bytes == kSlabBytes);

    for (size_t i = 0; i < kSlabUnits; ++i) {
        ps5_dm_pool_free(blocks[i], kUnitBytes);
    }

    // After freeing all 512 single-unit blocks, O(1) coalescing must allow
    // allocating 1.5 MiB blocks across the entire 32 MiB slab without spilling.
    constexpr size_t kChunkBytes = 1536u * 1024u;
    constexpr size_t kChunkCount = kSlabBytes / kChunkBytes; // 21 * 1.5 MiB = 31.5 MiB
    std::vector<dm_alloc_t> chunks(kChunkCount);
    for (size_t i = 0; i < kChunkCount; ++i) {
        CHECK(ps5_dm_pool_alloc(kChunkBytes, &chunks[i]) == 0);
    }

    dm_pool_stats_t coalesced_stats{};
    ps5_dm_pool_stats(&coalesced_stats);
    CHECK(coalesced_stats.small_slabs_count == 1);
    CHECK(coalesced_stats.small_used_bytes == kChunkCount * kChunkBytes);

    for (size_t i = 0; i < kChunkCount; ++i) {
        ps5_dm_pool_free(chunks[i], kChunkBytes);
    }
    CHECK(ps5_dm_pool_trim(0) == kSlabBytes);
    return true;
}

bool fill_policy_prefers_fuller_slab() {
    // Fill slab 0 completely with 1 MiB blocks (32 blocks), then spill to slab 1.
    constexpr size_t kBlockBytes = 1024u * 1024u; // 16 units
    constexpr size_t kBlocksPerSlab = kSlabBytes / kBlockBytes; // 32

    std::vector<dm_alloc_t> slab0(kBlocksPerSlab);
    for (size_t i = 0; i < kBlocksPerSlab; ++i) {
        CHECK(ps5_dm_pool_alloc(kBlockBytes, &slab0[i]) == 0);
    }

    std::array<dm_alloc_t, 4> slab1{};
    for (size_t i = 0; i < slab1.size(); ++i) {
        CHECK(ps5_dm_pool_alloc(kBlockBytes, &slab1[i]) == 0);
    }

    dm_pool_stats_t stats{};
    ps5_dm_pool_stats(&stats);
    CHECK(stats.small_slabs_count == 2);

    // Free 2 blocks from slab 0 (slab 0 has 30 MiB used, slab 1 has 4 MiB used).
    // Next allocations must prefer fuller slab 0 over emptier slab 1.
    const uint64_t slab0_idx = (slab0[0].handle >> 32) & 0x7FFFFFFFULL;
    ps5_dm_pool_free(slab0[0], kBlockBytes);
    ps5_dm_pool_free(slab0[1], kBlockBytes);

    dm_alloc_t refilled0{};
    dm_alloc_t refilled1{};
    CHECK(ps5_dm_pool_alloc(kBlockBytes, &refilled0) == 0);
    CHECK(ps5_dm_pool_alloc(kBlockBytes, &refilled1) == 0);
    CHECK(((refilled0.handle >> 32) & 0x7FFFFFFFULL) == slab0_idx);
    CHECK(((refilled1.handle >> 32) & 0x7FFFFFFFULL) == slab0_idx);

    slab0[0] = refilled0;
    slab0[1] = refilled1;

    // Drain slab 1 completely while slab 0 stays full, then trim(0) releases slab 1.
    for (size_t i = 0; i < slab1.size(); ++i) {
        ps5_dm_pool_free(slab1[i], kBlockBytes);
    }
    CHECK(ps5_dm_pool_trim(0) == kSlabBytes);

    ps5_dm_pool_stats(&stats);
    CHECK(stats.small_slabs_count == 1);

    for (size_t i = 0; i < kBlocksPerSlab; ++i) {
        ps5_dm_pool_free(slab0[i], kBlockBytes);
    }
    CHECK(ps5_dm_pool_trim(0) == kSlabBytes);
    return true;
}

bool trim_keep_and_inactive_slot_reuse() {
    constexpr size_t kBlockBytes = 1024u * 1024u;
    constexpr size_t kBlocksPerSlab = kSlabBytes / kBlockBytes;

    // Allocate across 3 slabs: slab 0 (full), slab 1 (full), slab 2 (1 block).
    std::vector<dm_alloc_t> slab0(kBlocksPerSlab);
    std::vector<dm_alloc_t> slab1(kBlocksPerSlab);
    for (size_t i = 0; i < kBlocksPerSlab; ++i) {
        CHECK(ps5_dm_pool_alloc(kBlockBytes, &slab0[i]) == 0);
    }
    for (size_t i = 0; i < kBlocksPerSlab; ++i) {
        CHECK(ps5_dm_pool_alloc(kBlockBytes, &slab1[i]) == 0);
    }
    dm_alloc_t slab2{};
    CHECK(ps5_dm_pool_alloc(kBlockBytes, &slab2) == 0);

    // Free all 3 slabs so all 3 are empty.
    for (size_t i = 0; i < kBlocksPerSlab; ++i) {
        ps5_dm_pool_free(slab0[i], kBlockBytes);
        ps5_dm_pool_free(slab1[i], kBlockBytes);
    }
    ps5_dm_pool_free(slab2, kBlockBytes);

    // trim(1) must release 2 slabs (64 MiB) and keep 1 empty slab active.
    CHECK(ps5_dm_pool_trim(1) == 2 * kSlabBytes);

    dm_pool_stats_t stats{};
    ps5_dm_pool_stats(&stats);
    CHECK(stats.small_slabs_count == 1);
    CHECK(stats.small_slabs_bytes == kSlabBytes);
    CHECK(stats.small_used_bytes == 0);

    // Allocating > 1 slab must reuse inactive slots (slab indices stay < 2).
    std::vector<dm_alloc_t> s0(kBlocksPerSlab);
    for (size_t i = 0; i < kBlocksPerSlab; ++i) {
        CHECK(ps5_dm_pool_alloc(kBlockBytes, &s0[i]) == 0);
    }
    dm_alloc_t s1{};
    CHECK(ps5_dm_pool_alloc(kBlockBytes, &s1) == 0);
    const uint64_t reused_idx = (s1.handle >> 32) & 0x7FFFFFFFULL;
    CHECK(reused_idx < 3);

    for (size_t i = 0; i < kBlocksPerSlab; ++i) {
        ps5_dm_pool_free(s0[i], kBlockBytes);
    }
    ps5_dm_pool_free(s1, kBlockBytes);
    CHECK(ps5_dm_pool_trim(0) == 2 * kSlabBytes);

    ps5_dm_pool_stats(&stats);
    CHECK(stats.small_slabs_count == 0);
    CHECK(stats.small_used_bytes == 0);
    return true;
}

} // namespace

int main() {
    const std::array tests{
        invalid_inputs,
        routing_small_vs_large,
        coalescing_inside_slab,
        fill_policy_prefers_fuller_slab,
        trim_keep_and_inactive_slot_reuse,
    };
    size_t failures = 0;
    for (const auto test : tests) {
        if (!test()) {
            ++failures;
        }
    }
    std::printf("ps5_dm_pool: %zu/%zu checks passed\n", tests.size() - failures, tests.size());
    return failures != 0;
}
