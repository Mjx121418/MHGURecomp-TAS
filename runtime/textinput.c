// Typed text for the game's text entries. On the Switch a text entry brings up the system keyboard (on screen, or a
// USB keyboard). Here, while the game asks for text, the physical keyboard types: characters go into the entry (the
// game shows them in its own text box as they change), Backspace deletes, Ctrl+V pastes, Enter confirms, Escape
// cancels. Meanwhile the keys don't act as controller buttons (L = A, WASD...): runtime/host_input.c asks
// textinput_event first. A controller can still confirm the entry as it is with Plus (Start), or cancel with B.
#include <pthread.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "overlay.h"
#include "rt.h"
#include "textinput.h"

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_active, g_window_on;
static uint32_t g_prompt;
static char g_text[TEXTINPUT_CAPACITY];
static int g_max_chars, g_event;  // g_event: TI_* waiting for the game's next poll (ENTER / CANCEL win over CHANGED)

static int utf8_chars(const char *s) {
    int n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

static unsigned utf8_size(const unsigned char *s) {
    if (*s < 0x80) return 1;
    unsigned size = *s >= 0xc2 && *s <= 0xdf ? 2 :
                    *s >= 0xe0 && *s <= 0xef ? 3 :
                    *s >= 0xf0 && *s <= 0xf4 ? 4 : 0;
    if (!size) return 0;
    for (unsigned i = 1; i < size; i++) if ((s[i] & 0xc0) != 0x80) return 0;
    if ((*s == 0xe0 && s[1] < 0xa0) || (*s == 0xed && s[1] >= 0xa0) ||
        (*s == 0xf0 && s[1] < 0x90) || (*s == 0xf4 && s[1] >= 0x90)) return 0;
    return size;
}

static bool control_char(unsigned char c) { return c < 0x20 || c == 0x7f; }

bool textinput_valid_text(const char *text, int max_chars) {
    size_t bytes = 0;
    int chars = 0;
    while (*text) {
        unsigned size = utf8_size((const unsigned char *)text);
        if (!size || control_char((unsigned char)*text) || bytes + size >= TEXTINPUT_CAPACITY ||
            (max_chars > 0 && chars >= max_chars)) return false;
        bytes += size;
        text += size;
        chars++;
    }
    return true;
}

static void post(int ev) {
    if (ev > g_event) g_event = ev;
}

void textinput_begin(const char *initial, int max_chars) {
    pthread_mutex_lock(&g_lock);
    __atomic_store_n(&g_active, true, __ATOMIC_RELAXED);
    if (!++g_prompt) ++g_prompt;
    g_max_chars = max_chars;
    g_event = TI_NONE;
    snprintf(g_text, sizeof g_text, "%s", initial ? initial : "");
    pthread_mutex_unlock(&g_lock);
    LOG("[textinput] text entry (up to %d characters, \"%s\"): type, Enter confirms, Escape cancels\n", max_chars,
        initial ? initial : "");
}

void textinput_end(void) {
    pthread_mutex_lock(&g_lock);
    __atomic_store_n(&g_active, false, __ATOMIC_RELAXED);
    g_event = TI_NONE;
    pthread_mutex_unlock(&g_lock);
}

int textinput_poll(char *out, size_t size, int *chars) {
    pthread_mutex_lock(&g_lock);
    int ev = g_event;
    g_event = TI_NONE;
    snprintf(out, size, "%s", g_text);
    if (chars) *chars = utf8_chars(g_text);
    pthread_mutex_unlock(&g_lock);
    return ev;
}

bool textinput_active(void) { return __atomic_load_n(&g_active, __ATOMIC_RELAXED); }

bool textinput_snapshot(TextinputPrompt *out) {
    pthread_mutex_lock(&g_lock);
    bool active = textinput_active();
    if (active) {
        out->id = g_prompt;
        out->max_chars = g_max_chars;
        memcpy(out->text, g_text, sizeof out->text);
    }
    pthread_mutex_unlock(&g_lock);
    return active;
}

static bool accepts(uint32_t prompt, int event, const char *text) {
    bool has_text = event == TI_CHANGED || event == TI_ENTER;
    return textinput_active() && (!prompt || prompt == g_prompt) && event >= TI_NONE && event <= TI_CANCEL &&
           (has_text ? textinput_valid_text(text, g_max_chars) : !*text);
}

bool textinput_accepts(uint32_t prompt, int event, const char *text) {
    pthread_mutex_lock(&g_lock);
    bool ok = accepts(prompt, event, text);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool textinput_replace(uint32_t prompt, int event, const char *text) {
    pthread_mutex_lock(&g_lock);
    bool ok = event != TI_NONE && accepts(prompt, event, text);
    if (ok) {
        if (event != TI_CANCEL) memcpy(g_text, text, strlen(text) + 1);
        post(event);
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

void textinput_type(const char *s) {
    pthread_mutex_lock(&g_lock);
    if (textinput_active()) {
        size_t len = strlen(g_text);
        int chars = utf8_chars(g_text);
        bool added = false;
        while (*s) {
            unsigned n = utf8_size((const unsigned char *)s);
            if (!n) break;
            if (!control_char((unsigned char)*s)) {
                if ((g_max_chars > 0 && chars >= g_max_chars) || len + n >= sizeof g_text) break;
                memcpy(g_text + len, s, n);
                g_text[len += n] = 0;
                chars++;
                added = true;
            }
            s += n;
        }
        if (added) post(TI_CHANGED);
    }
    pthread_mutex_unlock(&g_lock);
}

void textinput_key(int what) {
    pthread_mutex_lock(&g_lock);
    if (textinput_active()) {
        if (what == TI_NONE) {  // Backspace: the last character
            size_t len = strlen(g_text);
            if (len) {
                while (len > 0 && ((unsigned char)g_text[len - 1] & 0xC0) == 0x80) len--;
                if (len > 0) len--;
                g_text[len] = 0;
                post(TI_CHANGED);
            }
        } else {
            post(what);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

bool textinput_event(const SDL_Event *e) {
    if (!textinput_active()) return false;
    switch (e->type) {
    case SDL_EVENT_TEXT_INPUT:
        textinput_type(e->text.text);
        return true;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Scancode sc = e->key.scancode;
        if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return false;  // (screenshots and renderer debugging)
        if ((sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER) && (e->key.mod & SDL_KMOD_ALT)) return false;
        if ((sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER) && !e->key.repeat) textinput_key(TI_ENTER);
        else if (sc == SDL_SCANCODE_ESCAPE && !e->key.repeat) textinput_key(TI_CANCEL);
        else if (sc == SDL_SCANCODE_BACKSPACE) textinput_key(TI_NONE);
        else if (sc == SDL_SCANCODE_V && (e->key.mod & SDL_KMOD_CTRL)) {
            char *clip = SDL_GetClipboardText();
            if (clip) textinput_type(clip);
            SDL_free(clip);
        }
        return true;
    }
    case SDL_EVENT_KEY_UP:
        return true;
    }
    return false;
}

void textinput_update(void) {
    bool want = textinput_active() || overlay_menu_open();  // (Forge's menu takes typed text too)
    if (want == g_window_on) return;
    SDL_Window *w = ui_window();
    if (!w) return;
    if (want) SDL_StartTextInput(w);
    else SDL_StopTextInput(w);
    g_window_on = want;
}
