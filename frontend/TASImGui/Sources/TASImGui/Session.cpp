#include "Session.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#endif

namespace tas {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct ProcessDeleter {
    void operator()(SDL_Process *process) const {
        if (!SDL_WaitProcess(process, false, nullptr)) {
            SDL_KillProcess(process, true);
            SDL_WaitProcess(process, true, nullptr);
        }
        SDL_DestroyProcess(process);
    }
};

using Process = std::unique_ptr<SDL_Process, ProcessDeleter>;
using Environment = std::unique_ptr<SDL_Environment, decltype(&SDL_DestroyEnvironment)>;
using Stream = std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)>;

void check_sdl(bool ok, const char *operation) {
    if (!ok) throw std::runtime_error(std::string(operation) + ": " + SDL_GetError());
}

void set_environment(SDL_Environment *env, const char *key, const std::string &value) {
    check_sdl(SDL_SetEnvironmentVariable(env, key, value.c_str(), true), "Setting the game environment");
}

void set_path(SDL_Environment *env, const char *key, const fs::path &value) {
    if (!value.empty()) set_environment(env, key, value.u8string());
}

Process spawn(const std::vector<std::string> &arguments, SDL_Environment *env,
              const fs::path &working_directory, bool pipe_input = false,
              SDL_IOStream *stdout_destination = nullptr, SDL_IOStream *stderr_destination = nullptr) {
    std::vector<const char *> args;
    for (const auto &arg : arguments) args.push_back(arg.c_str());
    args.push_back(nullptr);

    const auto properties = SDL_CreateProperties();
    check_sdl(properties != 0, "Creating launch settings");
    struct Properties {
        SDL_PropertiesID id;
        ~Properties() { SDL_DestroyProperties(id); }
    } cleanup{properties};

    check_sdl(SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args.data()), "Setting launch arguments");
    if (env)
        check_sdl(SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, env), "Setting launch environment");
    if (!working_directory.empty())
        check_sdl(SDL_SetStringProperty(properties, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING,
                                        working_directory.u8string().c_str()), "Setting the game working directory");
    if (pipe_input)
        check_sdl(SDL_SetNumberProperty(properties, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_APP),
                  "Opening the encoder pipe");
    if (stdout_destination)
        check_sdl(SDL_SetNumberProperty(properties, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_REDIRECT) &&
                  SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_STDOUT_POINTER, stdout_destination),
                  "Redirecting game output");
    if (stderr_destination)
        check_sdl(SDL_SetNumberProperty(properties, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_REDIRECT) &&
                  SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_STDERR_POINTER, stderr_destination),
                  "Redirecting encoder errors");
    Process process(SDL_CreateProcessWithProperties(properties));
    check_sdl(bool(process), "Starting the process");
    return process;
}

fs::path ffmpeg_path() {
    if (const char *configured = SDL_getenv("MHGU_TAS_FFMPEG")) {
        const auto path = absolute_path(configured);
        if (fs::is_regular_file(path)) return path;
        throw Rejected("The executable in MHGU_TAS_FFMPEG could not be found.");
    }
#ifdef _WIN32
    constexpr char delimiter = ';';
    constexpr auto executable = "ffmpeg.exe";
#else
    constexpr char delimiter = ':';
    constexpr auto executable = "ffmpeg";
#endif
    const char *search = SDL_getenv("PATH");
    std::string paths = search ? search : "";
#ifndef _WIN32
    paths += ":/opt/homebrew/bin:/usr/local/bin";
#endif
    for (size_t start = 0; start < paths.size();) {
        const auto end = paths.find(delimiter, start);
        if (end != start) {
            auto path = absolute_path(paths.substr(start, end - start)) / executable;
            std::error_code error;
            if (fs::is_regular_file(path, error)) return path;
        }
        if (end == paths.npos) break;
        start = end + 1;
    }
    throw Rejected("Install FFmpeg with libx264 or set MHGU_TAS_FFMPEG to its executable path.");
}

