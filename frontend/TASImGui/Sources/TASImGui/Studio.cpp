#include "App.h"
#include "imgui.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <limits>

namespace {
constexpr const char *pad_labels[] = {"A", "B", "X", "Y", "L3", "R3", "L", "R", "ZL", "ZR", "+", "-",
                                      "Left", "Up", "Right", "Down"};
constexpr TASButtonIcon direction_icons[] = {TAS_ARROW_LEFT, TAS_ARROW_UP, TAS_ARROW_RIGHT, TAS_ARROW_DOWN};
constexpr float gap = 8, button_width = 36, button_height = 32, stick_size = 92;
constexpr float opposing_button_gap = button_height + 2 * gap;
constexpr float cross_width = 2 * button_width + opposing_button_gap;
constexpr float group_width(float content) { return content + 2 * gap; }
constexpr float side_width = group_width(button_width) + gap + group_width(stick_size);
constexpr float pads_width = 2 * group_width(cross_width) + gap;
constexpr float controller_width = 2 * (side_width + gap) + pads_width;
}

void App::draw_studio() {
    if (!state_) return;
    const auto &state = *state_;
    draw_toolbar(state);
    draw_message();
    tas_ui_gap();

    const float width = tas_ui_available_width();
    const float panes_width = width - gap;
    const auto &style = ImGui::GetStyle();
    const float panel_insets = 2 * style.WindowPadding.x + style.ScrollbarSize;
    const float min_preview_width = std::max(pads_width, 2 * side_width + gap) + panel_insets;
    const float min_inspector_width = 180;
    const float default_inspector_width = std::min({320.f, width * 0.30f,
        std::max(min_inspector_width, panes_width - controller_width - panel_insets)});
    float inspector_width = std::clamp(inspector_width_.value_or(default_inspector_width),
                                       min_inspector_width, panes_width - min_preview_width);
    float preview_width = panes_width - inspector_width;
    if (tas_ui_vertical_splitter("Studio panes", gap, &preview_width, &inspector_width,
                                 min_preview_width, min_inspector_width))
        inspector_width_ = inspector_width;

    const ImVec2 pane_padding = style.WindowPadding;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pane_padding.x, 0));
    tas_ui_begin_panel("Preview and controls", preview_width, 0, false);
    ImGui::PopStyleVar();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + pane_padding.y);

    constexpr float keyboard_bottom_inset = 4;
    const float keyboard_height = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing() +
                                  keyboard_bottom_inset;
    if (ImGui::BeginChild("Preview and controller", ImVec2(0, -keyboard_height))) {
        const float controls = tas_ui_available_width() >= controller_width ? 280 : 480;
        tas_ui_preview(std::max(tas_ui_available_height() - controls, 180.f));
        tas_ui_heading("Controller");
        const bool editable = state.live && !state.pending && !waiting_for_state_file_;
        tas_ui_disable(!editable);
        const auto before = input_;
        draw_controller(state.live);
        if (editable && before != input_) session_.set_input(input_);
        tas_ui_enable();
    }
    ImGui::EndChild();
    draw_keyboard(state);
    tas_ui_end_panel();

    ImGui::SameLine(0, gap);
    tas_ui_begin_panel("Inspector", 0, 0, true);
    draw_inspector(state, previous_inspection_);
    tas_ui_end_panel();
}

