/* Widescreen (settings.ini [display] aspect): the game renders a wider field of view
 * (widescreen.c hooks its projection) and the back ends show the image in that shape.
 * Mode 0, the default, is the original 4:3 and changes nothing. */
#ifndef NHL_WIDESCREEN_H
#define NHL_WIDESCREEN_H

#define NHL_WS_MODES 4          /* 0 = 4:3, 1 = 16:9, 2 = 16:10, 3 = 21:9 */

int  nhl_ws_mode(void);
void nhl_ws_set(int mode);      /* from the saved setting or the F1 menu; RECOMP_WIDESCREEN=0..3 overrides */
void nhl_ws_ratio(int *w, int *h);   /* the shape of the current mode */

#endif
