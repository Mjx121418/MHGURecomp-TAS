#include <string.h>

#include "../gamelib.h"
#include "../rt.h"
#include "boot.h"
#include "control.h"
#include "input.h"
#include "kernel.h"
#include "remote.h"
#include "savestate.h"
#include "trace.h"

#ifndef TAS_STATE_BUILD
#define TAS_STATE_BUILD "dev"
#endif

typedef struct {
    char magic[8], runtime[17], game[17];
    uint64_t input;
} StateHeader;

typedef struct {
    uint64_t checkpoint;
    int64_t epoch;
    InputPacket staged;
} FrontendState;

static StateHeader state_header(void) {
    bool interactive = tas_boot_frontend_state();
    StateHeader header = {.magic = {'M','H','G','U','S','T','A',1}, .runtime = TAS_STATE_BUILD,
                          .input = interactive ? 0 : tas_input_fingerprint()};
    if (interactive) header.magic[7] = 2;
    snprintf(header.game, sizeof header.game, "%s", gamelib_tables()->id);
    return header;
}

static bool checkpoint_frontend(FILE *file, uint64_t *frame, bool restore) {
    FrontendState state;
    if (!restore) {
        state = (FrontendState){*frame, tas_kernel_unix_epoch(), tas_control_status().input};
        if (fwrite(&state, sizeof state, 1, file) != 1) return false;
    } else {
        if (fread(&state, sizeof state, 1, file) != 1 || state.staged.buttons > UINT16_MAX) return false;
        for (unsigned i = 0; i < 4; i++)
            if (state.staged.sticks[i] < -32767 || state.staged.sticks[i] > 32767) return false;
        if (tas_kernel_set_unix_epoch(state.epoch) != TAS_SCHED_OK) return false;
        *frame = state.checkpoint;
        tas_control_set_input(state.staged);
    }
    return tas_input_checkpoint_history(file, state.checkpoint, restore) &&
           tas_inspection_checkpoint(file, restore) && tas_remote_checkpoint_preview(file, restore);
}

bool tas_save_state(const char *path, uint64_t frame) {
    FILE *file = fopen(path, "wbx");
    if (!file) { LOG("[tas] cannot create checkpoint %s\n", path); return false; }
    StateHeader header = state_header();
    bool ok = fwrite(&header, sizeof header, 1, file) == 1 &&
              (!tas_boot_frontend_state() || checkpoint_frontend(file, &frame, false)) &&
              tas_kernel_write_state(file, frame);
    if (fclose(file)) ok = false;
    if (!ok) remove(path);
    else LOG("[tas] saved native state at checkpoint %llu to %s\n", (unsigned long long)frame, path);
    return ok;
}

bool tas_load_state(const char *path, uint64_t *frame, uint64_t *tick, uint64_t limit) {
    FILE *file = fopen(path, "rb");
    if (!file) { LOG("[tas] cannot open checkpoint %s\n", path); return false; }
    StateHeader stored, want = state_header();
    bool ok = fread(&stored, sizeof stored, 1, file) == 1 &&
              !memcmp(stored.magic, want.magic, sizeof want.magic) &&
              !memcmp(stored.runtime, want.runtime, sizeof want.runtime) &&
              !memcmp(stored.game, want.game, sizeof want.game) && stored.input == want.input;
    uint64_t frontend_frame = 0;
    if (!ok) LOG("[tas] checkpoint does not match this build or replay script\n");
    else ok = (!tas_boot_frontend_state() || checkpoint_frontend(file, &frontend_frame, true)) &&
              tas_kernel_read_state(file, frame, tick, limit) &&
              (!tas_boot_frontend_state() || frontend_frame == *frame);
    if (fclose(file)) ok = false;
    if (ok) LOG("[tas] loaded native state at checkpoint %llu from %s\n", (unsigned long long)*frame, path);
    return ok;
}
