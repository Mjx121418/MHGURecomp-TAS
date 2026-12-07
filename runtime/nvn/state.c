#include <stdlib.h>

#include "../rt.h"
#include "nvn.h"
#include "state.h"

// NVN command records contain pointers into the NVN arena. In a TAS savestate their
// allocations and allocator metadata share the fixed guest address window, so
// a guest-memory restore also restores the pointers and their targets.
enum { NVN_HEAP_SIZE = 32u << 20, BLOCK_ALIGNMENT = 16 };
#define IN_USE UINT32_MAX

typedef struct {
    uint32_t size, next;
    uint32_t type, requested;
} NvnBlock;
_Static_assert(sizeof(NvnBlock) == BLOCK_ALIGNMENT, "NVN block alignment");

static NvnLocalState default_state = {.next_debug_id = 1};
NvnLocalState *nvn_state = &default_state;

uint32_t nvn_tas_heap_base(void) { return HLE_HEAP + HLE_HEAP_SIZE - NVN_HEAP_SIZE; }
bool nvn_tas_enabled(void) { return nvn_state != &default_state; }

static uint32_t aligned(size_t size) {
    return (uint32_t)((size + BLOCK_ALIGNMENT - 1) & ~(size_t)(BLOCK_ALIGNMENT - 1));
}

void nvn_tas_enable(void) {
    if (nvn_tas_enabled()) return;
    nvn_state = G2H(nvn_tas_heap_base());
    *nvn_state = (NvnLocalState){.end = aligned(sizeof *nvn_state), .next_debug_id = 1};
}

static NvnBlock *block_at(uint32_t offset) {
    return (NvnBlock *)((uint8_t *)nvn_state + offset);
}

bool nvn_tas_validate(void) {
    uint32_t offset = aligned(sizeof *nvn_state);
    if (!nvn_tas_enabled() || nvn_state->end < offset || nvn_state->end > NVN_HEAP_SIZE) return false;
    uint32_t hole = nvn_state->free_head;
    while (offset < nvn_state->end) {
        uint32_t remaining = nvn_state->end - offset;
        if (remaining < 2 * BLOCK_ALIGNMENT) return false;
        const NvnBlock *block = block_at(offset);
        if (block->size < 2 * BLOCK_ALIGNMENT || block->size % BLOCK_ALIGNMENT || block->size > remaining)
            return false;
        if (block->next != IN_USE) {
            if (hole != offset || (block->next && block->next < offset + block->size)) return false;
            hole = block->next;
        } else if (block->type >= NVN_ALLOC_TYPES || block->requested > block->size - sizeof *block) return false;
        offset += block->size;
    }
    return !hole;
}

// Strip process-local caches from the copy, and derive the format table pointer
// in the fresh process. Vulkan resources themselves live in the renderer section.
static bool checkpoint_objects(NvnLocalState *image, bool restore) {
    for (uint32_t offset = aligned(sizeof *image); offset < image->end;) {
        NvnBlock *block = (NvnBlock *)((uint8_t *)image + offset);
        void *object = block + 1;
        offset += block->size;
        if (block->next != IN_USE) {
            if (!restore) memset(object, 0, block->size - sizeof *block);
            continue;
        }
        switch (block->type) {
        case NVN_TEXTURE: {
            if (block->requested != sizeof(NvnTexture)) return false;
            NvnTexture *t = object;
            t->backend = NULL;
            t->layout.fmt = restore ? nvn_format_info(t->format) : NULL;
            break;
        }
        case NVN_SAMPLER:
        case NVN_SAMPLER_ENTRIES: {
            if (block->requested % sizeof(NvnSamplerDesc) ||
                (block->type == NVN_SAMPLER && block->requested != sizeof(NvnSamplerDesc))) return false;
            NvnSamplerDesc *s = object;
            for (size_t i = 0; i < block->requested / sizeof *s; i++) s[i].backend = NULL;
            break;
        }
        case NVN_PROGRAM: {
            if (block->requested != sizeof(NvnProgram)) return false;
            NvnProgram *p = object;
            p->backend = NULL;
            for (unsigned i = 0; i < 6; i++) p->stages[i].backend = NULL;
            break;
        }
        case NVN_SYNC:
            if (block->requested != sizeof(NvnSync)) return false;
            ((NvnSync *)object)->seq = 0;  // all submitted work completed before the snapshot
            break;
        default: break;
        }
    }
    return true;
}

void *nvn_tas_memory_image(uint32_t *size) {
    if (!nvn_tas_validate()) return NULL;
    *size = nvn_state->end;
    NvnLocalState *copy = malloc(*size);
    if (!copy) return NULL;
    memcpy(copy, nvn_state, *size);
    if (checkpoint_objects(copy, false)) return copy;
    free(copy);
    return NULL;
}

