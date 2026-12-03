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

static void words(uint32_t base, uint32_t offset, unsigned count) {
    uint32_t values[4];
    if (!read_guest(base, offset, values, count * sizeof *values)) {
        fputs("null", trace);
        return;
    }
    fputc('[', trace);
    for (unsigned i = 0; i < count; i++) fprintf(trace, "%s%" PRIu32, i ? "," : "", values[i]);
    fputc(']', trace);
}

static void field(const char *name, uint32_t base, uint32_t offset, uint32_t size) {
    uint32_t value = 0;
    fprintf(trace, ",\"%s\":", name);
    if (read_guest(base, offset, &value, size)) fprintf(trace, "%" PRIu32, value);
    else fputs("null", trace);
}

static void entity(uint32_t addr, bool enemy) {
    if (!addr) { fputs("null", trace); return; }
    uint32_t vtable = pointer(addr, 0);
    bool readable = !(addr & 3) && vtable >= 0x200000 && vtable < 0x2400000;
    fprintf(trace, "{\"address\":%" PRIu32 ",\"readable\":%s", addr, readable ? "true" : "false");
    if (readable) {
        uint32_t info = enemy ? pointer(addr, 0x1428) : addr;
        fprintf(trace, ",\"vtable\":%" PRIu32 ",\"position_bits\":", vtable);
        words(info, 0x40, 3);
        field("zone", addr, 0x1054, 1);
        field("action", addr, enemy ? 0x73e0 : 0x2506, enemy ? 4 : 2);
        if (enemy) field("hp_bits", info, 0x370, 4);
        else field("action_no", addr, 0x250a, 2);
    }
    fputc('}', trace);
}

static void entities(uint32_t manager, unsigned count, bool enemy) {
    uint32_t slots[10];
    if (!read_guest(manager, 0x1c, slots, count * sizeof *slots)) {
        fputs("null", trace);
        return;
    }
    fputc('[', trace);
    for (unsigned i = 0; i < count; i++) {
        if (i) fputc(',', trace);
        entity(slots[i], enemy);
    }
    fputc(']', trace);
}

void tas_trace_checkpoint(uint64_t index, uint64_t tick) {
    uint32_t control = pointer(GAME_CONTROL, 0), quest = pointer(QUEST_MANAGER, 0);
    uint32_t system = pointer(ENGINE_SYSTEM, 0);
    fprintf(trace, "{\"kind\":\"checkpoint\",\"index\":%" PRIu64 ",\"tick\":%" PRIu64, index, tick);
    field("town", control, 0x4c, 1);
    field("quest_number", quest, 0xe0, 4);
    field("quest_phase", quest, 0x50, 1);
    field("quest_stage", pointer(quest, 0xa4), 0x10, 1);
    field("step_bits", system, 0x68, 4);
    fputs(",\"timer_bits\":", trace);
    words(system, 0x20, 2);
    fputs(",\"game_rng\":", trace);
    words(control, 0x20, 4);
    fputs(",\"global_rng\":", trace);
    words(GLOBAL_RNG, 0, 4);
    fputs(",\"players\":", trace);
    entities(pointer(PLAYER_MANAGER, 0), 4, false);
    fputs(",\"enemies\":", trace);
    entities(pointer(ENEMY_MANAGER, 0), 10, true);
    if (fputs("}\n", trace) == EOF || ferror(trace)) FATAL("TAS trace: write failed\n");
}

void tas_trace_close(uint64_t checkpoints) {
    fprintf(trace, "{\"kind\":\"end\",\"checkpoints\":%" PRIu64 "}\n", checkpoints);
    if (ferror(trace) || fclose(trace)) FATAL("TAS trace: close failed\n");
    trace = NULL;
}
