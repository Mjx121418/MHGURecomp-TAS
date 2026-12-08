#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "../nvn/nvn.h"
#include "boot.h"
#include "control.h"
#include "frame_trace.h"
#include "input.h"
#include "kernel.h"
#include "remote.h"
#include "savestate.h"
#include "trace.h"
#include "video.h"

static struct {
    void (*boot)(const char *, bool);
    const char *game_dir;
    const char *test_memory_image;
    const char *save_state, *load_state;
    uint64_t checkpoints;
    uint64_t test_restart_at;
    uint64_t save_at;
    uint32_t input_intervals;
    int64_t unix_epoch;
    bool frontend_state;
} probe = {.unix_epoch = TAS_DEFAULT_UNIX_EPOCH};

static uint64_t checkpoint_count(const char *value, const char *name) {
    errno = 0;
    char *end;
    uint64_t count = strtoull(value, &end, 10);
    if (errno || *value < '0' || *value > '9' || *end || !count)
        FATAL("%s must be a positive checkpoint count\n", name);
    return count;
}

bool tas_boot_configure(void) {
    const char *script = getenv("MHGU_TAS_INPUT_SCRIPT");
    const char *record = getenv("MHGU_TAS_RECORD_INPUT");
    const char *value = getenv("MHGU_TAS_BOOT_CHECKPOINTS");
    const char *restart = getenv("MHGU_TAS_TEST_RESTART_THREADS");
    const char *frame_trace = getenv("MHGU_TAS_FRAME_TRACE");
    probe.save_state = getenv("MHGU_TAS_SAVE_STATE");
    probe.load_state = getenv("MHGU_TAS_LOAD_STATE");
    const char *save_at = getenv("MHGU_TAS_SAVE_CHECKPOINT");
    probe.test_memory_image = getenv("MHGU_TAS_TEST_MEMORY_IMAGE");
    const char *interactive_env = getenv("MHGU_TAS_INTERACTIVE");
    bool interactive = interactive_env && strcmp(interactive_env, "0");
    if (interactive && strcmp(interactive_env, "1")) FATAL("MHGU_TAS_INTERACTIVE must be 0 or 1\n");
    tas_video_configure(script && !interactive);
    const char *frontend_state = getenv("MHGU_TAS_NATIVE_STATE");
    if (frontend_state) {
        if (strcmp(frontend_state, "1") || !interactive || !getenv("MHGU_TAS_FRONTEND_PORT") ||
            getenv("MHGU_TAS_VM_VSOCK") || probe.save_state || frame_trace || record ||
            (probe.load_state && (script || value)) || tas_video_enabled())
            FATAL("MHGU_TAS_NATIVE_STATE=1 requires an interactive native frontend session\n");
        probe.frontend_state = true;
    }
    if (record) {
        if (!interactive || script)
            FATAL("MHGU_TAS_RECORD_INPUT requires MHGU_TAS_INTERACTIVE=1 with live input\n");
        tas_input_begin_recording(record);
    }
    if (script) probe.input_intervals = tas_input_load(script);
    if (!!probe.save_state != !!save_at) FATAL("Use MHGU_TAS_SAVE_STATE and MHGU_TAS_SAVE_CHECKPOINT together\n");
    if ((probe.save_state || probe.load_state) && !script && !probe.frontend_state)
        FATAL("Native savestates require a replay script\n");
    if (frame_trace && !script) FATAL("TAS frame traces require a replay script\n");
    if (restart && !script) FATAL("TAS thread restart test requires a replay script\n");
    if (probe.test_memory_image && !restart) FATAL("TAS memory image requires a thread restart checkpoint\n");
    if (!value && !script && !interactive) return false;
    renderer_audit_configure(getenv("MHGU_TAS_GPU_AUDIT"));
    const char *epoch = getenv("MHGU_TAS_UNIX_EPOCH");
    if (epoch) {
        errno = 0;
        char *end;
        uintmax_t seconds = strtoumax(epoch, &end, 10);
        if (errno || *epoch < '0' || *epoch > '9' || *end || !tas_boot_set_unix_epoch(seconds))
            FATAL("MHGU_TAS_UNIX_EPOCH must be Unix seconds in [0, %" PRId64 "]\n", TAS_MAX_UNIX_EPOCH);
    }
    probe.checkpoints = script ? (uint64_t)probe.input_intervals + 1 : 0;
    if (value) {
        uint64_t count = checkpoint_count(value, "MHGU_TAS_BOOT_CHECKPOINTS");
        if (script && count > probe.checkpoints)
            FATAL("TAS input: script supplies at most %" PRIu64 " checkpoints\n", probe.checkpoints);
        probe.checkpoints = count;
    }
    if (restart) {
#ifndef MHGU_NULL_BACKEND
        FATAL("TAS thread restart test requires the null renderer\n");
#endif
        const char *silent = getenv("MHGU_NO_AUDIO");
        if (interactive || !silent || strcmp(silent, "1") ||
            getenv("MHGU_TAS_VM_VSOCK") || getenv("MHGU_TAS_FRONTEND_PORT"))
            FATAL("TAS thread restart test requires a silent automatic native replay\n");
        probe.test_restart_at = checkpoint_count(restart, "MHGU_TAS_TEST_RESTART_THREADS");
        if (probe.test_restart_at >= probe.checkpoints)
            FATAL("TAS thread restart test needs at least one further replay checkpoint\n");
    }
    if (probe.frontend_state || probe.save_state || probe.load_state || frame_trace) {
#ifdef MHGU_NULL_BACKEND
        if (frame_trace) FATAL("TAS frame traces require the Vulkan renderer\n");
#endif
        const char *silent = getenv("MHGU_NO_AUDIO");
        if (frame_trace && (!silent || strcmp(silent, "1"))) FATAL("TAS frame traces require MHGU_NO_AUDIO=1\n");
        if (!probe.frontend_state && (interactive || tas_video_enabled() ||
            getenv("MHGU_TAS_VM_VSOCK") || getenv("MHGU_TAS_FRONTEND_PORT")))
            FATAL("Native savestates and frame traces require an automatic native replay\n");
        if (save_at) {
            probe.save_at = checkpoint_count(save_at, "MHGU_TAS_SAVE_CHECKPOINT");
            if (probe.save_at >= probe.checkpoints) FATAL("Save before the last replay checkpoint\n");
        }
        if (frame_trace) tas_frame_trace_open(frame_trace);
    }
    if (interactive) tas_control_enable(!script, probe.checkpoints ? probe.checkpoints : UINT64_MAX);
    return true;
}

