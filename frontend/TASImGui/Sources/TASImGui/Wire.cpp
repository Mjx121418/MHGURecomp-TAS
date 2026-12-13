#include "Wire.h"

#include <limits>
#include <system_error>

namespace tas {
namespace {
constexpr uint8_t reply_ok = 0x80, reply_error = 0x81, reply_state = 0x82, reply_frame = 0x83, reply_movie = 0x84;

uint64_t read_be(const uint8_t *bytes, unsigned count) {
    uint64_t value = 0;
    for (unsigned i = 0; i < count; i++) value = (value << 8) | bytes[i];
    return value;
}

void append_be(Bytes &bytes, uint64_t value, unsigned count) {
    while (count) bytes.push_back(uint8_t(value >> (8 * --count)));
}

std::runtime_error socket_failure(const char *operation, int error) {
    return std::runtime_error(std::string(operation) + ": " + std::error_code(error, std::system_category()).message());
}
}

Connection::~Connection() {
    if (socket_ != TAS_SOCKET_INVALID) tas_socket_close(socket_);
}

Bytes Connection::read(size_t size) {
    Bytes data(size);
    int error = 0;
    switch (tas_socket_read(socket_, data.data(), size, &error)) {
    case TAS_SOCKET_OK: return data;
    case TAS_SOCKET_TIMEOUT: throw std::runtime_error("The game did not reply within " + std::to_string(read_timeout_) + " seconds.");
    case TAS_SOCKET_CLOSED: throw std::runtime_error("The game closed the connection.");
    default: throw socket_failure("Reading from the game", error);
    }
}

void Connection::write(const Bytes &data) {
    int error = 0;
    switch (tas_socket_write(socket_, data.data(), data.size(), &error)) {
    case TAS_SOCKET_OK: return;
    case TAS_SOCKET_CLOSED: throw std::runtime_error("The game closed the connection.");
    default: throw socket_failure("Writing to the game", error);
    }
}

Connection::Reply Connection::exchange(Command command, const Bytes &data) {
    Bytes header{uint8_t(command)};
    append_be(header, data.size(), 4);
    write(header);
    write(data);
    const auto reply = read(5);
    const uint8_t kind = reply[0];
    const auto size = read_be(reply.data() + 1, 4);
    if (kind < reply_ok || kind > reply_movie || size > movie_limit) throw std::runtime_error("Invalid game reply.");
    auto body = read(static_cast<size_t>(size));
    if (kind == reply_error) throw Rejected(std::string(body.begin(), body.end()));
    return {kind, std::move(body)};
}

void Connection::expect_ok(Command command, const Bytes &data) {
    const auto reply = exchange(command, data);
    if (reply.kind != reply_ok || !reply.data.empty()) throw std::runtime_error("Expected a command acknowledgement.");
}

State Connection::state(Command command) {
    const auto reply = exchange(command);
    if (reply.kind != reply_state) throw std::runtime_error("Expected session state.");
    const auto json = nlohmann::json::parse(reply.data);
    const auto decode_input = [](const nlohmann::json &packet) {
        return Input{packet.at("buttons").get<uint16_t>(), packet.at("sticks").get<std::array<int16_t, 4>>()};
    };
    const auto groups = json.find("inspectorGroups");
    if (groups != json.end() && groups->is_array()) inspector_groups_ = std::make_shared<nlohmann::json>(*groups);
    const auto tree = json.find("inspectorTree");
    if (tree != json.end() && tree->is_object()) inspector_tree_ = std::make_shared<nlohmann::json>(*tree);
    auto inspection = json.value("inspection", nlohmann::json());
    std::optional<AppliedInput> applied_input;
    const auto applied = inspection.find("applied_input");
    if (applied != inspection.end() && applied->is_object())
        applied_input = AppliedInput{applied->at("interval").get<uint64_t>(), decode_input(*applied)};

    return {json.at("checkpoint").get<uint64_t>(), json.at("limit").get<uint64_t>(), json.at("mode").get<std::string>(),
            json.at("pending").get<bool>(), json.at("live").get<bool>(), json.at("canExport").get<bool>(),
            json.value("supportsSavestates", false), json.value("supportsReplayRecording", false), decode_input(json),
            applied_input, std::move(inspection), json.value("queuedKeyboard", nlohmann::json()), inspector_groups_, inspector_tree_};
}

std::optional<Frame> Connection::frame(uint64_t after) {
    Bytes query;
    append_be(query, after, 8);
    auto reply = exchange(Command::frame, query);
    if (reply.kind == reply_ok && reply.data.empty()) return {};
    constexpr unsigned header = 17;
    if (reply.kind != reply_frame || reply.data.size() < header) throw std::runtime_error("Invalid preview frame.");
    const auto *data = reply.data.data();
    const uint64_t width = read_be(data + 8, 4), height = read_be(data + 12, 4);
    const auto pixels = reply.data.size() - header;
    if (!width || !height || width > pixels / 4 / height || width * height * 4 != pixels || data[16] > 1)
        throw std::runtime_error("Invalid preview dimensions or pixel order.");
    Frame frame{read_be(data, 8), int(width), int(height), data[16] == 1, std::move(reply.data)};
    frame.pixels.erase(frame.pixels.begin(), frame.pixels.begin() + header);
    return frame;
}

void Connection::control(Command command) { expect_ok(command); }

void Connection::step(uint32_t count) {
    Bytes data;
    append_be(data, count, 4);
    expect_ok(Command::step, data);
}

void Connection::set_input(const Input &input) {
    Bytes data;
    append_be(data, input.buttons, 2);
    for (int16_t axis : input.sticks) append_be(data, uint16_t(axis), 2);
    expect_ok(Command::input, data);
}

void Connection::keyboard(uint32_t prompt, uint8_t action, const std::string &text) {
    Bytes data;
    append_be(data, prompt, 4);
    data.push_back(action);
    if (action == 1 || action == 2) {
        if (text.size() >= 2000) throw Rejected("Use up to 1,999 bytes of keyboard text.");
        for (unsigned char byte : text) {
            if (byte < 0x20 || byte == 0x7f) throw Rejected("Keyboard text cannot contain control characters.");
            data.push_back(byte);
        }
    }
    expect_ok(Command::keyboard, data);
}

void Connection::save_state(const fs::path &path) {
    const auto name = path.u8string();
    if (name.empty() || name.size() > 4096) throw std::runtime_error("Choose a local savestate path.");
    set_read_timeout(300);
    try {
        expect_ok(Command::save_state, Bytes(name.begin(), name.end()));
    } catch (...) {
        set_read_timeout(4);
        throw;
    }
    set_read_timeout(4);
}

void Connection::set_read_timeout(int seconds) {
    int error = 0;
    if (!tas_socket_set_read_timeout(socket_, seconds * 1000, &error)) throw socket_failure("Setting the read timeout", error);
    read_timeout_ = seconds;
}

Bytes Connection::export_input() {
    auto reply = exchange(Command::export_movie);
    if (reply.kind != reply_movie) throw std::runtime_error("Expected a movie input stream.");
    return std::move(reply.data);
}

Listener::Listener() {
    int error = 0;
    socket_ = tas_socket_listen_loopback(&port_, &error);
    if (socket_ == TAS_SOCKET_INVALID) throw socket_failure("Opening the TAS listener", error);
}
Listener::~Listener() { tas_socket_close(socket_); }

std::unique_ptr<Connection> Listener::accept(const std::string &token) {
    auto peer = std::make_unique<Connection>();
    int error = 0;
    peer->socket_ = tas_socket_accept(socket_, 100, &error);
    if (peer->socket_ == TAS_SOCKET_INVALID) {
        if (error) throw socket_failure("Accepting the game connection", error);
        return {};
    }
    const auto greeting = "MHGUTAS1-UI" + token;
    try {
        const auto data = peer->read(greeting.size());
        if (std::string(data.begin(), data.end()) == greeting) return peer;
    } catch (const std::exception &) {
        // A peer on loopback may disconnect or send an unrelated greeting.
    }
    return {};
}
}
