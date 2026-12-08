#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "../rt.h"
#include "boot.h"
#include "remote.h"

#ifndef _WIN32
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include "control.h"
#include "input.h"
#include "trace.h"

// See docs/TAS-FRONTEND-PROTOCOL.md. One socket worker owns all transport I/O.
enum { CMD_STATE = 1, CMD_FRAME, CMD_PAUSE, CMD_RESUME, CMD_STEP, CMD_INPUT, CMD_EXPORT, CMD_STOP };
enum { CMD_NATIVE_SAVE = 9, CMD_RECORD_FROM_HERE = 13, CMD_KEYBOARD = 16 };
enum { REPLY_OK = 0x80, REPLY_ERROR, REPLY_STATE, REPLY_FRAME, REPLY_MOVIE };
enum { FRAME_HEADER = 17, FRAME_WIDTH = 960, FRAME_MAX_BYTES = 32 << 20, CHECKPOINT_MAX_BYTES = 32768 };
enum { STATE_PATH_BYTES = 4096 };
enum { KEYBOARD_HEADER_BYTES = 5, KEYBOARD_MAX_BYTES = KEYBOARD_HEADER_BYTES + TEXTINPUT_CAPACITY - 1 };
static const char wire_magic[] = "MHGUTAS1-UI";

static bool enabled;
static char token[32];
static pthread_mutex_t snapshots = PTHREAD_MUTEX_INITIALIZER;
static char checkpoint_json[CHECKPOINT_MAX_BYTES] = "null";
static struct {
    uint8_t *bytes;
    uint32_t size;
    uint64_t number;
} frame;

bool tas_remote_enabled(void) { return enabled; }

void tas_remote_checkpoint(uint64_t index, uint64_t tick) {
    if (!enabled) return;
    char *json = NULL;
    size_t size = 0;
    FILE *out = open_memstream(&json, &size);
    if (!out) return;
    tas_write_inspection(out, index, tick);
    if (!fclose(out) && size < sizeof checkpoint_json) {
        pthread_mutex_lock(&snapshots);
        memcpy(checkpoint_json, json, size + 1);
        pthread_mutex_unlock(&snapshots);
    }
    free(json);
}

static uint32_t get_u32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t get_u64(const uint8_t *p) {
    return (uint64_t)get_u32(p) << 32 | get_u32(p + 4);
}

static void put_u32(uint8_t *p, uint32_t x) {
    p[0] = (uint8_t)(x >> 24);
    p[1] = (uint8_t)(x >> 16);
    p[2] = (uint8_t)(x >> 8);
    p[3] = (uint8_t)x;
}

static void put_u64(uint8_t *p, uint64_t x) {
    put_u32(p, (uint32_t)(x >> 32));
    put_u32(p + 4, (uint32_t)x);
}

bool tas_remote_checkpoint_preview(FILE *file, bool restore) {
    pthread_mutex_lock(&snapshots);
    bool ok;
    if (restore) {
        uint32_t size;
        ok = fread(&size, sizeof size, 1, file) == 1 &&
             (!size || (size >= FRAME_HEADER && size <= FRAME_MAX_BYTES + FRAME_HEADER));
        if (ok && size) {
            uint8_t *bytes = malloc(size);
            ok = bytes && fread(bytes, 1, size, file) == size;
            if (ok) {
                free(frame.bytes);
                frame.bytes = bytes;
                frame.size = size;
                frame.number = get_u64(bytes);
            } else free(bytes);
        }
    } else {
        ok = fwrite(&frame.size, sizeof frame.size, 1, file) == 1 &&
             (!frame.size || fwrite(frame.bytes, 1, frame.size, file) == frame.size);
    }
    pthread_mutex_unlock(&snapshots);
    return ok;
}

bool tas_remote_frame_due(void) {
    if (!enabled) return false;
    static uint64_t next_capture;
    const uint64_t interval = UINT64_C(1000000000) / 30;
    const uint64_t tolerance = UINT64_C(2000000);
    uint64_t now = plat_now_ns();
    if (now + tolerance < next_capture)
        return !strcmp(tas_control_status().mode, "stepping");

    // Keep the capture cadence through small variations in presentation time.
    if (!next_capture || now >= next_capture + interval) next_capture = now;
    next_capture += interval;
    return true;
}

bool tas_remote_wait_for_shader_build(void) {
    return tas_boot_frontend_state() || tas_boot_replaying();
}