bool tas_boot_native_state(void) { return probe.frontend_state || probe.save_state || probe.load_state; }

bool tas_boot_set_unix_epoch(uint64_t epoch) {
    if (epoch > TAS_MAX_UNIX_EPOCH) return false;
    probe.unix_epoch = (int64_t)epoch;
    return true;
}

uint64_t tas_boot_unix_epoch(void) { return (uint64_t)probe.unix_epoch; }
bool tas_boot_frontend_state(void) { return probe.frontend_state; }

bool tas_boot_live_input(void) {
    return tas_control_enabled() && !probe.input_intervals;
}

bool tas_boot_replaying(void) {
    return probe.input_intervals && !tas_control_status().live;
}

static void check(TasSchedResult result, const char *operation) {
    if (result != TAS_SCHED_OK) FATAL("TAS boot: %s failed (%u)\n", operation, (unsigned)result);
}

static uint64_t next_boundary(void) {
    check(tas_kernel_step(), "step to next frame");
    for (;;) {
        TasDispatch dispatch;
        check(tas_kernel_next(&dispatch), "dispatch");
        switch (dispatch.kind) {
        case TAS_DISPATCH_THREAD: break;
        case TAS_DISPATCH_EVENT:
            tas_control_pace(dispatch.tick);
            check(tas_kernel_deliver(dispatch.id), "device event");
            break;
        case TAS_DISPATCH_PAUSED:
            tas_control_pace(dispatch.tick);
            return dispatch.tick;
        case TAS_DISPATCH_DEADLOCK: FATAL("TAS boot: guest deadlock at tick %" PRIu64 "\n", dispatch.tick);
        default: FATAL("TAS boot: unexpected dispatch %u at tick %" PRIu64 "\n", dispatch.kind, dispatch.tick);
        }
    }
}

