/* config.exe -- the player's settings program, installed next to the game.
 *
 * Drawn by ../ui/nhl_ui.c like the game's F1 menu, in the look of the game's own menus.
 * Video tab: the same options as the F1 menu, so they can be set before the game runs. Saved in
 * <install folder>\data\settings.ini, [display], and read when the game starts.
 * Controls tab: the keyboard remapper, <install folder>\data\keymap.ini (see overrides/nhl_keymap.h).
 * Textures tab: switches for the hi-res texture pack (a download button when it is not installed), saved in
 * settings.ini, [textures]: enabled and one key per kind of texture (rink, logos, jerseys, glow, other).
 *
 * Mouse: click a tab, a row's arrows, a key slot or a button; right click on a key slot clears it.
 * Keyboard: arrows, Enter, Tab (next page), Delete (clear a key), Ctrl+S (save), Esc (close).
 *
 * config.exe /shot <file.bmp> <page 0-2> draws one page into a picture and exits (for checks). */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ui/nhl_ui_gdi.h"

/* ---- video options (the same as the game's F1 menu) ------------------------------------------- */
typedef struct {
    const char *label;       /* the line's name */
    const char *key;         /* settings.ini [display] key, or "section:key" */
    int count;               /* number of choices */
    const char *const *text; /* their names */
    const int *value;        /* the number stored for each choice */
    int def;                 /* the choice shown when the key is missing, and by Reset */
} VideoOpt;

static const char *const T_RES[] = { "1x  640x480 (Native)", "2x  1280x960", "3x  1920x1440", "4x  2560x1920", "5x  3200x2400" };
static const int V_RES[] = { 1, 2, 3, 4, 5 };
static const char *const T_OFFON[] = { "Off", "On" };
static const int V_OFFON[] = { 0, 1 };
static const char *const T_STRETCH[] = { "Off (keeps shape)", "On (fills window)" };
static const char *const T_ASPECT[] = { "Auto (match screen)", "4:3 (original)", "16:9 widescreen", "16:10 widescreen", "21:9 ultrawide" };
static const int V_ASPECT[] = { 4, 0, 1, 2, 3 };   /* 4 = Auto (widescreen.h NHL_WS_AUTO), the default */
static const char *const T_FPS[] = { "30", "60 (original)", "120", "144", "240" };
static const int V_FPS[] = { 30, 60, 120, 144, 240 };
static const char *const T_ANISO[] = { "Off", "2x", "4x", "8x", "16x" };
static const int V_ANISO[] = { 1, 2, 4, 8, 16 };

#define NVIDEO 9
static const VideoOpt VIDEO[NVIDEO] = {
    { "Render scale",       "resolution_scale", 5, T_RES,     V_RES,    0 },
    { "Fullscreen",         "fullscreen",       2, T_OFFON,   V_OFFON,  1 },
    { "Aspect ratio",       "aspect",           5, T_ASPECT,  V_ASPECT, 0 },
    { "Stretch image",      "stretch",          2, T_STRETCH, V_OFFON,  0 },
    { "VSync",              "vsync",            2, T_OFFON,   V_OFFON,  0 },
    { "Frame rate",         "frame_rate",       5, T_FPS,     V_FPS,    1 },
    { "SMAA anti-aliasing", "smaa",             2, T_OFFON,   V_OFFON,  0 },
    { "Anisotropic filter", "anisotropy",       5, T_ANISO,   V_ANISO,  0 },
    { "Check for updates",  "update:check",     2, T_OFFON,   V_OFFON,  1 },   /* not in the F1 menu */
};

enum { PAGE_VIDEO, PAGE_CONTROLS, PAGE_TEXTURES };
static const char *const TABS[3] = { "VIDEO", "CONTROLS", "TEXTURES" };
static const char *const VIDEO_HELP[NVIDEO] = {
    "The size the game is drawn at. 1x is the Xbox's 640x480.",
    "Starts the game in a borderless full-screen window.",
    "Widescreen shows more rink. Menus keep their shape.",
    "Fills the window instead of keeping the picture's shape.",
    "Waits for the screen, which stops tearing.",
    "Above 60 the game is smoother at the same speed.",
    "Smooths jagged edges (SMAA, Ultra quality).",
    "Keeps the ice and boards sharp at an angle.",
    "Once a day at start-up; asks before it updates." };