void App::draw_toolbar(const tas::State &state) {
    const bool can_pause = !state.pending && (state.mode == "running" || state.mode == "stepping");
    const bool ready = !waiting_for_state_file_ && !dialog_;
    std::string mode = state.mode;
    if (!mode.empty()) mode[0] = char(std::toupper(static_cast<unsigned char>(mode[0])));
    const auto title = "Checkpoint " + std::to_string(state.checkpoint) + "   " + mode;
    tas_ui_heading(title.c_str());

    const auto &style = ImGui::GetStyle();
    const auto label_width = [](const char *label) { return ImGui::CalcTextSize(label).x; };
    const auto toolbar_button_width = [&](const char *label) { return label_width(label) + 2 * style.FramePadding.x; };
    const auto actions_width = [&] {
        float width = toolbar_button_width("Export Movie") + style.ItemSpacing.x + toolbar_button_width("Close Session");
        if (state.supports_states)
            width += toolbar_button_width("Save State") + toolbar_button_width("Load State") + 2 * style.ItemSpacing.x;
        return width;
    };
    float frames_width = 70;
    const auto controls_width = [&] {
        return toolbar_button_width("Resume (P)") + toolbar_button_width("Step") + frames_width +
               style.ItemInnerSpacing.x + label_width("Frames") + 2 * style.ItemSpacing.x;
    };
    const float toolbar_width = tas_ui_available_width();
    const bool compact = controls_width() + style.ItemSpacing.x + actions_width() > toolbar_width;
    if (compact) {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6, style.FramePadding.y));
        frames_width = 64;
    }
    const bool can_branch = state.can_branch();
    const bool branch_on_row = can_branch && controls_width() + toolbar_button_width("Record from Here") +
                               2 * style.ItemSpacing.x + actions_width() <= toolbar_width;

    tas_ui_disable(!ready);
    tas_ui_disable(!can_pause && !state.can_advance());
    if ((button(can_pause ? "Pause (P)" : "Resume (P)") || tas_ui_key_pressed('P')) && ready) {
        if (can_pause) session_.control(tas::Command::pause);
        else if (state.can_advance()) {
            if (state.live) session_.set_input(input_);
            session_.control(tas::Command::resume);
        }
    }
    tas_ui_enable();

    tas_ui_same_line();
    tas_ui_disable(!state.can_advance());
    bool counted = button("Step");
    bool single = tas_ui_key_pressed('N');
    if ((counted || single) && state.can_advance() && ready) {
        if (state.live) session_.set_input(input_);
        session_.step(single ? 1 : step_count());
    }
    tas_ui_enable();
    tas_ui_same_line();
    text_field("Frames", step_text_, frames_width, 24);
    if (tas_ui_deactivated()) step_text_ = std::to_string(step_count());

    if (branch_on_row) {
        tas_ui_same_line();
        if (button("Record from Here", true)) session_.branch();
    }

    tas_ui_same_line();
    tas_ui_offset(std::max(0.f, tas_ui_available_width() - actions_width()));
    tas_ui_disable(state.mode != "paused" || state.pending || !state.can_export);
    if (button("Export Movie")) {
        choose(TAS_SAVE_FILE, "recording.bin", [this](const std::string &path) {
            if (phase_ == Phase::studio) session_.export_movie(tas::absolute_path(path));
        });
    }
    tas_ui_enable();

    if (state.supports_states) {
        tas_ui_same_line();
        tas_ui_disable(!state.can_save());
        if (button("Save State")) {
            choose(TAS_SAVE_FILE, "Checkpoint " + std::to_string(state.checkpoint) + ".mhgu-state", [this](const std::string &path) {
                if (phase_ != Phase::studio) return;
                auto output = tas::absolute_path(path);
                waiting_for_state_file_ = true;
                message_ = "Saving state...";
                session_.save_state(std::move(output));
            });
        }
        tas_ui_same_line();
        if (button("Load State")) {
            choose(TAS_OPEN_FOLDER, "", [this](const std::string &path) {
                if (phase_ != Phase::studio || !active_launch_) return;
                auto folder = tas::absolute_path(path);
                tas::read_state_boot(folder);
                restart_ = active_launch_;
                restart_->state = std::move(folder);
                restart_->movie.clear();
                stop();
            });
        }
        tas_ui_enable();
    }
    tas_ui_same_line();
    if (button("Close Session")) stop();
    if (can_branch && !branch_on_row && button("Record from Here", true)) session_.branch();
    tas_ui_enable();
    if (compact) ImGui::PopStyleVar();
}

uint32_t App::step_count() const {
    uint32_t frames = 0;
    const auto end = step_text_.data() + step_text_.size();
    const auto result = std::from_chars(step_text_.data(), end, frames);
    if (result.ptr == end) {
        if (result.ec == std::errc::result_out_of_range) return std::numeric_limits<uint32_t>::max();
        if (result.ec == std::errc()) return std::max(frames, uint32_t(1));
    }
    return 1;
}

void App::draw_controller(bool live) {
    const float available = tas_ui_available_width();
    const bool wide = available >= controller_width;
    const auto center = [available](float width) {
        tas_ui_offset(std::max(0.f, (available - width) * 0.5f));
    };
    const auto left_controls = [this] {
        shoulder(8, 6);
        tas_ui_same_line();
        stick("Left stick", 0, 4);
    };
    const auto right_controls = [this] {
        stick("Right stick", 2, 5);
        tas_ui_same_line();
        shoulder(9, 7);
    };

    center(wide ? controller_width : pads_width);
    if (wide) {
        left_controls();
        tas_ui_same_line();
    }

    ImGui::BeginGroup();
    tas_ui_offset((pads_width - group_width(cross_width)) * 0.5f);
    tas_ui_begin_control_group("Plus and minus", cross_width, gap);
    pad_button(11);
    ImGui::SameLine(0, opposing_button_gap);
    pad_button(10);
    tas_ui_end_panel();
    cross(13, 12, 14, 15);
    tas_ui_same_line();
    cross(2, 3, 0, 1);
    if (live && input_ != tas::Input{}) {
        constexpr const char *label = "Clear Input";
        const float width = ImGui::CalcTextSize(label).x + 2 * ImGui::GetStyle().FramePadding.x;
        tas_ui_offset((pads_width - width) * 0.5f);
        if (button(label)) adopt_input({});
    }
    ImGui::EndGroup();

    if (wide) tas_ui_same_line();
    else {
        center(2 * side_width + gap);
        left_controls();
        tas_ui_same_line();
    }
    right_controls();
}

