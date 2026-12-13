#include "profile_json.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_TOKENS = 8192, MAX_DEPTH = 16 };

typedef struct {
    const char *at, *end;
    ProfileJson *token, *limit;
    char *string;
} Parser;

static void whitespace(Parser *p) {
    while (p->at < p->end && strchr(" \r\n\t", *p->at) && *p->at) p->at++;
}

static bool take(Parser *p, char c) {
    if (p->at == p->end || *p->at != c) return false;
    p->at++;
    return true;
}

static bool digits(Parser *p) {
    const char *start = p->at;
    while (p->at < p->end && *p->at >= '0' && *p->at <= '9') p->at++;
    return p->at != start;
}

static bool number(Parser *p, ProfileJson *token) {
    const char *start = p->at;
    take(p, '-');
    if (!take(p, '0') && !digits(p)) return false;
    if (take(p, '.') && !digits(p)) return false;
    if (take(p, 'e') || take(p, 'E')) {
        if (!take(p, '+')) take(p, '-');
        if (!digits(p)) return false;
    }
    char *end;
    token->number = strtod(start, &end);
    return end == p->at && isfinite(token->number);
}

static bool hex4(Parser *p, uint32_t *result) {
    if (p->end - p->at < 4) return false;
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; i++) {
        unsigned char c = *p->at++;
        if (c >= '0' && c <= '9') value = (value << 4) | (c - '0');
        else if ((c | 32) >= 'a' && (c | 32) <= 'f') value = (value << 4) | ((c | 32) - 'a' + 10);
        else return false;
    }
    *result = value;
    return true;
}

static bool unicode_escape(Parser *p) {
    uint32_t value, low;
    if (!hex4(p, &value) || !value) return false;
    if (value >= 0xd800 && value <= 0xdbff) {
        if (!take(p, '\\') || !take(p, 'u') || !hex4(p, &low) || low < 0xdc00 || low > 0xdfff)
            return false;
        value = 0x10000 + ((value - 0xd800) << 10) + (low - 0xdc00);
    } else if (value >= 0xdc00 && value <= 0xdfff) return false;

    if (value < 0x80) *p->string++ = (char)value;
    else {
        unsigned extra = value < 0x800 ? 1 : value < 0x10000 ? 2 : 3;
        static const unsigned char prefix[] = {0, 0xc0, 0xe0, 0xf0};
        *p->string++ = (char)(prefix[extra] | (value >> (extra * 6)));
        while (extra) *p->string++ = (char)(0x80 | ((value >> (--extra * 6)) & 0x3f));
    }
    return true;
}

static bool utf8(Parser *p, unsigned char first) {
    if (first < 0xc2 || first > 0xf4) return false;
    unsigned extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    if (p->end - p->at < extra) return false;
    unsigned char second = *p->at;
    if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second > 0x9f) ||
        (first == 0xf0 && second < 0x90) || (first == 0xf4 && second > 0x8f)) return false;
    *p->string++ = (char)first;
    while (extra--) {
        unsigned char c = *p->at++;
        if ((c & 0xc0) != 0x80) return false;
        *p->string++ = (char)c;
    }
    return true;
}

static bool string(Parser *p, ProfileJson *token) {
    if (!take(p, '"')) return false;
    token->string = p->string;
    while (p->at < p->end) {
        unsigned char c = *p->at++;
        if (c == '"') {
            *p->string++ = '\0';
            return true;
        }
        if (c < 0x20) return false;
        if (c >= 0x80) {
            if (!utf8(p, c)) return false;
        } else if (c != '\\') *p->string++ = (char)c;
        else {
            if (p->at == p->end) return false;
            c = *p->at++;
            if (c == 'u') {
                if (!unicode_escape(p)) return false;
            } else {
                const char escapes[] = "\"\\/bfnrt";
                const char *match = c ? strchr(escapes, c) : NULL;
                if (!match) return false;
                *p->string++ = "\"\\/\b\f\n\r\t"[match - escapes];
            }
        }
    }
    return false;
}

