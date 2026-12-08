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
#ifdef __linux__
#include <linux/vm_sockets.h>
#include <sys/stat.h>
#endif

#include "../nvn/nvn.h"
#include "../ipc.h"
#include "control.h"
#include "input.h"
#include "trace.h"

// See docs/TAS-FRONTEND-PROTOCOL.md. One socket worker owns all transport I/O.
enum { CMD_STATE = 1, CMD_FRAME, CMD_PAUSE, CMD_RESUME, CMD_STEP, CMD_INPUT, CMD_EXPORT, CMD_STOP };
enum { CMD_NATIVE_SAVE = 9, CMD_SNAPSHOT_READY = 11, CMD_STARTING_SAVE = 12, CMD_RECORD_FROM_HERE = 13,
       CMD_STARTING_EPOCH = 14, CMD_MOVIE_START = 15, CMD_KEYBOARD = 16, VM_PORT = 4053 };
enum { REPLY_OK = 0x80, REPLY_ERROR, REPLY_STATE, REPLY_FRAME, REPLY_MOVIE, REPLY_MOVIE_START };
enum { FRAME_HEADER = 17, FRAME_WIDTH = 960, FRAME_MAX_BYTES = 32 << 20, CHECKPOINT_MAX_BYTES = 32768 };
enum { VM_WRITE_CHUNK = 16 << 10, STATE_PATH_BYTES = 4096 };
enum { KEYBOARD_HEADER_BYTES = 5, KEYBOARD_MAX_BYTES = KEYBOARD_HEADER_BYTES + TEXTINPUT_CAPACITY - 1 };
static const char wire_magic[] = "MHGUTAS1-UI";

static bool enabled, vm_transport;
static uint8_t *vm_movie_start;
static uint32_t vm_movie_start_size;
static char token[32];
static pthread_mutex_t snapshots = PTHREAD_MUTEX_INITIALIZER;
static char checkpoint_json[CHECKPOINT_MAX_BYTES] = "null";
static struct {
    uint8_t *bytes;
    uint32_t size;
    uint64_t number;
} frame;

bool tas_remote_enabled(void) { return enabled; }
bool tas_remote_is_vm(void) { return vm_transport; }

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

bool tas_remote_wait_for_frame(void) {
    return vm_transport && !strcmp(tas_control_status().mode, "stepping");
}

