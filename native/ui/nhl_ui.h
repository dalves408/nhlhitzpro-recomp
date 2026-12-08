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

/* The ONLINE tab's lobby: a chat drawn as message bubbles in place of the rows (online_menu.c). */
/* who: 0 another player (left), 1 me (right), 2 the lobby. name/color: who sent it (who 0; NULL: no name) */
typedef struct { int who; const char *text; const char *name; uint32_t color; } NuiChatLine;
/* a player card over the chat: P1..P4. name NULL: an open place ("Open", "waiting...") */
typedef struct { const char *name, *sub; uint32_t color; int you; } NuiSeat;
#define NUI_SEATS 4
typedef struct {
    NuiSeat seats[NUI_SEATS];      /* nseats > 0: the cards in place of the title */
    int nseats;
    int no_open;                   /* only the nseats cards (the online game: no "Open" places) */
    const char *title, *status;    /* the header: the friend's name (or "Lobby"), and a line under it */
    const NuiChatLine *lines;      /* oldest first; the newest that fit are shown */
    int nlines;
    const char *input;             /* the message being typed */
    int input_sel;                 /* the message box has the cursor */
    int dial;                      /* the pad's letter dial is up (online_menu.c om_pad) */
    int dial_slice;                /* the slice the left stick points at: -1 none, 0..7 clockwise from the top */
    int dial_caps;                 /* capitals */
    const char *words[3];          /* suggestions: the right stick left / up / right takes one */
    int nwords;
    int phone;                     /* the PHONE chip: 0 none, 1 shown, 2 shown and the QR card open over the chat */
    const unsigned char *qr;       /* the card's code: qr_n * qr_n modules, 1 dark (qr_n 0: no code, only the note) */
    int qr_n;
    const char *phone_url;         /* the address under the code */
    const char *phone_note;        /* a line under it ("1 phone connected", or why it cannot) */
    int phone_ok;                  /* the note is good news: a green dot */
} NuiChat;
#define NUI_CHAT_SEND 100          /* NUI_HIT_ROW id of the send button */
#define NUI_CHAT_PHONE 101         /* NUI_HIT_ROW id of the PHONE chip */
/* The dial's 8 slices, clockwise from the top; in each, the letters of the bottom, right, left and top face
 * buttons (Xbox A, B, X, Y). */
extern const char *const NUI_DIAL[8];
/* The pad whose buttons the menus draw: 0 Xbox, 1 PlayStation, 2 Nintendo (others: Xbox). */
void nui_pad_style(int style);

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
    const NuiChat *chat;       /* set: the page is the lobby chat, not rows */
} NuiSettings;

void nui_settings(NuiCanvas *c, const NuiSettings *s, NuiHits *hits);

/* The online chat pop-up: a card NUI_TOAST_W x NUI_TOAST_H with the sender's name and the message. */
#define NUI_TOAST_W 460
#define NUI_TOAST_H 96
void nui_toast(NuiCanvas *c, const char *name, const char *msg);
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

/* The online connection screen (NUI_NETLOST_W x NUI_NETLOST_H, transparent around it), netplay.c netplay_conn_screen:
 * the game waiting for the other player (a countdown, rows Keep waiting / Stop waiting) or the other player gone
 * (rows Keep playing on my own / Quit the game). */
#define NUI_NETLOST_W 520
#define NUI_NETLOST_H 380
enum { NUI_NET_WAITING = 1, NUI_NET_LEFT = 2 };
typedef struct {
    int stage, sel;
    const char *name;              /* the friend's name */
    int waited, left;              /* NUI_NET_WAITING: seconds */
} NuiNetLost;
void nui_netlost(NuiCanvas *c, const NuiNetLost *u, NuiHits *hits);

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
