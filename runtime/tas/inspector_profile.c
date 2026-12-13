#include "inspector_profile.h"

#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform.h"
#include "profile_json.h"
#include "inspector_tree.h"

enum {
    MAX_PROFILE_BYTES = 64 << 10, MAX_GROUPS = 8, MAX_BASES = 8, MAX_FIELDS = 32,
    MAX_ROWS = 16, MAX_CONDITIONS = 8, MAX_CHOICES = 16, MAX_ID = 31, MAX_DISPLAY = 256
};

typedef enum { HUNTER, MONSTER, LARGE_MONSTER } Scope;
typedef enum { U8, I8, U16, I16, U32, I32, F32 } FieldType;
typedef enum { EQ, IN, GT } ConditionOp;

typedef struct {
    int parent;
    uint32_t offset;
} Base;

typedef struct {
    int base;
    uint32_t offset, mask;
    FieldType type;
} Field;

typedef struct {
    int field;
    ConditionOp op;
    unsigned count;
    double choices[MAX_CHOICES];
} Condition;

typedef struct {
    char id[MAX_ID + 1];
    int value, max;
    unsigned condition_count;
    Condition conditions[MAX_CONDITIONS];
} Row;

typedef struct {
    char id[MAX_ID + 1];
    Scope scope;
    unsigned base_count, field_count, row_count;
    Base bases[MAX_BASES];
    Field fields[MAX_FIELDS];
    Row rows[MAX_ROWS];
} Group;

typedef struct {
    char *next;
    size_t left;
} Writer;

static Group groups[MAX_GROUPS];
static unsigned group_count;
static bool is_tree;
static char metadata[TAS_INSPECTOR_META_BYTES];
static const char default_profile[] = {
#include "tas-inspector-default.inc"
};

static void append(Writer *writer, const char *format, ...) {
    if (!writer->left) return;
    va_list args;
    va_start(args, format);
    int count = vsnprintf(writer->next, writer->left, format, args);
    va_end(args);
    if (count < 0 || (size_t)count >= writer->left) writer->left = 0;
    else {
        writer->next += count;
        writer->left -= count;
    }
}

static bool identifier(const char *name) {
    if (!name || *name < 'a' || *name > 'z' || strlen(name) > MAX_ID) return false;
    for (const char *c = name + 1; *c; c++)
        if ((*c < 'a' || *c > 'z') && (*c < '0' || *c > '9') && *c != '_') return false;
    return true;
}

static const char *string(const ProfileJson *node) {
    return node && node->kind == PROFILE_STRING ? node->string : NULL;
}

static int find_name(const char *name, const char *const names[], unsigned count) {
    if (name) for (unsigned i = 0; i < count; i++) if (!strcmp(name, names[i])) return (int)i;
    return -1;
}

static bool collect_names(const ProfileJson *map, const char **names, unsigned *count, unsigned capacity) {
    if (!map || map->kind != PROFILE_OBJECT) return false;
    for (const ProfileJson *key = map + 1; key < map->next; key = (key + 1)->next) {
        if (*count == capacity || !identifier(key->string) || find_name(key->string, names, *count) >= 0)
            return false;
        names[(*count)++] = key->string;
    }
    return true;
}

static bool display(const ProfileJson *node) {
    return string(node) && node->length <= MAX_DISPLAY;
}

static bool bases(Group *group, const ProfileJson *map, const char **names) {
    if (!map) return true;
    unsigned count = 1;  // The runtime supplies base zero, actor.
    if (!collect_names(map, names, &count, MAX_BASES + 1)) return false;
    group->base_count = count - 1;
    const ProfileJson *key = map + 1;
    for (unsigned i = 0; i < group->base_count; i++, key = (key + 1)->next) {
        const ProfileJson *keys[2] = {0};
        Base *base = &group->bases[i];
        if (!profile_json_object(key + 1, (const char *[]){"base", "pointer_at"}, keys, 2, 2)) return false;
        base->parent = find_name(string(keys[0]), names, count);
        if (base->parent < 0 || !profile_json_offset(keys[1], &base->offset)) return false;
    }
    for (unsigned i = 1; i < count; i++) {
        unsigned steps = 0;
        int current = (int)i;
        while (current && steps++ < count) current = group->bases[current - 1].parent;
        if (current) return false;
    }
    return true;
}

