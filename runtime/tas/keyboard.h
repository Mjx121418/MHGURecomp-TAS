#pragma once

#include <stdio.h>

#include "../textinput.h"

typedef struct {
    uint32_t prompt;
    int event;
    char text[TEXTINPUT_CAPACITY];
} TasKeyboardInput;

enum { TAS_MOVIE_LIMIT = 64 << 20, TAS_KEYBOARD_EVENT_HEADER = 16 };

void tas_keyboard_begin_live(uint64_t interval);
void tas_keyboard_begin_replay(uint32_t interval);
void tas_keyboard_end_interval(void);
int tas_keyboard_poll(char *text, size_t size, int *chars);
void tas_keyboard_write_inspection(FILE *out);

// The event stream is stored after the controller packets.
uint32_t tas_keyboard_size(void);
const uint8_t *tas_keyboard_events(void);
bool tas_keyboard_read(FILE *file, uint32_t size, uint32_t intervals);
void tas_keyboard_branch(uint32_t intervals);
bool tas_keyboard_checkpoint(FILE *file, uint32_t intervals, bool restore);