/* VIDEO[i]'s settings.ini section and key */
static const char *opt_key(int i, char *sect, size_t n)
{
    const char *colon = strchr(VIDEO[i].key, ':');
    if (!colon) { snprintf(sect, n, "display"); return VIDEO[i].key; }
    snprintf(sect, n, "%.*s", (int)(colon - VIDEO[i].key), VIDEO[i].key);
    return colon + 1;
}

#define NTEXCAT 5
static const char *const TEX_KEY[NTEXCAT] = { "rink", "logos", "jerseys", "glow", "other" };
static const char *const TEX_LABEL[NTEXCAT] = { "Rink", "Logos", "Jerseys", "Glow", "Other" };
static const char *const TEX_NOTE[NTEXCAT] = {
    "ice, lines, boards, glass, center-ice logo", "team and league art", "jerseys, numbers, names",
    "lights and spotlights", "faces, arena details, the rest" };
#define TEX_URL "https://github.com/dalves408/nhlhitzpro-recomp/releases/tag/textures-1"
static int s_tex_on = 1, s_tex_cat[NTEXCAT] = { 1, 1, 1, 1, 1 };
static int s_tex_installed;

static unsigned char s_key[NHL_KEYMAP_COUNT][2];
static int s_vsel[NVIDEO];                    /* chosen index of each video option */
static int s_dirty;
static int s_page = PAGE_VIDEO;
static int s_light = 1;                       /* see system_light */
static int s_sel = 0, s_col;                  /* see NuiSettings.sel */
static int s_listen;                          /* the selected key slot waits for a key */
static char s_msg[200];                       /* the footer line; "" shows the selected row's help */
static NuiHits s_hits;
static HWND s_main;

