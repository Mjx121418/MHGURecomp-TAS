// Player settings (config.h): mhgurecomp.ini in the game folder (next to the executable, or MHGU_HOME; with a game
// folder argument, the current folder). A missing file is written with the defaults, so
// deleting it resets everything; keys that are missing or not understood keep their defaults (the log says which).
//   MHGU_CONFIG=<path>   another settings file
//   MHGU_WINDOW=WxH      windowed at that size, MHGU_RENDER=WxH  3D resolution, MHGU_MSAA=1|2|4|8, MHGU_FXAA=0|1,
//                        MHGU_PAD_POSITIONAL=0|1 (test runs; override the file)
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "config.h"
#include "rt.h"

Config g_config = {DISPLAY_BORDERLESS, 1920, 1080, 0, 0, 1, 1, 1, FACE_POSITION, 39500, "", 1.0f, 0.0f, 1.0f, 1};
uint32_t g_render_size[2] = {1920, 1080};
float g_render_aspect = 16.0f / 9.0f;
float g_fov_scale = 1.0f;
uint32_t g_ui_size[2] = {1280, 720};
float g_ui_anchor_aspect = 16.0f / 9.0f;

static const char DEFAULT_INI[] =
    "; MHGU Recomp settings. Delete this file to get the defaults back: it is written again at the next start.\n"
    "\n"
    "[Display]\n"
    "; Fullscreen, Windowed or Borderless (a borderless window covering the whole screen).\n"
    "; Alt+Enter switches between Windowed and the full-screen mode chosen here.\n"
    "Mode = Borderless\n"
    "\n"
    "; Screen size: WxH (1280x720, 1600x900, 1920x1080, 2560x1440...) or Desktop (the monitor's own resolution).\n"
    "; Fullscreen switches the monitor to this mode, Windowed opens a window this size (it can be resized), and\n"
    "; Borderless always covers the screen, scaling the game's image to it.\n"
    "Resolution = 1920x1080\n"
    "\n"
    "; The game's 3D resolution: Auto (matches Resolution) or WxH. Lower is faster, higher is sharper;\n"
    "; the Switch renders 1920x1080 docked. Above Resolution it supersamples (smoothest at exactly double, e.g.\n"
    "; 3840x2160 for 1920x1080).\n"
    "RenderResolution = Auto\n"
    "\n"
    "; Aspect ratio: Auto (matches screen / render resolution, supports 21:9, 32:9, etc.; a screen narrower than 16:9,\n"
    "; such as 16:10, gets 16:9 with bars above and below), 16:9, 21:9, 32:9 or custom float.\n"
    "AspectRatio = Auto\n"
    "\n"
    "; 3D camera FOV scale multiplier: 1.0 = default (Hor+ scaling for ultrawide).\n"
    "; Set > 1.0 (e.g. 1.1, 1.2) for wider view, < 1.0 for closer view.\n"
    "FOV = 1.0\n"
    "\n"
    "; 2D UI anchor mode for ultrawide / super ultrawide displays:\n"
    "; 1 = 16:9 (centered 16:9 pillarbox HUD area, classic layout)\n"
    "; 2 = 21:9 (HUD elements spread to 21:9 bounds)\n"
    "; 3 = 32:9 (HUD elements spread to 32:9 screen bounds)\n"
    "; If a mode is chosen that is wider than the current display aspect ratio, it automatically\n"
    "; defaults back to default 16:9 (Mode 1). 2D UI elements always maintain 1:1 square pixel aspect ratio.\n"
    "UIAnchor = 1\n"
    "\n"
    "[Anti-aliasing]\n"
    "; MSAA: Off, 2x, 4x or 8x. Smooths the edges of 3D geometry and of some cut-out leaves and fences; each step\n"
    "; costs GPU time and video memory, a lot on older cards (an R9 270X at 1080p: 56 fps off, 35 at 2x, 28 at 4x).\n"
    "; F7 cycles through them while playing, to compare. (The Switch version has none.)\n"
    "MSAA = Off\n"
    "\n"
    "; FXAA: On or Off. The game's own edge smoothing: a filter over the finished image, slightly blurry.\n"
    "FXAA = On\n"
    "\n"
    "[Performance]\n"
    "; With VSync on, frames are presented in sync with the display. With it off, tearing is possible.\n"
    "VSync = On\n"
    "\n"
    "[Controls]\n"
    "; Controller face buttons: Position or Label.\n"
    "; Position: the Switch layout the game is made for - the right button is A (confirm), the bottom one B, the left\n"
    ";   one Y, the top one X, whatever is printed on them (on an Xbox controller the in-game icons then don't match).\n"
    "; Label: by the letter printed on the button (an Xbox controller's A is A; the icons match, the layout is awkward).\n"
    "FaceButtons = Position\n"
    "\n"
    "[Mouse]\n"
    "; Mouse look: click in the game window to capture the mouse (it then turns the camera, as the right stick), Esc\n"
    "; lets it go. Sensitivity: 1 = full stick tilt at a brisk mouse movement; 0.5 slower, 2 faster (0.1 to 10). The\n"
    "; game's own camera options (speed, inverted axes) apply on top.\n"
    "MouseSensitivity = 1.0\n"
    "\n"
    "[Multiplayer]\n"
    "; Local Play (the Switch's wireless play with people nearby) over the network. Create a hub under Local Play to\n"
    "; host: the others reach your computer on this port. Over the internet the host forwards it in their router,\n"
    "; TCP and UDP (TCP alone works too, but copes worse with a bad connection); nobody else needs to.\n"
    "Port = 39500\n"
    "\n"
    "; Search Hubs finds hubs on your LAN by itself. To reach a host elsewhere, put its address here: an IP or name,\n"
    "; with :port if it isn't the Port above. Several: separate them with commas. Example: Join = 203.0.113.7:39500\n"
    "Join =\n";

