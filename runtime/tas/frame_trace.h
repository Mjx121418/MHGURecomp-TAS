#pragma once

#include <stdbool.h>
#include <stdint.h>

void tas_frame_trace_open(const char *path);
bool tas_frame_trace_enabled(void);
void tas_frame_trace_boundary(uint64_t checkpoint);
void tas_frame_trace_present(uint64_t present, uint32_t width, uint32_t height, bool bgra, bool flip_y, const void *pixels);
void tas_frame_trace_close(void);