bool nvn_tas_attach(void) {
    uint64_t cursor = GUEST_BASE + nvn_tas_heap_base(), end;
    if (!plat_committed(cursor, &end)) return false;
    NvnLocalState *restored = G2H(nvn_tas_heap_base());
    if (restored->end > NVN_HEAP_SIZE) return false;
    uint64_t limit = cursor + restored->end;
    while (end < limit) {
        cursor = end;
        if (!plat_committed(cursor, &end) || end <= cursor) return false;
    }
    NvnLocalState *previous = nvn_state;
    nvn_state = restored;
    if (nvn_tas_validate() && checkpoint_objects(restored, true)) return true;
    nvn_state = previous;
    return false;
}

void *nvn_alloc(size_t count, size_t size) {
    return nvn_alloc_typed(count, size, NVN_RAW);
}

void *nvn_alloc_typed(size_t count, size_t size, NvnAllocType type) {
    if (!nvn_tas_enabled()) return calloc(count, size);
    if (size && count > (NVN_HEAP_SIZE - sizeof(NvnBlock)) / size)
        FATAL("NVN state heap: allocation too large\n");
    size_t bytes = count * size;
    uint32_t total = aligned(bytes ? bytes : 1) + sizeof(NvnBlock);
    uint32_t *link = &nvn_state->free_head;
    NvnBlock *block = NULL;
    while (*link) {
        uint32_t offset = *link;
        NvnBlock *candidate = block_at(offset);
        if (candidate->size >= total) {
            block = candidate;
            uint32_t remain = block->size - total;
            if (remain >= 2 * BLOCK_ALIGNMENT) {
                *block_at(offset + total) = (NvnBlock){.size = remain, .next = block->next};
                *link = offset + total;
                block->size = total;
            } else *link = block->next;
            break;
        }
        link = &candidate->next;
    }
    if (!block) {
        if (total > NVN_HEAP_SIZE - nvn_state->end) FATAL("NVN state heap exhausted\n");
        block = block_at(nvn_state->end);
        *block = (NvnBlock){.size = total};
        nvn_state->end += total;
    }
    block->next = IN_USE;
    block->requested = (uint32_t)bytes;
    block->type = type;
    memset(block + 1, 0, block->size - sizeof *block);
    return block + 1;
}

bool nvn_allocation_valid(const void *memory, size_t size) {
    if (!nvn_tas_enabled() || !memory) return false;
    uintptr_t offset = (uintptr_t)memory - (uintptr_t)nvn_state;
    if (offset < aligned(sizeof *nvn_state) + sizeof(NvnBlock) || offset >= nvn_state->end ||
        offset % BLOCK_ALIGNMENT) return false;
    const NvnBlock *block = block_at((uint32_t)offset - sizeof(NvnBlock));
    return block->next == IN_USE && block->size >= sizeof *block &&
           block->size - sizeof *block <= nvn_state->end - offset && size <= block->size - sizeof *block;
}

bool nvn_allocation_is(const void *memory, size_t size, NvnAllocType type) {
    if (!nvn_allocation_valid(memory, size)) return false;
    const NvnBlock *block = (const NvnBlock *)memory - 1;
    return block->type == (uint32_t)type && size <= block->requested;
}

void *nvn_realloc(void *memory, size_t size) {
    if (!nvn_tas_enabled()) return realloc(memory, size);
    if (!memory) return nvn_alloc(1, size);
    if (!nvn_allocation_valid(memory, 0)) FATAL("NVN state heap: invalid reallocation address\n");
    NvnBlock *block = (NvnBlock *)memory - 1;
    size_t capacity = block->size - sizeof *block;
    if (size <= capacity) {
        block->requested = (uint32_t)size;
        return memory;
    }
    void *replacement = nvn_alloc_typed(1, size, block->type);
    memcpy(replacement, memory, capacity);
    nvn_free(memory);
    return replacement;
}

void nvn_free(void *memory) {
    if (!nvn_tas_enabled()) { free(memory); return; }
    if (!memory) return;
    uintptr_t distance = (uintptr_t)memory - (uintptr_t)nvn_state;
    if (distance < aligned(sizeof *nvn_state) + sizeof(NvnBlock) || distance >= nvn_state->end ||
        distance % BLOCK_ALIGNMENT) FATAL("NVN state heap: invalid allocation address\n");
    uint32_t offset = (uint32_t)distance - sizeof(NvnBlock);
    NvnBlock *block = block_at(offset);
    if (block->next != IN_USE || block->size < 2 * BLOCK_ALIGNMENT || block->size > nvn_state->end - offset)
        FATAL("NVN state heap: invalid allocation header\n");
    block->type = NVN_RAW;
    block->requested = 0;
    NvnBlock *before = NULL;
    uint32_t *link = &nvn_state->free_head;
    while (*link && *link < offset) {
        before = block_at(*link);
        link = &before->next;
    }
    uint32_t after = *link;
    block->next = after;
    *link = offset;
    if (after && offset + block->size == after) {
        NvnBlock *next = block_at(after);
        block->size += next->size;
        block->next = next->next;
    }
    if (before && (uint8_t *)before + before->size == (uint8_t *)block) {
        before->size += block->size;
        before->next = block->next;
    }
}
