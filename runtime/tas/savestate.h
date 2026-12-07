#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

bool tas_save_state(const char *path, uint64_t frame);
bool tas_load_state(const char *path, uint64_t *frame, uint64_t *tick, uint64_t limit);

bool tas_kernel_write_state(FILE *file, uint64_t frame);
bool tas_kernel_read_state(FILE *file, uint64_t *frame, uint64_t *tick, uint64_t limit);
const char *tas_kernel_checkpoint_restriction(void);
bool hle_write_state(FILE *file);
bool hle_read_state(FILE *file);
bool movie_can_checkpoint(void);
bool movie_checkpoint_host(FILE *file, bool restore);
bool swkbd_can_checkpoint(void);
bool swkbd_checkpoint_host(FILE *file, bool restore);
bool vi_checkpoint_host(FILE *file, bool restore);
bool am_checkpoint_host(FILE *file, bool restore);
bool time_checkpoint_host(FILE *file, bool restore);
bool hid_checkpoint_host(FILE *file, bool restore);
bool input_checkpoint_host(FILE *file, bool restore);
bool tas_input_checkpoint_host(FILE *file, bool restore);
