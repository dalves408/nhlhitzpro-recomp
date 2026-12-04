/* Widescreen (settings.ini [display] aspect): the game renders a wider field of view
 * (widescreen.c hooks its projection) and the back ends show the image in that shape.
 * Mode 0, the default, is the original 4:3 and changes nothing. */
#ifndef NHL_WIDESCREEN_H
#define NHL_WIDESCREEN_H

#define NHL_WS_MODES 4          /* 0 = 4:3, 1 = 16:9, 2 = 16:10, 3 = 21:9 */
#define NHL_WS_AUTO  4          /* saved setting only (the default): the mode closest to the screen's shape */

int  nhl_ws_mode(void);
void nhl_ws_set(int mode);      /* from the saved setting or the F1 menu; RECOMP_WIDESCREEN=0..3 overrides */
void nhl_ws_ratio(int *w, int *h);   /* the shape of the current mode */
int  nhl_ws_mode_for(int w, int h);  /* the mode closest to a w x h screen (5:4 -> 4:3, 32:9 -> 21:9) */
const char *nhl_ws_short(int mode);  /* "4:3", "16:9", "16:10", "21:9" */

#endif