static void ini_path(char *buf, size_t size) {
    const char *e = getenv("MHGU_CONFIG");
    if (e && *e) { snprintf(buf, size, "%s", e); return; }
    snprintf(buf, size, "mhgurecomp.ini");  // (started on its own the game runs in its folder, or MHGU_HOME: main.c)
}

// lower case, spaces and '_' / '-' removed: "Borderless Window" == "borderlesswindow"
static void squash(char *s) {
    char *d = s;
    for (; *s; s++) if (!isspace((unsigned char)*s) && *s != '_' && *s != '-') *d++ = (char)tolower((unsigned char)*s);
    *d = 0;
}

static bool parse_size(const char *v, int *w, int *h) {
    int a, b;
    char x;
    if (sscanf(v, "%d %c %d", &a, &x, &b) != 3 || (x != 'x' && x != 'X' && x != '*')) return false;
    if (a < 320 || b < 180 || a > 16384 || b > 16384) return false;
    *w = a, *h = b;
    return true;
}

static int desktop_w, desktop_h;
static bool render_auto = true;

static void set_key(const char *key, char *val, int line) {
    char k[64], v[256];
    snprintf(k, sizeof k, "%s", key);
    snprintf(v, sizeof v, "%s", val);
    squash(k);
    squash(v);
    bool ok = true;
    if (!strcmp(k, "mode")) {
        if (!strcmp(v, "fullscreen") || !strcmp(v, "exclusive") || !strcmp(v, "exclusivefullscreen"))
            g_config.display_mode = DISPLAY_FULLSCREEN;
        else if (!strcmp(v, "windowed") || !strcmp(v, "window")) g_config.display_mode = DISPLAY_WINDOWED;
        else if (!strncmp(v, "borderless", 10)) g_config.display_mode = DISPLAY_BORDERLESS;
        else ok = false;
    } else if (!strcmp(k, "resolution")) {
        if (!strcmp(v, "desktop") || !strcmp(v, "auto")) g_config.width = g_config.height = 0;
        else ok = parse_size(v, &g_config.width, &g_config.height);
    } else if (!strcmp(k, "renderresolution")) {
        if (!strcmp(v, "auto")) render_auto = true;
        else if ((ok = parse_size(v, &g_config.render_w, &g_config.render_h))) render_auto = false;
    } else if (!strcmp(k, "aspectratio") || !strcmp(k, "aspect")) {
        if (!strcmp(v, "auto") || !strcmp(v, "native") || !strcmp(v, "default")) {
            g_config.aspect_ratio = 0.0f;
        } else if (strchr(v, ':') || strchr(v, '/')) {
            float num = 0, den = 0;
            char sep = strchr(v, ':') ? ':' : '/';
            if (sscanf(v, "%f%c%f", &num, &sep, &den) == 3 && den > 0.0f && num > 0.0f) {
                g_config.aspect_ratio = num / den;
            } else ok = false;
        } else {
            float f = strtof(v, NULL);
            if (f >= 0.5f && f <= 10.0f) g_config.aspect_ratio = f;
            else ok = false;
        }
    } else if (!strcmp(k, "fov") || !strcmp(k, "fovscale")) {
        float f = strtof(v, NULL);
        if (f >= 0.1f && f <= 5.0f) g_config.fov = f;
        else ok = false;
    } else if (!strcmp(k, "uianchor") || !strcmp(k, "ui_anchor") || !strcmp(k, "anchor")) {
        if (!strcmp(v, "1") || !strcmp(v, "16:9") || !strcmp(v, "16/9")) g_config.ui_anchor = 1;
        else if (!strcmp(v, "2") || !strcmp(v, "21:9") || !strcmp(v, "21/9")) g_config.ui_anchor = 2;
        else if (!strcmp(v, "3") || !strcmp(v, "32:9") || !strcmp(v, "32/9")) g_config.ui_anchor = 3;
        else ok = false;
    } else if (!strcmp(k, "msaa")) {
        if (!strcmp(v, "off") || !strcmp(v, "none") || !strcmp(v, "0") || !strcmp(v, "1") || !strcmp(v, "1x"))
            g_config.msaa = 1;
        else if (!strcmp(v, "2x") || !strcmp(v, "2")) g_config.msaa = 2;
        else if (!strcmp(v, "4x") || !strcmp(v, "4")) g_config.msaa = 4;
        else if (!strcmp(v, "8x") || !strcmp(v, "8")) g_config.msaa = 8;
        else ok = false;
    } else if (!strcmp(k, "fxaa")) {
        if (!strcmp(v, "on") || !strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "yes")) g_config.fxaa = 1;
        else if (!strcmp(v, "off") || !strcmp(v, "0") || !strcmp(v, "false") || !strcmp(v, "no")) g_config.fxaa = 0;
        else ok = false;
    } else if (!strcmp(k, "vsync")) {
        if (!strcmp(v, "on") || !strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "yes")) g_config.vsync = 1;
        else if (!strcmp(v, "off") || !strcmp(v, "0") || !strcmp(v, "false") || !strcmp(v, "no")) g_config.vsync = 0;
        else ok = false;
    } else if (!strcmp(k, "facebuttons")) {
        if (!strcmp(v, "position") || !strcmp(v, "positional") || !strcmp(v, "nintendo"))
            g_config.face_buttons = FACE_POSITION;
        else if (!strcmp(v, "label") || !strcmp(v, "labels") || !strcmp(v, "xbox"))
            g_config.face_buttons = FACE_LABEL;
        else ok = false;
    } else if (!strcmp(k, "mousesensitivity")) {
        float f = strtof(v, NULL);
        if ((ok = f >= 0.1f && f <= 10.0f)) g_config.mouse_sensitivity = f;
    } else if (!strcmp(k, "port")) {
        int p = atoi(v);
        if (p > 0 && p < 65536) g_config.ldn_port = p;
        else ok = false;
    } else if (!strcmp(k, "join")) {
        snprintf(g_config.ldn_join, sizeof g_config.ldn_join, "%s", val);  // (as written: names keep their dashes)
    } else {
        LOG("[config] line %d: unknown setting \"%s\" (ignored)\n", line, key);
        return;
    }
    if (!ok) LOG("[config] line %d: \"%s\" is not a value %s takes; using the default\n", line, val, key);
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