void export_video(const Launch &launch, SDL_Environment *env, const std::atomic<bool> &stopping) {
    if (fs::exists(launch.video)) throw Rejected("Choose a new filename for the video.");
    TemporaryDirectory staging(launch.video.parent_path());
    const auto pending = staging.path() / "capture.mp4";
    const auto log = staging.path() / "ffmpeg.log";
    Stream stderr_log(SDL_IOFromFile(log.u8string().c_str(), "wb"), SDL_CloseIO);
    check_sdl(bool(stderr_log), "Opening the encoder log");
    auto encoder = spawn({ffmpeg_path().u8string(), "-v", "error", "-xerror", "-nostdin", "-f", "nut", "-i", "pipe:0",
                          "-map", "0:v:0", "-map", "0:a:0", "-fps_mode", "passthrough", "-enc_time_base:v", "1:19200000",
                          "-filter_threads", "1", "-c:v", "libx264", "-preset", "veryfast", "-crf", "18", "-threads", "2",
                          "-bf", "0", "-pix_fmt", "yuv420p", "-video_track_timescale", "19200000", "-c:a", "aac", "-b:a",
                          "192k", "-movie_timescale", "19200000", "-movflags", "+faststart", "-n", pending.u8string()},
                         nullptr, {}, true, nullptr, stderr_log.get());
    stderr_log.reset();
    Stream pipe(SDL_GetProcessInput(encoder.get()), SDL_CloseIO);
    check_sdl(bool(pipe), "Opening the FFmpeg input");
#ifndef _WIN32
    // SDL exposes an application pipe in nonblocking mode. The game writes to it
    // directly and expects a blocking stdout so FFmpeg provides backpressure.
    const int fd = int(SDL_GetNumberProperty(SDL_GetIOProperties(pipe.get()),
                                            SDL_PROP_IOSTREAM_FILE_DESCRIPTOR_NUMBER, -1));
    const int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0)
        throw std::runtime_error("Could not configure the FFmpeg pipe.");
#endif
    set_environment(env, "MHGU_TAS_VIDEO", "1");
    auto game = spawn({launch.executable.u8string()}, env, launch.executable.parent_path(), false, pipe.get());
    pipe.reset();  // The game owns the only remaining writer.
    int game_status = 0, encoder_status = 0;
    bool game_done = false, encoder_done = false;
    while (!stopping) {
        if (!game_done) game_done = SDL_WaitProcess(game.get(), false, &game_status);
        if (!encoder_done) encoder_done = SDL_WaitProcess(encoder.get(), false, &encoder_status);
        if (encoder_done && encoder_status && !game_done) SDL_KillProcess(game.get(), true);
        if (game_done && encoder_done) break;
        std::this_thread::sleep_for(20ms);
    }
    if (stopping) return;
    if (game_status || encoder_status) {
        std::ifstream file(log, std::ios::binary);
        char details[4096];
        file.read(details, sizeof details);
        throw Rejected("Video export failed. Game status " + std::to_string(game_status) +
                       ", FFmpeg status " + std::to_string(encoder_status) + ". " +
                       std::string(details, static_cast<size_t>(file.gcount())));
    }
    if (!fs::is_regular_file(pending) || !fs::file_size(pending)) throw Rejected("The export produced no video.");
    fs::create_hard_link(pending, launch.video);
}
}

Session::~Session() {
    stop();
    if (worker_.joinable()) worker_.join();
}

void Session::start(Launch launch) {
    if (worker_.joinable()) worker_.join();
    {
        std::lock_guard<std::mutex> lock(lock_);
        updates_ = {};
        tasks_.clear();
        stopping_ = false;
    }
    worker_ = std::thread([this, launch = std::move(launch)] {
        try {
            run(launch);
        } catch (const std::exception &error) {
            if (!stopping_) publish_message(error.what());
        }
        std::lock_guard<std::mutex> lock(lock_);
        updates_.finished = true;
    });
}

void Session::stop() {
    stopping_ = true;
    work_ready_.notify_one();
}

Updates Session::take_updates() {
    std::lock_guard<std::mutex> lock(lock_);
    Updates result = std::move(updates_);
    updates_ = {};
    return result;
}

void Session::enqueue(Task task) {
    {
        std::lock_guard<std::mutex> lock(lock_);
        tasks_.push_back(std::move(task));
    }
    work_ready_.notify_one();
}

void Session::publish_state(State state) {
    std::lock_guard<std::mutex> lock(lock_);
    updates_.state = std::move(state);
}