static bool literal(Parser *p, const char *name) {
    size_t length = strlen(name);
    if ((size_t)(p->end - p->at) < length || memcmp(p->at, name, length)) return false;
    p->at += length;
    return true;
}

static bool value(Parser *p, unsigned depth) {
    whitespace(p);
    if (depth >= MAX_DEPTH || p->at == p->end || p->token == p->limit) return false;
    ProfileJson *token = p->token++;
    token->raw = p->at;
    char first = *p->at;
    if (first == '{' || first == '[') {
        bool object = first == '{';
        char close = object ? '}' : ']';
        token->kind = object ? PROFILE_OBJECT : PROFILE_ARRAY;
        p->at++;
        whitespace(p);
        if (!take(p, close)) {
            do {
                if (object) {
                    whitespace(p);
                    if (p->at == p->end || *p->at != '"' || !value(p, depth + 1)) return false;
                    whitespace(p);
                    if (!take(p, ':')) return false;
                }
                if (!value(p, depth + 1)) return false;
                whitespace(p);
            } while (take(p, ','));
            if (!take(p, close)) return false;
        }
    } else if (first == '"') {
        token->kind = PROFILE_STRING;
        if (!string(p, token)) return false;
    } else if (first == 't' || first == 'f' || first == 'n') {
        token->kind = first == 'n' ? PROFILE_NULL : PROFILE_BOOL;
        token->number = first == 't';
        if (!literal(p, first == 't' ? "true" : first == 'f' ? "false" : "null")) return false;
    } else {
        token->kind = PROFILE_NUMBER;
        if (!number(p, token)) return false;
    }
    token->next = p->token;
    token->length = (size_t)(p->at - token->raw);
    return true;
}

// The caller provides length bytes followed by a NUL for strtod.
bool profile_json_parse(ProfileJsonDocument *doc, const char *text, size_t length) {
    doc->tokens = calloc(MAX_TOKENS, sizeof *doc->tokens);
    doc->strings = malloc(length + 1);
    if (!doc->tokens || !doc->strings) return false;
    Parser parser = {text, text + length, doc->tokens, doc->tokens + MAX_TOKENS, doc->strings};
    if (!value(&parser, 0)) return false;
    whitespace(&parser);
    return parser.at == parser.end;
}

void profile_json_free(ProfileJsonDocument *doc) {
    free(doc->tokens);
    free(doc->strings);
}

const ProfileJson *profile_json_get(const ProfileJson *node, const char *name) {
    if (!node || node->kind != PROFILE_OBJECT) return NULL;
    for (const ProfileJson *key = node + 1; key < node->next; key = (key + 1)->next)
        if (!strcmp(key->string, name)) return key + 1;
    return NULL;
}

bool profile_json_object(const ProfileJson *node, const char *const keys[], const ProfileJson **out,
                         unsigned count, unsigned required) {
    if (!node || node->kind != PROFILE_OBJECT) return false;
    for (const ProfileJson *key = node + 1; key < node->next; key = (key + 1)->next) {
        unsigned i = 0;
        while (i < count && strcmp(keys[i], key->string)) i++;
        if (i == count || out[i]) return false;
        out[i] = key + 1;
    }
    for (unsigned i = 0; i < required; i++) if (!out[i]) return false;
    return true;
}

bool profile_json_uint(const ProfileJson *node, uint32_t limit, uint32_t *result) {
    if (!node || node->kind != PROFILE_NUMBER || node->number < 0 || node->number > limit ||
        floor(node->number) != node->number) return false;
    *result = (uint32_t)node->number;
    return true;
}

bool profile_json_offset(const ProfileJson *node, uint32_t *result) {
    if (!node || node->kind != PROFILE_STRING) return profile_json_uint(node, UINT32_MAX, result);
    const char *text = node->string;
    if (strncmp(text, "0x", 2) || !text[2] || strspn(text + 2, "0123456789abcdefABCDEF") != strlen(text + 2))
        return false;
    errno = 0;
    unsigned long number = strtoul(text + 2, NULL, 16);
    if (errno || number > UINT32_MAX) return false;
    *result = (uint32_t)number;
    return true;
}