// The largest size inside w x h matching the given aspect ratio, even numbers.
static void fit_aspect(int w, int h, float aspect, int *rw, int *rh) {
    if (aspect <= 0.0f) aspect = 16.0f / 9.0f;
    if ((float)w / (float)h > aspect)
        w = (int)((float)h * aspect + 0.5f);
    else
        h = (int)((float)w / aspect + 0.5f);
    *rw = w & ~1, *rh = h & ~1;
}

// Sections of DEFAULT_INI the file lacks (written by an older build) are added with their defaults at its end; the
// player's own settings stay as they are.
static void append_missing_sections(const char *path, const char *seen) {
    FILE *o = NULL;
    for (const char *p = strstr(DEFAULT_INI, "\n["); p;) {
        const char *start = p + 1, *end = strstr(start, "\n["), *close = strchr(start, ']');
        p = end;
        char name[64], key[70];
        snprintf(name, sizeof name, "%.*s", (int)(close - start - 1), start + 1);
        for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
        snprintf(key, sizeof key, "|%s|", name);
        if (strstr(seen, key)) continue;
        if (!o && !(o = fopen(path, "a"))) return;
        fprintf(o, "\n%.*s", (int)(end ? end - start : (long)strlen(start)), start);
        LOG("[config] added the [%s] section to %s\n", name, path);
    }
    if (o) fclose(o);
}

