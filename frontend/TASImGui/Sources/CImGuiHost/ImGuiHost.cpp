#include "ImGuiHost.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

namespace {
SDL_Window *window;
SDL_Renderer *renderer;
SDL_Texture *preview;
int preview_width, preview_height;

struct PickPath {
    TASPathCallback callback;
    void *context;
    std::string initial_path;
};

void SDLCALL picked_path(void *userdata, const char *const *paths, int) {
    std::unique_ptr<PickPath> picker(static_cast<PickPath *>(userdata));
    picker->callback(picker->context, paths ? paths[0] : nullptr, paths ? nullptr : SDL_GetError());
}

void set_style() {
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.FontSizeBase = 17;
    style.WindowPadding = ImVec2(16, 14);
    style.FramePadding = ImVec2(8, 5);
    style.ItemSpacing = ImVec2(8, 8);
    style.ChildRounding = 8;
    style.FrameRounding = 5;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(.085f, .10f, .125f, 1);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(.11f, .13f, .155f, 1);
    style.Colors[ImGuiCol_Button] = ImVec4(.15f, .19f, .25f, 1);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(.22f, .30f, .41f, 1);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(.23f, .43f, .70f, 1);
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(.62f, .67f, .75f, 1);
}
}

bool tas_ui_open(void) {
    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) return false;
    if (!SDL_CreateWindowAndRenderer("MHGU TAS Studio (ImGui)", 1220, 850,
                                     SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY,
                                     &window, &renderer)) return false;
    SDL_SetWindowMinimumSize(window, 820, 660);
    SDL_SetRenderVSync(renderer, 1);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    set_style();
    if (!ImGui_ImplSDL3_InitForSDLRenderer(window, renderer)) return SDL_SetError("Could not initialize ImGui input.");
    if (!ImGui_ImplSDLRenderer3_Init(renderer)) return SDL_SetError("Could not initialize ImGui rendering.");
    return true;
}

bool tas_ui_begin(void) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        ImGui_ImplSDL3_ProcessEvent(&event);
        if (event.type == SDL_EVENT_QUIT ||
            (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window)))
            return false;
    }
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::Begin("MHGU TAS Studio", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus);
    return true;
}

void tas_ui_end(void) {
    ImGui::End();
    ImGui::Render();
    const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
    SDL_SetRenderScale(renderer, scale.x, scale.y);
    SDL_SetRenderDrawColor(renderer, 20, 23, 28, 255);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
    SDL_RenderPresent(renderer);
}

void tas_ui_close(void) {
    tas_ui_clear_preview();
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplSDLRenderer3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
}

const char *tas_ui_error(void) { return SDL_GetError(); }
void tas_ui_text(const char *text) { ImGui::TextUnformatted(text); }
void tas_ui_note(const char *text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}
void tas_ui_heading(const char *text) { ImGui::SeparatorText(text); }
void tas_ui_same_line(void) { ImGui::SameLine(); }
void tas_ui_offset(float offset) { ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offset); }
void tas_ui_gap(void) { ImGui::Spacing(); }
void tas_ui_separator(void) { ImGui::Separator(); }
void tas_ui_width(float width) { ImGui::SetNextItemWidth(width); }
float tas_ui_available_width(void) { return ImGui::GetContentRegionAvail().x; }
float tas_ui_available_height(void) { return ImGui::GetContentRegionAvail().y; }
bool tas_ui_vertical_splitter(const char *id, float gap, float *left_width, float *right_width,
                              float min_left_width, float min_right_width) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float center = origin.x + *left_width + gap * .5f;
    const ImRect bar(center - 1, origin.y, center + 1, origin.y + tas_ui_available_height());
    ImGui::SplitterBehavior(bar, ImGui::GetID(id), ImGuiAxis_X, left_width, right_width,
                            min_left_width, min_right_width, gap * .5f - 1);
    return ImGui::IsItemEdited();
}
void tas_ui_begin_panel(const char *id, float width, float height, bool scrollbar) {
    ImGuiChildFlags flags = ImGuiChildFlags_Borders;
    if (height < 0) {
        height = 0;
        flags |= ImGuiChildFlags_AutoResizeY;
    }
    ImGui::BeginChild(id, ImVec2(width, height), flags,
                      scrollbar ? 0 : ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}
void tas_ui_begin_control_group(const char *id, float content_width, float padding) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
    ImGui::BeginChild(id, ImVec2(content_width + 2 * padding, 0),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
}
void tas_ui_end_panel(void) { ImGui::EndChild(); }
bool tas_ui_section(const char *label) {
    return ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_DefaultOpen);
}
bool tas_ui_inspector_section(const char *label, const char *id, bool open) {
    const auto title = std::string(label) + "###" + id;
    return ImGui::CollapsingHeader(title.c_str(), open ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
}
void tas_ui_disable(bool disabled) { ImGui::BeginDisabled(disabled); }
void tas_ui_enable(void) { ImGui::EndDisabled(); }

bool tas_ui_button(const char *label, bool selected, float width, float height, enum TASButtonIcon icon) {
    if (selected) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.18f, .39f, .69f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.25f, .48f, .80f, 1));
    }
    constexpr ImGuiDir arrows[] = {ImGuiDir_None, ImGuiDir_Left, ImGuiDir_Up, ImGuiDir_Right, ImGuiDir_Down};
    const ImVec2 size(width, height);
    const bool clicked = icon == TAS_BUTTON_TEXT ? ImGui::Button(label, size) : ImGui::ArrowButtonEx(label, arrows[icon], size);
    if (selected) ImGui::PopStyleColor(2);
    return clicked;
}
bool tas_ui_choice(const char *label, int *selected, const char *items) {
    return ImGui::Combo(label, selected, items);
}
bool tas_ui_input(const char *label, char *value, size_t capacity) {
    return ImGui::InputText(label, value, capacity);
}
bool tas_ui_deactivated(void) { return ImGui::IsItemDeactivated(); }
bool tas_ui_key_pressed(char key) {
    const ImGuiIO &io = ImGui::GetIO();
    return !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt && !io.KeySuper &&
           key >= 'A' && key <= 'Z' && ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_A + key - 'A'), false);
}

