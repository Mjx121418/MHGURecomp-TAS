#include <inttypes.h>
#include <pthread.h>

#include "../rt.h"
#include "control.h"

typedef enum { STARTING, PAUSED, RUNNING, STEPPING, FINISHED } ControlMode;

static bool enabled;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static ControlMode mode = STARTING;
static TasControlCommand pending;
static uint64_t step_frames, target;

void tas_control_enable(void) { enabled = true; }
bool tas_control_enabled(void) { return enabled; }

bool tas_control_request(TasControlCommand command, uint64_t frames) {
    if (!enabled) return false;
    pthread_mutex_lock(&lock);
    bool accepted = false;
    if (mode != FINISHED && command == TAS_CONTROL_STOP) {
        pending = command;
        accepted = true;
    } else if (mode != STARTING && mode != FINISHED && pending == TAS_CONTROL_NONE) {
        // Resolve the toggle at keypress time, even if a step is about to reach its target.
        if (command == TAS_CONTROL_TOGGLE)
            command = mode == PAUSED ? TAS_CONTROL_RESUME : TAS_CONTROL_PAUSE;
        if (command == TAS_CONTROL_PAUSE || (mode == PAUSED &&
            (command == TAS_CONTROL_RESUME || (command == TAS_CONTROL_STEP && frames)))) {
            pending = command;
            step_frames = frames;
            accepted = true;
        }
    }
    if (accepted) pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
    return accepted;
}

static void pause_at(uint64_t checkpoint, uint64_t tick) {
    mode = PAUSED;
    LOG("[tas] paused at checkpoint %" PRIu64 " tick %" PRIu64 "\n", checkpoint, tick);
}

bool tas_control_advance(uint64_t checkpoint, uint64_t tick, uint64_t limit) {
    pthread_mutex_lock(&lock);
    if (mode == STARTING || (mode == STEPPING && checkpoint == target) || (mode != PAUSED && checkpoint == limit))
        pause_at(checkpoint, tick);

    for (;;) {
        if (pending == TAS_CONTROL_STOP) {
            LOG("[tas] stopped at checkpoint %" PRIu64 " tick %" PRIu64 "\n", checkpoint, tick);
            pthread_mutex_unlock(&lock);
            return false;
        }
        switch (pending) {
        case TAS_CONTROL_STEP:
            if (step_frames > limit - checkpoint) LOG("[tas] step exceeds the remaining checkpoints\n");
            else {
                target = checkpoint + step_frames;
                mode = STEPPING;
                LOG("[tas] stepping %" PRIu64 " frame(s) to checkpoint %" PRIu64 "\n", step_frames, target);
            }
            break;
        case TAS_CONTROL_PAUSE:
            if (mode != PAUSED) pause_at(checkpoint, tick);
            break;
        case TAS_CONTROL_RESUME:
            if (checkpoint == limit) LOG("[tas] no more checkpoints\n");
            else {
                mode = RUNNING;
                LOG("[tas] running from checkpoint %" PRIu64 "\n", checkpoint);
            }
            break;
        default: break;
        }
        pending = TAS_CONTROL_NONE;
        if (mode != PAUSED) {
            pthread_mutex_unlock(&lock);
            return true;
        }
        int error = pthread_cond_wait(&changed, &lock);
        if (error) FATAL("TAS control: wait failed (%d)\n", error);
    }
}

void tas_control_finish(void) {
    pthread_mutex_lock(&lock);
    mode = FINISHED;
    pthread_mutex_unlock(&lock);
}