void App::shoulder(int first, int second) {
    tas_ui_begin_control_group(pad_labels[first], button_width, gap);
    pad_button(first);
    pad_button(second);
    tas_ui_end_panel();
}

void App::cross(int top, int left, int right, int bottom) {
    const auto id = "Pad " + std::to_string(top);
    tas_ui_begin_control_group(id.c_str(), cross_width, gap);
    const float center = (cross_width - button_width) * 0.5f;
    tas_ui_offset(center);
    pad_button(top);
    pad_button(left);
    ImGui::SameLine(0, opposing_button_gap);
    pad_button(right);
    tas_ui_offset(center);
    pad_button(bottom);
    tas_ui_end_panel();
}

void App::stick(const char *name, int axis, int press) {
    tas_ui_begin_control_group(name, stick_size, gap);
    int x = input_.sticks[axis], y = input_.sticks[axis + 1];
    if (tas_ui_stick(name, &x, &y, stick_size)) {
        input_.sticks[axis] = int16_t(x);
        input_.sticks[axis + 1] = int16_t(y);
        stick_text_[axis] = std::to_string(x);
        stick_text_[axis + 1] = std::to_string(y);
    }
    const auto padding = ImGui::GetStyle().FramePadding;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x, padding.y + 3));
    axis_field("X", axis);
    axis_field("Y", axis + 1);
    ImGui::PopStyleVar();
    tas_ui_offset((stick_size - button_width) * 0.5f);
    pad_button(press);
    tas_ui_end_panel();
}

void App::axis_field(const char *label, int axis) {
    auto &text = stick_text_[axis];
    auto &value = input_.sticks[axis];
    const float width = stick_size - ImGui::CalcTextSize(label).x - ImGui::GetStyle().ItemInnerSpacing.x;
    if (text_field(label, text, width, 20)) {
        int parsed = 0;
        const auto end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, parsed);
        if (result.ptr == end) {
            if (result.ec == std::errc()) value = int16_t(std::clamp(parsed, -32767, 32767));
            else if (result.ec == std::errc::result_out_of_range) value = text.front() == '-' ? -32767 : 32767;
        }
    }
    if (tas_ui_deactivated()) {
        if (text.empty() || text == "-") value = 0;
        text = std::to_string(value);
    }
}

void App::pad_button(int index) {
    const uint16_t bit = uint16_t(1) << index;
    const auto icon = index >= 12 ? direction_icons[index - 12] : TAS_BUTTON_TEXT;
    if (button(pad_labels[index], (input_.buttons & bit) != 0, button_width, button_height, icon))
        input_.buttons ^= bit;
}

void App::draw_keyboard(const tas::State &state) {
    const bool ready = keyboard_id_ && state.live && !state.pending && !waiting_for_state_file_ &&
                       (state.mode == "paused" || state.mode == "running");
    const auto &queued = state.queued_keyboard;
    const int selected = keyboard_id_ && queued.is_object() && queued.value("prompt", 0u) == keyboard_id_ ?
                         queued.value("action", 0) : 0;
    constexpr const char *actions[] = {"Set Text", "Confirm", "Cancel"};
    const auto &style = ImGui::GetStyle();
    float action_width = 3 * style.ItemSpacing.x;
    for (const auto *label : actions) action_width += ImGui::CalcTextSize(label).x + 2 * style.FramePadding.x;

    tas_ui_text("Software keyboard");
    tas_ui_disable(!ready);
    ImGui::PushID(int(keyboard_id_));
    text_field("##Software keyboard", keyboard_text_, tas_ui_available_width() - action_width, 2000);
    for (uint8_t action = 1; action <= 3; action++) {
        tas_ui_same_line();
        if (button(actions[action - 1], selected == action))
            session_.keyboard(keyboard_id_, selected == action ? 0 : action, keyboard_text_);
    }
    ImGui::PopID();
    tas_ui_enable();
}
