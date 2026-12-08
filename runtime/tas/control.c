#include <inttypes.h>
#include <pthread.h>

#include "../audio.h"
#include "../rt.h"
#include "clock.h"
#include "control.h"
#include "input.h"
#include "savestate.h"

typedef enum { STARTING, PAUSED, RUNNING, STEPPING, FINISHED } ControlMode;

static bool enabled, live_mode;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static ControlMode mode = STARTING;
static TasControlCommand pending;
static uint64_t step_frames, target;
static InputPacket live_input, requested_input;
static TasKeyboardInput keyboard_input, eligible_keyboard;
static uint64_t run_start_tick, run_start_ns;
static uint64_t current_checkpoint, checkpoint_limit;
static const char *save_path, *save_error;
static pthread_cond_t saved = PTHREAD_COND_INITIALIZER;

void tas_control_enable(bool live, uint64_t limit) {
    live_mode = live;
    checkpoint_limit = limit;
    audio_checkpoint_pause_output(true);
    enabled = true;
}
bool tas_control_enabled(void) { return enabled; }

void tas_control_set_input(InputPacket input) {
    pthread_mutex_lock(&lock);
    live_input = input;
    pthread_mutex_unlock(&lock);
}

const char *tas_control_set_keyboard(const TasKeyboardInput *input) {
    pthread_mutex_lock(&lock);
    const char *error = NULL;
    if (!live_mode || (mode != PAUSED && mode != RUNNING) || pending != TAS_CONTROL_NONE || save_path)
        error = "Keyboard input is available while a live session is paused or running.";
    else if (!textinput_accepts(input->prompt, input->event, input->text))
        error = "The keyboard prompt closed or the text exceeds its limits.";
    else
        keyboard_input = *input;
    pthread_mutex_unlock(&lock);
    return error;
}

bool tas_control_take_keyboard(TasKeyboardInput *input) {
    pthread_mutex_lock(&lock);
    bool available = eligible_keyboard.event != TI_NONE;
    if (available) {
        *input = eligible_keyboard;
        eligible_keyboard.event = TI_NONE;
    }
    pthread_mutex_unlock(&lock);
    return available;
}

bool tas_control_request(TasControlCommand command, uint64_t frames) {
    if (!enabled) return false;
    pthread_mutex_lock(&lock);
    bool accepted = false;
    if (mode != FINISHED && command == TAS_CONTROL_STOP) {
        pending = command;
        accepted = true;
    } else if (mode != STARTING && mode != FINISHED && pending == TAS_CONTROL_NONE && !save_path) {
        // Resolve the toggle at keypress time, even if a step is about to reach its target.
        if (command == TAS_CONTROL_TOGGLE)
            command = mode == PAUSED ? TAS_CONTROL_RESUME : TAS_CONTROL_PAUSE;
        if (command == TAS_CONTROL_PAUSE || (mode == PAUSED &&
            (command == TAS_CONTROL_RESUME || (command == TAS_CONTROL_STEP && frames)))) {
            pending = command;
            step_frames = frames;
            requested_input = live_input;
            accepted = true;
        }
    }
    if (accepted) pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
    return accepted;
}

TasControlStatus tas_control_status(void) {
    static const char *const names[] = {"starting", "paused", "running", "stepping", "finished"};
    pthread_mutex_lock(&lock);
    const TasKeyboardInput *keyboard = keyboard_input.prompt ? &keyboard_input : &eligible_keyboard;
    TasControlStatus result = {names[mode], current_checkpoint, checkpoint_limit,
                               pending != TAS_CONTROL_NONE || save_path != NULL, live_mode, live_input,
                               keyboard->prompt, keyboard->event};
    pthread_mutex_unlock(&lock);
    return result;
}

const char *tas_control_record_from_here(void) {
    pthread_mutex_lock(&lock);
    const char *error = "Pause a replay before starting a new recording.";
    if (mode == PAUSED && !live_mode && pending == TAS_CONTROL_NONE && !save_path) {
        error = tas_input_record_from_replay((uint32_t)(current_checkpoint - 1));
        if (!error) {
            live_mode = true;
            checkpoint_limit = UINT64_MAX;
            LOG("[tas] recording live input from checkpoint %" PRIu64 "\n", current_checkpoint);
        }
    }
    pthread_mutex_unlock(&lock);
    return error;
}