static const uint8_t widths[] = {1, 1, 2, 2, 4, 4, 4};

static bool fields(Group *group, const ProfileJson *map, const char *const base_names[], const char **names) {
    if (!collect_names(map, names, &group->field_count, MAX_FIELDS)) return false;
    const ProfileJson *key = map + 1;
    for (unsigned i = 0; i < group->field_count; i++, key = (key + 1)->next) {
        const ProfileJson *keys[4] = {0};
        static const char *const types[] = {"u8", "i8", "u16", "i16", "u32", "i32", "f32"};
        Field *field = &group->fields[i];
        if (!profile_json_object(key + 1, (const char *[]){"base", "offset", "type", "mask"}, keys, 4, 3)) return false;
        field->base = find_name(string(keys[0]), base_names, group->base_count + 1);
        int type = find_name(string(keys[2]), types, sizeof types / sizeof *types);
        if (field->base < 0 || type < 0 || !profile_json_offset(keys[1], &field->offset)) return false;
        field->type = (FieldType)type;
        if (keys[3] && ((type != U8 && type != U16 && type != U32) ||
                        !profile_json_offset(keys[3], &field->mask) || !field->mask ||
                        field->mask > (UINT32_MAX >> (32 - widths[type] * 8)))) return false;
    }
    return true;
}

static bool conditions(Row *row, const Group *group, const ProfileJson *list, const char *const names[]) {
    if (!list) return true;
    if (list->kind != PROFILE_ARRAY) return false;
    for (const ProfileJson *item = list + 1; item < list->next; item = item->next) {
        const ProfileJson *keys[4] = {0};
        if (row->condition_count == MAX_CONDITIONS ||
            !profile_json_object(item, (const char *[]){"field", "eq", "in", "gt"}, keys, 4, 1) ||
            (keys[1] != NULL) + (keys[2] != NULL) + (keys[3] != NULL) != 1) return false;
        Condition *condition = &row->conditions[row->condition_count++];
        condition->field = find_name(string(keys[0]), names, group->field_count);
        if (condition->field < 0) return false;
        const Field *field = &group->fields[condition->field];
        bool boolean = field->mask != 0;
        ProfileJsonKind kind = boolean ? PROFILE_BOOL : PROFILE_NUMBER;
        if (keys[2]) {
            condition->op = IN;
            if (keys[2]->kind != PROFILE_ARRAY) return false;
            for (const ProfileJson *choice = keys[2] + 1; choice < keys[2]->next; choice = choice->next) {
                if (condition->count == MAX_CHOICES || choice->kind != kind) return false;
                condition->choices[condition->count++] = choice->number;
            }
            if (!condition->count) return false;
        } else {
            condition->op = keys[3] ? GT : EQ;
            const ProfileJson *operand = keys[3] ? keys[3] : keys[1];
            if (operand->kind != kind || (boolean && keys[3])) return false;
            condition->choices[0] = operand->number;
            condition->count = 1;
        }
        if (field->type == F32) {
            for (unsigned i = 0; i < condition->count; i++) {
                if (fabs(condition->choices[i]) > FLT_MAX) return false;
                condition->choices[i] = (float)condition->choices[i];
            }
        }
    }
    return true;
}

static const char *display_type(const Field *field) {
    if (field->mask) return "boolean";
    return field->type == F32 ? "float" : "integer";
}

