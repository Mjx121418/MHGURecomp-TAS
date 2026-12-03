#pragma once

#include <stdint.h>

uint32_t tas_input_load(const char *path);
// The controller selects a packet while all guest threads are parked.
void tas_input_select(uint32_t interval);
void tas_input_observe_npad(const uint8_t *state);
void tas_input_report(void);
