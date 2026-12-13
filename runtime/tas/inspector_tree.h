#pragma once

#include "inspector_profile.h"
#include "profile_json.h"

typedef uint64_t (*TasInspectorTrack)(bool monster, unsigned slot, uint32_t address, uint32_t vtable, uint32_t id);

// On success, the tree owns the parsed tokens for the duration of the session.
const char *tas_inspector_tree_load(ProfileJsonDocument *document, char metadata[TAS_INSPECTOR_META_BYTES]);
size_t tas_inspector_tree_write(char *json, size_t size, TasInspectorRead read, TasInspectorTrack track);