static bool rows(Group *group, const ProfileJson *list, const char *const names[], Writer *writer) {
    if (list->kind != PROFILE_ARRAY) return false;
    const char *ids[MAX_ROWS];
    for (const ProfileJson *item = list + 1; item < list->next; item = item->next) {
        const ProfileJson *keys[8] = {0};
        if (group->row_count == MAX_ROWS ||
            !profile_json_object(item, (const char *[]){"id", "label", "value", "max", "unit", "precision", "delta", "when"},
                    keys, 8, 3)) return false;
        const char *id = string(keys[0]);
        uint32_t precision = 2;
        if (!identifier(id) || find_name(id, ids, group->row_count) >= 0 || !display(keys[1]) ||
            (keys[4] && !display(keys[4])) || (keys[5] && !profile_json_uint(keys[5], 6, &precision)) ||
            (keys[6] && keys[6]->kind != PROFILE_BOOL)) return false;
        Row *row = &group->rows[group->row_count];
        row->value = find_name(string(keys[2]), names, group->field_count);
        row->max = find_name(string(keys[3]), names, group->field_count);
        bool delta = keys[6] && keys[6]->number;
        if (row->value < 0 || (keys[3] && row->max < 0) ||
            (row->max >= 0 && group->fields[row->max].mask) ||
            ((keys[3] || delta) && group->fields[row->value].mask) ||
            !conditions(row, group, keys[7], names)) return false;
        strcpy(row->id, id);
        append(writer, "%s{\"id\":\"%s\",\"label\":%.*s,\"type\":\"%s\",\"precision\":%" PRIu32,
               group->row_count ? "," : "", id, (int)keys[1]->length, keys[1]->raw,
               display_type(&group->fields[row->value]), precision);
        if (row->max >= 0) append(writer, ",\"maxType\":\"%s\"", display_type(&group->fields[row->max]));
        if (keys[4]) append(writer, ",\"unit\":%.*s", (int)keys[4]->length, keys[4]->raw);
        if (delta) append(writer, ",\"delta\":true");
        append(writer, "}");
        ids[group->row_count++] = id;
    }
    return writer->left != 0;
}

static bool build_matches(const ProfileJson *node, const uint8_t build_id[32]) {
    const char *text = string(node);
    if (!text || strlen(text) != 64) return false;
    char actual[65];
    for (unsigned i = 0; i < 32; i++) snprintf(actual + i * 2, 3, "%02x", (unsigned)build_id[i]);
    for (unsigned i = 0; i < 64; i++) {
        char digit = text[i];
        if (digit >= 'A' && digit <= 'F') digit += 'a' - 'A';
        if (digit != actual[i]) return false;
    }
    return true;
}

static const char *compile_profile(const ProfileJson *root, const uint8_t build_id[32]) {
    const ProfileJson *keys[3] = {0};
    uint32_t version;
    if (!profile_json_object(root, (const char *[]){"version", "main_build_id", "groups"}, keys, 3, 3) ||
        !profile_json_uint(keys[0], 1, &version) || version != 1 || keys[2]->kind != PROFILE_ARRAY)
        return "expected an inspector profile with version 1";
    if (!build_matches(keys[1], build_id)) return "main NSO build ID does not match";
    const char *ids[MAX_GROUPS];
    unsigned scope_rows[3] = {0};
    Writer writer = {metadata, sizeof metadata};
    append(&writer, "[");
    for (const ProfileJson *item = keys[2] + 1; item < keys[2]->next; item = item->next) {
        const ProfileJson *group_keys[6] = {0};
        if (group_count == MAX_GROUPS ||
            !profile_json_object(item, (const char *[]){"id", "label", "scope", "fields", "rows", "bases"}, group_keys, 6, 5))
            return "invalid group keys or too many groups";
        const char *id = string(group_keys[0]);
        static const char *const scopes[] = {"hunter", "monster", "large_monster"};
        int scope = find_name(string(group_keys[2]), scopes, sizeof scopes / sizeof *scopes);
        if (!identifier(id) || find_name(id, ids, group_count) >= 0 || !display(group_keys[1]) || scope < 0)
            return "invalid group ID, label, or scope";
        Group *group = &groups[group_count];
        group->scope = (Scope)scope;
        strcpy(group->id, id);
        const char *base_names[MAX_BASES + 1] = {"actor"}, *field_names[MAX_FIELDS];
        if (!bases(group, group_keys[5], base_names)) return "invalid base or pointer cycle";
        if (!fields(group, group_keys[3], base_names, field_names)) return "invalid field definition";
        append(&writer, "%s{\"id\":\"%s\",\"label\":%.*s,\"rows\":[",
               group_count ? "," : "", id, (int)group_keys[1]->length, group_keys[1]->raw);
        if (!rows(group, group_keys[4], field_names, &writer)) return "invalid row or condition";
        append(&writer, "]}");
        scope_rows[scope] += group->row_count;
        if (scope_rows[HUNTER] > MAX_ROWS || scope_rows[MONSTER] + scope_rows[LARGE_MONSTER] > MAX_ROWS)
            return "too many profile rows for one actor";
        ids[group_count++] = id;
    }
    append(&writer, "]");
    return writer.left ? NULL : "profile metadata exceeds its size limit";
}

