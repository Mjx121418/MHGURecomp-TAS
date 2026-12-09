#include "App.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <fstream>

namespace {
constexpr auto config_name = "TASImGui.json";

tas::fs::path config_path() {
    const auto *base = SDL_GetBasePath();
    if (!base) throw std::runtime_error("Could not find the TASImGui directory.");
    return tas::fs::u8path(base) / config_name;
}

std::string environment(const char *name, const char *fallback = "") {
    auto value = SDL_getenv(name);
    return value ? value : fallback;
}
}

LaunchForm::LaunchForm() : executable(environment("MHGU_TAS_EXECUTABLE")),
    state_executable(environment("MHGU_TAS_STATE_EXECUTABLE")),
    game(environment("MHGU_GAME_DIR")), save(environment("MHGU_SAVE_DIR")),
    epoch(environment("MHGU_TAS_UNIX_EPOCH", "2000-01-01T00:00:00Z")) {}

void LaunchForm::load_paths() {
    const auto path = config_path();
    if (!tas::fs::exists(path)) return;
    std::ifstream file(path, std::ios::binary);
    auto paths = nlohmann::json::parse(file, nullptr, false);
    if (!paths.is_object() || !std::all_of(paths.begin(), paths.end(), [](const auto &value) { return value.is_string(); }))
        throw std::runtime_error("Could not read " + path.u8string() + ". Expected a JSON object containing path strings.");
    saved_paths_ = std::move(paths);
    if (!SDL_getenv("MHGU_TAS_EXECUTABLE")) executable = saved_paths_.value("executable", std::string{});
    if (!SDL_getenv("MHGU_TAS_STATE_EXECUTABLE")) state_executable = saved_paths_.value("stateExecutable", std::string{});
    if (!SDL_getenv("MHGU_GAME_DIR")) game = saved_paths_.value("gameData", std::string{});
}

void LaunchForm::remember_path(const char *key, const std::string &value) {
    const auto path = config_path();
    if (value.empty()) saved_paths_.erase(key);
    else saved_paths_[key] = tas::absolute_path(value).u8string();

    try {
        tas::TemporaryDirectory staging(path.parent_path());
        const auto pending = staging.path() / config_name;
        std::ofstream file(pending, std::ios::binary);
        file << saved_paths_.dump(2) << '\n';
        file.close();
        if (!file) throw std::runtime_error("Writing the configuration failed.");
        tas::fs::rename(pending, path);
    } catch (const std::exception &error) {
        throw std::runtime_error("Could not save " + path.u8string() + ". " + error.what());
    }
}

tas::Launch LaunchForm::request() const {
    tas::Launch launch;
    launch.native_states = savestates();
    launch.executable = tas::absolute_path(savestates() ? state_executable : executable);
    if (!tas::fs::is_regular_file(launch.executable)) throw tas::Rejected("Choose the game executable.");
    launch.data = tas::absolute_path(game);
    if (restoring()) {
        launch.state = tas::absolute_path(state_folder);
        if (launch.state.empty()) throw tas::Rejected("Choose a native state folder.");
        return launch;
    }

    if (replaying()) {
        if (movie.empty()) throw tas::Rejected("Choose an input movie.");
        launch.movie = tas::absolute_path(movie);
        const auto intervals = tas::movie_interval_count(launch.movie);
        launch.replay_frames = tas::parse_frames(frames);
        const auto count = launch.replay_frames.value_or(intervals);
        if (count > intervals)
            throw tas::Rejected("Choose a frame count from 0 to " + std::to_string(intervals) + ".");
        if (exporting()) {
            if (!count) throw tas::Rejected("Select at least one frame interval for video export.");
            launch.video = tas::absolute_path(video_destination);
            if (launch.video.empty() || tas::fs::exists(launch.video)) throw tas::Rejected("Choose a new MP4 filename.");
        }
    } else {
        launch.save = tas::absolute_path(save);
        launch.epoch = tas::parse_epoch(epoch);
    }
    return launch;
}

void App::draw_launcher() {
    if (phase_ == Phase::exporting) {
        tas_ui_heading("Exporting replay to MP4");
        if (button("Cancel Export")) stop();
        draw_message();
        return;
    }

    const float available = tas_ui_available_width();
    const float width = std::min(720.f, available);
    tas_ui_offset((available - width) * 0.5f);
    tas_ui_begin_panel("Launch options", width, -1, true);
    tas_ui_heading("Launch TAS Session");
    tas_ui_width(230);
    if (tas_ui_choice("Mode", &launcher_.backend, "Native\0Native Savestates\0") &&
        !launcher_.savestates() && launcher_.action == 2) launcher_.action = 0;
    tas_ui_width(230);
    tas_ui_choice("Session", &launcher_.action, launcher_.savestates() ?
        "New Recording\0Replay Movie\0Load State\0" : "New Recording\0Replay Movie\0");
    if (launcher_.savestates())
        path_field("Game executable", &LaunchForm::state_executable, TAS_OPEN_FILE, "stateExecutable");
    else
        path_field("Game executable", &LaunchForm::executable, TAS_OPEN_FILE, "executable");
    path_field("Game data", &LaunchForm::game, TAS_OPEN_FOLDER, "gameData");
    if (launcher_.game.empty()) tas_ui_note("Game data defaults to the data folder next to the executable.");

    if (launcher_.restoring()) {
        path_field("State folder", &LaunchForm::state_folder, TAS_OPEN_FOLDER);
    } else if (launcher_.replaying()) {
        path_field("Input movie", &LaunchForm::movie, TAS_OPEN_FILE);
        text_field(launcher_.exporting() ? "Replay frames" : "Pause after frames", launcher_.frames, 145, 32);
        tas_ui_note("Leave the frame count blank for the entire movie.");
        if (!launcher_.savestates()) {
            if (button("Export MP4", launcher_.export_video)) launcher_.export_video = !launcher_.export_video;
            if (launcher_.export_video) path_field("MP4 output", &LaunchForm::video_destination, TAS_SAVE_FILE);
        }
    } else {
        path_field("Starting save", &LaunchForm::save, TAS_OPEN_FOLDER);
        text_field("Initial time (UTC)", launcher_.epoch, 230, 96);
    }

    tas_ui_gap();
    tas_ui_disable(bool(dialog_));
    if (button(launcher_.exporting() ? "Export Video" : "Launch", true, 128, 34)) {
        try { start(launcher_.request()); }
        catch (const std::exception &error) { message_ = error.what(); }
    }
    tas_ui_enable();
    draw_message();
    tas_ui_end_panel();
}

void App::path_field(const char *label, std::string LaunchForm::*member, TASPathDialog kind, const char *config_key) {
    const auto remember = [this, config_key](const std::string &value) {
        if (!config_key) return;
        try { launcher_.remember_path(config_key, value); message_.clear(); }
        catch (const std::exception &error) { message_ = error.what(); }
    };
    tas_ui_text(label);
    const std::string id = config_key ? config_key : label;
    if (text_field("##" + id, launcher_.*member, std::max(120.f, tas_ui_available_width() - 100.f)))
        remember(launcher_.*member);
    tas_ui_same_line();
    tas_ui_disable(bool(dialog_));
    if (button("Choose...##" + id, false, 86))
        choose(kind, launcher_.*member, [this, member, remember](const std::string &path) {
            launcher_.*member = path;
            remember(path);
        });
    tas_ui_enable();
}
