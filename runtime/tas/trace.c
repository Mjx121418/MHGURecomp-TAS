#include <inttypes.h>
#include <stdarg.h>
#include <string.h>

#include "../rt.h"
#include "../hle/input.h"
#include "../textinput.h"
#include "inspector_tree.h"
#include "trace.h"

static FILE *trace;

// Relocated MHGU 1.4.0 addresses and fields also sampled by the sibling TAS runtime.
enum {
    GAME_CONTROL = 0x1a8ca48, PLAYER_MANAGER = 0x1a85b58, ENEMY_MANAGER = 0x1a51fe0,
    QUEST_MANAGER = 0x1a8ad90, GLOBAL_RNG = 0x1b1ebb8, ENGINE_SYSTEM = 0x2326764,
    RNG_DRAW = 0x9cc110, PLAYER_SLOTS = 4, ENEMY_SLOTS = 10, COMMAND_SLOTS = 0x30
};

typedef struct {
    uint32_t address, vtable, network_id;
    uint64_t lifetime;
} ActorIdentity;

static ActorIdentity players[PLAYER_SLOTS], enemies[ENEMY_SLOTS];
static uint64_t game_draws, global_draws;
static bool observing_rng;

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

static bool read_address(uint32_t base, uint32_t offset, void *out, uint32_t size) {
    uint64_t addr = (uint64_t)base + offset;
    if (!kernel_mapped(addr, size)) return false;
    memcpy(out, G2H((uint32_t)addr), size);
    return true;
}

static bool read_guest(uint32_t base, uint32_t offset, void *out, uint32_t size) {
    return base && read_address(base, offset, out, size);
}

static uint64_t track_actor(bool monster, unsigned slot, uint32_t address, uint32_t vtable, uint32_t id) {
    ActorIdentity *identity = monster ? &enemies[slot] : &players[slot];
    if (address && (identity->address != address || identity->vtable != vtable || identity->network_id != id))
        identity->lifetime++;
    identity->address = address;
    identity->vtable = vtable;
    identity->network_id = id;
    return identity->lifetime;
}

static uint32_t pointer(uint32_t base, uint32_t offset) {
    uint32_t ptr = 0;
    read_guest(base, offset, &ptr, sizeof ptr);
    return ptr;
}

// Count the same integer RNG entry point as MHGURecomp-vm. Other paths can also update these streams.
static void observe_rng(const Cpu *cpu) {
    const uint32_t object = cpu->r[0];
    if (object == GLOBAL_RNG) global_draws++;
    else {
        const uint32_t control = LD32(GAME_CONTROL);  // The loaded main module owns this fixed global.
        if (control && (uint64_t)control + 0x20 == object) game_draws++;
    }
}

void tas_inspection_observe_rng(void) {
    observing_rng = kernel_mapped(GAME_CONTROL, sizeof(uint32_t)) && fnhook_observe(RNG_DRAW, observe_rng);
}

bool tas_inspection_checkpoint(FILE *file, bool restore) {
    if (restore)
        return fread(players, sizeof players, 1, file) == 1 && fread(enemies, sizeof enemies, 1, file) == 1 &&
               fread(&game_draws, sizeof game_draws, 1, file) == 1 && fread(&global_draws, sizeof global_draws, 1, file) == 1;
    return fwrite(players, sizeof players, 1, file) == 1 && fwrite(enemies, sizeof enemies, 1, file) == 1 &&
           fwrite(&game_draws, sizeof game_draws, 1, file) == 1 && fwrite(&global_draws, sizeof global_draws, 1, file) == 1;
}

typedef struct {
    FILE *file;
    char *next;
    size_t remaining;
} TraceOutput;

static void trace_printf(TraceOutput *out, const char *format, ...) {
    va_list args;
    va_start(args, format);
    if (out->file) vfprintf(out->file, format, args);
    else if (out->remaining) {
        int count = vsnprintf(out->next, out->remaining, format, args);
        if (count < 0 || (size_t)count >= out->remaining) out->remaining = 0;
        else {
            out->next += count;
            out->remaining -= (size_t)count;
        }
    }
    va_end(args);
}

