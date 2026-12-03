#include <inttypes.h>
#include <string.h>

#include "../rt.h"
#include "trace.h"

static FILE *trace;

// Relocated MHGU 1.4.0 addresses and fields also sampled by the sibling TAS runtime.
enum {
    GAME_CONTROL = 0x1a8ca48, PLAYER_MANAGER = 0x1a85b58, ENEMY_MANAGER = 0x1a51fe0,
    QUEST_MANAGER = 0x1a8ad90, GLOBAL_RNG = 0x1b1ebb8, ENGINE_SYSTEM = 0x2326764
};

void tas_trace_open(const char *path, int64_t unix_epoch, uint64_t checkpoints) {
    trace = fopen(path, "wx");
    if (!trace) FATAL("TAS trace: could not create %s\n", path);
    fprintf(trace, "{\"kind\":\"header\",\"format\":\"mhgu-tas-replay-v1\",\"unix_epoch\":%" PRId64
            ",\"checkpoints\":%" PRIu64 "}\n", unix_epoch, checkpoints);
}

void tas_trace_observe(TasSchedObservation kind, uint64_t tick, uint64_t id, uint64_t detail) {
    static const char *const names[] = {
        [TAS_OBSERVE_DISPATCH] = "dispatch", [TAS_OBSERVE_WAIT] = "wait",
        [TAS_OBSERVE_WAKE] = "wake", [TAS_OBSERVE_DEVICE] = "device"
    };
    fprintf(trace, "{\"kind\":\"%s\",\"tick\":%" PRIu64 ",\"id\":%" PRIu64 ",\"detail\":%" PRIu64 "}\n",
            names[kind], tick, id, detail);
}

static bool read_guest(uint32_t base, uint32_t offset, void *out, uint32_t size) {
    uint64_t addr = (uint64_t)base + offset;
    if (!base || !kernel_mapped(addr, size)) return false;
    memcpy(out, G2H((uint32_t)addr), size);
    return true;
}

static uint32_t pointer(uint32_t base, uint32_t offset) {
    uint32_t ptr = 0;
    read_guest(base, offset, &ptr, sizeof ptr);
    return ptr;
}

static void words(FILE *out, uint32_t base, uint32_t offset, unsigned count) {
    uint32_t values[4];
    if (!read_guest(base, offset, values, count * sizeof *values)) {
        fputs("null", out);
        return;
    }
    fputc('[', out);
    for (unsigned i = 0; i < count; i++) fprintf(out, "%s%" PRIu32, i ? "," : "", values[i]);
    fputc(']', out);
}

static void field(FILE *out, const char *name, uint32_t base, uint32_t offset, uint32_t size) {
    uint32_t value = 0;
    fprintf(out, ",\"%s\":", name);
    if (read_guest(base, offset, &value, size)) fprintf(out, "%" PRIu32, value);
    else fputs("null", out);
}

static void entity(FILE *out, uint32_t addr, bool enemy) {
    if (!addr) { fputs("null", out); return; }
    uint32_t vtable = pointer(addr, 0);
    bool readable = !(addr & 3) && vtable >= 0x200000 && vtable < 0x2400000;
    fprintf(out, "{\"address\":%" PRIu32 ",\"readable\":%s", addr, readable ? "true" : "false");
    if (readable) {
        uint32_t info = enemy ? pointer(addr, 0x1428) : addr;
        fprintf(out, ",\"vtable\":%" PRIu32 ",\"position_bits\":", vtable);
        words(out, info, 0x40, 3);
        field(out, "zone", addr, 0x1054, 1);
        field(out, "action", addr, enemy ? 0x73e0 : 0x2506, enemy ? 4 : 2);
        if (enemy) field(out, "hp_bits", info, 0x370, 4);
        else field(out, "action_no", addr, 0x250a, 2);
    }
    fputc('}', out);
}

static void entities(FILE *out, uint32_t manager, unsigned count, bool enemy) {
    uint32_t slots[10];
    if (!read_guest(manager, 0x1c, slots, count * sizeof *slots)) {
        fputs("null", out);
        return;
    }
    fputc('[', out);
    for (unsigned i = 0; i < count; i++) {
        if (i) fputc(',', out);
        entity(out, slots[i], enemy);
    }
    fputc(']', out);
}

void tas_write_checkpoint(FILE *out, uint64_t index, uint64_t tick) {
    uint32_t control = pointer(GAME_CONTROL, 0), quest = pointer(QUEST_MANAGER, 0);
    uint32_t system = pointer(ENGINE_SYSTEM, 0);
    fprintf(out, "{\"kind\":\"checkpoint\",\"index\":%" PRIu64 ",\"tick\":%" PRIu64, index, tick);
    field(out, "town", control, 0x4c, 1);
    field(out, "quest_number", quest, 0xe0, 4);
    field(out, "quest_phase", quest, 0x50, 1);
    field(out, "quest_stage", pointer(quest, 0xa4), 0x10, 1);
    field(out, "step_bits", system, 0x68, 4);
    fputs(",\"timer_bits\":", out);
    words(out, system, 0x20, 2);
    fputs(",\"game_rng\":", out);
    words(out, control, 0x20, 4);
    fputs(",\"global_rng\":", out);
    words(out, GLOBAL_RNG, 0, 4);
    fputs(",\"players\":", out);
    entities(out, pointer(PLAYER_MANAGER, 0), 4, false);
    fputs(",\"enemies\":", out);
    entities(out, pointer(ENEMY_MANAGER, 0), 10, true);
    fputs("}\n", out);
}

void tas_trace_checkpoint(uint64_t index, uint64_t tick) {
    tas_write_checkpoint(trace, index, tick);
    if (ferror(trace)) FATAL("TAS trace: write failed\n");
}

void tas_trace_close(uint64_t checkpoints) {
    fprintf(trace, "{\"kind\":\"end\",\"checkpoints\":%" PRIu64 "}\n", checkpoints);
    if (ferror(trace) || fclose(trace)) FATAL("TAS trace: close failed\n");
    trace = NULL;
}
