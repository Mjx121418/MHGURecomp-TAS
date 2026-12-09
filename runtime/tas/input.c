#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <wchar.h>
#include <windows.h>
#endif

#include "../rt.h"
#include "input.h"
#include "keyboard.h"

#define MOVIE_MAGIC "MHGUTAS1"
#define KEYBOARD_MOVIE_MAGIC "MHGUINP2"
enum { MOVIE_HEADER_SIZE = 16, MOVIE_COUNT_OFFSET = 8, MOVIE_PACKET_SIZE = 24 };
// Keep a single exported movie small enough to transfer as one message.
static const uint32_t max_export_intervals = (TAS_MOVIE_LIMIT - MOVIE_HEADER_SIZE) / MOVIE_PACKET_SIZE;

static const InputPacket neutral;
static InputPacket *packets;
static uint32_t current;
static const InputPacket *selected = &neutral;
static uint64_t polls, button_polls, stick_polls;
static uint64_t script_fingerprint;

uint64_t tas_input_fingerprint(void) { return script_fingerprint; }

bool tas_input_checkpoint_host(FILE *file, bool restore) {
    uint64_t counts[3] = {polls, button_polls, stick_polls};
    if (!restore) return fwrite(counts, sizeof counts, 1, file) == 1;
    if (fread(counts, sizeof counts, 1, file) != 1) return false;
    polls = counts[0];
    button_polls = counts[1];
    stick_polls = counts[2];
    return true;
}

static struct {
    char *path;
    FILE *file;
    uint32_t count;
} recording;

static struct {
    pthread_mutex_t lock;
    FILE *file;
    uint32_t count;
    bool too_large, failed;
} export = {.lock = PTHREAD_MUTEX_INITIALIZER};

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put_le32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static void write_header(uint8_t *header, uint32_t count, uint32_t event_bytes) {
    memcpy(header, event_bytes ? KEYBOARD_MOVIE_MAGIC : MOVIE_MAGIC, MOVIE_COUNT_OFFSET);
    put_le32(header + MOVIE_COUNT_OFFSET, count);
    put_le32(header + MOVIE_COUNT_OFFSET + 4, event_bytes);
}

static bool write_packet(FILE *file, const InputPacket *input) {
    uint8_t row[MOVIE_PACKET_SIZE];
    put_le32(row, (uint32_t)input->buttons);
    put_le32(row + 4, (uint32_t)(input->buttons >> 32));
    for (unsigned i = 0; i < 4; i++) put_le32(row + 8 + 4 * i, (uint32_t)input->sticks[i]);
    return fwrite(row, 1, sizeof row, file) == sizeof row;
}

static bool read_packet(const uint8_t row[MOVIE_PACKET_SIZE], InputPacket *input) {
    uint64_t buttons = le32(row) | (uint64_t)le32(row + 4) << 32;
    if (buttons > 0xffff) return false;
    input->buttons = buttons;
    for (unsigned i = 0; i < 4; i++) {
        uint32_t bits = le32(row + 8 + 4 * i);
        int64_t axis = bits <= INT32_MAX ? (int64_t)bits : (int64_t)bits - INT64_C(0x100000000);
        if (axis < -32767 || axis > 32767) return false;
        input->sticks[i] = (int32_t)axis;
    }
    return true;
}

static void apply_packet(const InputPacket *input) {
    const int32_t *s = input->sticks;
    input_set(input->buttons, s[0], s[1], s[2], s[3]);
}

static FILE *open_temporary_movie(void) {
#ifdef _WIN32
    // The Windows CRT's tmpfile uses the drive root, which may be unwritable.
    wchar_t path[MAX_PATH];
    DWORD length = GetTempPathW(MAX_PATH, path);
    if (!length || length >= MAX_PATH) return NULL;
    for (int attempt = 0; attempt < 8; attempt++) {
        unsigned random;
        if (rand_s(&random) || swprintf(path + length, MAX_PATH - length, L"mhgu-tas-%08x.tmp", random) < 0)
            return NULL;
        HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW,
                                  FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_EXISTS) continue;
            return NULL;
        }
        int descriptor = _open_osfhandle((intptr_t)file, _O_RDWR | _O_BINARY | _O_NOINHERIT);
        if (descriptor < 0) {
            CloseHandle(file);
            return NULL;
        }
        FILE *movie = _fdopen(descriptor, "w+b");
        if (!movie) _close(descriptor);
        return movie;
    }
    return NULL;
#else
    return tmpfile();
#endif
}

