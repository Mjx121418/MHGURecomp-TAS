#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool tas_ui_open(void);
bool tas_ui_begin(void);
void tas_ui_end(void);
void tas_ui_close(void);
const char *tas_ui_error(void);

void tas_ui_text(const char *text);
void tas_ui_note(const char *text);
void tas_ui_heading(const char *text);
void tas_ui_same_line(void);
void tas_ui_gap(void);
void tas_ui_offset(float offset);
void tas_ui_separator(void);
void tas_ui_width(float width);
float tas_ui_available_width(void);
float tas_ui_available_height(void);
bool tas_ui_vertical_splitter(const char *id, float gap, float *left_width, float *right_width,
                              float min_left_width, float min_right_width);
void tas_ui_begin_panel(const char *id, float width, float height, bool scrollbar);
void tas_ui_begin_control_group(const char *id, float content_width, float padding);
void tas_ui_end_panel(void);
bool tas_ui_section(const char *label);
bool tas_ui_inspector_section(const char *label, const char *id, bool open);
void tas_ui_disable(bool disabled);
void tas_ui_enable(void);
enum TASButtonIcon {
    TAS_BUTTON_TEXT,
    TAS_ARROW_LEFT,
    TAS_ARROW_UP,
    TAS_ARROW_RIGHT,
    TAS_ARROW_DOWN
};
bool tas_ui_button(const char *label, bool selected, float width, float height, enum TASButtonIcon icon);
bool tas_ui_choice(const char *label, int *selected, const char *items);
bool tas_ui_input(const char *label, char *value, size_t capacity);
bool tas_ui_deactivated(void);
bool tas_ui_key_pressed(char key);
bool tas_ui_stick(const char *label, int *x, int *y, float size);

bool tas_ui_upload_preview(int width, int height, bool bgra, const void *pixels);
void tas_ui_clear_preview(void);
void tas_ui_preview(float maximum_height);

enum TASPathDialog {
    TAS_OPEN_FILE,
    TAS_OPEN_FOLDER,
    TAS_SAVE_FILE
};
typedef void (*TASPathCallback)(void *context, const char *path, const char *error);
void tas_ui_choose_path(enum TASPathDialog dialog, const char *initial_path, TASPathCallback callback, void *context);

#ifdef __cplusplus
}
#endif
