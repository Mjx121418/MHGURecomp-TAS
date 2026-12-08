#pragma once

#include <stdbool.h>
#include <stdint.h>

bool tas_boot_configure(void);
bool tas_boot_live_input(void);
bool tas_boot_replaying(void);
bool tas_boot_native_state(void);
bool tas_boot_frontend_state(void);
void tas_boot_start(void (*boot)(const char *, bool), const char *game_dir);