static bool load(const char *name, const char *data, size_t size, const uint8_t build_id[32]) {
    memset(groups, 0, sizeof groups);
    group_count = 0;
    is_tree = false;
    ProfileJsonDocument doc = {0};
    const char *error = "invalid JSON or document too complex";
    if (profile_json_parse(&doc, data, size)) {
        uint32_t version;
        if (!profile_json_uint(profile_json_get(doc.tokens, "version"), 2, &version) || !version)
            error = "unsupported profile version";
        else if (!build_matches(profile_json_get(doc.tokens, "main_build_id"), build_id))
            error = "main NSO build ID does not match";
        else if (version == 2) {
            error = tas_inspector_tree_load(&doc, metadata);
            is_tree = !error;
        } else error = compile_profile(doc.tokens, build_id);
    }
    profile_json_free(&doc);
    if (!error) return true;
    fprintf(stderr, "[tas] Inspector profile %s: %s\n", name, error);
    group_count = 0;
    metadata[0] = '\0';
    return false;
}

static FILE *open_override(char path[4096]) {
    const char *override = getenv("MHGU_TAS_INSPECTOR_PROFILE");
    if (override && *override) {
        FILE *file = fopen(override, "rb");
        if (!file) fprintf(stderr, "[tas] Could not open inspector profile %s: %s\n", override, strerror(errno));
        snprintf(path, 4096, "%s", override);
        return file;
    }
    if (!plat_exe_path(path, 4096)) return NULL;
    char *end = strrchr(path, '/');
#ifdef _WIN32
    char *backslash = strrchr(path, '\\');
    if (backslash && (!end || backslash > end)) end = backslash;
#endif
    static const char filename[] = "tas-inspector.json";
    if (!end || (size_t)(end + 1 - path) + sizeof filename > 4096) return NULL;
    memcpy(end + 1, filename, sizeof filename);
    FILE *file = fopen(path, "rb");
    if (!file && errno != ENOENT) fprintf(stderr, "[tas] Could not open inspector profile %s: %s\n", path, strerror(errno));
    return file;
}

void tas_inspector_load(const uint8_t build_id[32]) {
    char path[4096];
    FILE *file = open_override(path);
    if (file) {
        char *data = malloc(MAX_PROFILE_BYTES + 1);
        size_t size = data ? fread(data, 1, MAX_PROFILE_BYTES + 1, file) : 0;
        bool readable = data && !ferror(file) && size <= MAX_PROFILE_BYTES;
        fclose(file);
        if (readable) data[size] = '\0';
        else fprintf(stderr, "[tas] Could not read inspector profile %s within 64 KiB\n", path);
        bool loaded = readable && load(path, data, size, build_id);
        free(data);
        if (loaded) return;
    }
    load("built-in", default_profile, sizeof default_profile - 1, build_id);
}

const char *tas_inspector_metadata(void) {
    return is_tree || group_count ? metadata : NULL;
}

bool tas_inspector_is_tree(void) { return is_tree; }

