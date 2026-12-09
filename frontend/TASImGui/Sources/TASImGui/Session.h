#pragma once

#include "Wire.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace tas {
struct Launch {
    fs::path executable, data, save, movie, state, video;
    uint64_t epoch = default_epoch;
    std::optional<uint32_t> replay_frames;
    bool native_states = false;
};

struct Updates {
    std::optional<State> state;
    std::optional<Frame> frame;
    std::optional<std::string> message;
    bool finished = false;
    bool saved = false;
};

class Session {
public:
    Session() = default;
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    void start(Launch launch);
    void stop();
    Updates take_updates();

    void control(Command command);
    void step(uint32_t count);
    void set_input(Input input);
    void keyboard(uint32_t prompt, uint8_t action, std::string text);
    void branch();
    void save_state(fs::path path);
    void export_movie(fs::path path);

private:
    using Task = std::function<void(Connection &, const fs::path &, const std::optional<BootData> &)>;
    void enqueue(Task task);
    void run(const Launch &launch);
    void publish_state(State state);
    void publish_message(std::string message);

    std::thread worker_;
    std::atomic<bool> stopping_{false};
    std::condition_variable work_ready_;
    std::mutex lock_;
    std::deque<Task> tasks_;
    Updates updates_;
};
}