void Session::publish_message(std::string message) {
    std::lock_guard<std::mutex> lock(lock_);
    updates_.message = std::move(message);
}

void Session::control(Command command) {
    enqueue([command](Connection &connection, const auto &, const auto &) { connection.control(command); });
}

void Session::step(uint32_t count) {
    enqueue([count](Connection &connection, const auto &, const auto &) { connection.step(count); });
}

void Session::set_input(Input input) {
    enqueue([input](Connection &connection, const auto &, const auto &) { connection.set_input(input); });
}

void Session::keyboard(uint32_t prompt, uint8_t action, std::string text) {
    enqueue([prompt, action, text = std::move(text)](Connection &connection, const auto &, const auto &) {
        connection.keyboard(prompt, action, text);
    });
}

void Session::branch() {
    enqueue([this](Connection &connection, const auto &, const auto &) { publish_state(connection.state(Command::branch)); });
}

void Session::save_state(fs::path path) {
    enqueue([this, path = std::move(path)](Connection &connection, const fs::path &save, const std::optional<BootData> &boot) {
        try {
            if (fs::exists(path)) throw Rejected("Choose a new name for the native state folder.");
            TemporaryDirectory staging(path.parent_path());
            connection.save_state(staging.path() / "checkpoint.state");
            fs::copy(save, staging.path() / "save", fs::copy_options::recursive | fs::copy_options::copy_symlinks);
            if (boot) write_state_boot(staging.path(), *boot);
            if (fs::exists(path)) throw Rejected("Choose a new name for the native state folder.");
            fs::rename(staging.path(), path);
            publish_message("Saved " + path.filename().u8string() + ".");
        } catch (const std::exception &error) {
            publish_message(error.what());
        }
        std::lock_guard<std::mutex> lock(lock_);
        updates_.saved = true;
    });
}

void Session::export_movie(fs::path path) {
    enqueue([this, path = std::move(path)](Connection &connection, const auto &, const std::optional<BootData> &boot) {
        if (!boot) throw Rejected("Movie export requires the session's original starting save and time.");
        const auto data = connection.export_input();
        try {
            tas::export_movie(path, data, *boot);
            publish_message("Exported " + path.filename().u8string() + ".");
        } catch (const std::exception &error) {
            publish_message(error.what());
        }
    });
}