static bool word(TasInspectorRead read, uint32_t base, uint32_t offset, uint32_t size, uint32_t *value) {
    uint8_t bytes[4];
    if (!base || (uint64_t)base + offset + size > UINT64_C(0x100000000) ||
        !read(base, offset, bytes, size)) return false;
    *value = 0;
    for (uint32_t i = 0; i < size; i++) *value |= (uint32_t)bytes[i] << (i * 8);
    return true;
}

static uint32_t resolve(const Group *group, int index, uint32_t addresses[], bool known[], TasInspectorRead read) {
    if (known[index]) return addresses[index];
    const Base *base = &group->bases[index - 1];
    uint32_t parent = resolve(group, base->parent, addresses, known, read);
    word(read, parent, base->offset, 4, &addresses[index]);
    known[index] = true;
    return addresses[index];
}

typedef struct {
    double number;
    bool available;
} Sample;

static Sample sample(const Field *field, uint32_t address, TasInspectorRead read) {
    uint32_t value;
    if (!word(read, address, field->offset, widths[field->type], &value)) return (Sample){0};
    if (field->mask) return (Sample){(value & field->mask) != 0, true};
    switch (field->type) {
    case F32: {
        float result;
        memcpy(&result, &value, sizeof result);
        return (Sample){result, isfinite(result)};
    }
    case I8: case I16: case I32: {
        uint64_t modulus = UINT64_C(1) << (widths[field->type] * 8);
        int64_t result = value;
        if (value >= modulus / 2) result -= (int64_t)modulus;
        return (Sample){(double)result, true};
    }
    default: return (Sample){value, true};
    }
}

static bool visible(const Row *row, const Sample values[]) {
    if (!values[row->value].available || (row->max >= 0 && !values[row->max].available)) return false;
    for (unsigned i = 0; i < row->condition_count; i++) {
        const Condition *condition = &row->conditions[i];
        Sample field = values[condition->field];
        if (!field.available) return false;
        if (condition->op == GT) {
            if (field.number <= condition->choices[0]) return false;
        } else {
            unsigned match = 0;
            while (match < condition->count && field.number != condition->choices[match]) match++;
            if (match == condition->count) return false;
        }
    }
    return true;
}

static void write_sample(Writer *writer, const Field *field, Sample value) {
    if (field->mask) append(writer, "%s", value.number ? "true" : "false");
    else if (field->type == F32) append(writer, "%.17g", value.number);
    else append(writer, "%" PRId64, (int64_t)value.number);
}

bool tas_inspector_actor(char json[TAS_INSPECTOR_ACTOR_BYTES], uint32_t actor, bool enemy,
                         bool large, TasInspectorRead read) {
    if (!group_count) return false;
    Writer writer = {json, TAS_INSPECTOR_ACTOR_BYTES};
    bool any = false;
    for (unsigned i = 0; i < group_count; i++) {
        const Group *group = &groups[i];
        bool monster_group = group->scope != HUNTER;
        if (monster_group != enemy || (group->scope == LARGE_MONSTER && !large) || !group->row_count)
            continue;
        uint32_t addresses[MAX_BASES + 1] = {actor};
        bool known[MAX_BASES + 1] = {true};
        Sample values[MAX_FIELDS];
        for (unsigned j = 0; j < group->field_count; j++) {
            const Field *field = &group->fields[j];
            values[j] = sample(field, resolve(group, field->base, addresses, known, read), read);
        }
        bool any_row = false;
        for (unsigned j = 0; j < group->row_count; j++) {
            const Row *row = &group->rows[j];
            if (!visible(row, values)) continue;
            if (!any_row) append(&writer, "%s\"%s\":{", any ? "," : "{", group->id);
            append(&writer, "%s\"%s\":[", any_row ? "," : "", row->id);
            write_sample(&writer, &group->fields[row->value], values[row->value]);
            if (row->max >= 0) {
                append(&writer, ",");
                write_sample(&writer, &group->fields[row->max], values[row->max]);
            }
            append(&writer, "]");
            any_row = true;
        }
        if (any_row) {
            append(&writer, "}");
            any = true;
        }
    }
    if (any) append(&writer, "}");
    return any && writer.left;
}