bool tas_remote_wait_for_shader_build(void) {
    if (!vm_transport) return tas_boot_frontend_state() || tas_boot_replaying();
    const char *mode = tas_control_status().mode;
    return !strcmp(mode, "running") || !strcmp(mode, "stepping");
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
        // Keep large preview replies within the virtio socket transport's packet buffers.
        size_t chunk = vm_transport && size > VM_WRITE_CHUNK ? VM_WRITE_CHUNK : size;
        ssize_t n = send(socket_fd, bytes, chunk, flags);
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
                     vm_transport || tas_boot_frontend_state() ? ",\"supportsSavestates\":true" : "",
                     !vm_transport && !state.live ? ",\"supportsReplayRecording\":true" : "", keyboard);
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
    if (kind == CMD_MOVIE_START && !size) {
        if (!vm_transport) return reply(socket_fd, REPLY_OK, NULL, 0);
        if (!vm_movie_start) return fail(socket_fd, "Could not capture the VM's starting save.");
        return reply(socket_fd, REPLY_MOVIE_START, vm_movie_start, vm_movie_start_size);
    }
    if (kind == CMD_NATIVE_SAVE) {
        if (vm_transport || !tas_boot_frontend_state())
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
        [CMD_SNAPSHOT_READY] = 0, [CMD_RECORD_FROM_HERE] = 0
    };
    if (!kind || (kind > CMD_STOP && kind != CMD_SNAPSHOT_READY && kind != CMD_RECORD_FROM_HERE) ||
        size != lengths[kind])
        return fail(socket_fd, "Invalid command or payload length.");
    switch (kind) {
    case CMD_STATE: return send_state(socket_fd);
    case CMD_FRAME: return send_frame(socket_fd, get_u64(data));
    case CMD_INPUT: return set_input(socket_fd, data);
    case CMD_EXPORT: return send_movie(socket_fd);
    case CMD_RECORD_FROM_HERE: {
        if (vm_transport) return fail(socket_fd, "Recording from a replay requires a native session.");
        const char *error = tas_control_record_from_here();
        return error ? fail(socket_fd, error) : send_state(socket_fd);
    }
    case CMD_SNAPSHOT_READY: {
        if (!vm_transport) return fail(socket_fd, "The runtime has no VM snapshot backend.");
        TasControlStatus state = tas_control_status();
        if (strcmp(state.mode, "paused") || state.pending)
            return fail(socket_fd, "Pause the game at a checkpoint before saving or loading.");
        if (!renderer_sync()) return fail(socket_fd, "The renderer did not finish submitted work. Try again before saving.");
        return send_state(socket_fd);
    }
    case CMD_STOP:
        // Acknowledge before the game is allowed to exit.
        reply(socket_fd, REPLY_OK, NULL, 0);
        if (vm_transport) tas_control_request(TAS_CONTROL_STOP, 0);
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

#ifdef __linux__
static int accept_vm_host(int listener) {
    for (;;) {
        struct sockaddr_vm address = {0};
        socklen_t length = sizeof address;
        int peer = accept(listener, (struct sockaddr *)&address, &length);
        if (peer < 0) {
            if (errno == EINTR) continue;
            FATAL("TAS guest listen: %s\n", strerror(errno));
        }
        if (address.svm_cid == VMADDR_CID_HOST) return peer;
        close(peer);
    }
}

static bool receive_save_file(int peer, const char *path, uint32_t size) {
    if (!size) return true;
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    uint8_t buffer[VM_WRITE_CHUNK];
    while (size) {
        size_t chunk = size < sizeof buffer ? size : sizeof buffer;
        if (!read_exact(peer, buffer, chunk) || fwrite(buffer, 1, chunk, file) != chunk) break;
        size -= (uint32_t)chunk;
    }
    return fclose(file) == 0 && !size;
}

enum { SAVE_FILE_LIMIT = 16 << 20 };

static bool receive_starting_save(int peer, uint32_t size) {
    uint8_t header[4];
    if (size < sizeof header || size > sizeof header + 2 * SAVE_FILE_LIMIT ||
        !read_exact(peer, header, sizeof header)) {
        fail(peer, "Invalid starting save payload.");
        return false;
    }
    size -= sizeof header;
    uint32_t system_size = get_u32(header);
    if (!system_size || system_size > size || system_size > SAVE_FILE_LIMIT ||
        size - system_size > SAVE_FILE_LIMIT) {
        fail(peer, "Invalid starting save file sizes.");
        return false;
    }

    char root[] = "/run/mhgu-import-XXXXXX";
    if (!mkdtemp(root)) {
        fail(peer, "Could not create a directory for the starting save.");
        return false;
    }
    char slot[sizeof root + sizeof "/save_0"];
    char system[sizeof slot + sizeof "/system"], backup[sizeof slot + sizeof "/system_backup"];
    snprintf(slot, sizeof slot, "%s/save_0", root);
    snprintf(system, sizeof system, "%s/system", slot);
    snprintf(backup, sizeof backup, "%s/system_backup", slot);
    if (mkdir(slot, 0700) || !receive_save_file(peer, system, system_size) ||
        !receive_save_file(peer, backup, size - system_size) || setenv("MHGU_SAVE_DIR", root, 1)) {
        unlink(system);
        unlink(backup);
        rmdir(slot);
        rmdir(root);
        fail(peer, "Could not finish importing the starting save.");
        return false;
    }
    LOG("[tas] Imported starting save (%u bytes)\n", size);
    reply(peer, REPLY_OK, NULL, 0);
    return true;
}

// Accept the launcher's first request before the game can open its save. A status
// request starts the game with the runtime image's bundled or empty save.
static void wait_for_vm_boot(int listener) {
    for (;;) {
        int peer = accept_vm_host(listener);
        bool ready = false;
        uint8_t header[5];
        if (read_exact(peer, header, sizeof header)) {
            uint32_t size = get_u32(header + 1);
            if (header[0] == CMD_STATE && !size) ready = send_state(peer);
            else if (header[0] == CMD_STARTING_SAVE) ready = receive_starting_save(peer, size);
            else if (header[0] == CMD_STARTING_EPOCH && size == 8) {
                uint8_t epoch[8];
                if (!read_exact(peer, epoch, sizeof epoch) || !tas_boot_set_unix_epoch(get_u64(epoch)))
                    fail(peer, "Invalid initial TAS system time.");
                else reply(peer, REPLY_OK, NULL, 0);
            } else fail(peer, "The first guest request must be status, a starting save, or an initial time.");
        }
        close(peer);
        if (ready) return;
    }
}

// Capture the initial save before game writes. VM snapshots preserve this buffer.
static void capture_vm_movie_start(void) {
    char slot[1024], path[sizeof slot + sizeof "/system_backup"];
    if (!fs_prepare_starting_save(slot, sizeof slot)) return;
    const char *names[] = {"system", "system_backup"};
    FILE *files[2] = {0};
    uint32_t sizes[2] = {0};
    bool ok = true;
    for (unsigned i = 0; i < 2 && ok; i++) {
        snprintf(path, sizeof path, "%s/%s", slot, names[i]);
        files[i] = fopen(path, "rb");
        if (!files[i]) { ok = errno == ENOENT; continue; }
        struct stat info;
        ok = !fstat(fileno(files[i]), &info) && S_ISREG(info.st_mode) &&
             info.st_size > 0 && info.st_size <= SAVE_FILE_LIMIT;
        if (ok) sizes[i] = (uint32_t)info.st_size;
    }
    uint32_t size = 16 + sizes[0] + sizes[1];
    uint8_t *data = ok ? malloc(size) : NULL;
    if (data) {
        put_u64(data, tas_boot_unix_epoch());
        put_u32(data + 8, sizes[0]);
        put_u32(data + 12, sizes[1]);
        if (sizes[0]) ok = fread(data + 16, 1, sizes[0], files[0]) == sizes[0];
        if (ok && sizes[1]) ok = fread(data + 16 + sizes[0], 1, sizes[1], files[1]) == sizes[1];
        if (ok) {
            vm_movie_start = data;
            vm_movie_start_size = size;
        } else free(data);
    }
    for (unsigned i = 0; i < 2; i++) if (files[i]) fclose(files[i]);
}

static void *serve_vm(void *arg) {
    int listener = (int)(intptr_t)arg;
    for (;;) {
        // The host opens one connection per request. VM restores only need the listening socket.
        int peer = accept_vm_host(listener);
        serve_request(peer);
        close(peer);
    }
}

static int listen_vm(void) {
    int socket_fd = socket(AF_VSOCK, SOCK_STREAM, 0);
    struct sockaddr_vm address = {.svm_family = AF_VSOCK, .svm_cid = VMADDR_CID_ANY, .svm_port = VM_PORT};
    if (socket_fd < 0 || bind(socket_fd, (struct sockaddr *)&address, sizeof address) || listen(socket_fd, 1))
        FATAL("Could not start the TAS guest vsock listener: %s\n", strerror(errno));
    return socket_fd;
}
#endif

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
    const char *vsock = getenv("MHGU_TAS_VM_VSOCK");
    if (!env_port && !vsock) return;
    if (!tas_control_enabled()) FATAL("TAS frontend requires an interactive session\n");
    if (tas_boot_live_input()) tas_input_enable_export();
    void *(*worker_main)(void *) = serve;
    int socket_fd;
    if (vsock) {
#ifdef __linux__
        if (strcmp(vsock, "1") || env_port) FATAL("Set MHGU_TAS_VM_VSOCK=1 for a guest-only TAS connection\n");
        socket_fd = listen_vm();
        vm_transport = true;
        worker_main = serve_vm;
        wait_for_vm_boot(socket_fd);
        capture_vm_movie_start();
#else
        FATAL("The TAS guest vsock listener requires Linux\n");
#endif
    } else {
        socket_fd = connect_frontend(env_port);
    }
    enabled = true;
    pthread_t worker;
    int error = pthread_create(&worker, NULL, worker_main, (void *)(intptr_t)socket_fd);
    if (error) FATAL("Could not start TAS frontend transport (%d)\n", error);
    pthread_detach(worker);
}
#else
void tas_remote_start(void) {
    if (getenv("MHGU_TAS_FRONTEND_PORT")) FATAL("The TAS frontend transport requires macOS or Linux\n");
}
bool tas_remote_enabled(void) { return false; }
bool tas_remote_is_vm(void) { return false; }
void tas_remote_checkpoint(uint64_t index, uint64_t tick) { (void)index; (void)tick; }
bool tas_remote_checkpoint_preview(FILE *file, bool restore) { (void)file; (void)restore; return false; }
bool tas_remote_frame_due(void) { return false; }
bool tas_remote_wait_for_frame(void) { return false; }
bool tas_remote_wait_for_shader_build(void) { return tas_boot_replaying(); }
void tas_remote_publish_frame(uint64_t number, uint32_t width, uint32_t height,
                              bool bgra, bool flip_y, const void *pixels) {
    (void)number; (void)width; (void)height; (void)bgra; (void)flip_y; (void)pixels;
}
#endif
