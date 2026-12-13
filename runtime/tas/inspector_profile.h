#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { TAS_INSPECTOR_ACTOR_BYTES = 2048, TAS_INSPECTOR_META_BYTES = 32768 };
typedef bool (*TasInspectorRead)(uint32_t base, uint32_t offset, void *out, uint32_t size);

void tas_inspector_load(const uint8_t main_build_id[32]);
const char *tas_inspector_metadata(void);
bool tas_inspector_is_tree(void);
bool tas_inspector_actor(char json[TAS_INSPECTOR_ACTOR_BYTES], uint32_t actor, bool enemy,
                         bool large, TasInspectorRead read);
