/* Widescreen: more picture at the sides, not a stretched 4:3 image.
 *
 * The title has no widescreen mode of its own. Both of its perspective builders take an
 * aspect ratio argument that is 4:3; scaling that argument widens the horizontal field of
 * view and leaves the vertical one alone. The title makes its view-frustum culling planes
 * from the same matrix, so they widen with it. Menus and the HUD, which are drawn in screen
 * pixels, are kept in shape by overrides/nhl_ws2d.inc.
 *
 * The two _enter functions are entry hooks: scripts/prepare.py passes this file to the
 * recompiler (--exclude-manual), which calls each one at the top of the generated function. */
#include <stdlib.h>
#include "recomp/gen/recomp_types.h"
#include "widescreen.h"

static const int WS_RATIO[NHL_WS_MODES][2] = { { 4, 3 }, { 16, 9 }, { 16, 10 }, { 64, 27 } };
static volatile int s_mode;
extern volatile float nhl_ws_k;     /* overrides/nhl_ws2d.inc: how much wider than 4:3 */

void nhl_ws_set(int mode)
{
    const char *e = getenv("RECOMP_WIDESCREEN");
    if (e && *e) mode = atoi(e);
    s_mode = mode >= 0 && mode < NHL_WS_MODES ? mode : 0;
    nhl_ws_k = (float)(WS_RATIO[s_mode][0] * 3) / (float)(WS_RATIO[s_mode][1] * 4);
}

int nhl_ws_mode(void) { return s_mode; }

void nhl_ws_ratio(int *w, int *h)
{
    int m = s_mode;
    *w = WS_RATIO[m][0];
    *h = WS_RATIO[m][1];
}

/* Scale the aspect argument at this guest address. Only a 4:3 camera is changed: any other
 * shape belongs to something that is not the screen (a square render target, say). */
static void widen(uint32_t addr)
{
    int m = s_mode;
    float a;
    if (!m) return;
    a = MEMF(addr);
    if (a < 1.30f || a > 1.37f) return;
    MEMF(addr) = a * (float)(WS_RATIO[m][0] * 3) / (float)(WS_RATIO[m][1] * 4);
}

/* The title's own projection builder (cameras): output, field of view, aspect, near, far. */
void sub_0001B840_enter(void)
{
    widen(g_esp + 0xC);
}

/* D3DXMatrixPerspectiveFovLH: output, field of view, aspect, near, far. */
void sub_0026CE53_enter(void)
{
    widen(g_esp + 0xC);
}
