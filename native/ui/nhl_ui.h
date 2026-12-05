/* nhl_ui.h -- the menus of config.exe and the in-game F1 / Esc overlays, in the look of the game's own
 * menus (chrome title frame, blue scan-line panels, crimson selection bar) and its manual (the controls
 * page names every button for what it does on the ice).
 *
 * Portable C: shapes are drawn by a small anti-aliased rasterizer into a 32-bit buffer (premultiplied
 * 0xAARRGGBB, top-down); text goes through one callback, so GDI (Windows, nhl_ui_gdi.h) and the OpenGL
 * overlay (Linux, gl_overlay.inc) show the same screens. All sizes are in layout units; the canvas maps
 * them to pixels with one scale for both directions, so nothing is ever stretched. */
#ifndef NHL_UI_H
#define NHL_UI_H

#include <stdint.h>
#include <stddef.h>

#define NUI_W 960              /* the settings screen */
#define NUI_H 640
#define NUI_F1_W 972           /* ... inside the F1 overlay's chrome rim */
#define NUI_F1_H 652
#define NUI_QUIT_W 520         /* the Esc prompt */
#define NUI_QUIT_H 330

enum { NUI_REG, NUI_SEMI, NUI_BOLD };

typedef struct NuiCanvas NuiCanvas;
struct NuiCanvas {
    uint32_t *px;
    int w, h;
    float s, ox, oy;           /* pixel = o + layout * s */
    void *ctx;
    /* One line of text with its left edge at x and its middle at cy, size pixels high, wide times the normal
     * width. Returns the width in pixels; draws only when draw is set. */
    float (*text)(NuiCanvas *c, const char *s, float x, float cy, float size, int style, float wide,
                  uint32_t rgb, int draw);
};

/* What can be clicked, in pixel coordinates. */
enum { NUI_HIT_TAB = 1, NUI_HIT_ROW, NUI_HIT_PREV, NUI_HIT_NEXT, NUI_HIT_KEY, NUI_HIT_BUTTON };
#define NUI_BUTTON_DOWNLOAD 100
typedef struct { int kind, id, sub; float x0, y0, x1, y1; } NuiHit;
typedef struct { NuiHit h[160]; int n; } NuiHits;
const NuiHit *nui_hit(const NuiHits *hits, int x, int y);

enum { NUI_PAGE_VIDEO, NUI_PAGE_CONTROLS, NUI_PAGE_TEXTURES, NUI_PAGE_NOPACK };

typedef struct {
    const char *label, *value, *note;
    int disabled;
} NuiRow;

#define NUI_KEYS 24            /* the remappable inputs, NHL_KEYMAP_COUNT (nhl_keymap.h) */

typedef struct {
    int f1;                    /* the in-game menu: chrome rim, pad hints */
    int light;                 /* the light palette (the settings program out of dark mode); not with f1 */
    const char *tabs[3];
    int ntabs, tab, page;
    NuiRow rows[12];
    int nrows;
    /* -1: the tab row; 0..n-1: a row (controls page: nui_key_order index); n..: a button */
    int sel;
    int col;                   /* controls page: key slot 0 or 1 */
    int listening;             /* the selected slot waits for a key */
    const unsigned char (*keys)[2];
    const char *help;          /* the footer's line */
    const char *buttons[3];
    int nbuttons;
    int primary;               /* the button drawn in crimson, -1 none */
} NuiSettings;

void nui_settings(NuiCanvas *c, const NuiSettings *s, NuiHits *hits);
/* The Esc prompt (NUI_QUIT_W x NUI_QUIT_H, transparent around it). sel: 0 = No, 1 = Yes. */
void nui_quit(NuiCanvas *c, int sel, NuiHits *hits);
/* The first-start shader build (NUI_BUILD_W x NUI_BUILD_H, transparent around it). */
#define NUI_BUILD_W 520
#define NUI_BUILD_H 330
void nui_build(NuiCanvas *c, int done, int total);

/* The in-game update prompt (NUI_UPDATE_W x NUI_UPDATE_H, transparent around it): the offer (three rows: Update now,
 * Not now, Skip this version), the download with its bar, "installing", or a failure (one row: Keep playing). */
#define NUI_UPDATE_W 520
#define NUI_UPDATE_H 380
enum { NUI_UPD_OFFER, NUI_UPD_DOWNLOAD, NUI_UPD_INSTALL, NUI_UPD_FAILED };
typedef struct {
    int stage, sel;
    const char *version, *have;    /* "1.1.4", "1.1.3" */
    const char *msg;               /* NUI_UPD_FAILED: what went wrong */
    long long done, total;         /* NUI_UPD_DOWNLOAD: bytes */
} NuiUpdate;
void nui_update(NuiCanvas *c, const NuiUpdate *u, NuiHits *hits);

/* ---- the controls page's keys --------------------------------------------------------------------- */
extern const int nui_key_order[NUI_KEYS];          /* screen position -> keymap action */
int  nui_key_rows(void);                           /* NUI_KEYS */
void nui_key_name(int vk, char *out, size_t n);    /* a Windows virtual-key code, "" for 0 */
int  nui_key_reserved(int vk);                     /* used by the game itself */
/* Gives action's slot the key vk; whatever had that key loses it. Returns that action, or -1. */
int  nui_key_assign(unsigned char (*keys)[2], int action, int slot, int vk);
/* Arrow keys on the controls page: dx / dy are -1, 0 or 1. rows after the last key are the nbuttons. */
void nui_key_move(int *sel, int *col, int dx, int dy, int nbuttons);

#endif
