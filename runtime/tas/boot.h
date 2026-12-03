#pragma once

#include <stdint.h>

uint64_t tas_boot_checkpoints(void);
void tas_boot_start(void (*boot)(const char *), const char *game_dir, uint64_t checkpoints);