static void words(TraceOutput *out, uint32_t base, uint32_t offset, unsigned count) {
    uint32_t values[4];
    if (!read_guest(base, offset, values, count * sizeof *values)) {
        trace_printf(out, "null");
        return;
    }
    trace_printf(out, "%c", '[');
    for (unsigned i = 0; i < count; i++) trace_printf(out, "%s%" PRIu32, i ? "," : "", values[i]);
    trace_printf(out, "%c", ']');
}

static void field(TraceOutput *out, const char *name, uint32_t base, uint32_t offset, uint32_t size) {
    uint32_t value = 0;
    trace_printf(out, ",\"%s\":", name);
    if (read_guest(base, offset, &value, size)) trace_printf(out, "%" PRIu32, value);
    else trace_printf(out, "null");
}

static void command_entries(TraceOutput *out, uint32_t hunter, uint32_t table, uint32_t count) {
    uint32_t entries[COMMAND_SLOTS];
    uint32_t array = pointer(table, 0x14);
    if (count && ((array & 3) || !read_guest(array, 0, entries, count * sizeof *entries))) return;

    uint8_t flags[COMMAND_SLOTS];
    if (!count || read_guest(hunter, 0x24b0, flags, count)) {
        uint32_t matched[COMMAND_SLOTS], matches = 0;
        bool readable = true;
        for (uint32_t i = 0; i < count; i++) {
            if (!flags[i] || !entries[i]) continue;
            uint8_t enabled;
            if ((entries[i] & 3) || !read_guest(entries[i], 4, &enabled, sizeof enabled)) {
                readable = false;
                break;
            }
            if (enabled) matched[matches++] = i;
        }
        if (readable) {
            trace_printf(out, ",\"matched_entries\":[");
            for (uint32_t i = 0; i < matches; i++) trace_printf(out, "%s%" PRIu32, i ? "," : "", matched[i]);
            trace_printf(out, "%c", ']');
        }
    }

    // The entry reader at 0x46d018 loads PreFrame, StartFrame, and EndFrame as floats.
    trace_printf(out, ",\"entry_timing_bits\":[");
    for (uint32_t i = 0; i < count; i++) {
        if (i) trace_printf(out, "%c", ',');
        if (entries[i] & 3) trace_printf(out, "null");
        else words(out, entries[i], 0x0c, 3);
    }
    trace_printf(out, "%c", ']');
}

static void hunter_combat(TraceOutput *out, uint32_t hunter) {
    field(out, "motion_rate_bits", hunter, 0x50c, 4);

    // 0x499274 constructs the primary melee attack. 0x369328 checks whether its hitbox is open.
    uint8_t enabled;
    uint16_t number;
    int16_t motion_value;
    uint32_t timing[2];
    const uint32_t attack = 0x3020;
    if (read_guest(hunter, attack + 5, &enabled, sizeof enabled) && enabled &&
        pointer(hunter, attack + 0x0c) == hunter &&
        read_guest(hunter, attack + 0x34, &number, sizeof number) && number != UINT16_MAX &&
        read_guest(hunter, attack + 0x38, &motion_value, sizeof motion_value) &&
        read_guest(hunter, attack + 0x5c, timing, sizeof timing)) {
        trace_printf(out, ",\"melee_attack\":{\"number\":%u,\"motion_value\":%d,"
                     "\"opens_in_bits\":%" PRIu32 ",\"active_time_bits\":%" PRIu32 "}",
                (unsigned)number, (int)motion_value, timing[0], timing[1]);
    }

    uint32_t table, id, count;
    if (!read_guest(hunter, 0x24a8, &table, sizeof table) || !read_guest(hunter, 0x24ac, &id, sizeof id)) return;
    const bool active = table && id && id != 9999;
    trace_printf(out, ",\"command_table\":{\"table_id\":%" PRIu32 ",\"active\":%s", id, active ? "true" : "false");
    if (active) {
        // 0x47b9c8 samples the motion frame and step used by the command window check.
        trace_printf(out, ",\"frame_step_bits\":");
        words(out, hunter, 0x14d0, 2);
        field(out, "delay_bits", hunter, 0x24e0, 4);
        if (!(table & 3) && read_guest(table, 8, &count, sizeof count) && count <= COMMAND_SLOTS) {
            trace_printf(out, ",\"entry_count\":%" PRIu32, count);
            command_entries(out, hunter, table, count);
        }
    }
    trace_printf(out, "%c", '}');
}

