#pragma once

#include "ImGuiHost.h"
#include "Session.h"

struct DialogResult;

struct LaunchForm {
    LaunchForm();
    int backend = 0, action = 0;
    std::string executable, state_executable, game, save, epoch, movie, frames, state_folder, video_destination;
    bool export_video = false;

    bool savestates() const { return backend == 1; }
    bool replaying() const { return action == 1; }
    bool restoring() const { return savestates() && action == 2; }
    bool exporting() const { return !savestates() && replaying() && export_video; }
    void load_paths();
    void remember_path(const char *key, const std::string &value);
    tas::Launch request() const;

private:
    nlohmann::json saved_paths_ = nlohmann::json::object();
};

class App {
public:
    void run();

private:
    enum class Phase { launcher, starting, studio, exporting, stopping };

    tas::Session session_;
    LaunchForm launcher_;
    std::optional<tas::Launch> active_launch_, restart_;
    Phase phase_ = Phase::launcher;
    std::optional<tas::State> state_;
    nlohmann::json previous_inspection_;
    std::optional<uint64_t> uploaded_frame_;
    std::string message_;
    std::optional<float> inspector_width_;

    std::shared_ptr<DialogResult> dialog_;
    std::function<void(const std::string &)> chosen_path_;
    bool waiting_for_state_file_ = false;

    tas::Input input_;
    std::array<std::string, 4> stick_text_;
    std::string step_text_ = "1";
    uint32_t keyboard_id_ = 0;
    std::string keyboard_text_;

    void start(tas::Launch launch);
    void stop();
    void update_session();
    void adopt_input(const tas::Input &input);
    void choose(TASPathDialog kind, const std::string &initial, std::function<void(const std::string &)> action);
    void update_dialog();
    void draw_message() const;
    void draw_launcher();
    void path_field(const char *label, std::string LaunchForm::*member, TASPathDialog kind,
                    const char *config_key = nullptr);
    void draw_studio();
    void draw_toolbar(const tas::State &state);
    void draw_controller(bool live);
    void shoulder(int first, int second);
    void cross(int top, int left, int right, int bottom);
    void stick(const char *name, int axis, int press);
    void axis_field(const char *label, int axis);
    void pad_button(int index);
    void draw_keyboard(const tas::State &state);
    uint32_t step_count() const;
};

bool text_field(const std::string &label, std::string &value, float width, size_t capacity = 4096);
bool button(const std::string &label, bool selected = false, float width = 0, float height = 0,
            TASButtonIcon icon = TAS_BUTTON_TEXT);
void draw_inspector(const tas::State &state, const nlohmann::json &previous);
