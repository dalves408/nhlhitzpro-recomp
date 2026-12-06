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
int  om_start(void);                         /* START ONLINE or LEAVE ONLINE (restarts the game) */

#endif