void Session::run(const Launch &launch) {
    TemporaryDirectory work(fs::temp_directory_path());
    const auto save = work.path() / "save";
    Environment env(SDL_CreateEnvironment(true), SDL_DestroyEnvironment);
    check_sdl(bool(env), "Creating the game environment");
    for (const char *key : {"MHGU_TAS_INTERACTIVE", "MHGU_TAS_INPUT_SCRIPT", "MHGU_TAS_RECORD_INPUT",
                            "MHGU_TAS_BOOT_CHECKPOINTS", "MHGU_TAS_VIDEO", "MHGU_TAS_NATIVE_STATE", "MHGU_TAS_LOAD_STATE",
                            "MHGU_TAS_SAVE_STATE", "MHGU_TAS_SAVE_CHECKPOINT", "MHGU_TAS_FRAME_TRACE", "MHGU_TAS_UNIX_EPOCH",
                            "MHGU_TAS_FRONTEND_PORT", "MHGU_TAS_FRONTEND_HOST", "MHGU_TAS_FRONTEND_TOKEN", "MHGU_GAME_DIR"})
        SDL_UnsetEnvironmentVariable(env.get(), key);
    set_path(env.get(), "MHGU_GAME_DIR", launch.data);
    set_path(env.get(), "MHGU_SAVE_DIR", save);
    if (launch.native_states) set_environment(env.get(), "MHGU_TAS_NATIVE_STATE", "1");

    std::optional<BootData> boot;
    if (!launch.state.empty()) {
        boot = read_state_boot(launch.state);
        fs::copy(launch.state / "save", save, fs::copy_options::recursive | fs::copy_options::copy_symlinks);
        set_path(env.get(), "MHGU_TAS_LOAD_STATE", launch.state / "checkpoint.state");
        SDL_UnsetEnvironmentVariable(env.get(), "MHGU_TAS_REPLAY_TRACE");
    } else {
        if (!launch.movie.empty()) {
            auto replay = prepare_replay(launch.movie, work.path());
            const uint32_t frames = launch.replay_frames.value_or(replay.intervals);
            if (frames > replay.intervals)
                throw Rejected("Choose a frame count from 0 to " + std::to_string(replay.intervals) + ".");
            if (!launch.video.empty() && !frames) throw Rejected("Choose at least one frame interval for video export.");
            set_path(env.get(), "MHGU_TAS_INPUT_SCRIPT", replay.input);
            set_environment(env.get(), "MHGU_TAS_BOOT_CHECKPOINTS", std::to_string(uint64_t(frames) + 1));
            boot = std::move(replay.boot);
        } else {
            boot = read_starting_save(launch.save, launch.epoch);
        }
        write_starting_save(save, *boot);
    }
    if (boot) set_environment(env.get(), "MHGU_TAS_UNIX_EPOCH", std::to_string(boot->epoch));
    if (stopping_) return;

    if (!launch.video.empty()) {
        export_video(launch, env.get(), stopping_);
        if (!stopping_) publish_message("Exported " + launch.video.filename().u8string() + ".");
        return;
    }

    auto listener = std::make_unique<Listener>();
    const auto token = random_token();
    set_environment(env.get(), "MHGU_TAS_INTERACTIVE", "1");
    set_environment(env.get(), "MHGU_TAS_FRONTEND_PORT", std::to_string(listener->port()));
    set_environment(env.get(), "MHGU_TAS_FRONTEND_HOST", "127.0.0.1");
    set_environment(env.get(), "MHGU_TAS_FRONTEND_TOKEN", token);
    auto process = spawn({launch.executable.u8string()}, env.get(), launch.executable.parent_path());

    int status = 0;
    const char *seconds = SDL_getenv("MHGU_TAS_FRONTEND_CONNECT_TIMEOUT");
    int timeout = seconds ? std::clamp(SDL_atoi(seconds), 1, 300) : 15;
    std::unique_ptr<Connection> connection;
    auto deadline = Clock::now() + std::chrono::seconds(timeout);
    while (!stopping_ && Clock::now() < deadline && !connection) {
        if (SDL_WaitProcess(process.get(), false, &status))
            throw Rejected("Game exited before connecting with status " + std::to_string(status) + ".");
        connection = listener->accept(token);
    }
    listener.reset();
    if (stopping_) return;
    if (!connection) throw Rejected("The game did not connect in time.");

    bool start_replay = !launch.movie.empty() && launch.state.empty();
    bool poll_state = true;
    uint64_t last_frame = 0;
    auto next_poll = Clock::now();
    while (!stopping_) {
        if (SDL_WaitProcess(process.get(), false, &status)) {
            if (status != 0) throw Rejected("Game exited with status " + std::to_string(status) + ".");
            return;
        }
        Task task;
        {
            std::unique_lock<std::mutex> lock(lock_);
            work_ready_.wait_until(lock, next_poll, [this] { return stopping_ || !tasks_.empty(); });
            if (stopping_) break;
            if (!tasks_.empty()) {
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
        }
        if (task) {
            try { task(*connection, save, boot); }
            catch (const Rejected &error) { publish_message(error.what()); }
        }

        if (Clock::now() < next_poll) continue;
        next_poll = Clock::now() + 16667us;
        if (poll_state) {
            auto state = connection->state();
            if (launch.native_states && !state.supports_states)
                throw Rejected("Rebuild the game with TAS_CONTINUATIONS=1 to use Native Savestates.");
            if (start_replay && state.mode == "paused") {
                start_replay = false;
                if (state.can_advance()) connection->control(Command::resume);
            }
            publish_state(std::move(state));
        }
        poll_state = !poll_state;
        if (auto frame = connection->frame(last_frame)) {
            last_frame = frame->number;
            std::lock_guard<std::mutex> lock(lock_);
            updates_.frame = std::move(frame);
        }
    }

    try { connection->control(Command::stop); }
    catch (const std::exception &) {}
    connection.reset();
    deadline = Clock::now() + 5s;
    while (Clock::now() < deadline && !SDL_WaitProcess(process.get(), false, nullptr))
        std::this_thread::sleep_for(20ms);
}
}
