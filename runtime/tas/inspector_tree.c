#include "inspector_tree.h"

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

enum {
    MAX_TYPES = 128, MAX_FIELDS = 512, MAX_ITEMS = 64, MAX_DEPTH = 24, MAX_RULE_DEPTH = 8,
    MAX_NODES = 8192, READ_CACHE_SIZE = 512
};

typedef enum { U8, I8, U16, I16, U32, I32, F32, STRUCT, POINTER, LIST } Kind;
typedef enum { NO_TRACK, HUNTER, MONSTER } Track;

typedef struct Type Type;
typedef struct {
    const char *id;
    uint32_t offset, mask;
    const Type *type;
    const ProfileJson *when, *view;
} Field;

struct Type {
    Kind kind;
    const char *name;
    const ProfileJson *when, *view;
    union {
        struct { unsigned start, count; } fields;
        const Type *target;
        struct {
            const Type *element;
            const char *count_ref, *identity;
            uint32_t count, stride, offset;
            Track track;
        } list;
    };
};

typedef struct {
    char *at;
    size_t left;
} Out;

static struct {
    ProfileJsonDocument document;
    Type types[MAX_TYPES];
    Field fields[MAX_FIELDS];
    unsigned types_count, fields_count, roles;
    const Type *root;
} tree;

static const char *const scalar_names[] = {"u8", "i8", "u16", "i16", "u32", "i32", "f32"};
static const uint8_t scalar_width[] = {1, 1, 2, 2, 4, 4, 4};

static void write_json(Out *out, const char *format, ...) {
    if (!out->left) return;
    va_list args;
    va_start(args, format);
    int count = vsnprintf(out->at, out->left, format, args);
    va_end(args);
    if (count < 0 || (size_t)count >= out->left) out->left = 0;
    else {
        out->at += count;
        out->left -= (size_t)count;
    }
}

static const char *string(const ProfileJson *node) {
    return node && node->kind == PROFILE_STRING ? node->string : NULL;
}

static bool equals(const ProfileJson *node, const char *text) {
    const char *value = string(node);
    return value && !strcmp(value, text);
}

