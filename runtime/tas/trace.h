#pragma once

#include <stdio.h>

#include "scheduler.h"

void tas_trace_open(const char *path, int64_t unix_epoch, uint64_t checkpoints);
void tas_trace_observe(TasSchedObservation kind, uint64_t tick, uint64_t id, uint64_t detail);
// Read guest memory and close the stream only while the controller holds a frame pause.
void tas_trace_checkpoint(uint64_t index, uint64_t tick);
void tas_inspection_observe_rng(void);
bool tas_inspection_checkpoint(FILE *file, bool restore);
size_t tas_write_inspection(char *json, size_t capacity, uint64_t index, uint64_t tick);
void tas_trace_close(uint64_t checkpoints);
