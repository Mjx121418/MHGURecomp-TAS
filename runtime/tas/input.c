#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "../rt.h"
#include "input.h"

#define MOVIE_MAGIC "MHGUTAS1"
enum { MOVIE_HEADER_SIZE = 16, MOVIE_COUNT_OFFSET = 8, MOVIE_PACKET_SIZE = 24 };

static const InputPacket neutral;
static InputPacket *packets;
static uint32_t current;
static const InputPacket *selected = &neutral;
static uint64_t polls, button_polls, stick_polls;

static struct {
    char *path;
    FILE *file;
    uint32_t count;
} recording;

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put_le32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

uint32_t tas_input_load(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) FATAL("TAS input: could not open %s\n", path);
    uint8_t header[MOVIE_HEADER_SIZE], row[MOVIE_PACKET_SIZE];
    if (fread(header, 1, sizeof header, file) != sizeof header ||
        memcmp(header, MOVIE_MAGIC, MOVIE_COUNT_OFFSET) || le32(header + MOVIE_COUNT_OFFSET + 4))
        FATAL("TAS input: invalid MHGUTAS1 header in %s\n", path);
    uint32_t count = le32(header + MOVIE_COUNT_OFFSET);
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

static void apply_packet(const InputPacket *input) {
    const int32_t *s = input->sticks;
    input_set(input->buttons, s[0], s[1], s[2], s[3]);
}

void tas_input_select(uint32_t interval) {
    current = interval;
    selected = &packets[interval];
    apply_packet(selected);
}

void tas_input_begin_recording(const char *path) {
    if (!*path) FATAL("TAS input recording: output path is empty\n");
    if (recording.path) FATAL("TAS input recording: already active\n");
    recording.path = strdup(path);
    if (!recording.path) FATAL("TAS input recording: could not copy output path\n");
}

void tas_input_latch_live(const InputPacket *input) {
    apply_packet(input);
    if (!recording.path) return;

    if (!recording.file) {
        // A session that closes at the first pause has no intervals to save.
        recording.file = fopen(recording.path, "wbx");
        if (!recording.file) FATAL("TAS input recording: could not create %s\n", recording.path);
        const uint8_t header[MOVIE_HEADER_SIZE] = MOVIE_MAGIC;
        if (fwrite(header, 1, sizeof header, recording.file) != sizeof header)
            FATAL("TAS input recording: could not write header to %s\n", recording.path);
    }
    if (recording.count == UINT32_MAX) FATAL("TAS input recording: interval count exceeds the movie format\n");
    uint8_t row[MOVIE_PACKET_SIZE];
    put_le32(row, (uint32_t)input->buttons);
    put_le32(row + 4, (uint32_t)(input->buttons >> 32));
    for (unsigned i = 0; i < 4; i++) put_le32(row + 8 + 4 * i, (uint32_t)input->sticks[i]);
    if (fwrite(row, 1, sizeof row, recording.file) != sizeof row)
        FATAL("TAS input recording: could not write interval %" PRIu32 " to %s\n", recording.count, recording.path);
    recording.count++;
}

void tas_input_finish_recording(void) {
    if (!recording.path) return;

    if (recording.file) {
        uint8_t count[4];
        put_le32(count, recording.count);
        if (fseek(recording.file, MOVIE_COUNT_OFFSET, SEEK_SET) ||
            fwrite(count, 1, sizeof count, recording.file) != sizeof count || fclose(recording.file))
            FATAL("TAS input recording: could not finish %s\n", recording.path);
        LOG("[tas] recorded %" PRIu32 " input intervals to %s\n", recording.count, recording.path);
    } else {
        LOG("[tas] no input intervals recorded\n");
    }
    free(recording.path);
    recording.path = NULL;
    recording.file = NULL;
    recording.count = 0;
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
