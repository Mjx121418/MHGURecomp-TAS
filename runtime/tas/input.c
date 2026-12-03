#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "../hle/input.h"
#include "../rt.h"
#include "input.h"

typedef struct {
    uint64_t buttons;
    int32_t sticks[4];
} InputPacket;

static const InputPacket neutral;
static InputPacket *packets;
static uint32_t current;
static const InputPacket *selected = &neutral;
static uint64_t polls, button_polls, stick_polls;

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint32_t tas_input_load(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) FATAL("TAS input: could not open %s\n", path);
    uint8_t header[16], row[24];
    if (fread(header, 1, sizeof header, file) != sizeof header ||
        memcmp(header, "MHGUTAS1", 8) || le32(header + 12))
        FATAL("TAS input: invalid MHGUTAS1 header in %s\n", path);
    uint32_t count = le32(header + 8);
    if (!count || fseek(file, 0, SEEK_END)) FATAL("TAS input: invalid interval count in %s\n", path);
    long size = ftell(file);
    if (size < 0 || (uint64_t)size != sizeof header + (uint64_t)count * sizeof row ||
        fseek(file, sizeof header, SEEK_SET))
        FATAL("TAS input: file size does not match interval count in %s\n", path);
    packets = calloc(count, sizeof *packets);
    if (!packets) FATAL("TAS input: could not allocate %" PRIu32 " packets\n", count);
    for (uint32_t i = 0; i < count; i++) {
        if (fread(row, 1, sizeof row, file) != sizeof row)
            FATAL("TAS input: could not read interval %" PRIu32 "\n", i);
        uint64_t buttons = le32(row) | (uint64_t)le32(row + 4) << 32;
        if (buttons > 0xffff) FATAL("TAS input: invalid buttons at interval %" PRIu32 "\n", i);
        packets[i].buttons = buttons;
        for (unsigned j = 0; j < 4; j++) {
            uint32_t bits = le32(row + 8 + 4 * j);
            int64_t axis = bits <= INT32_MAX ? (int64_t)bits : (int64_t)bits - INT64_C(0x100000000);
            if (axis < -32767 || axis > 32767) FATAL("TAS input: invalid stick at interval %" PRIu32 "\n", i);
            packets[i].sticks[j] = (int32_t)axis;
        }
    }
    if (fgetc(file) != EOF || ferror(file) || fclose(file)) FATAL("TAS input: could not finish reading %s\n", path);
    LOG("[tas] input script intervals %" PRIu32 "\n", count);
    return count;
}

void tas_input_select(uint32_t interval) {
    current = interval;
    selected = &packets[interval];
    const int32_t *s = selected->sticks;
    input_set(selected->buttons, s[0], s[1], s[2], s[3]);
}

void tas_input_observe_npad(const uint8_t *state) {
    if (!packets) return;
    uint64_t buttons;
    memcpy(&buttons, state + 8, sizeof buttons);
    // The HID adapter also derives direction buttons from the sticks.
    buttons &= 0xffff;
    if (buttons != selected->buttons || memcmp(state + 16, selected->sticks, sizeof selected->sticks))
        FATAL("TAS input: controller state differs from the selected packet at interval %" PRIu32 "\n", current);
    polls++;
    if (buttons && !button_polls++)
        LOG("[tas] first scripted button poll at interval %" PRIu32 "\n", current);
    if (memcmp(selected->sticks, neutral.sticks, sizeof neutral.sticks) && !stick_polls++)
        LOG("[tas] first scripted stick poll at interval %" PRIu32 "\n", current);
}

void tas_input_report(void) {
    if (packets)
        LOG("[tas] input polls %" PRIu64 " buttons %" PRIu64 " sticks %" PRIu64 "\n", polls, button_polls, stick_polls);
}
