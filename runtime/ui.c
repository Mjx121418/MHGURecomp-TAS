// The game window and the host main thread's event loop (the guest runs on its own threads). The window is created
// before the guest starts so the renderer can attach to it from the game's graphics thread.
//   MHGU_HIDDEN=1     no visible window (test runs; controls then come only from MHGU_INPUT)
// The settings control the host window's display mode and size (runtime/config.c, mhgurecomp.ini).
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "config.h"
#include "rt.h"
#include "tas/boot.h"
#include "tas/control.h"
#include "tas/frame_trace.h"
#include "tas/remote.h"
#include "tas/video.h"

void backend_quit(void);  // (runtime/nvn: vulkan/device.c, backend_null.c)

volatile uint64_t g_present_count;
static SDL_Window *window;

SDL_Window *ui_window(void) { return window; }

// The window's size when windowed: the settings' size (or the last windowed size), no larger than the desktop's free
// area with the window frame.
static int win_w, win_h;
static const float picture_aspect = (float)DOCKED_WIDTH / DOCKED_HEIGHT;
static void fit_desktop(int *w, int *h) {
    SDL_Rect r;
    if (!SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &r)) return;
    int top = 0, left = 0, bottom = 0, right = 0;
    if (window) SDL_GetWindowBordersSize(window, &top, &left, &bottom, &right);
    if (!top) top = 32, left = right = bottom = 8;  // (not known before the window exists: typical Windows 10 frame)
    r.w -= left + right, r.h -= top + bottom;
    if (*w <= r.w && *h <= r.h) return;
    int fw = r.w, fh = r.w * *h / *w;
    if (fh > r.h) fh = r.h, fw = r.h * *w / *h;
    LOG("[ui] %dx%d does not fit the desktop: window %dx%d\n", *w, *h, fw, fh);
    *w = fw, *h = fh;
}

// The window in the picture's shape, so it shows no bars: the desktop or the window manager may make it narrower than
// asked (macOS Stage Manager keeps a strip at the left: 1480x833 came out 1291x833), and the other side follows.
// Resizing by hand keeps the shape too (the aspect ratio lock set at creation).
static void fit_picture(void) {
    int w = 0, h = 0, pw = 0, ph = 0;
    SDL_SyncWindow(window);
    SDL_GetWindowSize(window, &w, &h);
    if (!w || !h || (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)) return;
    int fw = w, fh = h;
    if ((float)w / (float)h > picture_aspect + 0.01f) fw = (int)((float)h * picture_aspect + 0.5f);
    else if ((float)w / (float)h < picture_aspect - 0.01f) fh = (int)((float)w / picture_aspect + 0.5f);
    if (fw != w || fh != h) {
        SDL_SetWindowSize(window, fw, fh);
        SDL_SyncWindow(window);
    }
    SDL_GetWindowSize(window, &fw, &fh);
    SDL_GetWindowSizeInPixels(window, &pw, &ph);
    LOG("[ui] window %dx%d (%dx%d pixels)%s\n", fw, fh, pw, ph, fw != w || fh != h ? ", narrowed to the picture's shape" : "");
}

// Full screen as the settings say (exclusive: the monitor mode closest to Resolution; else borderless desktop), or
// windowed. The cursor only shows in a window.
static void set_fullscreen(bool on) {
    bool was = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN;
    if (on && !was) SDL_GetWindowSize(window, &win_w, &win_h);
    if (on && g_config.display_mode == DISPLAY_FULLSCREEN) {
        SDL_DisplayMode m;
        SDL_DisplayID d = SDL_GetDisplayForWindow(window);
        if (SDL_GetClosestFullscreenDisplayMode(d, g_config.width, g_config.height, 0.0f, false, &m)) {
            SDL_SetWindowFullscreenMode(window, &m);
            LOG("[ui] fullscreen %dx%d @ %.0f Hz\n", m.w, m.h, m.refresh_rate);
        } else {
            SDL_SetWindowFullscreenMode(window, NULL);
            LOG("[ui] no fullscreen mode near %dx%d (%s): borderless instead\n", g_config.width, g_config.height,
                SDL_GetError());
        }
    } else if (on) {
        SDL_SetWindowFullscreenMode(window, NULL);
    }
    SDL_SetWindowFullscreen(window, on);
    if (!on && was) {  // (SDL restores the frame's size as the client size after an exclusive mode: set it again)
        SDL_SyncWindow(window);
        fit_desktop(&win_w, &win_h);
        SDL_SetWindowSize(window, win_w, win_h);
        fit_picture();
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    if (on) SDL_HideCursor(); else SDL_ShowCursor();
}

void ui_init(void) {
    if (tas_remote_enabled() || tas_video_enabled() || tas_frame_trace_enabled()) {
        if (!SDL_Init(SDL_INIT_EVENTS)) FATAL("SDL_Init: %s\n", SDL_GetError());
        config_load();
        return;
    }
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) FATAL("SDL_Init: %s\n", SDL_GetError());
    config_load();
    win_w = g_config.width, win_h = g_config.height;
    fit_desktop(&win_w, &win_h);
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifndef MHGU_NULL_BACKEND
    flags |= SDL_WINDOW_VULKAN;
#endif
    if (getenv("MHGU_HIDDEN")) flags |= SDL_WINDOW_HIDDEN;
    window = SDL_CreateWindow("Monster Hunter Generations Ultimate", win_w, win_h, flags);
    if (!window) FATAL("SDL_CreateWindow: %s\n", SDL_GetError());
    SDL_SetWindowAspectRatio(window, picture_aspect, picture_aspect);
    fit_picture();
    if (g_config.display_mode != DISPLAY_WINDOWED) set_fullscreen(true);
}

// Alt+Enter: windowed <-> the full-screen mode of the settings (Windowed in the settings: borderless).
void ui_toggle_fullscreen(void) {
    set_fullscreen(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
}

static TasControlCommand tas_key(const SDL_Event *e) {
    if (e->type != SDL_EVENT_KEY_DOWN || e->key.repeat ||
        (e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) return TAS_CONTROL_NONE;
    if (e->key.key == SDLK_P) return TAS_CONTROL_TOGGLE;
    if (e->key.key == SDLK_N) return TAS_CONTROL_STEP;
    return TAS_CONTROL_NONE;
}

int ui_run(bool host_input) {
    bool interactive = tas_control_enabled() && !tas_remote_enabled();
    bool live = tas_boot_live_input() && !tas_remote_enabled();
    for (;;) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 4)) {
            do {
                if (e.type == SDL_EVENT_QUIT) {
                    if (tas_control_request(TAS_CONTROL_STOP, 0)) continue;
                    LOG("window closed\n");
                    backend_quit();  // (before exit(): runtime/nvn/vulkan/device.c exit_handler says why)
                    exit(0);
                }
                TasControlCommand command = interactive ? tas_key(&e) : TAS_CONTROL_NONE;
                if (command != TAS_CONTROL_NONE) {
                    // Include any gameplay events processed just before this key.
                    if (live) host_input_update(true);
                    tas_control_request(command, command == TAS_CONTROL_STEP ? 1 : 0);
                } else if (host_input || live) {
                    host_input_event(&e, live);
                }
            } while (SDL_PollEvent(&e));
        }
        if (host_input || live) host_input_update(live);
    }
}