const char *tas_control_save_state(const char *path) {
    pthread_mutex_lock(&lock);
    const char *error = "Pause at a checkpoint before saving.";
    if (mode == PAUSED && pending == TAS_CONTROL_NONE && !save_path) {
        // The socket worker waits here until the controller has finished using its path.
        save_path = path;
        pthread_cond_signal(&changed);
        while (save_path) pthread_cond_wait(&saved, &lock);
        error = save_error;
    }
    pthread_mutex_unlock(&lock);
    return error;
}

static void pause_at(uint64_t checkpoint, uint64_t tick) {
    mode = PAUSED;
    audio_checkpoint_pause_output(true);
    LOG("[tas] paused at checkpoint %" PRIu64 " tick %" PRIu64 "\n", checkpoint, tick);
}

void tas_control_pace(uint64_t tick) {
    if (mode != RUNNING) return;

    uint64_t elapsed;
    if (!tas_ticks_to_ns(tick - run_start_tick, &elapsed) || elapsed > UINT64_MAX - run_start_ns)
        FATAL("TAS control: host pacing deadline overflow\n");
    uint64_t deadline = run_start_ns + elapsed;
    uint64_t now = plat_now_ns();
    const uint64_t frame_ns = 1000000000ull / 30;
    while (now < deadline) {
        pthread_mutex_lock(&lock);
        bool stopping = pending == TAS_CONTROL_STOP || pending == TAS_CONTROL_PAUSE;
        pthread_mutex_unlock(&lock);
        if (stopping) return;
        uint64_t wake = deadline - now > frame_ns ? now + frame_ns : deadline;
        plat_sleep_until_ns(wake);
        now = plat_now_ns();
    }
    // Rebase after a host stall so playback doesn't rush through the backlog.
    if (now - deadline > frame_ns) {
        run_start_tick = tick;
        run_start_ns = now;
    }
}

bool tas_control_advance(uint64_t checkpoint, uint64_t tick, InputPacket *input, bool *live) {
    pthread_mutex_lock(&lock);
    current_checkpoint = checkpoint;
    if (mode == STARTING || (mode == STEPPING && checkpoint == target) || (mode != PAUSED && checkpoint == checkpoint_limit))
        pause_at(checkpoint, tick);

    for (;;) {
        if (save_path) {
            const char *path = save_path;
            pthread_mutex_unlock(&lock);
            const char *error = tas_kernel_checkpoint_restriction();
            if (!error && !tas_save_state(path, checkpoint))
                error = "Could not save this checkpoint. See the game’s terminal output.";
            pthread_mutex_lock(&lock);
            save_error = error;
            save_path = NULL;
            pthread_cond_signal(&saved);
        }
        if (pending == TAS_CONTROL_STOP) {
            LOG("[tas] stopped at checkpoint %" PRIu64 " tick %" PRIu64 "\n", checkpoint, tick);
            pthread_mutex_unlock(&lock);
            return false;
        }
        TasControlCommand command = pending;
        switch (command) {
        case TAS_CONTROL_STEP:
            if (step_frames > checkpoint_limit - checkpoint) LOG("[tas] step exceeds the remaining checkpoints\n");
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
            if (checkpoint == checkpoint_limit) LOG("[tas] no more checkpoints\n");
            else {
                mode = RUNNING;
                run_start_tick = tick;
                run_start_ns = plat_now_ns();
                audio_checkpoint_pause_output(false);
                LOG("[tas] running from checkpoint %" PRIu64 "\n", checkpoint);
            }
            break;
        default: break;
        }
        pending = TAS_CONTROL_NONE;
        if (mode != PAUSED) {
            // Use the request's packet for each stepped frame and the first resumed frame.
            *live = live_mode;
            if (live_mode) {
                *input = mode == STEPPING || command == TAS_CONTROL_RESUME ? requested_input : live_input;
                if (keyboard_input.prompt) {
                    eligible_keyboard = keyboard_input;
                    keyboard_input.prompt = 0;
                }
                tas_keyboard_begin_live(checkpoint - 1);
            }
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
    audio_checkpoint_pause_output(true);
    pthread_mutex_unlock(&lock);
}