static void monster_parts(TraceOutput *out, uint32_t info) {
    // 0x2986a0 applies damage to the flinch (+2) and sever (+4) thresholds.
    // The first byte counts flinch-threshold depletions.
    uint8_t parts[8][12];
    if (!read_guest(info, 0x3bc, parts, sizeof parts)) return;
    trace_printf(out, ",\"parts\":[");
    for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        int16_t remaining, sever;
        memcpy(&remaining, parts[i] + 2, sizeof remaining);
        memcpy(&sever, parts[i] + 4, sizeof sever);
        trace_printf(out, "%s{\"slot\":%u,\"remaining\":%d,\"cycles\":%u", i ? "," : "", i, (int)remaining, (unsigned)parts[i][0]);
        if (sever > 0) trace_printf(out, ",\"sever_remaining\":%d", (int)sever);
        trace_printf(out, "%c", '}');
    }
    trace_printf(out, "%c", ']');
}

static void monster_combat(TraceOutput *out, uint32_t info) {
    // 0x2bd260 changes stamina, taking the cap from 0x506 via 0x2bd494.
    uint16_t stamina[2];
    if (read_guest(info, 0x506, stamina, sizeof stamina) && stamina[0])
        trace_printf(out, ",\"stamina\":%u,\"max_stamina\":%u", (unsigned)stamina[1], (unsigned)stamina[0]);

    // 0x29a34c selects hit reactions and 0x2aab9c handles blast. The counters and
    // thresholds are signed halfwords. An unconfigured threshold is often -1.
    static const struct {
        const char *kind;
        uint16_t amount, threshold;
        uint8_t active_mask;
    } buildup[] = {
        {"mount",        0x5d9a, 0x5d9c, 0},
        {"poison",       0x5c94, 0x5ca0, 0x02},
        {"sleep",        0x5c98, 0x5c96, 0x01},
        {"paralysis",    0x5cae, 0x5cac, 0x04},
        {"stun",         0x5d76, 0x5d78, 0x10},
        {"exhaust",      0x5d82, 0x5d84, 0},
        {"blast",        0x5daa, 0x5da8, 0},
        {"tranquilizer", 0x5d6e, 0x5d6c, 0},
    };
    enum { BUILDUP_START = 0x5c94, ACTIVE_STATUS = 0x5e08 };
    uint8_t status[ACTIVE_STATUS - BUILDUP_START + 1];
    if (!read_guest(info, BUILDUP_START, status, sizeof status)) return;
    uint8_t active = status[ACTIVE_STATUS - BUILDUP_START];
    trace_printf(out, ",\"buildup\":[");
    bool first = true;
    for (unsigned i = 0; i < sizeof buildup / sizeof buildup[0]; i++) {
        int16_t amount, threshold;
        memcpy(&amount, status + (buildup[i].amount - BUILDUP_START), sizeof amount);
        memcpy(&threshold, status + (buildup[i].threshold - BUILDUP_START), sizeof threshold);
        if (threshold <= 0) continue;
        trace_printf(out, "%s{\"kind\":\"%s\",\"amount\":%d,\"threshold\":%d",
                     first ? "" : ",", buildup[i].kind, (int)amount, (int)threshold);
        if (buildup[i].active_mask)
            trace_printf(out, ",\"active\":%s", (active & buildup[i].active_mask) ? "true" : "false");
        trace_printf(out, "%c", '}');
        first = false;
    }
    trace_printf(out, "%c", ']');
}

