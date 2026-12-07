#include "memory_state.h"

#include <stdlib.h>

#include "../nvn/state.h"
#include "../rt.h"

// Records are in guest address order. A zero-filled range carries no payload.
// An all-zero record ends the section. The supported hosts are little-endian.
static const char magic[8] = {'M','H','G','U','M','E','M',1};
enum { MEMORY_BLOCK = 0x10000 };
#define ZERO_BLOCK UINT32_C(0x80000000)
static const uint8_t zeros[MEMORY_BLOCK];

static bool span_committed(uint64_t start, uint64_t stop, bool want_committed) {
    while (start < stop) {
        uint64_t next;
        if (plat_committed(start, &next) != want_committed || next <= start) return false;
        start = next;
    }
    return true;
}

static bool capture_memory(FILE *file, const uint8_t *nvn_image, uint32_t nvn_size) {
    if (fwrite(magic, sizeof magic, 1, file) != 1) return false;
    uint64_t end = GUEST_BASE + GUEST_SPACE;
    uint64_t nvn_base = GUEST_BASE + nvn_tas_heap_base();
    uint8_t block[MEMORY_BLOCK];
    for (uint64_t cursor = GUEST_BASE; cursor < end;) {
        uint64_t range_end;
        bool committed = plat_committed(cursor, &range_end);
        if (range_end <= cursor || range_end > end) return false;
        if (!committed) { cursor = range_end; continue; }
        while (cursor < range_end) {
            uint64_t remaining = range_end - cursor;
            uint32_t length = remaining < MEMORY_BLOCK ? (uint32_t)remaining : MEMORY_BLOCK;
            const void *source = (const void *)(uintptr_t)cursor;
            if (nvn_size && cursor < nvn_base + nvn_size && cursor + length > nvn_base) {
                uint64_t lo = cursor > nvn_base ? cursor : nvn_base;
                uint64_t hi = cursor + length < nvn_base + nvn_size ? cursor + length : nvn_base + nvn_size;
                memcpy(block, source, length);
                memcpy(block + (lo - cursor), nvn_image + (lo - nvn_base), hi - lo);
                source = block;
            }
            bool zero = memcmp(source, zeros, length) == 0;
            uint32_t record[2] = {(uint32_t)(cursor - GUEST_BASE), length | (zero ? ZERO_BLOCK : 0)};
            if (fwrite(record, sizeof record, 1, file) != 1) return false;
            if (!zero && fwrite(source, length, 1, file) != 1) return false;
            cursor += length;
        }
    }
    uint32_t terminal[2] = {0};
    return fwrite(terminal, sizeof terminal, 1, file) == 1;
}

bool tas_memory_capture(FILE *file) {
    if (!nvn_tas_enabled()) return capture_memory(file, NULL, 0);
    uint32_t size;
    void *image = nvn_tas_memory_image(&size);
    if (!image) return false;
    bool ok = capture_memory(file, image, size);
    free(image);
    return ok;
}

bool tas_memory_restore(FILE *file) {
    char header[sizeof magic];
    if (fread(header, sizeof header, 1, file) != 1 || memcmp(header, magic, sizeof magic)) return false;
    uint64_t previous = 0;
    uint32_t record[2];
    while (fread(record, sizeof record, 1, file) == 1) {
        uint32_t offset = record[0], length = record[1] & ~ZERO_BLOCK;
        bool zero = (record[1] & ZERO_BLOCK) != 0;
        if (!record[0] && !record[1])
            return span_committed(GUEST_BASE + previous, GUEST_BASE + GUEST_SPACE, false);
        if (!length || length > MEMORY_BLOCK || offset < previous || (uint64_t)offset + length > GUEST_SPACE ||
            offset % PLAT_PAGE || length % PLAT_PAGE) return false;
        uint64_t start = GUEST_BASE + offset;
        if (!span_committed(GUEST_BASE + previous, start, false)) return false;
        plat_commit(start, length);
        if (!span_committed(start, start + length, true)) return false;
        void *target = G2H(offset);
        if (zero) {
            // Fresh anonymous pages are already zero. Keep them on the
            // shared zero page unless an earlier boot step populated them.
            if (memcmp(target, zeros, length)) memset(target, 0, length);
        } else if (fread(target, length, 1, file) != 1) return false;
        previous = (uint64_t)offset + length;
    }
    return false;
}
