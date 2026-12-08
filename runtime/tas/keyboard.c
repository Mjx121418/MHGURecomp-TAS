#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "../rt.h"
#include "control.h"
#include "keyboard.h"

// The controller selects an interval with all guest threads parked. Only the guest
// holding the execution token consumes input and grows the recording.
static uint8_t *events;
static uint32_t length, capacity, cursor, poll_number;
static uint64_t interval;
static bool started, replaying;

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void write_u32(uint8_t *p, uint32_t n) {
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(n >> (8 * i));
}

static uint32_t event_size(const uint8_t *event) {
    return TAS_KEYBOARD_EVENT_HEADER + read_u32(event + 12);
}

static uint32_t prefix_size(uint32_t intervals) {
    uint32_t pos = 0;
    while (pos < length && read_u32(events + pos) < intervals) pos += event_size(events + pos);
    return pos;
}

uint32_t tas_keyboard_size(void) { return length; }
const uint8_t *tas_keyboard_events(void) { return events; }

bool tas_keyboard_read(FILE *file, uint32_t size, uint32_t intervals) {
    if (size > TAS_MOVIE_LIMIT) return false;
    uint8_t *data = size ? malloc(size) : NULL;
    bool ok = !size || (data && fread(data, 1, size, file) == size);
    uint32_t last_interval = 0, last_poll = 0;
    uint32_t pos = 0;
    while (ok && pos < size) {
        if (size - pos < TAS_KEYBOARD_EVENT_HEADER) { ok = false; break; }
        const uint8_t *record = data + pos;
        uint32_t at = read_u32(record), poll = read_u32(record + 4);
        uint32_t event = read_u32(record + 8), bytes = read_u32(record + 12);
        if (at >= intervals || !poll || at < last_interval || (at == last_interval && poll <= last_poll) ||
            event < TI_CHANGED || event > TI_CANCEL || (event == TI_CANCEL && bytes) ||
            bytes >= TEXTINPUT_CAPACITY || bytes > size - pos - TAS_KEYBOARD_EVENT_HEADER) {
            ok = false;
            break;
        }
        char text[TEXTINPUT_CAPACITY];
        memcpy(text, record + TAS_KEYBOARD_EVENT_HEADER, bytes);
        text[bytes] = 0;
        ok = !memchr(text, 0, bytes) && textinput_valid_text(text, 0);
        last_interval = at;
        last_poll = poll;
        pos += TAS_KEYBOARD_EVENT_HEADER + bytes;
    }
    if (!ok) { free(data); return false; }
    free(events);
    events = data;
    length = capacity = size;
    cursor = 0;
    return true;
}

void tas_keyboard_branch(uint32_t intervals) {
    length = prefix_size(intervals);
    cursor = 0;
}

bool tas_keyboard_checkpoint(FILE *file, uint32_t intervals, bool restore) {
    uint8_t size[4];
    if (restore)
        return fread(size, 1, sizeof size, file) == sizeof size && tas_keyboard_read(file, read_u32(size), intervals);
    uint32_t bytes = prefix_size(intervals);
    write_u32(size, bytes);
    return fwrite(size, 1, sizeof size, file) == sizeof size &&
           (!bytes || fwrite(events, 1, bytes, file) == bytes);
}

static void begin_interval(uint64_t index, bool scripted) {
    interval = index;
    poll_number = 0;
    replaying = scripted;
    started = true;
}

void tas_keyboard_begin_live(uint64_t index) {
    begin_interval(index, false);
}

void tas_keyboard_begin_replay(uint32_t index) {
    // An automatic replay can start at a restored checkpoint.
    if (!started && index) cursor = prefix_size(index);
    begin_interval(index, true);
}

void tas_keyboard_end_interval(void) {
    if (started && replaying && cursor < length && read_u32(events + cursor) == interval)
        FATAL("TAS keyboard: expected a prompt poll at interval %" PRIu64 "\n", interval);
}

static void record_event(int event, const char *text) {
    uint32_t bytes = event == TI_CANCEL ? 0 : (uint32_t)strlen(text);
    uint32_t size = TAS_KEYBOARD_EVENT_HEADER + bytes;
    if (interval > UINT32_MAX || length > TAS_MOVIE_LIMIT - size)
        FATAL("TAS keyboard: recording exceeds the movie format\n");
    if (length + size > capacity) {
        uint32_t next = capacity ? 2 * capacity : 4096;
        if (next > TAS_MOVIE_LIMIT) next = TAS_MOVIE_LIMIT;
        if (next < length + size) next = length + size;
        uint8_t *larger = realloc(events, next);
        if (!larger) FATAL("TAS keyboard: could not grow the recording\n");
        events = larger;
        capacity = next;
    }
    uint8_t *record = events + length;
    write_u32(record, (uint32_t)interval);
    write_u32(record + 4, poll_number);
    write_u32(record + 8, (uint32_t)event);
    write_u32(record + 12, bytes);
    memcpy(record + TAS_KEYBOARD_EVENT_HEADER, text, bytes);
    length += size;
}

int tas_keyboard_poll(char *text, size_t size, int *chars) {
    if (started) {
        poll_number++;
        if (replaying && cursor < length && read_u32(events + cursor) == interval &&
            read_u32(events + cursor + 4) == poll_number) {
            const uint8_t *record = events + cursor;
            uint32_t bytes = read_u32(record + 12);
            char next[TEXTINPUT_CAPACITY];
            memcpy(next, record + TAS_KEYBOARD_EVENT_HEADER, bytes);
            next[bytes] = 0;
            if (!textinput_replace(0, (int)read_u32(record + 8), next))
                FATAL("TAS keyboard: input does not match the prompt at interval %" PRIu64 "\n", interval);
            cursor += event_size(record);
        } else if (!replaying) {
            TasKeyboardInput input;
            if (tas_control_take_keyboard(&input)) textinput_replace(input.prompt, input.event, input.text);
        }
    }
    int event = textinput_poll(text, size, chars);
    if (started && !replaying && event != TI_NONE) record_event(event, text);
    return event;
}

void tas_keyboard_write_inspection(FILE *out) {
    TextinputPrompt prompt;
    if (!textinput_snapshot(&prompt)) return;
    fprintf(out, ",\"keyboard\":{\"id\":%" PRIu32 ",\"max_chars\":%d,\"text\":\"", prompt.id, prompt.max_chars);
    for (const unsigned char *p = (const unsigned char *)prompt.text; *p; p++) {
        if (*p == '"' || *p == '\\') fputc('\\', out);
        if (*p < 0x20) fprintf(out, "\\u%04x", (unsigned)*p);
        else fputc(*p, out);
    }
    fputs("\"}", out);
}