void tas_remote_publish_frame(uint64_t number, uint32_t width, uint32_t height,
                              bool bgra, bool flip_y, const void *pixels) {
    if (!enabled || !width || !height || (uint64_t)width * height > FRAME_MAX_BYTES / 4) return;
    uint32_t out_width = width < FRAME_WIDTH ? width : FRAME_WIDTH;
    uint32_t out_height = height * out_width / width;
    if (!out_height) out_height = 1;
    uint32_t row_bytes = out_width * 4, size = FRAME_HEADER + row_bytes * out_height;
    uint8_t *bytes = malloc(size);
    if (!bytes) return;
    put_u64(bytes, number);
    put_u32(bytes + 8, out_width);
    put_u32(bytes + 12, out_height);
    bytes[16] = bgra;
    const uint8_t *src = pixels;
    uint32_t columns[FRAME_WIDTH];
    for (uint32_t x = 0; x < out_width; x++) columns[x] = (uint64_t)x * width / out_width;
    for (uint32_t y = 0; y < out_height; y++) {
        uint32_t line = (uint64_t)y * height / out_height;
        const uint8_t *from = src + (flip_y ? height - 1 - line : line) * width * 4;
        uint8_t *to = bytes + FRAME_HEADER + y * row_bytes;
        if (out_width == width) memcpy(to, from, row_bytes);
        else for (uint32_t x = 0; x < out_width; x++) memcpy(to + x * 4, from + columns[x] * 4, 4);
    }
    pthread_mutex_lock(&snapshots);
    free(frame.bytes);
    frame.bytes = bytes;
    frame.size = size;
    frame.number = number;
    pthread_mutex_unlock(&snapshots);
}