bool tas_ui_stick(const char *label, int *x, int *y, float size) {
    const ImVec2 top = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(label, ImVec2(size, size));
    const ImVec2 center(top.x + size * .5f, top.y + size * .5f);
    const float radius = size * .5f - 7;
    bool changed = false;
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(0)) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const int next_x = static_cast<int>(std::lround(std::clamp((mouse.x - center.x) / radius, -1.f, 1.f) * 32767));
        const int next_y = static_cast<int>(std::lround(std::clamp((center.y - mouse.y) / radius, -1.f, 1.f) * 32767));
        changed = next_x != *x || next_y != *y;
        *x = next_x;
        *y = next_y;
    }
    ImDrawList *draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(top, ImVec2(top.x + size, top.y + size), IM_COL32(19, 25, 36, 255), 5);
    draw->AddLine(ImVec2(center.x, top.y + 5), ImVec2(center.x, top.y + size - 5), IM_COL32(61, 74, 95, 255));
    draw->AddLine(ImVec2(top.x + 5, center.y), ImVec2(top.x + size - 5, center.y), IM_COL32(61, 74, 95, 255));
    draw->AddCircle(center, radius, IM_COL32(61, 74, 95, 255));
    draw->AddCircleFilled(ImVec2(center.x + *x * radius / 32767, center.y - *y * radius / 32767),
                          6, IM_COL32(85, 160, 255, 255));
    return changed;
}

void tas_ui_clear_preview(void) {
    if (preview) SDL_DestroyTexture(preview);
    preview = nullptr;
    preview_width = preview_height = 0;
}

bool tas_ui_upload_preview(int width, int height, bool bgra, const void *pixels) {
    const auto format = bgra ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32;
    if (!preview || preview_width != width || preview_height != height || preview->format != format) {
        tas_ui_clear_preview();
        preview = SDL_CreateTexture(renderer, format, SDL_TEXTUREACCESS_STREAMING, width, height);
        if (!preview) return false;
        SDL_SetTextureBlendMode(preview, SDL_BLENDMODE_NONE);
        preview_width = width;
        preview_height = height;
    }
    return SDL_UpdateTexture(preview, nullptr, pixels, width * 4);
}

void tas_ui_preview(float maximum_height) {
    const float available = ImGui::GetContentRegionAvail().x;
    const float aspect = 16.f / 9.f;
    const float width = std::min(available, maximum_height * aspect);
    const float height = width / aspect;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (available - width) * .5f);
    if (preview) {
        ImGui::Image((ImTextureID)(uintptr_t)preview, ImVec2(width, height));
    } else {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height),
                                                 IM_COL32(12, 16, 23, 255), 5);
        constexpr const char *waiting = "Waiting for a game frame";
        const ImVec2 text = ImGui::CalcTextSize(waiting);
        ImGui::GetWindowDrawList()->AddText(ImVec2(pos.x + (width - text.x) * .5f, pos.y + (height - text.y) * .5f),
                                            ImGui::GetColorU32(ImGuiCol_TextDisabled), waiting);
        ImGui::Dummy(ImVec2(width, height));
    }
}

void tas_ui_choose_path(enum TASPathDialog dialog, const char *initial_path, TASPathCallback callback, void *context) {
    auto *picker = new PickPath{callback, context, initial_path ? initial_path : ""};
    const char *initial = picker->initial_path.empty() ? nullptr : picker->initial_path.c_str();
    switch (dialog) {
    case TAS_OPEN_FOLDER: SDL_ShowOpenFolderDialog(picked_path, picker, window, initial, false); break;
    case TAS_SAVE_FILE: SDL_ShowSaveFileDialog(picked_path, picker, window, nullptr, 0, initial); break;
    default: SDL_ShowOpenFileDialog(picked_path, picker, window, nullptr, 0, initial, false); break;
    }
}
