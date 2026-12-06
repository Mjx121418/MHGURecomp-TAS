#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "boot.h"
#include "control.h"
#include "input.h"
#include "kernel.h"
#include "remote.h"
#include "trace.h"
#include "video.h"

static struct {
    void (*boot)(const char *);
    const char *game_dir;
    uint64_t checkpoints;
    uint32_t input_intervals;
    int64_t unix_epoch;
} probe = {.unix_epoch = TAS_DEFAULT_UNIX_EPOCH};

bool tas_boot_configure(void) {
    const char *script = getenv("MHGU_TAS_INPUT_SCRIPT");
    const char *record = getenv("MHGU_TAS_RECORD_INPUT");
    const char *value = getenv("MHGU_TAS_BOOT_CHECKPOINTS");
    const char *interactive_env = getenv("MHGU_TAS_INTERACTIVE");
    bool interactive = interactive_env && strcmp(interactive_env, "0");
    if (interactive && strcmp(interactive_env, "1")) FATAL("MHGU_TAS_INTERACTIVE must be 0 or 1\n");
    tas_video_configure(script && !interactive);
    if (record) {
        if (!interactive || script)
            FATAL("MHGU_TAS_RECORD_INPUT requires MHGU_TAS_INTERACTIVE=1 with live input\n");
        tas_input_begin_recording(record);
    }
    if (script) probe.input_intervals = tas_input_load(script);
    if (!value && !script && !interactive) return false;
    const char *epoch = getenv("MHGU_TAS_UNIX_EPOCH");
    if (epoch) {
        errno = 0;
        char *end;
        uintmax_t seconds = strtoumax(epoch, &end, 10);
        if (errno || *epoch < '0' || *epoch > '9' || *end || seconds > TAS_MAX_UNIX_EPOCH)
            FATAL("MHGU_TAS_UNIX_EPOCH must be Unix seconds in [0, %" PRId64 "]\n", TAS_MAX_UNIX_EPOCH);
        probe.unix_epoch = (int64_t)seconds;
    }
    probe.checkpoints = script ? (uint64_t)probe.input_intervals + 1 : 0;
    if (value) {
        errno = 0;
        char *end;
        uint64_t count = strtoull(value, &end, 10);
        if (errno || *value < '0' || *value > '9' || *end || !count)
            FATAL("MHGU_TAS_BOOT_CHECKPOINTS must be a positive checkpoint count\n");
        if (script && count > probe.checkpoints)
            FATAL("TAS input: script supplies at most %" PRIu64 " checkpoints\n", probe.checkpoints);
        probe.checkpoints = count;
    }
    if (interactive) tas_control_enable(!script, probe.checkpoints ? probe.checkpoints : UINT64_MAX);
    return true;
}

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
    probe.boot(probe.game_dir);
    uint64_t limit = probe.checkpoints ? probe.checkpoints : UINT64_MAX;
    uint64_t checkpoint = 0;
    uint64_t tick;
    for (;;) {
        tick = next_boundary();
        checkpoint++;
        LOG("[tas] checkpoint %" PRIu64 " tick %" PRIu64 "\n", checkpoint, tick);
        if (trace_path) tas_trace_checkpoint(checkpoint, tick);
        tas_remote_checkpoint(checkpoint, tick);
        if (interactive) {
            InputPacket input;
            if (!tas_control_advance(checkpoint, tick, &input, &live)) break;
            if (live) tas_input_latch_live(&input);
        } else if (checkpoint == limit) break;
        if (!live && probe.input_intervals) tas_input_select((uint32_t)(checkpoint - 1));
    }
    tas_input_finish_recording();
    if (tas_video_enabled()) tas_video_finish(tick);
    tas_input_report();
    if (trace_path) tas_trace_close(checkpoint);
    if (interactive) tas_control_finish();
    // The controller has stopped dispatching. The SDL main thread owns shutdown.
    SDL_Event quit = {.type = SDL_EVENT_QUIT};
    if (!SDL_PushEvent(&quit)) FATAL("TAS boot: could not signal completion: %s\n", SDL_GetError());
    return NULL;
}

void tas_boot_start(void (*boot)(const char *), const char *game_dir) {
    probe.boot = boot;
    probe.game_dir = game_dir;
    pthread_t thread;
    int error = pthread_create(&thread, NULL, run_probe, NULL);
    if (error) FATAL("TAS boot: could not start controller (%d)\n", error);
    pthread_detach(thread);
}
