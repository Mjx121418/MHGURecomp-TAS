#pragma once

#include "Movie.h"
#include "tas_socket.h"

#include <nlohmann/json.hpp>

#include <array>
#include <memory>
#include <stdexcept>

namespace tas {
struct Input {
    uint16_t buttons = 0;
    std::array<int16_t, 4> sticks{};
    bool operator==(const Input &other) const { return buttons == other.buttons && sticks == other.sticks; }
    bool operator!=(const Input &other) const { return !(*this == other); }
};

struct AppliedInput {
    uint64_t interval;
    Input input;
};

struct State {
    uint64_t checkpoint, limit;
    std::string mode;
    bool pending, live, can_export, supports_states, supports_branching;
    Input input;
    std::optional<AppliedInput> applied_input;
    nlohmann::json inspection, queued_keyboard;
    std::shared_ptr<const nlohmann::json> inspector_groups, inspector_tree;

    bool can_advance() const { return mode == "paused" && !pending && (!limit || checkpoint < limit); }
    bool can_save() const { return mode == "paused" && !pending && supports_states; }
    bool can_branch() const { return mode == "paused" && !pending && supports_branching; }
};

struct Frame {
    uint64_t number;
    int width, height;
    bool bgra;
    Bytes pixels;
};

struct Rejected : std::runtime_error { using std::runtime_error::runtime_error; };

enum class Command : uint8_t {
    state = 1, frame, pause, resume, step, input, export_movie, stop, save_state, branch = 13, keyboard = 16
};

class Connection {
public:
    Connection() = default;
    ~Connection();
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;

    State state(Command command = Command::state);
    std::optional<Frame> frame(uint64_t after);
    void control(Command command);
    void step(uint32_t count);
    void set_input(const Input &input);
    void keyboard(uint32_t prompt, uint8_t action, const std::string &text);
    void save_state(const fs::path &path);
    Bytes export_input();

private:
    friend class Listener;
    struct Reply { uint8_t kind; Bytes data; };
    Reply exchange(Command command, const Bytes &data = {});
    void expect_ok(Command command, const Bytes &data = {});
    Bytes read(size_t size);
    void write(const Bytes &data);
    void set_read_timeout(int seconds);
    TasSocket socket_ = TAS_SOCKET_INVALID;
    int read_timeout_ = 4;
    std::shared_ptr<const nlohmann::json> inspector_groups_, inspector_tree_;
};

class Listener {
public:
    Listener();
    ~Listener();
    Listener(const Listener &) = delete;
    Listener &operator=(const Listener &) = delete;
    uint16_t port() const { return port_; }
    std::unique_ptr<Connection> accept(const std::string &token);

private:
    uint16_t port_;
    TasSocket socket_;
};
}
