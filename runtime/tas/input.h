#pragma once

#include <stdbool.h>
#include <stdio.h>

#include "../hle/input.h"

uint32_t tas_input_load(const char *path);
uint64_t tas_input_fingerprint(void);
// The controller selects a packet while all guest threads are parked.
void tas_input_select(uint32_t interval);
// Configure before boot. The controller records and finalizes the movie.
void tas_input_begin_recording(const char *path);
void tas_input_latch_live(const InputPacket *input);
void tas_input_finish_recording(void);
// Frontend sessions spool their live input for exporting a snapshot while paused.
void tas_input_enable_export(void);
// Seed a new recording with the intervals already played by a paused replay.
const char *tas_input_record_from_replay(uint32_t intervals);
bool tas_input_can_export(void);
const char *tas_input_copy_movie(uint8_t **data, uint32_t *size);
bool tas_input_checkpoint_history(FILE *state, uint64_t checkpoint, bool restore);
void tas_input_observe_npad(const uint8_t *state);
void tas_input_report(void);