void tas_input_enable_export(void) {
    export.file = open_temporary_movie();
    if (!export.file) FATAL("TAS input export: could not create a temporary movie\n");
}

const char *tas_input_record_from_replay(uint32_t intervals) {
    if (!packets) return "No replay is active.";
    if (intervals >= max_export_intervals) return "The replay prefix leaves no room in the 64 MiB movie.";
    FILE *file = open_temporary_movie();
    if (!file) return "Could not create a temporary movie.";
    uint32_t count = 0;
    while (count < intervals && write_packet(file, &packets[count])) count++;
    if (count != intervals || fflush(file)) {
        fclose(file);
        return "Could not copy the replay prefix.";
    }
    pthread_mutex_lock(&export.lock);
    export.file = file;
    export.count = count;
    pthread_mutex_unlock(&export.lock);
    free(packets);
    packets = NULL;
    selected = &neutral;
    tas_keyboard_branch(intervals);
    return NULL;
}

bool tas_input_can_export(void) {
    pthread_mutex_lock(&export.lock);
    bool ready = export.file && export.count && !export.failed && !export.too_large;
    pthread_mutex_unlock(&export.lock);
    return ready;
}

const char *tas_input_copy_movie(uint8_t **data, uint32_t *size) {
    pthread_mutex_lock(&export.lock);
    const char *error = NULL;
    if (export.too_large) error = "The movie exceeds the 64 MiB export limit.";
    else if (export.failed) error = "The temporary movie could not be written.";
    else if (!export.file || !export.count) error = "Advance a frame before exporting.";
    else {
        uint32_t bytes = export.count * MOVIE_PACKET_SIZE;
        uint32_t event_bytes = tas_keyboard_size();
        uint32_t total = MOVIE_HEADER_SIZE + bytes + event_bytes;
        uint8_t *movie = total <= TAS_MOVIE_LIMIT ? malloc(total) : NULL;
        if (total > TAS_MOVIE_LIMIT) error = "The movie exceeds the 64 MiB export limit.";
        else if (!movie) error = "Could not allocate the export buffer.";
        else if (fseek(export.file, 0, SEEK_SET) ||
                 fread(movie + MOVIE_HEADER_SIZE, 1, bytes, export.file) != bytes ||
                 fseek(export.file, 0, SEEK_END)) {
            export.failed = true;
            free(movie);
            error = "Could not read the temporary movie.";
        } else {
            write_header(movie, export.count, event_bytes);
            if (event_bytes) memcpy(movie + MOVIE_HEADER_SIZE + bytes, tas_keyboard_events(), event_bytes);
            *data = movie;
            *size = total;
        }
    }
    pthread_mutex_unlock(&export.lock);
    return error;
}

// A state carries the applied prefix. After restore the same spool accepts new live input.
bool tas_input_checkpoint_history(FILE *state, uint64_t checkpoint, bool restore) {
    if (!checkpoint || checkpoint - 1 >= max_export_intervals) return false;
    uint32_t count = (uint32_t)(checkpoint - 1);
    if (!restore && packets) {
        for (uint32_t i = 0; i < count; i++) if (!write_packet(state, &packets[i])) return false;
        return tas_keyboard_checkpoint(state, count, false);
    }

    pthread_mutex_lock(&export.lock);
    bool ok = export.file && (restore || (!export.failed && !export.too_large && export.count == count));
    if (ok && !restore) ok = !fseek(export.file, 0, SEEK_SET);
    FILE *source = restore ? state : export.file;
    FILE *target = restore ? export.file : state;
    uint8_t bytes[MOVIE_PACKET_SIZE * 128];
    InputPacket applied = neutral;
    for (uint32_t left = count; ok && left;) {
        uint32_t batch = left < 128 ? left : 128;
        ok = fread(bytes, MOVIE_PACKET_SIZE, batch, source) == batch &&
             fwrite(bytes, MOVIE_PACKET_SIZE, batch, target) == batch;
        left -= batch;
        if (ok && restore && !left) ok = read_packet(bytes + (batch - 1) * MOVIE_PACKET_SIZE, &applied);
    }
    if (!restore && export.file && fseek(export.file, 0, SEEK_END)) {
        export.failed = true;
        ok = false;
    }
    if (ok && restore) {
        export.count = count;
        apply_packet(&applied);
    }
    pthread_mutex_unlock(&export.lock);
    return ok && tas_keyboard_checkpoint(state, count, restore);
}

