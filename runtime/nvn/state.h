#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t end, free_head;
    uint32_t window_origin, depth_mode;
    uint64_t next_debug_id, copy_row_stride, copy_image_stride, presents;
    bool initialized;
} NvnLocalState;

typedef enum {
    NVN_RAW, NVN_TEXTURE, NVN_SAMPLER, NVN_SAMPLER_ENTRIES, NVN_TEXTURE_ENTRIES,
    NVN_TEXTURE_POOL, NVN_SAMPLER_POOL, NVN_PROGRAM, NVN_SYNC, NVN_ALLOC_TYPES,
} NvnAllocType;

extern NvnLocalState *nvn_state;
// Before guest startup or before applying guest memory in a fresh process.
void nvn_tas_enable(void);
bool nvn_tas_attach(void);
bool nvn_tas_enabled(void);
bool nvn_tas_validate(void);
uint32_t nvn_tas_heap_base(void);
void *nvn_alloc(size_t count, size_t size);
void *nvn_alloc_typed(size_t count, size_t size, NvnAllocType type);
void *nvn_realloc(void *memory, size_t size);
void nvn_free(void *memory);
bool nvn_allocation_valid(const void *memory, size_t size);
bool nvn_allocation_is(const void *memory, size_t size, NvnAllocType type);
void *nvn_tas_memory_image(uint32_t *size);
