#include <inttypes.h>

#include "../rt.h"
#include "frame_trace.h"

static FILE *trace;
static uint64_t interval_start;

void tas_frame_trace_open(const char *path) {
    trace = fopen(path, "wbx");
    if (!trace) FATAL("Could not create TAS frame trace %s\n", path);
}

bool tas_frame_trace_enabled(void) { return trace != NULL; }

// The controller sets the interval before it gives the first guest thread the token.
void tas_frame_trace_boundary(uint64_t checkpoint) { interval_start = checkpoint; }

void tas_frame_trace_present(uint64_t present, uint32_t width, uint32_t height, bool bgra, bool flip_y, const void *pixels) {
    const uint8_t *data = pixels;
    uint64_t hash = UINT64_C(14695981039346656037);
    uint64_t size = (uint64_t)width * height * 4;
    for (uint64_t i = 0; i < size; i++) hash = (hash ^ data[i]) * UINT64_C(1099511628211);
    if (fprintf(trace, "%" PRIu64 " %" PRIu64 " %u %u %u %u %016" PRIx64 "\n",
                interval_start, present, width, height, bgra, flip_y, hash) < 0)
        FATAL("Could not write TAS frame trace\n");
}

void tas_frame_trace_close(void) {
    if (trace && fclose(trace)) FATAL("Could not close TAS frame trace\n");
    trace = NULL;
}
