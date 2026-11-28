#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    off_t phys_addr;
    uint64_t handle;
} dm_alloc_t;

typedef struct {
    size_t small_slabs_count;
    size_t small_slabs_bytes;
    size_t small_used_bytes;
    uint64_t released_slabs_bytes;
} dm_pool_stats_t;

int ps5_dm_pool_alloc(size_t bytes, dm_alloc_t *out);
void ps5_dm_pool_free(dm_alloc_t alloc, size_t bytes);
size_t ps5_dm_pool_trim(size_t keep_empty_slabs);
void ps5_dm_pool_stats(dm_pool_stats_t *out);

#ifdef __cplusplus
}
#endif