static bool read_exact(int socket_fd, uint8_t *bytes, size_t size) {
    while (size) {
        ssize_t n = recv(socket_fd, bytes, size, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        bytes += n;
        size -= (size_t)n;
    }
    return true;
}

static bool send_exact(int socket_fd, const void *data, size_t size) {
    const uint8_t *bytes = data;
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    while (size) {
        ssize_t n = send(socket_fd, bytes, size, flags);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        bytes += n;
        size -= (size_t)n;
    }
    return true;
}

static bool reply(int socket_fd, uint8_t kind, const void *data, uint32_t size) {
    uint8_t header[5] = {kind};
    put_u32(header + 1, size);
    return send_exact(socket_fd, header, sizeof header) && send_exact(socket_fd, data, size);
}

static bool fail(int socket_fd, const char *message) {
    return reply(socket_fd, REPLY_ERROR, message, (uint32_t)strlen(message));
}

static bool send_state(int socket_fd) {
    TasControlStatus state = tas_control_status();
    char inspection[CHECKPOINT_MAX_BYTES], body[CHECKPOINT_MAX_BYTES + 512], keyboard[72] = "";
    if (state.keyboard_action != TI_NONE)
        snprintf(keyboard, sizeof keyboard, ",\"queuedKeyboard\":{\"prompt\":%" PRIu32 ",\"action\":%d}",
                 state.keyboard_prompt, state.keyboard_action);
    pthread_mutex_lock(&snapshots);
    memcpy(inspection, checkpoint_json, strlen(checkpoint_json) + 1);
    pthread_mutex_unlock(&snapshots);
    int n = snprintf(body, sizeof body,
                     "{\"mode\":\"%s\",\"checkpoint\":%" PRIu64 ",\"limit\":%" PRIu64
                     ",\"pending\":%s,\"live\":%s,\"canExport\":%s,"
                     "\"buttons\":%" PRIu64 ",\"sticks\":[%d,%d,%d,%d],\"inspection\":%s%s%s%s}",
                     state.mode, state.checkpoint, state.limit == UINT64_MAX ? 0 : state.limit,
                     state.pending ? "true" : "false", state.live ? "true" : "false",
                     tas_input_can_export() ? "true" : "false", state.input.buttons,
                     state.input.sticks[0], state.input.sticks[1], state.input.sticks[2], state.input.sticks[3], inspection,
                     tas_boot_frontend_state() ? ",\"supportsSavestates\":true" : "",
                     !state.live ? ",\"supportsReplayRecording\":true" : "", keyboard);
    if (n < 0 || (size_t)n >= sizeof body) return fail(socket_fd, "Could not serialize the checkpoint.");
    return reply(socket_fd, REPLY_STATE, body, (uint32_t)n);
}

static bool send_frame(int socket_fd, uint64_t last) {
    pthread_mutex_lock(&snapshots);
    uint32_t size = frame.number > last ? frame.size : 0;
    uint8_t *copy = size ? malloc(size) : NULL;
    if (copy) memcpy(copy, frame.bytes, size);
    pthread_mutex_unlock(&snapshots);

    if (size && !copy) return fail(socket_fd, "Could not allocate the preview buffer.");
    bool ok = reply(socket_fd, size ? REPLY_FRAME : REPLY_OK, copy, size);
    free(copy);
    return ok;
}

static bool send_movie(int socket_fd) {
    TasControlStatus state = tas_control_status();
    if (!state.live || strcmp(state.mode, "paused") || state.pending)
        return fail(socket_fd, "Pause a live session before exporting.");
    uint8_t *data;
    uint32_t size;
    const char *error = tas_input_copy_movie(&data, &size);
    if (error) return fail(socket_fd, error);
    bool ok = reply(socket_fd, REPLY_MOVIE, data, size);
    free(data);
    return ok;
}

static bool set_input(int socket_fd, const uint8_t *data) {
    if (!tas_control_status().live) return fail(socket_fd, "This session is playing recorded input.");
    InputPacket input = {.buttons = (uint16_t)data[0] << 8 | data[1]};
    for (unsigned i = 0; i < 4; i++) {
        uint16_t wire = (uint16_t)data[2 + 2 * i] << 8 | data[3 + 2 * i];
        int32_t axis = wire <= INT16_MAX ? (int32_t)wire : (int32_t)wire - 65536;
        if (axis < -32767) return fail(socket_fd, "Invalid stick value.");
        input.sticks[i] = axis;
    }
    tas_control_set_input(input);
    return reply(socket_fd, REPLY_OK, NULL, 0);
}

static bool set_keyboard(int socket_fd, const uint8_t *data, uint32_t size) {
    if (size < KEYBOARD_HEADER_BYTES || size > KEYBOARD_MAX_BYTES || !get_u32(data) ||
        memchr(data + KEYBOARD_HEADER_BYTES, 0, size - KEYBOARD_HEADER_BYTES))
        return fail(socket_fd, "Invalid software keyboard input.");
    TasKeyboardInput input = {.prompt = get_u32(data), .event = data[4]};
    memcpy(input.text, data + KEYBOARD_HEADER_BYTES, size - KEYBOARD_HEADER_BYTES);
    const char *error = tas_control_set_keyboard(&input);
    return error ? fail(socket_fd, error) : reply(socket_fd, REPLY_OK, NULL, 0);
}

static bool command(int socket_fd, uint8_t kind, uint32_t size, const uint8_t *data) {
    if (kind == CMD_KEYBOARD) return set_keyboard(socket_fd, data, size);
    if (kind == CMD_NATIVE_SAVE) {
        if (!tas_boot_frontend_state())
            return fail(socket_fd, "This session has no native savestate backend.");
        if (!size || size > STATE_PATH_BYTES || memchr(data, 0, size))
            return fail(socket_fd, "Invalid native savestate path.");
        char path[STATE_PATH_BYTES + 1];
        memcpy(path, data, size);
        path[size] = '\0';
        const char *error = tas_control_save_state(path);
        return error ? fail(socket_fd, error) : reply(socket_fd, REPLY_OK, NULL, 0);
    }
    static const uint8_t lengths[] = {
        [CMD_STATE] = 0, [CMD_FRAME] = 8, [CMD_PAUSE] = 0, [CMD_RESUME] = 0,
        [CMD_STEP] = 4, [CMD_INPUT] = 10, [CMD_EXPORT] = 0, [CMD_STOP] = 0,
        [CMD_RECORD_FROM_HERE] = 0
    };
    if (!kind || (kind > CMD_STOP && kind != CMD_RECORD_FROM_HERE) ||
        size != lengths[kind])
        return fail(socket_fd, "Invalid command or payload length.");
    switch (kind) {
    case CMD_STATE: return send_state(socket_fd);
    case CMD_FRAME: return send_frame(socket_fd, get_u64(data));
    case CMD_INPUT: return set_input(socket_fd, data);
    case CMD_EXPORT: return send_movie(socket_fd);
    case CMD_RECORD_FROM_HERE: {
        const char *error = tas_control_record_from_here();
        return error ? fail(socket_fd, error) : send_state(socket_fd);
    }
    case CMD_STOP:
        // Acknowledge before the game is allowed to exit.
        reply(socket_fd, REPLY_OK, NULL, 0);
        return false;
    default: break;
    }

    TasControlStatus state = tas_control_status();
    uint32_t frames = kind == CMD_STEP ? get_u32(data) : 0;
    if ((kind == CMD_RESUME || kind == CMD_STEP) && state.checkpoint >= state.limit)
        return fail(socket_fd, "The session reached its last checkpoint.");
    if (kind == CMD_STEP && (!frames || frames > state.limit - state.checkpoint))
        return fail(socket_fd, "Step count exceeds the remaining checkpoints or is zero.");
    TasControlCommand action = kind == CMD_PAUSE ? TAS_CONTROL_PAUSE :
                               kind == CMD_RESUME ? TAS_CONTROL_RESUME : TAS_CONTROL_STEP;
    if (!tas_control_request(action, frames))
        return fail(socket_fd, "The session is busy or the command is unavailable in its current state.");
    return reply(socket_fd, REPLY_OK, NULL, 0);
}

static bool serve_request(int socket_fd) {
    uint8_t header[5], data[STATE_PATH_BYTES];
    if (!read_exact(socket_fd, header, sizeof header)) return false;
    uint32_t size = get_u32(header + 1);
    uint32_t max = header[0] == CMD_NATIVE_SAVE ? STATE_PATH_BYTES :
                   header[0] == CMD_KEYBOARD ? KEYBOARD_MAX_BYTES : 10;
    return size <= max && read_exact(socket_fd, data, size) && command(socket_fd, header[0], size, data);
}

static void *serve(void *arg) {
    int socket_fd = (int)(intptr_t)arg;
    if (send_exact(socket_fd, wire_magic, sizeof wire_magic - 1) && send_exact(socket_fd, token, sizeof token))
        while (serve_request(socket_fd)) {}
    close(socket_fd);
    tas_control_request(TAS_CONTROL_STOP, 0);
    return NULL;
}

static int connect_frontend(const char *env_port) {
    const char *key = getenv("MHGU_TAS_FRONTEND_TOKEN"), *host = getenv("MHGU_TAS_FRONTEND_HOST");
    if (!key || strlen(key) != sizeof token) FATAL("TAS frontend requires a 32-byte session token\n");
    char *end;
    long port = strtol(env_port, &end, 10);
    if (end == env_port || *end || port <= 0 || port > UINT16_MAX) FATAL("Invalid TAS frontend port\n");
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, host ? host : "127.0.0.1", &address.sin_addr) != 1)
        FATAL("TAS frontend host must be an IPv4 address\n");
    int socket_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_fd < 0 || connect(socket_fd, (struct sockaddr *)&address, sizeof address))
        FATAL("Could not connect to the TAS frontend: %s\n", strerror(errno));
    int one = 1;
    setsockopt(socket_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(socket_fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    memcpy(token, key, sizeof token);
    return socket_fd;
}

void tas_remote_start(void) {
    const char *env_port = getenv("MHGU_TAS_FRONTEND_PORT");
    if (!env_port) return;
    if (!tas_control_enabled()) FATAL("TAS frontend requires an interactive session\n");
    if (tas_boot_live_input()) tas_input_enable_export();
    int socket_fd = connect_frontend(env_port);
    enabled = true;
    pthread_t worker;
    int error = pthread_create(&worker, NULL, serve, (void *)(intptr_t)socket_fd);
    if (error) FATAL("Could not start TAS frontend transport (%d)\n", error);
    pthread_detach(worker);
}
#else
void tas_remote_start(void) {
    if (getenv("MHGU_TAS_FRONTEND_PORT")) FATAL("The TAS frontend transport requires macOS or Linux\n");
}
bool tas_remote_enabled(void) { return false; }
void tas_remote_checkpoint(uint64_t index, uint64_t tick) { (void)index; (void)tick; }
bool tas_remote_checkpoint_preview(FILE *file, bool restore) { (void)file; (void)restore; return false; }
bool tas_remote_frame_due(void) { return false; }
bool tas_remote_wait_for_shader_build(void) { return tas_boot_replaying(); }
void tas_remote_publish_frame(uint64_t number, uint32_t width, uint32_t height,
                              bool bgra, bool flip_y, const void *pixels) {
    (void)number; (void)width; (void)height; (void)bgra; (void)flip_y; (void)pixels;
}
#endif