uint32_t tas_input_load(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) FATAL("TAS input: could not open %s\n", path);
    uint8_t header[MOVIE_HEADER_SIZE], row[MOVIE_PACKET_SIZE];
    if (fread(header, 1, sizeof header, file) != sizeof header)
        FATAL("TAS input: incomplete header in %s\n", path);
    bool keyboard = !memcmp(header, KEYBOARD_MOVIE_MAGIC, MOVIE_COUNT_OFFSET);
    uint32_t event_bytes = le32(header + MOVIE_COUNT_OFFSET + 4);
    if (keyboard ? event_bytes < TAS_KEYBOARD_EVENT_HEADER
                 : (event_bytes || memcmp(header, MOVIE_MAGIC, MOVIE_COUNT_OFFSET)))
        FATAL("TAS input: invalid header in %s\n", path);
    uint32_t count = le32(header + MOVIE_COUNT_OFFSET);
    if (!count || fseek(file, 0, SEEK_END)) FATAL("TAS input: invalid interval count in %s\n", path);
    long size = ftell(file);
    if (size < 0 || (keyboard && (uint64_t)size > TAS_MOVIE_LIMIT) ||
        (uint64_t)size != sizeof header + (uint64_t)count * sizeof row + event_bytes ||
        fseek(file, sizeof header, SEEK_SET))
        FATAL("TAS input: file size does not match interval count in %s\n", path);
    packets = calloc(count, sizeof *packets);
    if (!packets) FATAL("TAS input: could not allocate %" PRIu32 " packets\n", count);
    script_fingerprint = UINT64_C(14695981039346656037);
    for (uint32_t i = 0; i < count; i++) {
        if (fread(row, 1, sizeof row, file) != sizeof row)
            FATAL("TAS input: could not read interval %" PRIu32 "\n", i);
        for (unsigned j = 0; j < sizeof row; j++)
            script_fingerprint = (script_fingerprint ^ row[j]) * UINT64_C(1099511628211);
        if (!read_packet(row, &packets[i])) FATAL("TAS input: invalid packet at interval %" PRIu32 "\n", i);
    }
    if (!tas_keyboard_read(file, event_bytes, count))
        FATAL("TAS input: invalid keyboard events in %s\n", path);
    const uint8_t *events = tas_keyboard_events();
    for (uint32_t i = 0; i < event_bytes; i++)
        script_fingerprint = (script_fingerprint ^ events[i]) * UINT64_C(1099511628211);
    if (fgetc(file) != EOF || ferror(file) || fclose(file)) FATAL("TAS input: could not finish reading %s\n", path);
    LOG("[tas] input script intervals %" PRIu32 "\n", count);
    return count;
}

void tas_input_select(uint32_t interval) {
    current = interval;
    selected = &packets[interval];
    apply_packet(selected);
    tas_keyboard_begin_replay(interval);
}

void tas_input_begin_recording(const char *path) {
    if (!*path) FATAL("TAS input recording: output path is empty\n");
    if (recording.path) FATAL("TAS input recording: already active\n");
    recording.path = strdup(path);
    if (!recording.path) FATAL("TAS input recording: could not copy output path\n");
}

void tas_input_latch_live(const InputPacket *input) {
    apply_packet(input);
    if (!recording.path && !export.file) return;

    if (export.file) {
        pthread_mutex_lock(&export.lock);
        if (export.count == max_export_intervals) export.too_large = true;
        else if (!export.failed) {
            if (write_packet(export.file, input)) export.count++;
            else export.failed = true;
        }
        pthread_mutex_unlock(&export.lock);
    }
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
    if (!write_packet(recording.file, input))
        FATAL("TAS input recording: could not write interval %" PRIu32 " to %s\n", recording.count, recording.path);
    recording.count++;
}

void tas_input_finish_recording(void) {
    pthread_mutex_lock(&export.lock);
    if (export.file) fclose(export.file);
    export.file = NULL;
    pthread_mutex_unlock(&export.lock);
    if (!recording.path) return;

    if (recording.file) {
        uint32_t event_bytes = tas_keyboard_size();
        uint8_t header[MOVIE_HEADER_SIZE];
        write_header(header, recording.count, event_bytes);
        if (event_bytes && (MOVIE_HEADER_SIZE + (uint64_t)recording.count * MOVIE_PACKET_SIZE + event_bytes > TAS_MOVIE_LIMIT ||
                            fwrite(tas_keyboard_events(), 1, event_bytes, recording.file) != event_bytes))
            FATAL("TAS input recording: could not write keyboard events to %s\n", recording.path);
        if (fseek(recording.file, 0, SEEK_SET) ||
            fwrite(header, 1, sizeof header, recording.file) != sizeof header || fclose(recording.file))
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
