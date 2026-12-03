#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    TAS_CONTROL_NONE, TAS_CONTROL_TOGGLE, TAS_CONTROL_PAUSE, TAS_CONTROL_RESUME, TAS_CONTROL_STEP, TAS_CONTROL_STOP
} TasControlCommand;

// Enable on the main thread before creating the TAS controller.
void tas_control_enable(void);
bool tas_control_enabled(void);
// Queue a host request without waiting for guest execution. Frames applies to STEP only.
bool tas_control_request(TasControlCommand command, uint64_t frames);
// Controller only, at a parked frame boundary. Waits when paused and returns false on Stop.
bool tas_control_advance(uint64_t checkpoint, uint64_t tick, uint64_t limit);
void tas_control_finish(void);
