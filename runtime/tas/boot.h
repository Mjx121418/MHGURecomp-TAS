#pragma once

#include <stdbool.h>

bool tas_boot_configure(void);
bool tas_boot_live_input(void);
void tas_boot_start(void (*boot)(const char *), const char *game_dir);
