/* online_menu.h -- the F1 menu's ONLINE tab (Windows backend_d3d11.c, Linux gl_overlay.inc).
 *
 * The page's rows, its keys and its settings ([online] in settings.ini) live here, so both menus behave the
 * same; each backend only draws it (nhl_ui.c) and restarts the game when the player starts or leaves an online
 * game. Netplay (netplay.c) needs both games to start from their first frame together, so starting one is a
 * restart into netplay mode, and leaving is a restart without it. */
#ifndef ONLINE_MENU_H
#define ONLINE_MENU_H

#include <stddef.h>
#include "../ui/nhl_ui.h"

enum { OM_UP, OM_DOWN, OM_LEFT, OM_RIGHT, OM_ENTER, OM_PAD_A, OM_BACKSPACE, OM_CLEAR };
enum { OM_STAY, OM_CLOSE };

/* cfg_path: the full path of settings.ini (0 when there is none). restart: relaunch this program with the
 * current environment and never return (Windows: online_menu.c has its own when NULL). */
void om_init(int (*cfg_path)(char *out, size_t n), void (*restart)(void));
void om_open(void);                          /* the tab is shown: first row, fresh status */
void om_fill(NuiSettings *u);                /* rows, buttons, sel, help */
int  om_action(int a);                       /* OM_* key; OM_CLOSE: close the menu */
void om_char(int ch);                        /* a typed character (keyboard) */
void om_paste(const char *s);                /* clipboard text */
int  om_editing(void);                       /* the selected row takes typed characters */
int  om_tick(void);                          /* per frame while shown: 1 when the page changed (status, search) */
int  om_sel(void);                           /* -1: the player went up to the tab row */
void om_set_sel(int sel);
int  om_click(int kind, int id, int right);  /* a NUI_HIT_* on the page; OM_CLOSE: close the menu */
int  om_start(void);                         /* OPEN/JOIN LOBBY, START GAME in the lobby, or LEAVE ONLINE */
int  om_chat(void);                          /* the page is the chat (the lobby, or the online game) */
int  om_typing(void);                       /* the lobby's Message row: every printable character counts */
void om_poll(void);                          /* every frame, menu shown or not: the lobby's START GAME restarts us */
/* The chat pop-up over the game: 0 none, else the friend's name and newest message (5 s after it came; not
 * for messages seen on the chat page). The number changes with each new message. */
int  om_toast(char *name, size_t nn, char *text, size_t tn);
/* Controller 1 on the chat page, every frame (XInput layout: d-pad 1 2 4 8, Start 0x10, Back 0x20, LB 0x100,
 * RB 0x200, A 0x1000, B 0x2000, X 0x4000, Y 0x8000; sticks up positive). While the letter dial is up it takes
 * the pad: OM_PAD_USED (the menu ignores the pad), | OM_PAD_REDRAW. 0: the dial is down, the menu as usual. */
enum { OM_PAD_USED = 1, OM_PAD_REDRAW = 2 };
int  om_pad(unsigned buttons, int lx, int ly, int rx, int ry, int lt, int rt);
int  om_dial(void);                          /* the letter dial is up */

#endif
