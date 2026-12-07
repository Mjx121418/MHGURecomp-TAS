#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// Disabled unless the game is started by a frontend.
void tas_remote_start(void);
bool tas_remote_enabled(void);
bool tas_remote_is_vm(void);
void tas_remote_checkpoint(uint64_t index, uint64_t tick);
bool tas_remote_checkpoint_preview(FILE *file, bool restore);
bool tas_remote_frame_due(void);
bool tas_remote_wait_for_frame(void);
bool tas_remote_wait_for_shader_build(void);
void tas_remote_publish_frame(uint64_t number, uint32_t width, uint32_t height,
                              bool bgra, bool flip_y, const void *pixels);