static void entity(TraceOutput *out, uint32_t addr, bool enemy, ActorIdentity *identity, bool in_quest, bool local) {
    if (!addr) {
        if (identity) identity->address = 0;
        trace_printf(out, "null");
        return;
    }
    uint32_t vtable = pointer(addr, 0);
    bool readable = !(addr & 3) && vtable >= 0x200000 && vtable < 0x2400000;
    trace_printf(out, "{\"address\":%" PRIu32 ",\"readable\":%s", addr, readable ? "true" : "false");
    if (identity && !readable) identity->address = 0;
    if (readable) {
        uint32_t info = enemy ? pointer(addr, 0x1428) : addr;
        trace_printf(out, ",\"vtable\":%" PRIu32 ",\"position_bits\":", vtable);
        words(out, info, 0x40, 3);
        field(out, "zone", addr, 0x1054, 1);
        field(out, "action", addr, enemy ? 0x73e0 : 0x2506, enemy ? 4 : 2);
        if (enemy) field(out, "hp_bits", info, 0x370, 4);
        else field(out, "action_no", addr, 0x250a, 2);
        if (identity) {
            uint16_t network_id = 0;
            bool has_id = enemy && read_guest(info, 0x1b6, &network_id, sizeof network_id);
            if (identity->address != addr || identity->vtable != vtable || identity->network_id != network_id)
                identity->lifetime++;
            identity->address = addr;
            identity->vtable = vtable;
            identity->network_id = network_id;
            trace_printf(out, ",\"lifetime\":%" PRIu64, identity->lifetime);
            bool large = false;
            if (enemy) {
                uint32_t max_hp;
                if (has_id) trace_printf(out, ",\"network_id\":%u", (unsigned)network_id);
                if (read_guest(info, 0x374, &max_hp, sizeof max_hp) && max_hp && max_hp <= INT32_MAX) {
                    trace_printf(out, ",\"max_hp\":%" PRIu32, max_hp);
                    large = has_id && network_id < 10000;
                    if (large) {
                        monster_combat(out, info);
                        monster_parts(out, info);
                    }
                }
            } else if (in_quest) {
                uint8_t zone;
                if (read_guest(addr, 0x1054, &zone, sizeof zone) && zone != UINT8_MAX) {
                    field(out, "hp_bits", addr, 0x13d6, 2);
                    if (local) hunter_combat(out, addr);
                }
            }
            char profile[TAS_INSPECTOR_ACTOR_BYTES];
            if (tas_inspector_actor(profile, addr, enemy, large, read_guest))
                trace_printf(out, ",\"profile_rows\":%s", profile);
        }
    }
    trace_printf(out, "%c", '}');
}

static void entities(TraceOutput *out, uint32_t manager, unsigned count, bool enemy,
                     ActorIdentity *identities, bool in_quest, uint32_t local_slot) {
    uint32_t slots[ENEMY_SLOTS];
    if (!read_guest(manager, 0x1c, slots, count * sizeof *slots)) {
        if (identities) for (unsigned i = 0; i < count; i++) identities[i].address = 0;
        trace_printf(out, "null");
        return;
    }
    trace_printf(out, "%c", '[');
    for (unsigned i = 0; i < count; i++) {
        if (i) trace_printf(out, "%c", ',');
        entity(out, slots[i], enemy, identities ? &identities[i] : NULL, in_quest, i == local_slot);
    }
    trace_printf(out, "%c", ']');
}

static void write_keyboard(TraceOutput *out) {
    TextinputPrompt prompt;
    if (!textinput_snapshot(&prompt)) return;
    trace_printf(out, ",\"keyboard\":{\"id\":%" PRIu32 ",\"max_chars\":%d,\"text\":\"", prompt.id, prompt.max_chars);
    for (const unsigned char *p = (const unsigned char *)prompt.text; *p; p++) {
        if (*p == '"' || *p == '\\') trace_printf(out, "%c", '\\');
        if (*p < 0x20) trace_printf(out, "\\u%04x", (unsigned)*p);
        else trace_printf(out, "%c", *p);
    }
    trace_printf(out, "\"}");
}