static bool advance_interactive(uint64_t checkpoint, uint64_t tick, bool *live) {
    InputPacket input;
    tas_remote_checkpoint(checkpoint, tick);
    if (!tas_control_advance(checkpoint, tick, &input, live)) return false;
    if (*live) tas_input_latch_live(&input);
    return true;
}

static void *run_probe(void *unused) {
    (void)unused;
    check(kernel_tas_enable(1), "enable scheduler");
    check(tas_kernel_set_unix_epoch(probe.unix_epoch), "set UTC epoch");
    LOG("[tas] Unix epoch %" PRId64 "\n", probe.unix_epoch);
    const char *trace_path = getenv("MHGU_TAS_REPLAY_TRACE");
    if (trace_path) {
        tas_trace_open(trace_path, probe.unix_epoch, probe.checkpoints);
        check(tas_kernel_observe(tas_trace_observe), "attach replay observer");
    }
    bool interactive = tas_control_enabled();
    bool live = tas_boot_live_input();
    if (interactive) LOG("[tas] P pause/resume, N single-step\n");
    probe.boot(probe.game_dir, !probe.load_state);
    uint64_t limit = probe.checkpoints ? probe.checkpoints : UINT64_MAX;
    uint64_t checkpoint = 0;
    uint64_t tick;
    bool advance = true;
    if (probe.load_state) {
        if (!tas_load_state(probe.load_state, &checkpoint, &tick, limit))
            FATAL("Native savestate restore failed\n");
        if (probe.save_at && probe.save_at <= checkpoint) FATAL("Save after the loaded checkpoint\n");
        renderer_audit_checkpoint(checkpoint);
        if (trace_path) tas_trace_checkpoint(checkpoint, tick);
        if (interactive) advance = advance_interactive(checkpoint, tick, &live);
        else tas_input_select((uint32_t)(checkpoint - 1));
    }
    while (advance) {
        if (tas_frame_trace_enabled()) tas_frame_trace_boundary(checkpoint);
        tick = next_boundary();
        tas_keyboard_end_interval();
        checkpoint++;
        LOG("[tas] checkpoint %" PRIu64 " tick %" PRIu64 "\n", checkpoint, tick);
        renderer_audit_checkpoint(checkpoint);
        if (trace_path) tas_trace_checkpoint(checkpoint, tick);
        if (checkpoint == probe.save_at && !tas_save_state(probe.save_state, checkpoint))
            FATAL("Native savestate capture failed\n");
        if (checkpoint == probe.test_restart_at)
            check(tas_kernel_test_restart_threads(probe.test_memory_image), "replace parked host threads");
        if (interactive) {
            if (!advance_interactive(checkpoint, tick, &live)) break;
        } else if (checkpoint == limit) break;
        if (!live && probe.input_intervals) tas_input_select((uint32_t)(checkpoint - 1));
    }
    if (getenv("MHGU_TAS_CONTINUATION_AUDIT")) tas_kernel_report_continuations();
    tas_input_finish_recording();
    if (tas_video_enabled()) tas_video_finish(tick);
    tas_frame_trace_close();
    tas_input_report();
    if (trace_path) tas_trace_close(checkpoint);
    if (interactive) tas_control_finish();
    // The controller has stopped dispatching. The SDL main thread owns shutdown.
    SDL_Event quit = {.type = SDL_EVENT_QUIT};
    if (!SDL_PushEvent(&quit)) FATAL("TAS boot: could not signal completion: %s\n", SDL_GetError());
    return NULL;
}

void tas_boot_start(void (*boot)(const char *, bool), const char *game_dir) {
    probe.boot = boot;
    probe.game_dir = game_dir;
    pthread_t thread;
    int error = pthread_create(&thread, NULL, run_probe, NULL);
    if (error) FATAL("TAS boot: could not start controller (%d)\n", error);
    pthread_detach(thread);
}
