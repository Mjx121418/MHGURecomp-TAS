#include "App.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

struct DialogResult {
    std::mutex lock;
    bool ready = false;
    std::string path, error;
};

void App::run() {
    using namespace std::chrono;
    try { launcher_.load_paths(); }
    catch (const std::exception &error) { message_ = error.what(); }
    while (tas_ui_begin()) {
        auto start = steady_clock::now();
        update_session();
        update_dialog();
        switch (phase_) {
        case Phase::launcher:
        case Phase::exporting: draw_launcher(); break;
        case Phase::studio: draw_studio(); break;
        case Phase::starting:
        case Phase::stopping:
            tas_ui_heading(phase_ == Phase::starting ? "Opening game" : "Closing game");
            if (phase_ == Phase::starting && button("Cancel")) stop();
            draw_message();
            break;
        }
        tas_ui_end();
        std::this_thread::sleep_until(start + microseconds(16667));
    }
    session_.stop();
}

void App::start(tas::Launch launch) {
    active_launch_ = launch;
    phase_ = launch.video.empty() ? Phase::starting : Phase::exporting;
    state_.reset();
    previous_inspection_ = nullptr;
    uploaded_frame_.reset();
    waiting_for_state_file_ = false;
    message_.clear();
    adopt_input({});
    keyboard_id_ = 0;
    keyboard_text_.clear();
    tas_ui_clear_preview();
    session_.start(std::move(launch));
}

void App::stop() {
    phase_ = Phase::stopping;
    session_.stop();
}

void App::adopt_input(const tas::Input &input) {
    input_ = input;
    for (size_t axis = 0; axis < input.sticks.size(); axis++) stick_text_[axis] = std::to_string(input.sticks[axis]);
}

void App::update_session() {
    auto updates = session_.take_updates();
    if (updates.message) message_ = std::move(*updates.message);
    if (updates.saved) waiting_for_state_file_ = false;
    if (updates.finished) {
        phase_ = Phase::launcher;
        active_launch_.reset();
        state_.reset();
        previous_inspection_ = nullptr;
        uploaded_frame_.reset();
        waiting_for_state_file_ = false;
        if (restart_) {
            auto launch = std::move(*restart_);
            restart_.reset();
            start(std::move(launch));
        }
        return;
    }

    if (auto &next = updates.state) {
        if (!next->live) adopt_input(next->applied_input ? next->applied_input->input : tas::Input{});
        else if (!state_ || !state_->live) adopt_input(next->input);
        const auto found = next->inspection.find("keyboard");
        const auto id = found != next->inspection.end() ? found->value("id", 0u) : 0;
        if (keyboard_id_ != id || !next->live) {
            keyboard_id_ = id;
            keyboard_text_ = id ? found->value("text", std::string{}) : std::string{};
        }
        if (state_ && state_->inspection.is_object() && next->inspection.is_object()) {
            const auto before = state_->inspection.value("index", uint64_t{0});
            const auto after = next->inspection.value("index", uint64_t{0});
            if (before < after) previous_inspection_ = std::move(state_->inspection);
            else if (before > after) previous_inspection_ = nullptr;
        }
        state_ = std::move(next);
        if (phase_ == Phase::starting) phase_ = Phase::studio;
    }

    if (auto &frame = updates.frame; frame && uploaded_frame_ != frame->number) {
        if (tas_ui_upload_preview(frame->width, frame->height, frame->bgra, frame->pixels.data()))
            uploaded_frame_ = frame->number;
        else message_ = std::string("Could not display the game preview. ") + tas_ui_error();
    }
}

void App::choose(TASPathDialog kind, const std::string &initial, std::function<void(const std::string &)> action) {
    if (dialog_) return;
    dialog_ = std::make_shared<DialogResult>();
    chosen_path_ = std::move(action);
    using Selection = std::shared_ptr<DialogResult>;
    tas_ui_choose_path(kind, initial.c_str(), [](void *context, const char *path, const char *error) {
        std::unique_ptr<Selection> result(static_cast<Selection *>(context));
        auto &selection = **result;
        std::lock_guard<std::mutex> lock(selection.lock);
        selection.ready = true;
        if (path) selection.path = path;
        if (error) selection.error = error;
    }, new Selection(dialog_));
}

void App::update_dialog() {
    if (!dialog_) return;
    std::string path, error;
    {
        std::lock_guard<std::mutex> lock(dialog_->lock);
        if (!dialog_->ready) return;
        path = std::move(dialog_->path);
        error = std::move(dialog_->error);
    }
    dialog_.reset();
    auto action = std::move(chosen_path_);
    try {
        if (!error.empty()) message_ = std::move(error);
        else if (!path.empty()) action(path);
    } catch (const std::exception &failure) {
        message_ = failure.what();
    }
}

void App::draw_message() const {
    if (!message_.empty()) tas_ui_note(message_.c_str());
}

bool text_field(const std::string &label, std::string &value, float width, size_t capacity) {
    std::vector<char> buffer(capacity);
    std::copy_n(value.begin(), std::min(value.size(), capacity - 1), buffer.begin());
    tas_ui_width(width);
    if (!tas_ui_input(label.c_str(), buffer.data(), buffer.size())) return false;
    value = buffer.data();
    return true;
}

bool button(const std::string &label, bool selected, float width, float height, TASButtonIcon icon) {
    return tas_ui_button(label.c_str(), selected, width, height, icon);
}

int main() {
    if (!tas_ui_open()) {
        std::fprintf(stderr, "Could not open TAS Studio. %s\n", tas_ui_error());
        return 1;
    }
    {
        App studio;
        studio.run();
    }
    tas_ui_close();
}
