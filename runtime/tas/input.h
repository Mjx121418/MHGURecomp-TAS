#pragma once

#include "../hle/input.h"

uint32_t tas_input_load(const char *path);
// The controller selects a packet while all guest threads are parked.
void tas_input_select(uint32_t interval);
// Configure before boot. The controller records and finalizes the movie.
void tas_input_begin_recording(const char *path);
void tas_input_latch_live(const InputPacket *input);
void tas_input_finish_recording(void);
void tas_input_observe_npad(const uint8_t *state);
void tas_input_report(void);
