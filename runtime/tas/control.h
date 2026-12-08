#pragma once

#include <stdbool.h>

#include "../hle/input.h"
#include "keyboard.h"

typedef enum {
    TAS_CONTROL_NONE, TAS_CONTROL_TOGGLE, TAS_CONTROL_PAUSE, TAS_CONTROL_RESUME, TAS_CONTROL_STEP, TAS_CONTROL_STOP
} TasControlCommand;

typedef struct {
    const char *mode;
    uint64_t checkpoint, limit;
    bool pending, live;
    InputPacket input;
    uint32_t keyboard_prompt;
    int keyboard_action;
} TasControlStatus;

// Enable on the main thread before creating the TAS controller.
void tas_control_enable(bool live, uint64_t limit);
bool tas_control_enabled(void);
// Publish the latest host controller state from the window thread.
void tas_control_set_input(InputPacket input);
const char *tas_control_set_keyboard(const TasKeyboardInput *input);
bool tas_control_take_keyboard(TasKeyboardInput *input);
// Queue a host request without waiting for guest execution. Frames applies to STEP only.
bool tas_control_request(TasControlCommand command, uint64_t frames);
TasControlStatus tas_control_status(void);
const char *tas_control_record_from_here(void);
const char *tas_control_save_state(const char *path);
// Controller only, with the guest parked at an event or checkpoint.
void tas_control_pace(uint64_t tick);
// Wait at a parked frame boundary. On advance, write the next live packet if requested.
bool tas_control_advance(uint64_t checkpoint, uint64_t tick, InputPacket *input, bool *live);
void tas_control_finish(void);