void config_load(void) {
    char path[1100];
    ini_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) {
        FILE *o = fopen(path, "w");
        if (o) { fputs(DEFAULT_INI, o); fclose(o); LOG("[config] wrote the default settings to %s\n", path); }
        else LOG("[config] %s is missing and could not be written; using the defaults\n", path);
    } else {
        char buf[512], seen[512] = "|";
        int line = 0;
        while (fgets(buf, sizeof buf, f)) {
            line++;
            char *s = trim(buf);
            if (*s == '[' && strchr(s, ']') && strlen(seen) + strlen(s) + 2 < sizeof seen) {
                for (char *q = s + 1; *q != ']'; q++) {
                    size_t n = strlen(seen);
                    seen[n] = (char)tolower((unsigned char)*q), seen[n + 1] = 0;
                }
                strcat(seen, "|");
            }
            if (!*s || *s == ';' || *s == '#' || *s == '[') continue;
            char *eq = strchr(s, '=');
            if (!eq) { LOG("[config] line %d: no '=' (ignored)\n", line); continue; }
            *eq = 0;
            char *val = trim(eq + 1), *cmt = strpbrk(val, ";#");
            if (cmt) *cmt = 0;
            set_key(trim(s), trim(val), line);
        }
        fclose(f);
        append_missing_sections(path, seen);
    }

    const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    // (in pixels: a mode's size is in points where pixel_density is above 1, as on a Retina Mac)
    float density = dm && dm->pixel_density > 0.0f ? dm->pixel_density : 1.0f;
    desktop_w = dm ? (int)(dm->w * density + 0.5f) : 1920, desktop_h = dm ? (int)(dm->h * density + 0.5f) : 1080;
    if (!g_config.width) g_config.width = desktop_w, g_config.height = desktop_h;

    const char *e = getenv("MHGU_WINDOW");
    int w, h;
    if (e && parse_size(e, &w, &h)) g_config.display_mode = DISPLAY_WINDOWED, g_config.width = w, g_config.height = h;
    if (getenv("MHGU_HIDDEN")) g_config.display_mode = DISPLAY_WINDOWED;
    if ((e = getenv("MHGU_MSAA"))) g_config.msaa = atoi(e) >= 8 ? 8 : atoi(e) >= 4 ? 4 : atoi(e) >= 2 ? 2 : 1;
    if ((e = getenv("MHGU_FXAA"))) g_config.fxaa = atoi(e) != 0;
    if ((e = getenv("MHGU_PAD_POSITIONAL"))) g_config.face_buttons = atoi(e) ? FACE_POSITION : FACE_LABEL;
    if ((e = getenv("MHGU_LDN_PORT")) && atoi(e) > 0) g_config.ldn_port = atoi(e);
    if ((e = getenv("MHGU_LDN_JOIN"))) snprintf(g_config.ldn_join, sizeof g_config.ldn_join, "%s", e);
    if ((e = getenv("MHGU_ASPECT"))) {
        if (!strcmp(e, "auto")) g_config.aspect_ratio = 0.0f;
        else if (strchr(e, ':')) { float n = 0, d = 0; if (sscanf(e, "%f:%f", &n, &d) == 2 && d > 0) g_config.aspect_ratio = n / d; }
        else g_config.aspect_ratio = strtof(e, NULL);
    }
    if ((e = getenv("MHGU_FOV"))) {
        float f = strtof(e, NULL);
        if (f >= 0.1f && f <= 5.0f) g_config.fov = f;
    }
    e = getenv("MHGU_RENDER");
    if (e && parse_size(e, &w, &h)) render_auto = false, g_config.render_w = w, g_config.render_h = h;

    int target_w = g_config.width;
    int target_h = g_config.height;
    if (g_config.display_mode == DISPLAY_BORDERLESS) {
        if (target_w > desktop_w) target_w = desktop_w;
        if (target_h > desktop_h) target_h = desktop_h;
    }

    if (render_auto) {
        if (g_config.aspect_ratio > 0.0f) {
            fit_aspect(target_w, target_h, g_config.aspect_ratio, &w, &h);
            g_config.render_w = w, g_config.render_h = h;
        } else {
            g_config.render_w = target_w & ~1, g_config.render_h = target_h & ~1;
        }
    } else {
        if (g_config.aspect_ratio > 0.0f) {
            fit_aspect(g_config.render_w, g_config.render_h, g_config.aspect_ratio, &w, &h);
            g_config.render_w = w, g_config.render_h = h;
        } else {
            g_config.render_w = g_config.render_w & ~1, g_config.render_h = g_config.render_h & ~1;
        }
    }
    // Auto on a screen narrower than 16:9 (16:10 laptops): the game's 2D UI is laid out on a 16:9 canvas and is only
    // unstretched for wider screens (exec.c), so the picture stays 16:9 and the presentation fits it with bars.
    if (g_config.aspect_ratio <= 0.0f && (float)g_config.render_w / (float)g_config.render_h < 16.0f / 9.0f - 0.01f) {
        fit_aspect(g_config.render_w, g_config.render_h, 16.0f / 9.0f, &w, &h);
        g_config.render_w = w, g_config.render_h = h;
    }
    g_render_size[0] = (uint32_t)g_config.render_w;
    g_render_size[1] = (uint32_t)g_config.render_h;

    if (g_config.aspect_ratio > 0.0f)
        g_render_aspect = g_config.aspect_ratio;
    else
        g_render_aspect = (float)g_config.render_w / (float)g_config.render_h;
    g_fov_scale = g_config.fov > 0.0f ? g_config.fov : 1.0f;

    if ((e = getenv("MHGU_UI_ANCHOR"))) {
        int a = atoi(e);
        if (a >= 1 && a <= 3) g_config.ui_anchor = a;
    }

    float chosen_aspect = 16.0f / 9.0f;
    if (g_config.ui_anchor == 2) chosen_aspect = 21.0f / 9.0f;
    else if (g_config.ui_anchor == 3) chosen_aspect = 32.0f / 9.0f;

    // If an anchor mode is selected that the current aspect ratio doesn't support, default back to 16:9 (Mode 1)
    if (chosen_aspect > g_render_aspect + 0.05f) {
        LOG("[config] UIAnchor mode %d (aspect %.3f) is not supported by current aspect ratio (%.3f); defaulting to Mode 1 (16:9)\n",
            g_config.ui_anchor, chosen_aspect, g_render_aspect);
        g_config.ui_anchor = 1;
        chosen_aspect = 16.0f / 9.0f;
    }
    g_ui_anchor_aspect = chosen_aspect;

    g_ui_size[1] = 720;
    g_ui_size[0] = (uint32_t)(720.0f * chosen_aspect + 0.5f) & ~1;
    if (g_ui_size[0] < 1280) g_ui_size[0] = 1280;

    static const char *const modes[] = {"windowed", "fullscreen", "borderless"};
    LOG("[config] %s: %s %dx%d, 3D %dx%d (aspect %.3f, FOV x%.2f, UI anchor %d [%.3f], canvas %ux%u), vsync %s, MSAA %dx, FXAA %s, face buttons by %s\n", path,
        modes[g_config.display_mode], g_config.width, g_config.height, g_config.render_w, g_config.render_h, g_render_aspect, g_fov_scale,
        g_config.ui_anchor, g_ui_anchor_aspect, g_ui_size[0], g_ui_size[1],
        g_config.vsync ? "on" : "off", g_config.msaa, g_config.fxaa ? "on" : "off", g_config.face_buttons == FACE_LABEL ? "label" : "position");
}