static void write_runtime_inspection(TraceOutput *out, uint64_t index) {
    write_keyboard(out);
    if (index > 1) {
        InputPacket applied;
        input_get(&applied.buttons, applied.sticks);
        const int32_t *s = applied.sticks;
        trace_printf(out, ",\"applied_input\":{\"interval\":%" PRIu64 ",\"buttons\":%" PRIu64
                     ",\"sticks\":[%d,%d,%d,%d]}", index - 2, applied.buttons, s[0], s[1], s[2], s[3]);
    }
    if (observing_rng)
        trace_printf(out, ",\"rng_draws\":{\"game\":%" PRIu64 ",\"global\":%" PRIu64 "}", game_draws, global_draws);
}

static void write_guest_tree(TraceOutput *out) {
    trace_printf(out, ",\"profile_tree\":");
    if (out->remaining < 3) return;
    size_t count = tas_inspector_tree_write(out->next, out->remaining - 2, read_address, track_actor);
    if (!count) {
        static bool logged;
        if (!logged) fprintf(stderr, "[tas] Inspector tree exceeded its checkpoint budget\n");
        logged = true;
        trace_printf(out, "null");
    } else {
        out->next += count;
        out->remaining -= count;
    }
}

static void write_checkpoint(TraceOutput *out, uint64_t index, uint64_t tick, bool inspection) {
    trace_printf(out, "{\"kind\":\"checkpoint\",\"index\":%" PRIu64 ",\"tick\":%" PRIu64, index, tick);
    if (inspection && tas_inspector_is_tree()) {
        write_runtime_inspection(out, index);
        write_guest_tree(out);
        trace_printf(out, "}\n");
        return;
    }
    uint32_t control = pointer(GAME_CONTROL, 0), quest = pointer(QUEST_MANAGER, 0);
    uint32_t system = pointer(ENGINE_SYSTEM, 0);
    field(out, "town", control, 0x4c, 1);
    field(out, "quest_number", quest, 0xe0, 4);
    field(out, "quest_phase", quest, 0x50, 1);
    field(out, "quest_stage", pointer(quest, 0xa4), 0x10, 1);
    field(out, "step_bits", system, 0x68, 4);
    trace_printf(out, ",\"timer_bits\":");
    words(out, system, 0x20, 2);
    trace_printf(out, ",\"game_rng\":");
    words(out, control, 0x20, 4);
    trace_printf(out, ",\"global_rng\":");
    words(out, GLOBAL_RNG, 0, 4);
    uint32_t local_slot = UINT32_MAX;
    uint8_t town;
    bool in_quest = false;
    if (inspection) {
        if (read_guest(control, 0x30, &local_slot, sizeof local_slot) && local_slot < PLAYER_SLOTS)
            trace_printf(out, ",\"local_slot\":%" PRIu32, local_slot);
        in_quest = read_guest(control, 0x4c, &town, sizeof town) && town == UINT8_MAX;
        write_runtime_inspection(out, index);
    }
    trace_printf(out, ",\"players\":");
    entities(out, pointer(PLAYER_MANAGER, 0), PLAYER_SLOTS, false, inspection ? players : NULL, in_quest, local_slot);
    trace_printf(out, ",\"enemies\":");
    entities(out, pointer(ENEMY_MANAGER, 0), ENEMY_SLOTS, true, inspection ? enemies : NULL, in_quest, UINT32_MAX);
    trace_printf(out, "}\n");
}

size_t tas_write_inspection(char *json, size_t capacity, uint64_t index, uint64_t tick) {
    TraceOutput out = {.next = json, .remaining = capacity};
    write_checkpoint(&out, index, tick, true);
    return out.remaining ? capacity - out.remaining : 0;
}

void tas_trace_checkpoint(uint64_t index, uint64_t tick) {
    TraceOutput out = {.file = trace};
    write_checkpoint(&out, index, tick, false);
    if (ferror(trace)) FATAL("TAS trace: write failed\n");
}

void tas_trace_close(uint64_t checkpoints) {
    fprintf(trace, "{\"kind\":\"end\",\"checkpoints\":%" PRIu64 "}\n", checkpoints);
    if (ferror(trace) || fclose(trace)) FATAL("TAS trace: close failed\n");
    trace = NULL;
}
