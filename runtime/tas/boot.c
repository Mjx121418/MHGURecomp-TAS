#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "boot.h"
#include "input.h"
#include "kernel.h"
#include "trace.h"

static struct {
    void (*boot)(const char *);
    const char *game_dir;
    uint64_t checkpoints;
    uint32_t input_intervals;
    int64_t unix_epoch;
} probe = {.unix_epoch = TAS_DEFAULT_UNIX_EPOCH};

uint64_t tas_boot_checkpoints(void) {
    const char *script = getenv("MHGU_TAS_INPUT_SCRIPT");
    if (script) probe.input_intervals = tas_input_load(script);
    const char *value = getenv("MHGU_TAS_BOOT_CHECKPOINTS");
    if (!value && !script) return 0;
    const char *epoch = getenv("MHGU_TAS_UNIX_EPOCH");
    if (epoch) {
        errno = 0;
        char *end;
        uintmax_t seconds = strtoumax(epoch, &end, 10);
        if (errno || *epoch < '0' || *epoch > '9' || *end || seconds > TAS_MAX_UNIX_EPOCH)
            FATAL("MHGU_TAS_UNIX_EPOCH must be Unix seconds in [0, %" PRId64 "]\n", TAS_MAX_UNIX_EPOCH);
        probe.unix_epoch = (int64_t)seconds;
    }
    uint64_t script_checkpoints = (uint64_t)probe.input_intervals + 1;
    if (!value) return script_checkpoints;
    errno = 0;
    char *end;
    uint64_t count = strtoull(value, &end, 10);
    if (errno || *value < '0' || *value > '9' || *end || !count)
        FATAL("MHGU_TAS_BOOT_CHECKPOINTS must be a positive checkpoint count\n");
    if (script && count > script_checkpoints)
        FATAL("TAS input: script supplies at most %" PRIu64 " checkpoints\n", script_checkpoints);
    return count;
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
        case TAS_DISPATCH_EVENT: check(tas_kernel_deliver(dispatch.id), "device event"); break;
        case TAS_DISPATCH_PAUSED: return dispatch.tick;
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
    probe.boot(probe.game_dir);
    for (uint64_t i = 0; i < probe.checkpoints; i++) {
        uint64_t tick = next_boundary();
        LOG("[tas] checkpoint %" PRIu64 " tick %" PRIu64 "\n", i + 1, tick);
        if (trace_path) tas_trace_checkpoint(i + 1, tick);
        if (probe.input_intervals && i + 1 < probe.checkpoints) tas_input_select((uint32_t)i);
    }
    tas_input_report();
    if (trace_path) tas_trace_close(probe.checkpoints);
    // The controller has stopped dispatching. The SDL main thread owns shutdown.
    SDL_Event quit = {.type = SDL_EVENT_QUIT};
    if (!SDL_PushEvent(&quit)) FATAL("TAS boot: could not signal completion: %s\n", SDL_GetError());
    return NULL;
}

void tas_boot_start(void (*boot)(const char *), const char *game_dir, uint64_t checkpoints) {
    probe.boot = boot;
    probe.game_dir = game_dir;
    probe.checkpoints = checkpoints;
    pthread_t thread;
    int error = pthread_create(&thread, NULL, run_probe, NULL);
    if (error) FATAL("TAS boot: could not start controller (%d)\n", error);
    pthread_detach(thread);
}