/* Is there a picture in this folder or below it (three levels)? */
static int has_pictures(const char *dir, int depth)
{
    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH + 8];
    HANDLE h;
    int found = 0;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        size_t n = strlen(fd.cFileName);
        if (fd.cFileName[0] == '.') continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char sub[MAX_PATH];
            snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
            if (depth < 3 && has_pictures(sub, depth + 1)) found = 1;
        } else if (n > 20 && (!_stricmp(fd.cFileName + n - 4, ".png") || !_stricmp(fd.cFileName + n - 4, ".bmp")))
            found = 1;
    } while (!found && FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

/* The pack the installer put next to this program, or pictures in the player's own folder */
static int pack_installed(void)
{
    char d[MAX_PATH], *sl;
    if (GetModuleFileNameA(NULL, d, sizeof d - 16) && (sl = strrchr(d, '\\'))) {
        strcpy(sl, "\\texture_pack");
        if (has_pictures(d, 0)) return 1;
    }
    if (nhl_data_path(d, sizeof d - 40, "texture_pack")) {
        if (has_pictures(d, 0)) return 1;
    }
    return 0;
}

static void ini_path(const char *name, char *out, size_t n)
{
    if (!nhl_data_path(out, n, name))
        snprintf(out, n, "%s", name);
}

/* ---- load and save --------------------------------------------------------------------------- */
static void load_video(void)
{
    char path[MAX_PATH];
    int i, j;
    ini_path("settings.ini", path, sizeof path);
    for (i = 0; i < NVIDEO; i++) {
        char sect[16];
        const char *key = opt_key(i, sect, sizeof sect);
        int v = (int)GetPrivateProfileIntA(sect, key, -1000, path);
        int pick = VIDEO[i].def;
        if (v == -1000 && !strcmp(VIDEO[i].key, "smaa")) {   /* an older file: msaa=1 (off), 2, 4 or 8 reads as SMAA off/on */
            int m = (int)GetPrivateProfileIntA("display", "msaa", -1000, path);
            if (m != -1000) v = m > 1;
        }
        if (v != -1000) {                              /* the choice with the nearest stored number */
            int best = 1 << 30;
            if (VIDEO[i].value == V_FPS && (v <= 0 || v > 240)) v = 240;   /* the old "Uncapped" */
            for (j = 0; j < VIDEO[i].count; j++) {
                int d = abs(VIDEO[i].value[j] - v);
                if (d < best) { best = d; pick = j; }
            }
        }
        s_vsel[i] = pick;
    }
}

static void load_textures(void)
{
    char path[MAX_PATH];
    int i;
    ini_path("settings.ini", path, sizeof path);
    s_tex_on = GetPrivateProfileIntA("textures", "enabled", 1, path) != 0;
    for (i = 0; i < NTEXCAT; i++) s_tex_cat[i] = GetPrivateProfileIntA("textures", TEX_KEY[i], 1, path) != 0;
    s_tex_installed = pack_installed();
}

static int save_textures(void)
{
    char path[MAX_PATH];
    int i, ok;
    ini_path("settings.ini", path, sizeof path);
    ok = WritePrivateProfileStringA("textures", "enabled", s_tex_on ? "1" : "0", path);
    for (i = 0; i < NTEXCAT; i++)
        ok &= WritePrivateProfileStringA("textures", TEX_KEY[i], s_tex_cat[i] ? "1" : "0", path);
    return ok;
}

static int save_video(void)
{
    char path[MAX_PATH], val[16];
    int i, ok = 1;
    ini_path("settings.ini", path, sizeof path);
    for (i = 0; i < NVIDEO; i++) {
        char sect[16];
        const char *key = opt_key(i, sect, sizeof sect);
        snprintf(val, sizeof val, "%d", VIDEO[i].value[s_vsel[i]]);
        ok &= WritePrivateProfileStringA(sect, key, val, path);
    }
    return ok;
}

/* ---- the screen ------------------------------------------------------------------------------ */
static int cur_page(void)
{
    if (s_page == PAGE_CONTROLS) return NUI_PAGE_CONTROLS;
    if (s_page == PAGE_TEXTURES) return s_tex_installed ? NUI_PAGE_TEXTURES : NUI_PAGE_NOPACK;
    return NUI_PAGE_VIDEO;
}

/* rows that can be selected on this page; the buttons follow */
static int row_count(void)
{
    if (s_page == PAGE_CONTROLS) return NUI_KEYS;
    if (s_page == PAGE_TEXTURES) return s_tex_installed ? 1 + NTEXCAT : 1;
    return NVIDEO;
}

/* the 4x pictures need Render Scale 2x or higher */
static int tex_row_disabled(int i) { return s_vsel[0] == 0 || (i > 0 && !s_tex_on); }

static void build(NuiSettings *u)
{
    static const char *const NOPACK[4] = {
        "The hi-res texture pack is not installed.",
        "It replaces the ice, boards, logos, jerseys and more with 4x sharper pictures.",
        "Download it with the button, run its installer,",
        "then open this program again." };
    int i;
    memset(u, 0, sizeof *u);
    for (i = 0; i < 3; i++) u->tabs[i] = TABS[i];
    u->ntabs = 3;
    u->tab = s_page;
    u->page = cur_page();
    u->sel = s_sel;
    u->col = s_col;
    u->listening = s_listen;
    u->keys = (const unsigned char (*)[2])s_key;
    u->buttons[0] = "DEFAULTS"; u->buttons[1] = "SAVE"; u->buttons[2] = "CLOSE";
    u->nbuttons = 3;
    u->primary = s_dirty ? 1 : -1;
    u->light = s_light;
    if (u->page == NUI_PAGE_VIDEO) {
        for (i = 0; i < NVIDEO; i++) {
            u->rows[i].label = VIDEO[i].label;
            u->rows[i].value = VIDEO[i].text[s_vsel[i]];
        }
        u->nrows = NVIDEO;
    } else if (u->page == NUI_PAGE_TEXTURES) {
        for (i = 0; i <= NTEXCAT; i++) {
            int on = i ? s_tex_cat[i - 1] : s_tex_on;
            u->rows[i].label = i ? TEX_LABEL[i - 1] : "Hi-res textures";
            u->rows[i].note = i ? TEX_NOTE[i - 1] : NULL;
            u->rows[i].disabled = tex_row_disabled(i);
            u->rows[i].value = s_vsel[0] == 0 && i == 0 ? "Needs 2x or higher" : on ? "On" : "Off";
        }
        u->nrows = 1 + NTEXCAT;
    } else if (u->page == NUI_PAGE_NOPACK) {
        for (i = 0; i < 4; i++) u->rows[i].label = NOPACK[i];
        u->nrows = 4;
    }
    if (s_msg[0]) u->help = s_msg;
    else if (s_page == PAGE_CONTROLS) u->help = "Click a slot, then press a key. Del clears it.";
    else if (s_page == PAGE_VIDEO)
        u->help = s_sel >= 0 && s_sel < NVIDEO ? VIDEO_HELP[s_sel] : "These are also in the game's F1 menu.";
    else if (!s_tex_installed) u->help = "The game plays with its own textures until the pack is installed.";
    else if (s_vsel[0] == 0) u->help = "Set Render scale to 2x or higher to use the pack.";
    else u->help = "Changes apply the next time the game starts.";
}

/* ---- light or dark ------------------------------------------------------------------------------ */
/* Light unless Windows is set to dark mode for apps (Settings, Personalization, Colors). NHL_UI_THEME=light
 * or dark overrides it (screenshots). */
static int system_light(void)
{
    const char *force = getenv("NHL_UI_THEME");
    DWORD v = 1, n = sizeof v;
    if (force && !_stricmp(force, "dark")) return 0;
    if (force && !_stricmp(force, "light")) return 1;
    if (RegGetValueA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     "AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &n) != ERROR_SUCCESS)
        return 1;
    return v != 0;
}

/* The title bar follows: DWMWA_USE_IMMERSIVE_DARK_MODE (20; 19 before Windows 10 20H1). */
static void title_bar_theme(HWND h)
{
    typedef HRESULT (WINAPI *SetAttr)(HWND, DWORD, LPCVOID, DWORD);
    static SetAttr set;
    static int tried;
    BOOL dark = !s_light;
    if (!tried) {
        HMODULE dwm = LoadLibraryA("dwmapi.dll");
        tried = 1;
        if (dwm) set = (SetAttr)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
    }
    if (set && FAILED(set(h, 20, &dark, sizeof dark))) set(h, 19, &dark, sizeof dark);
}

/* Draws the screen at w x h, as large as fits without changing its shape, centred. */
static void draw(NuiGdi *g, int w, int h)
{
    NuiSettings u;
    float sx = (float)w / NUI_W, sy = (float)h / NUI_H;
    g->c.s = sx < sy ? sx : sy;
    g->c.ox = (w - NUI_W * g->c.s) / 2;
    g->c.oy = (h - NUI_H * g->c.s) / 2;
    build(&u);
    nui_settings(&g->c, &u, &s_hits);
}

static void paint(HWND h)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT r;
    NuiGdi g;
    GetClientRect(h, &r);
    if (r.right > 0 && r.bottom > 0 && nui_gdi_begin(&g, dc, r.right, r.bottom)) {
        draw(&g, r.right, r.bottom);
        BitBlt(dc, 0, 0, r.right, r.bottom, g.dc, 0, 0, SRCCOPY);
        nui_gdi_end(&g);
    }
    EndPaint(h, &ps);
}

static void redraw(void) { InvalidateRect(s_main, NULL, FALSE); }

/* ---- actions ----------------------------------------------------------------------------------- */
static void set_page(int page)
{
    s_page = (page + 3) % 3;
    if (s_sel >= 0) s_sel = 0;
    s_col = 0;
    s_listen = 0;
    s_msg[0] = 0;
}

static void change(int row, int dir)
{
    if (s_page == PAGE_VIDEO && row >= 0 && row < NVIDEO) {
        s_vsel[row] = (s_vsel[row] + dir + VIDEO[row].count) % VIDEO[row].count;
    } else if (s_page == PAGE_TEXTURES && s_tex_installed && row >= 0 && row <= NTEXCAT) {
        if (tex_row_disabled(row)) return;
        if (row == 0) s_tex_on = !s_tex_on;
        else s_tex_cat[row - 1] = !s_tex_cat[row - 1];
    } else
        return;
    s_dirty = 1;
    s_msg[0] = 0;
}

static void begin_listen(void)
{
    char what[32];
    s_listen = 1;
    snprintf(what, sizeof what, "%s", s_col ? "alternate key" : "key");
    snprintf(s_msg, sizeof s_msg, "Press the new %s  (Esc cancels).", what);
}

static void assign(int vk)
{
    char n[32];
    int from;
    if (vk == VK_ESCAPE) { s_listen = 0; snprintf(s_msg, sizeof s_msg, "Cancelled."); return; }
    nui_key_name(vk, n, sizeof n);
    if (nui_key_reserved(vk) || vk > 255) {
        snprintf(s_msg, sizeof s_msg, "%s is used by the game itself. Press another key.", n);
        return;
    }
    from = nui_key_assign(s_key, nui_key_order[s_sel], s_col, vk);
    if (from >= 0 && from != nui_key_order[s_sel])
        snprintf(s_msg, sizeof s_msg, "%s was moved here from another action.", n);
    else
        s_msg[0] = 0;
    s_listen = 0;
    s_dirty = 1;
}

static void clear_slot(void)
{
    if (s_page != PAGE_CONTROLS || s_sel < 0 || s_sel >= NUI_KEYS) return;
    s_key[nui_key_order[s_sel]][s_col] = 0;
    s_dirty = 1;
    snprintf(s_msg, sizeof s_msg, "Cleared.");
}

static void do_reset(void)
{
    int i;
    if (s_page == PAGE_VIDEO) {
        for (i = 0; i < NVIDEO; i++) s_vsel[i] = VIDEO[i].def;
        snprintf(s_msg, sizeof s_msg, "Default video settings. Save to keep them.");
    } else if (s_page == PAGE_TEXTURES) {
        s_tex_on = 1;
        for (i = 0; i < NTEXCAT; i++) s_tex_cat[i] = 1;
        snprintf(s_msg, sizeof s_msg, "All textures on. Save to keep it.");
    } else {
        memcpy(s_key, NUI_KEY_DEFAULT, sizeof s_key);
        s_listen = 0;
        snprintf(s_msg, sizeof s_msg, "Default keys. Save to keep them.");
    }
    s_dirty = 1;
}

static int do_save(void)
{
    if (!save_video() || !nui_keys_save(s_key) || !save_textures()) {
        MessageBoxA(s_main, "The settings could not be saved.", "NHL Hitz Pro", MB_ICONERROR);
        return 0;
    }
    s_dirty = 0;
    snprintf(s_msg, sizeof s_msg, "Saved. The game uses this the next time it starts.");
    return 1;
}

static void press_button(int id)
{
    if (id == NUI_BUTTON_DOWNLOAD) {
        ShellExecuteA(s_main, "open", TEX_URL, NULL, NULL, SW_SHOWNORMAL);
        snprintf(s_msg, sizeof s_msg, "The download page opened in your browser.");
    } else if (id == 0) do_reset();
    else if (id == 1) do_save();
    else if (id == 2) PostMessageA(s_main, WM_CLOSE, 0, 0);
}

static void on_key(int vk)
{
    int rows = row_count();
    if (s_listen) { assign(vk); return; }
    if (vk == VK_ESCAPE) { PostMessageA(s_main, WM_CLOSE, 0, 0); return; }
    if (vk == 'S' && (GetKeyState(VK_CONTROL) & 0x8000)) { do_save(); return; }
    if (vk == VK_TAB) {
        set_page(s_page + ((GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1));
        return;
    }
    if (vk == VK_DELETE) { clear_slot(); return; }
    if (s_sel < 0) {
        if (vk == VK_LEFT) set_page(s_page - 1);
        else if (vk == VK_RIGHT) set_page(s_page + 1);
        else if (vk == VK_DOWN || vk == VK_RETURN) s_sel = 0;
        return;
    }
    if (s_page == PAGE_CONTROLS && (vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT)) {
        nui_key_move(&s_sel, &s_col, vk == VK_LEFT ? -1 : vk == VK_RIGHT ? 1 : 0,
                     vk == VK_UP ? -1 : vk == VK_DOWN ? 1 : 0, 3);
        s_msg[0] = 0;
        return;
    }
    switch (vk) {
    case VK_UP:
        s_sel = s_sel >= rows ? rows - 1 : s_sel - 1;
        break;
    case VK_DOWN:
        if (s_sel < rows) s_sel++;
        break;
    case VK_LEFT:
        if (s_sel >= rows) { if (s_sel > rows) s_sel--; }
        else change(s_sel, -1);
        break;
    case VK_RIGHT:
        if (s_sel >= rows) { if (s_sel < rows + 2) s_sel++; }
        else change(s_sel, 1);
        break;
    case VK_RETURN: case VK_SPACE:
        if (s_sel >= rows) press_button(s_sel - rows);
        else if (s_page == PAGE_CONTROLS) begin_listen();
        else if (s_page == PAGE_TEXTURES && !s_tex_installed) press_button(NUI_BUTTON_DOWNLOAD);
        else change(s_sel, 1);
        return;
    default:
        return;
    }
    s_msg[0] = 0;
}

static void on_click(int x, int y, int right)
{
    const NuiHit *h = nui_hit(&s_hits, x, y);
    if (s_listen) { s_listen = 0; s_msg[0] = 0; }
    if (!h) return;
    switch (h->kind) {
    case NUI_HIT_TAB: set_page(h->id); break;
    case NUI_HIT_ROW: s_sel = h->id; s_msg[0] = 0; break;
    case NUI_HIT_PREV: case NUI_HIT_NEXT:
        s_sel = h->id;
        change(h->id, h->kind == NUI_HIT_PREV || right ? -1 : 1);
        break;
    case NUI_HIT_KEY:
        s_sel = h->id;
        s_col = h->sub;
        if (right) clear_slot(); else begin_listen();
        break;
    case NUI_HIT_BUTTON:
        if (!right) press_button(h->id);
        break;
    }
}

/* ---- window ------------------------------------------------------------------------------------ */
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_PAINT: paint(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (s_listen) {
            if (!(l & (1L << 30))) assign((int)w);
            redraw();
            return 0;                       /* no beeps, no menu keys, nothing leaks through */
        }
        if (m == WM_SYSKEYDOWN) break;      /* Alt+F4 */
        on_key((int)w);
        redraw();
        return 0;
    case WM_KEYUP: case WM_SYSKEYUP:
        if (s_listen) return 0;
        break;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN:
        on_click((short)LOWORD(l), (short)HIWORD(l), m == WM_RBUTTONDOWN);
        redraw();
        return 0;
    case WM_MOUSEMOVE: {
        const NuiHit *t = nui_hit(&s_hits, (short)LOWORD(l), (short)HIWORD(l));
        SetCursor(LoadCursorA(NULL, t && t->kind != NUI_HIT_ROW ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) return TRUE;
        break;
    case WM_CLOSE:
        if (s_dirty) {
            int r = MessageBoxA(h, "Save your changes before closing?", "NHL Hitz Pro", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (r == IDCANCEL) return 0;
            if (r == IDYES && !do_save()) return 0;
        }
        DestroyWindow(h);
        return 0;
    case WM_SETTINGCHANGE:                  /* dark mode switched on or off while open */
        if (l && !strcmp((const char *)l, "ImmersiveColorSet")) {
            s_light = system_light();
            title_bar_theme(h);
            redraw();
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

/* /shot: one page as a .bmp, without a window */
static int shot(const char *path, int page, int w, int h)
{
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    HDC screen = GetDC(NULL);
    NuiGdi g;
    FILE *f;
    if (!nui_gdi_begin(&g, screen, w, h)) return 1;
    set_page(page);
    draw(&g, w, h);
    GdiFlush();
    memset(&fh, 0, sizeof fh);
    memset(&ih, 0, sizeof ih);
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + (DWORD)w * h * 4;
    ih.biSize = sizeof ih; ih.biWidth = w; ih.biHeight = -h; ih.biPlanes = 1; ih.biBitCount = 32;
    f = fopen(path, "wb");
    if (f) {
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&ih, sizeof ih, 1, f);
        fwrite(g.c.px, 4, (size_t)w * h, f);
        fclose(f);
    }
    nui_gdi_end(&g);
    ReleaseDC(NULL, screen);
    return f ? 0 : 1;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSA wc;
    MSG msg;
    RECT r, work;
    float scale = 1;
    HDC dc;
    int w, h;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    (void)prev; (void)cmd;

    {   /* sharp on scaled screens: the window is sized for the screen's DPI */
        FARPROC aware = GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDPIAware");
        if (aware) aware();
    }
    s_light = system_light();
    nui_keys_load(s_key);
    load_video();
    load_textures();
    if (__argc >= 4 && !strcmp(__argv[1], "/shot"))
        return shot(__argv[2], atoi(__argv[3]), __argc > 5 ? atoi(__argv[4]) : NUI_W,
                    __argc > 5 ? atoi(__argv[5]) : NUI_H);

    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    wc.lpszClassName = "NhlHitzConfig";
    RegisterClassA(&wc);
    dc = GetDC(NULL);
    scale = GetDeviceCaps(dc, LOGPIXELSX) / 96.0f;
    ReleaseDC(NULL, dc);
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    /* never larger than the screen has room for */
    if (NUI_W * scale > (work.right - work.left) * 0.95f) scale = (work.right - work.left) * 0.95f / NUI_W;
    if (NUI_H * scale > (work.bottom - work.top) * 0.90f) scale = (work.bottom - work.top) * 0.90f / NUI_H;
    SetRect(&r, 0, 0, (int)(NUI_W * scale + 0.5f), (int)(NUI_H * scale + 0.5f));
    AdjustWindowRect(&r, style, FALSE);
    w = r.right - r.left;
    h = r.bottom - r.top;
    s_main = CreateWindowExA(0, wc.lpszClassName, "NHL Hitz Pro - Settings", style,
                             work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2,
                             w, h, NULL, NULL, inst, NULL);
    title_bar_theme(s_main);
    ShowWindow(s_main, show);
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return (int)msg.wParam;
}
