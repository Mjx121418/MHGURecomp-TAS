#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    PROFILE_OBJECT, PROFILE_ARRAY, PROFILE_STRING, PROFILE_NUMBER, PROFILE_BOOL, PROFILE_NULL
} ProfileJsonKind;

// Preorder tokens. In an object each key's token is followed by its value.
typedef struct ProfileJson ProfileJson;
struct ProfileJson {
    ProfileJsonKind kind;
    const ProfileJson *next;
    const char *raw, *string;
    size_t length;
    double number;
};

typedef struct {
    ProfileJson *tokens;
    char *strings;
} ProfileJsonDocument;

bool profile_json_parse(ProfileJsonDocument *doc, const char *text, size_t length);
void profile_json_free(ProfileJsonDocument *doc);

const ProfileJson *profile_json_get(const ProfileJson *object, const char *key);
bool profile_json_object(const ProfileJson *node, const char *const keys[], const ProfileJson **out,
                         unsigned count, unsigned required);
bool profile_json_uint(const ProfileJson *node, uint32_t limit, uint32_t *result);
bool profile_json_offset(const ProfileJson *node, uint32_t *result);