static bool name(const char *id) {
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static const char rest[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    return id && *id && strchr(letters, *id) && strlen(id) <= 31 && strspn(id, rest) == strlen(id);
}

static const Type *named(const char *id) {
    if (!id) return NULL;
    for (unsigned i = 0; i < tree.types_count; i++)
        if (tree.types[i].name && !strcmp(tree.types[i].name, id)) return &tree.types[i];
    return NULL;
}

static bool path(const char *ref) {
    static const char chars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$@";
    return ref && *ref && strlen(ref) <= 127 && strspn(ref, chars) == strlen(ref) &&
           *ref != '.' && ref[strlen(ref) - 1] != '.' && !strstr(ref, "..");
}

static bool operand(const ProfileJson *node) {
    if (node->kind == PROFILE_NUMBER || node->kind == PROFILE_BOOL) return true;
    const ProfileJson *keys[1] = {0};
    return profile_json_object(node, (const char *[]){"ref"}, keys, 1, 1) && path(string(keys[0]));
}

static bool rule(const ProfileJson *node, unsigned depth) {
    if (!node) return true;
    if (depth >= MAX_RULE_DEPTH) return false;
    const ProfileJson *keys[10] = {0};
    if (!profile_json_object(node, (const char *[]){"all", "any", "ref", "eq", "ne", "lt", "le", "gt", "ge", "in"},
                             keys, 10, 0)) return false;
    unsigned count = 0;
    for (unsigned i = 0; i < 10; i++) count += keys[i] != NULL;
    if (keys[0] || keys[1]) {
        const ProfileJson *list = keys[0] ? keys[0] : keys[1];
        if (count != 1 || list->kind != PROFILE_ARRAY || list + 1 == list->next) return false;
        for (const ProfileJson *item = list + 1; item < list->next; item = item->next)
            if (!rule(item, depth + 1)) return false;
        return true;
    }
    if (count != 2 || !path(string(keys[2]))) return false;
    if (keys[9]) {
        const ProfileJson *list = keys[9];
        if (list->kind != PROFILE_ARRAY || list + 1 == list->next) return false;
        for (const ProfileJson *item = list + 1; item < list->next; item = item->next)
            if (!operand(item)) return false;
        return true;
    }
    for (unsigned i = 3; i < 9; i++) if (keys[i]) return operand(keys[i]);
    return false;
}

static bool view(const ProfileJson *node) {
    if (!node) return true;
    const ProfileJson *keys[11] = {0};
    if (!profile_json_object(node, (const char *[]){"label", "layout", "separator", "prefix", "suffix", "text", "empty",
                                                    "format", "precision", "open", "delta"}, keys, 11, 0)) return false;
    for (unsigned i = 0; i < 8; i++)
        if (keys[i] && (!string(keys[i]) || keys[i]->length > 256)) return false;
    if (keys[1] && !equals(keys[1], "stack") && !equals(keys[1], "inline") &&
        !equals(keys[1], "section") && !equals(keys[1], "hidden")) return false;
    if (keys[7] && !equals(keys[7], "hex32")) return false;
    uint32_t precision;
    return (!keys[8] || profile_json_uint(keys[8], 6, &precision)) &&
           (!keys[9] || keys[9]->kind == PROFILE_BOOL) && (!keys[10] || keys[10]->kind == PROFILE_BOOL);
}

static bool compile_list(Type *type, const ProfileJson *node, unsigned depth);

static const Type *compile_type(const ProfileJson *node, unsigned depth) {
    if (string(node)) return named(node->string);
    if (depth >= MAX_DEPTH || tree.types_count == MAX_TYPES) return NULL;
    const ProfileJson *keys[2] = {0};
    if (!profile_json_object(node, (const char *[]){"pointer", "list"}, keys, 2, 0) ||
        (keys[0] != NULL) == (keys[1] != NULL)) return NULL;
    Type *type = &tree.types[tree.types_count++];
    if (keys[0]) {
        type->kind = POINTER;
        type->target = compile_type(keys[0], depth + 1);
        return type->target ? type : NULL;
    }
    type->kind = LIST;
    return compile_list(type, keys[1], depth) ? type : NULL;
}

static bool compile_list(Type *type, const ProfileJson *node, unsigned depth) {
    const ProfileJson *keys[7] = {0};
    if (!profile_json_object(node, (const char *[]){"element", "count", "stride", "offset", "track", "identity", "view"},
                             keys, 7, 3) || !view(keys[6]) ||
        !profile_json_offset(keys[2], &type->list.stride) || !type->list.stride ||
        (keys[3] && !profile_json_offset(keys[3], &type->list.offset))) return false;
    type->view = keys[6];
    type->list.element = compile_type(keys[0], depth + 1);
    if (!type->list.element) return false;
    if (!profile_json_uint(keys[1], MAX_ITEMS, &type->list.count)) {
        const ProfileJson *count[2] = {0};
        if (!profile_json_object(keys[1], (const char *[]){"ref", "max"}, count, 2, 2) ||
            !path(string(count[0])) || !profile_json_uint(count[1], MAX_ITEMS, &type->list.count) ||
            !type->list.count) return false;
        type->list.count_ref = count[0]->string;
    }
    if (keys[4]) {
        Track track = equals(keys[4], "hunter") ? HUNTER : equals(keys[4], "monster") ? MONSTER : NO_TRACK;
        if (!track || tree.roles & (1u << track) || type->list.count_ref ||
            type->list.count > (track == HUNTER ? 4 : 10) ||
            type->list.element->kind != POINTER || type->list.element->target->kind != STRUCT) return false;
        type->list.track = track;
        tree.roles |= 1u << track;
    }
    if (keys[5]) {
        if (!type->list.track || !path(string(keys[5]))) return false;
        type->list.identity = keys[5]->string;
    }
    return (uint64_t)type->list.offset + (uint64_t)type->list.stride * type->list.count <= UINT64_C(0x100000000);
}

static bool compile_structure(Type *type, const ProfileJson *node) {
    const ProfileJson *keys[3] = {0};
    if (!profile_json_object(node, (const char *[]){"fields", "when", "view"}, keys, 3, 1) ||
        keys[0]->kind != PROFILE_ARRAY || !rule(keys[1], 0) || !view(keys[2])) return false;
    type->when = keys[1];
    type->view = keys[2];
    type->fields.start = tree.fields_count;
    for (const ProfileJson *item = keys[0] + 1; item < keys[0]->next; item = item->next) {
        const ProfileJson *field[6] = {0};
        if (tree.fields_count == MAX_FIELDS ||
            !profile_json_object(item, (const char *[]){"id", "type", "offset", "when", "view", "mask"}, field, 6, 2) ||
            !name(string(field[0])) || !rule(field[3], 0) || !view(field[4])) return false;
        for (unsigned j = type->fields.start; j < tree.fields_count; j++)
            if (!strcmp(tree.fields[j].id, field[0]->string)) return false;
        Field *compiled = &tree.fields[tree.fields_count++];
        compiled->id = field[0]->string;
        compiled->type = compile_type(field[1], 0);
        compiled->when = field[3];
        compiled->view = field[4];
        if (!compiled->type || (field[2] && !profile_json_offset(field[2], &compiled->offset))) return false;
        if (field[5]) {
            Kind kind = compiled->type->kind;
            if ((kind != U8 && kind != U16 && kind != U32) || !profile_json_offset(field[5], &compiled->mask) ||
                !compiled->mask || compiled->mask > (UINT32_MAX >> (32 - scalar_width[kind] * 8))) return false;
        }
        type->fields.count++;
    }
    return true;
}

static bool validate_inline(const Type *type, uint8_t states[MAX_TYPES]) {
    unsigned i = (unsigned)(type - tree.types);
    if (states[i]) return states[i] == 2;
    states[i] = 1;
    if (type->kind == STRUCT) {
        for (unsigned j = 0; j < type->fields.count; j++)
            if (!validate_inline(tree.fields[type->fields.start + j].type, states)) return false;
    } else if (type->kind == LIST && !validate_inline(type->list.element, states)) return false;
    states[i] = 2;
    return true;
}

static void write_view(Out *out, const ProfileJson *view_def) {
    if (view_def) write_json(out, ",\"view\":%.*s", (int)view_def->length, view_def->raw);
}

static void write_type(Out *out, const Type *type) {
    switch (type->kind) {
    case STRUCT:
        write_json(out, "{\"fields\":[");
        for (unsigned i = 0; i < type->fields.count; i++) {
            const Field *field = &tree.fields[type->fields.start + i];
            write_json(out, "%s{\"id\":\"%s\",\"type\":%td", i ? "," : "", field->id, field->type - tree.types);
            write_view(out, field->view);
            write_json(out, "}");
        }
        write_json(out, "]");
        write_view(out, type->view);
        break;
    case POINTER:
        write_json(out, "{\"target\":%td", type->target - tree.types);
        break;
    case LIST:
        write_json(out, "{\"element\":%td", type->list.element - tree.types);
        if (type->list.track) write_json(out, ",\"track\":\"%s\"", type->list.track == HUNTER ? "hunter" : "monster");
        write_view(out, type->view);
        break;
    default:
        write_json(out, "{\"scalar\":\"%s\"", type->kind == F32 ? "float" : "integer");
        write_view(out, type->view);
    }
    write_json(out, "}");
}

const char *tas_inspector_tree_load(ProfileJsonDocument *document,
                                    char metadata[TAS_INSPECTOR_META_BYTES]) {
    profile_json_free(&tree.document);
    memset(&tree, 0, sizeof tree);
    const ProfileJson *keys[4] = {0};
    if (!profile_json_object(document->tokens, (const char *[]){"version", "main_build_id", "root", "types"},
                             keys, 4, 4) || keys[3]->kind != PROFILE_OBJECT) return "invalid V2 profile keys";
    for (unsigned i = 0; i < sizeof scalar_names / sizeof *scalar_names; i++)
        tree.types[tree.types_count++] = (Type){.kind = (Kind)i, .name = scalar_names[i]};
    unsigned first = tree.types_count;
    for (const ProfileJson *key = keys[3] + 1; key < keys[3]->next; key = (key + 1)->next) {
        if (tree.types_count == MAX_TYPES || !name(key->string) || named(key->string)) return "invalid V2 type name";
        Type *type = &tree.types[tree.types_count++];
        *type = (Type){.kind = STRUCT, .name = key->string};
        if (profile_json_get(key + 1, "scalar")) {
            const ProfileJson *definition[2] = {0};
            if (!profile_json_object(key + 1, (const char *[]){"scalar", "view"}, definition, 2, 1) ||
                !view(definition[1])) return type->name;
            const char *kind = string(definition[0]);
            unsigned i = 0;
            while (i < sizeof scalar_names / sizeof *scalar_names && (!kind || strcmp(scalar_names[i], kind))) i++;
            if (i == sizeof scalar_names / sizeof *scalar_names) return type->name;
            type->kind = (Kind)i;
            type->view = definition[1];
        }
    }
    const Type *root = named(string(keys[2]));
    if (!root || root->kind != STRUCT) return "root must name a V2 structure";
    const ProfileJson *key = keys[3] + 1;
    for (unsigned i = first; key < keys[3]->next; i++, key = (key + 1)->next)
        if (tree.types[i].kind == STRUCT && !compile_structure(&tree.types[i], key + 1)) return tree.types[i].name;
    uint8_t states[MAX_TYPES] = {0};
    unsigned root_roles = 0;
    for (unsigned i = 0; i < root->fields.count; i++) {
        const Type *type = tree.fields[root->fields.start + i].type;
        while (type->kind == POINTER) type = type->target;
        if (type->kind == LIST && type->list.track) root_roles |= 1u << type->list.track;
    }
    if (root_roles != tree.roles) return "tracked actor lists must be root fields";
    for (unsigned i = first; i < tree.types_count; i++)
        if (!validate_inline(&tree.types[i], states)) return "V2 structure contains itself inline";

    Out out = {metadata, TAS_INSPECTOR_META_BYTES};
    write_json(&out, "{\"root\":%td,\"types\":[", root - tree.types);
    for (unsigned i = 0; i < tree.types_count; i++) {
        if (i) write_json(&out, ",");
        write_type(&out, &tree.types[i]);
    }
    write_json(&out, "]}");
    if (!out.left) return "V2 presentation metadata exceeds its size limit";
    tree.root = root;
    tree.document = *document;
    *document = (ProfileJsonDocument){0};
    return NULL;
}

typedef struct Frame Frame;
struct Frame {
    const Type *type;
    uint32_t address;
    const Frame *parent;
    int index;
};

typedef struct {
    const Type *type;
    uint32_t address, mask;
} Location;

typedef struct {
    double number;
    Kind kind;
    bool available, boolean;
} Value;

typedef struct {
    TasInspectorRead read;
    TasInspectorTrack track;
    unsigned nodes, reads, sampled[3];
    bool exhausted;
    struct {
        uint32_t address, value;
        unsigned width;
        bool available;
    } cache[READ_CACHE_SIZE];
} Eval;

static bool word(Eval *eval, uint32_t address, unsigned width, uint32_t *value) {
    if ((uint64_t)address + width > UINT64_C(0x100000000)) return false;
    unsigned slot = ((address ^ address >> 9) + width * 17u) % READ_CACHE_SIZE;
    if (eval->cache[slot].width != width || eval->cache[slot].address != address) {
        if (++eval->reads > MAX_NODES) {
            eval->exhausted = true;
            return false;
        }
        uint8_t bytes[4];
        bool available = eval->read(address, 0, bytes, width);
        uint32_t bits = 0;
        if (available) for (unsigned i = 0; i < width; i++) bits |= (uint32_t)bytes[i] << (i * 8);
        eval->cache[slot].address = address;
        eval->cache[slot].width = width;
        eval->cache[slot].available = available;
        eval->cache[slot].value = bits;
    }
    *value = eval->cache[slot].value;
    return eval->cache[slot].available;
}

static Location at_offset(Location location, uint64_t offset) {
    if ((uint64_t)location.address + offset > UINT32_MAX) return (Location){0};
    location.address += (uint32_t)offset;
    return location;
}

static Location dereference(Eval *eval, Location location) {
    while (location.type && location.type->kind == POINTER) {
        uint32_t pointer;
        if (!word(eval, location.address, 4, &pointer) || !pointer || (pointer & 3)) return (Location){0};
        location = (Location){location.type->target, pointer, 0};
    }
    return location;
}

static Value scalar(Eval *eval, Location location) {
    if (!location.type || location.type->kind >= STRUCT) return (Value){0};
    Kind kind = location.type->kind;
    uint32_t bits;
    if (!word(eval, location.address, scalar_width[kind], &bits)) return (Value){0};
    if (location.mask) return (Value){(bits & location.mask) != 0, kind, true, true};
    if (kind == F32) {
        float number;
        memcpy(&number, &bits, sizeof number);
        return (Value){number, kind, isfinite(number), false};
    }
    int64_t number = bits;
    if (kind == I8 || kind == I16 || kind == I32) {
        int64_t modulus = INT64_C(1) << (scalar_width[kind] * 8);
        if (number >= modulus / 2) number -= modulus;
    }
    return (Value){(double)number, kind, true, false};
}

static bool matches_segment(const char *start, size_t length, const char *name) {
    return strlen(name) == length && !memcmp(start, name, length);
}

static const Field *find_field(const Type *structure, const char *start, size_t length) {
    for (unsigned i = 0; i < structure->fields.count; i++) {
        const Field *field = &tree.fields[structure->fields.start + i];
        if (matches_segment(start, length, field->id)) return field;
    }
    return NULL;
}

static Value reference(Eval *eval, const Frame *origin, const char *path, unsigned fuel);

static bool list_count(Eval *eval, const Type *type, const Frame *context, unsigned fuel, unsigned *count) {
    *count = type->list.count;
    if (!type->list.count_ref) return true;
    if (!fuel || !context) return false;
    Value dynamic = reference(eval, context, type->list.count_ref, fuel - 1);
    if (!dynamic.available || dynamic.boolean || dynamic.number < 0 || dynamic.number > *count ||
        floor(dynamic.number) != dynamic.number) return false;
    *count = (unsigned)dynamic.number;
    return true;
}

static bool element_index(const char *part, size_t length, const Frame *origin, unsigned *index) {
    if (matches_segment(part, length, "$index")) {
        if (origin->index < 0) return false;
        *index = (unsigned)origin->index;
        return true;
    }
    if (!length || length > 2) return false;
    *index = 0;
    for (size_t i = 0; i < length; i++) {
        if (part[i] < '0' || part[i] > '9') return false;
        *index = *index * 10 + (unsigned)(part[i] - '0');
    }
    return true;
}

static Value walk(Eval *eval, Location location, const Frame *context, const Frame *origin,
                  const char *path, int index, unsigned fuel) {
    if (!fuel) return (Value){0};
    location = dereference(eval, location);
    if (!location.type) return (Value){0};
    if (!path || !*path) return scalar(eval, location);
    const char *dot = strchr(path, '.');
    size_t length = dot ? (size_t)(dot - path) : strlen(path);
    const char *rest = dot ? dot + 1 : NULL;

    if (location.type->kind == STRUCT) {
        Frame entered = {location.type, location.address, context, index};
        if (context->type != entered.type || context->address != entered.address || context->index != index)
            context = &entered;
        if (!rest && matches_segment(path, length, "$address")) return (Value){location.address, U32, true, false};
        if (!rest && matches_segment(path, length, "$index"))
            return (Value){context->index, U32, context->index >= 0, false};
        const Field *field = find_field(location.type, path, length);
        if (!field) return (Value){0};
        Location child = at_offset((Location){field->type, location.address, field->mask}, field->offset);
        return walk(eval, child, context, origin, rest, index, fuel - 1);
    }
    if (location.type->kind == LIST) {
        unsigned index, count;
        if (!element_index(path, length, origin, &index) ||
            !list_count(eval, location.type, context, fuel - 1, &count) || index >= count) return (Value){0};
        uint64_t offset = location.type->list.offset + (uint64_t)index * location.type->list.stride;
        Location child = at_offset((Location){location.type->list.element, location.address, 0}, offset);
        return walk(eval, child, context, origin, rest, (int)index, fuel - 1);
    }
    return (Value){0};
}

static Value reference(Eval *eval, const Frame *origin, const char *path, unsigned fuel) {
    if (!origin || !path || !fuel) return (Value){0};
    const Frame *context = origin;
    if (!strncmp(path, "$root.", 6)) {
        while (context->parent) context = context->parent;
        path += 6;
    } else if (*path == '@') {
        const char *dot = strchr(++path, '.');
        if (!dot) return (Value){0};
        while (context && (!context->type->name || !matches_segment(path, (size_t)(dot - path), context->type->name)))
            context = context->parent;
        if (!context) return (Value){0};
        path = dot + 1;
    }
    return walk(eval, (Location){context->type, context->address, 0}, context, origin, path, context->index, fuel);
}

static bool compare(Eval *eval, const Frame *context, Value left, const char *op, const ProfileJson *right) {
    Value rhs;
    if (right->kind == PROFILE_OBJECT)
        rhs = reference(eval, context, string(profile_json_get(right, "ref")), MAX_DEPTH);
    else
        rhs = (Value){right->number, F32, true, right->kind == PROFILE_BOOL};
    if (!rhs.available || rhs.boolean != left.boolean) return false;
    double number = rhs.number;
    if (left.kind == F32 && right->kind == PROFILE_NUMBER) {
        if (fabs(number) > FLT_MAX) return false;
        number = (float)number;
    }
    if (!strcmp(op, "eq")) return left.number == number;
    if (!strcmp(op, "ne")) return left.number != number;
    if (left.boolean) return false;
    if (!strcmp(op, "lt")) return left.number < number;
    if (!strcmp(op, "le")) return left.number <= number;
    if (!strcmp(op, "gt")) return left.number > number;
    return left.number >= number;  // ge, the remaining validated operation
}

static bool visible(Eval *eval, const Frame *context, const ProfileJson *rule) {
    if (!rule) return true;
    const ProfileJson *tests = profile_json_get(rule, "all");
    bool all = tests != NULL;
    if (!tests) tests = profile_json_get(rule, "any");
    if (tests) {
        for (const ProfileJson *item = tests + 1; item < tests->next; item = item->next)
            if (visible(eval, context, item) != all) return !all;
        return all;
    }
    Value left = reference(eval, context, string(profile_json_get(rule, "ref")), MAX_DEPTH);
    if (!left.available) return false;
    for (const ProfileJson *key = rule + 1; key < rule->next; key = (key + 1)->next) {
        const ProfileJson *right = key + 1;
        if (equals(key, "ref")) continue;
        if (!equals(key, "in")) return compare(eval, context, left, key->string, right);
        for (const ProfileJson *item = right + 1; item < right->next; item = item->next)
            if (compare(eval, context, left, "eq", item)) return true;
    }
    return false;
}

static bool already_visit(const Frame *frame) {
    for (const Frame *parent = frame->parent; parent; parent = parent->parent)
        if (parent->address == frame->address && parent->type == frame->type) return true;
    return false;
}

static void write_node(Out *out, Eval *eval, Location location, const Frame *parent, unsigned depth,
                       int index, const Type *tracked_list);

static void write_struct(Out *out, Eval *eval, const Frame *frame, unsigned depth, const Type *tracked_list) {
    if (already_visit(frame) || !visible(eval, frame, frame->type->when)) {
        write_json(out, "null");
        return;
    }
    write_json(out, "{");
    bool comma = false;
    if (tracked_list && eval->track) {
        Track track = tracked_list->list.track;
        unsigned slot = (unsigned)frame->index;
        Value vtable = reference(eval, frame, "vtable", MAX_DEPTH);
        Value id = reference(eval, frame, tracked_list->list.identity, MAX_DEPTH);
        uint32_t vtable_id = vtable.available && vtable.kind == U32 ? (uint32_t)vtable.number : 0;
        uint32_t other_id = id.available && id.number >= 0 && id.number <= UINT32_MAX ? (uint32_t)id.number : 0;
        uint64_t lifetime = eval->track(track == MONSTER, slot, frame->address, vtable_id, other_id);
        eval->sampled[track] |= 1u << slot;
        write_json(out, "\"_lifetime\":%" PRIu64, lifetime);
        comma = true;
    }
    for (unsigned i = 0; out->left && i < frame->type->fields.count; i++) {
        const Field *field = &tree.fields[frame->type->fields.start + i];
        if (!visible(eval, frame, field->when)) continue;
        write_json(out, "%s\"%s\":", comma ? "," : "", field->id);
        Location child = at_offset((Location){field->type, frame->address, field->mask}, field->offset);
        write_node(out, eval, child, frame, depth + 1, frame->index, NULL);
        comma = true;
    }
    write_json(out, "}");
}

static void write_list(Out *out, Eval *eval, Location location, const Frame *parent, unsigned depth) {
    const Type *type = location.type;
    unsigned count;
    if (!list_count(eval, type, parent, MAX_DEPTH, &count)) {
        write_json(out, "null");
        return;
    }
    write_json(out, "[");
    for (unsigned i = 0; out->left && i < count; i++) {
        if (i) write_json(out, ",");
        uint64_t offset = type->list.offset + (uint64_t)i * type->list.stride;
        Location child = at_offset((Location){type->list.element, location.address, 0}, offset);
        const Type *tracked = type->list.track && parent && !parent->parent ? type : NULL;
        write_node(out, eval, child, parent, depth + 1, (int)i, tracked);
    }
    write_json(out, "]");
}

static void write_node(Out *out, Eval *eval, Location location, const Frame *parent, unsigned depth,
                       int index, const Type *tracked_list) {
    if (depth >= MAX_DEPTH || eval->exhausted || ++eval->nodes > MAX_NODES) {
        eval->exhausted |= eval->nodes > MAX_NODES;
        write_json(out, "null");
        return;
    }
    location = dereference(eval, location);
    if (!location.type) {
        write_json(out, "null");
        return;
    }
    if (location.type->kind == STRUCT) {
        Frame frame = {location.type, location.address, parent, index};
        write_struct(out, eval, &frame, depth, tracked_list);
    } else if (location.type->kind == LIST) {
        write_list(out, eval, location, parent, depth);
    } else {
        Value value = scalar(eval, location);
        if (!value.available) write_json(out, "null");
        else if (value.boolean) write_json(out, "%s", value.number ? "true" : "false");
        else if (value.kind == F32) write_json(out, "%.17g", value.number);
        else write_json(out, "%" PRId64, (int64_t)value.number);
    }
}

size_t tas_inspector_tree_write(char *json, size_t size, TasInspectorRead read, TasInspectorTrack track) {
    if (!tree.root || !size) return 0;
    Eval eval = {.read = read, .track = track};
    Out out = {json, size};
    write_node(&out, &eval, (Location){tree.root, 0, 0}, NULL, 0, -1, NULL);
    if (eval.exhausted || !out.left) return 0;
    if (track) for (Track kind = HUNTER; kind <= MONSTER; kind++) {
        if (!(tree.roles & (1u << kind))) continue;
        for (unsigned i = 0; i < (kind == HUNTER ? 4u : 10u); i++)
            if (!(eval.sampled[kind] & (1u << i))) track(kind == MONSTER, i, 0, 0, 0);
    }
    return size - out.left;
}
