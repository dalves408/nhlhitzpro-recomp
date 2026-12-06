/* nhl_ui.c -- see nhl_ui.h. */
#include "nhl_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the game's colours ---------------------------------------------------------------------------- */
/* Fixed: the chrome, the blue title band, crimson selection bars and blue buttons, with white or gold text
 * on them. The rest comes from the palette: the game's navy (the in-game menus, and the settings program when
 * Windows is in dark mode) or a light one (the settings program otherwise). */
#define BAND0    0x2870C8
#define BAND1    0x081A48
#define CRIMSON0 0x961634
#define CRIMSON1 0x4A0A20
#define GOLD     0xF6E26A
#define WHITE    0xF6F9FC      /* text on the band, a crimson bar or a button */
#define TEAL0    0x268092
#define TEAL1    0x0E3E4E
#define TEALTXT  0xBEE28C
#define DARK     0x0C182C

typedef struct { float t; uint32_t c; } Stop;
static const Stop CHROME[] = { { 0, 0xFCFDFE }, { .45f, 0xB0B8C0 }, { .55f, 0x767F89 }, { 1, 0xD6DBE0 } };

typedef struct {
    int light;
    Stop bg[7];                /* the backdrop: ice bands at the top and bottom */
    uint32_t ring, stripe;     /* the backdrop's rings and lines, the panels' scan lines */
    int ring_a, stripe_a;      /* their opacity, in 1/100 of the dark palette's */
    uint32_t panel0, panel1, edge;
    uint32_t fg, text, dim;    /* labels, help lines, disabled */
    uint32_t accent;           /* the selected label without a bar under it, "without the puck" */
    uint32_t row; int row_a;   /* an unselected row's strip */
    uint32_t well, welledge;   /* an unselected value box or key slot */
    int well_a;
    uint32_t tick;             /* the marks above and below the selected row */
    uint32_t foot0, foot1;     /* inside the footer's chrome */
    uint32_t tab0, tab1, tabedge, tabtext;
} Palette;

static const Palette PAL_DARK = {
    0,
    { { 0, 0x568EB8 }, { .13f, 0x30588A }, { .135f, 0x162648 }, { .55f, 0x090F1F }, { .88f, 0x162648 },
      { .885f, 0x30588A }, { 1, 0x568EB8 } },
    0x96D7FF, 0xAADCFF, 100, 100,
    0x1864A0, 0x0C3464, 0x60BEF0,
    WHITE, 0xCCDCEA, 0x7A96B2,
    GOLD,
    0x041C3A, 95,
    0x03122A, 0x3076AA, 150,
    0xC8D6E2,
    0x164A6E, 0x081E34,
    0x1A5482, 0x0A2848, 0x3C82B4, 0xCCDCEA,
};

static const Palette PAL_LIGHT = {
    1,
    { { 0, 0xB4D2EA }, { .13f, 0x8DB4D8 }, { .135f, 0xE8F0F8 }, { .55f, 0xFAFCFE }, { .88f, 0xE8F0F8 },
      { .885f, 0x8DB4D8 }, { 1, 0xB4D2EA } },
    0x3C78B4, 0x3C78B4, 45, 60,
    0xFFFFFF, 0xDDE9F5, 0x4A90D0,
    0x10264A, 0x2E4A6E, 0x8494AA,
    0x9A1838,
    0x2C64A0, 26,
    0xFFFFFF, 0x7EA8D2, 235,
    0x7C90AA,
    0xDCE8F4, 0xB6CEE8,
    0xE4EEF8, 0xBCD2EA, 0x6E9CCC, 0x2E4A6E,
};

static const Palette *P = &PAL_DARK;
#define FG       (P->fg)
#define TEXT     (P->text)
#define DIM      (P->dim)
#define EDGE     (P->edge)
#define WELL     (P->well)
#define WELLEDGE (P->welledge)

/* ---- rasterizer ------------------------------------------------------------------------------------ */
#define MAXPT 256
#define SUB 4

static uint32_t mix(uint32_t a, uint32_t b, float t)
{
    int r = (int)(((a >> 16) & 255) + ((int)((b >> 16) & 255) - (int)((a >> 16) & 255)) * t);
    int g = (int)(((a >> 8) & 255) + ((int)((b >> 8) & 255) - (int)((a >> 8) & 255)) * t);
    int bl = (int)((a & 255) + ((int)(b & 255) - (int)(a & 255)) * t);
    return (uint32_t)((r << 16) | (g << 8) | bl);
}

static uint32_t stop_at(const Stop *g, int n, float t)
{
    int i;
    for (i = 0; i + 1 < n; i++)
        if (t <= g[i + 1].t)
            return mix(g[i].c, g[i + 1].c, (t - g[i].t) / (g[i + 1].t - g[i].t > 0 ? g[i + 1].t - g[i].t : 1));
    return g[n - 1].c;
}

static void blend(uint32_t *p, uint32_t rgb, int a)       /* a 0..255, premultiplied "over" */
{
    uint32_t d = *p;
    int ia = 255 - a;
    uint32_t r = (((rgb >> 16) & 255) * a + ((d >> 16) & 255) * ia + 127) / 255;
    uint32_t g = (((rgb >> 8) & 255) * a + ((d >> 8) & 255) * ia + 127) / 255;
    uint32_t b = ((rgb & 255) * a + (d & 255) * ia + 127) / 255;
    uint32_t al = (uint32_t)a + ((d >> 24) * ia + 127) / 255;
    *p = (al << 24) | (r << 16) | (g << 8) | b;
}

/* A polygon (even-odd) in pixel coordinates, filled with a top-to-bottom gradient at opacity 0..255. */
static void fill_px(NuiCanvas *c, const float *xy, int n, const Stop *g, int ng, int opacity)
{
    static float *acc;
    static int acc_n;
    float miny = 1e9f, maxy = -1e9f, xs[MAXPT];
    int y, y0, y1, i, k;

    if (n < 3 || n > MAXPT) return;
    if (acc_n < c->w + 2) {
        free(acc);
        acc_n = c->w + 2;
        acc = (float *)calloc((size_t)acc_n, sizeof *acc);
        if (!acc) { acc_n = 0; return; }
    }
    for (i = 0; i < n; i++) {
        if (xy[2 * i + 1] < miny) miny = xy[2 * i + 1];
        if (xy[2 * i + 1] > maxy) maxy = xy[2 * i + 1];
    }
    y0 = (int)floorf(miny); if (y0 < 0) y0 = 0;
    y1 = (int)ceilf(maxy);  if (y1 > c->h) y1 = c->h;
    for (y = y0; y < y1; y++) {
        int lo = c->w, hi = 0;
        float cover = 0;
        uint32_t rgb;
        for (k = 0; k < SUB; k++) {
            float sy = y + (k + 0.5f) / SUB;
            int m = 0, j;
            for (i = 0, j = n - 1; i < n; j = i++) {
                float ay = xy[2 * j + 1], by = xy[2 * i + 1];
                if ((ay <= sy) != (by <= sy)) {
                    float x = xy[2 * j] + (sy - ay) * (xy[2 * i] - xy[2 * j]) / (by - ay);
                    int q = m++;
                    while (q > 0 && xs[q - 1] > x) { xs[q] = xs[q - 1]; q--; }
                    xs[q] = x;
                }
            }
            for (i = 0; i + 1 < m; i += 2) {
                float a = xs[i], b = xs[i + 1], w = 1.0f / SUB;
                int ia, ib;
                if (a < 0) a = 0;
                if (b > c->w) b = (float)c->w;
                if (b <= a) continue;
                ia = (int)a; ib = (int)b;
                /* a difference array: the running sum is each pixel's coverage */
                acc[ia] += w * (1 - (a - ia));
                acc[ia + 1] += w * (a - ia);
                acc[ib] -= w * (1 - (b - ib));
                acc[ib + 1] -= w * (b - ib);
                if (ia < lo) lo = ia;
                if (ib + 2 > hi) hi = ib + 2;
            }
        }
        if (hi <= lo) continue;
        rgb = stop_at(g, ng, maxy > miny ? (y + 0.5f - miny) / (maxy - miny) : 0);
        if (hi > c->w + 2) hi = c->w + 2;
        for (i = lo; i < hi; i++) {
            cover += acc[i];
            acc[i] = 0;
            if (i < c->w) {
                int a = (int)(cover * opacity + 0.5f);
                if (a > 255) a = 255;
                if (a > 0) blend(&c->px[(size_t)y * c->w + i], rgb, a);
            }
        }
    }
}

/* pts are layout units */
static void poly_g(NuiCanvas *c, const float *pts, int n, const Stop *g, int ng, int opacity)
{
    float xy[2 * MAXPT];
    int i;
    if (n > MAXPT) return;
    for (i = 0; i < n; i++) {
        xy[2 * i] = c->ox + pts[2 * i] * c->s;
        xy[2 * i + 1] = c->oy + pts[2 * i + 1] * c->s;
    }
    fill_px(c, xy, n, g, ng, opacity);
}

static void poly(NuiCanvas *c, const float *pts, int n, uint32_t rgb, int opacity)
{
    Stop g[1];
    g[0].t = 0; g[0].c = rgb;
    poly_g(c, pts, n, g, 1, opacity);
}

static void poly2(NuiCanvas *c, const float *pts, int n, uint32_t top, uint32_t bottom, int opacity)
{
    Stop g[2];
    g[0].t = 0; g[0].c = top; g[1].t = 1; g[1].c = bottom;
    poly_g(c, pts, n, g, 2, opacity);
}

static void line(NuiCanvas *c, float x0, float y0, float x1, float y1, float w, uint32_t rgb, int opacity)
{
    float dx = x1 - x0, dy = y1 - y0, l = (float)sqrt(dx * dx + dy * dy), nx, ny, p[8];
    if (l <= 0) return;
    if (w * c->s < 1) w = 1 / c->s;
    nx = -dy / l * w / 2; ny = dx / l * w / 2;
    p[0] = x0 + nx; p[1] = y0 + ny; p[2] = x1 + nx; p[3] = y1 + ny;
    p[4] = x1 - nx; p[5] = y1 - ny; p[6] = x0 - nx; p[7] = y0 - ny;
    poly(c, p, 4, rgb, opacity);
}

static void outline(NuiCanvas *c, const float *pts, int n, float w, uint32_t rgb, int opacity)
{
    int i, j;
    for (i = 0, j = n - 1; i < n; j = i++)
        line(c, pts[2 * j], pts[2 * j + 1], pts[2 * i], pts[2 * i + 1], w, rgb, opacity);
}

static void rect(NuiCanvas *c, float x0, float y0, float x1, float y1, uint32_t rgb, int opacity)
{
    float p[8];
    p[0] = x0; p[1] = y0; p[2] = x1; p[3] = y0; p[4] = x1; p[5] = y1; p[6] = x0; p[7] = y1;
    poly(c, p, 4, rgb, opacity);
}

/* a parallelogram leaning like the game's bars: the top edge starts and ends k to the right */
static void slant(float *p, float x0, float y0, float x1, float y1, float k)
{
    p[0] = x0 + k; p[1] = y0; p[2] = x1; p[3] = y0; p[4] = x1 - k; p[5] = y1; p[6] = x0; p[7] = y1;
}

static void circle_pts(float *p, int n, float cx, float cy, float r)
{
    int i;
    for (i = 0; i < n; i++) {
        double a = i * 6.28318530718 / n;
        p[2 * i] = cx + r * (float)cos(a);
        p[2 * i + 1] = cy + r * (float)sin(a);
    }
}

static void ring(NuiCanvas *c, float cx, float cy, float r, float w, uint32_t rgb, int opacity)
{
    float p[2 * 202];
    circle_pts(p, 100, cx, cy, r);
    p[200] = p[0]; p[201] = p[1];
    circle_pts(p + 202, 100, cx, cy, r - w);
    p[402] = p[202]; p[403] = p[203];
    poly(c, p, 202, rgb, opacity);
}

/* ---- text ------------------------------------------------------------------------------------------ */
enum { AL, AC, AR };

static float tw(NuiCanvas *c, const char *s, float size, int style, float wide)
{
    return c->text(c, s, 0, 0, size * c->s, style, wide, 0, 0) / c->s;
}

/* y is the middle of the line; maxw > 0 shrinks the text to fit. Returns the width. */
static float text(NuiCanvas *c, float x, float y, const char *s, float size, uint32_t rgb, int style, float wide,
                  int align, int shadow, float maxw)
{
    float w, px, py;
    if (!s || !*s) return 0;
    w = tw(c, s, size, style, wide);
    if (maxw > 0 && w > maxw) {
        size *= maxw / w;
        w = tw(c, s, size, style, wide);
    }
    if (align == AC) x -= w / 2;
    else if (align == AR) x -= w;
    px = c->ox + x * c->s;
    py = c->oy + y * c->s;
    /* a shadow only under light text: dark text on the light palette goes without */
    if (shadow && ((rgb >> 16 & 255) + (rgb >> 8 & 255) + (rgb & 255)) > 3 * 110) {
        float d = 2 * size / 24 * c->s;
        if (d < 1) d = 1;
        c->text(c, s, px + d, py + d, size * c->s, style, wide, 0x000612, 1);
    }
    c->text(c, s, px, py, size * c->s, style, wide, rgb, 1);
    return w;
}

/* ---- hits ------------------------------------------------------------------------------------------ */
static void hit(NuiCanvas *c, NuiHits *h, int kind, int id, int sub, float x0, float y0, float x1, float y1)
{
    NuiHit *r;
    if (!h || h->n >= (int)(sizeof h->h / sizeof h->h[0])) return;
    r = &h->h[h->n++];
    r->kind = kind; r->id = id; r->sub = sub;
    r->x0 = c->ox + x0 * c->s; r->y0 = c->oy + y0 * c->s;
    r->x1 = c->ox + x1 * c->s; r->y1 = c->oy + y1 * c->s;
}

/* the last one added wins, so a row's arrows lie over the row */
const NuiHit *nui_hit(const NuiHits *h, int x, int y)
{
    int i;
    for (i = h->n - 1; i >= 0; i--)
        if (x >= h->h[i].x0 && x < h->h[i].x1 && y >= h->h[i].y0 && y < h->h[i].y1)
            return &h->h[i];
    return NULL;
}

/* ---- parts ----------------------------------------------------------------------------------------- */
static void background(NuiCanvas *c)
{
    const Stop *g = P->bg;
    static const float R[4][3] = { { .62f, 26, 22 }, { .48f, 4, 55 }, { .36f, 14, 18 }, { .80f, 3, 40 } };
    static const float Y[4] = { .150f, .165f, .850f, .868f };
    int y, i;
    /* the background has more stops than one polygon's height can sample exactly: row by row */
    float x0 = c->ox, y0 = c->oy, x1 = c->ox + NUI_W * c->s, y1 = c->oy + NUI_H * c->s;
    for (y = (int)y0; y < (int)(y1 + 0.5f); y++) {
        uint32_t rgb = stop_at(g, 7, (y + 0.5f - y0) / (y1 - y0));
        int x;
        if (y < 0 || y >= c->h) continue;
        for (x = (int)x0 < 0 ? 0 : (int)x0; x < c->w && x < (int)(x1 + 0.5f); x++)
            c->px[(size_t)y * c->w + x] = 0xFF000000u | rgb;
    }
    for (i = 0; i < 4; i++)
        ring(c, NUI_W * .70f, NUI_H * .50f, NUI_H * R[i][0], R[i][1], P->ring, (int)R[i][2] * P->ring_a / 100);
    for (i = 0; i < 4; i++)
        line(c, 0, NUI_H * Y[i], NUI_W, NUI_H * Y[i], 1.5f, P->ring, 55 * P->ring_a / 100);
}

/* The chrome frame over every menu screen: slash at the left, wing at the right, glossy blue band. */
static void titlebar(NuiCanvas *c, float x, float y, float w, const char *title, float size)
{
    static const Stop band[] = { { 0, BAND0 }, { .5f, 0x144696 }, { 1, BAND1 } };
    float b[8] = { x + 34, y + 14, x + w - 92, y + 14, x + w - 118, y + 54, x + 54, y + 54 };
    float f[32] = { x, y, x + w - 130, y, x + w - 112, y - 8, x + w, y - 8, x + w, y + 8, x + w - 70, y + 8,
                    x + w - 106, y + 62, x + w - 210, y + 62, x + w - 200, y + 52, x + w - 112, y + 52,
                    x + w - 82, y + 8, x + w - 124, y + 8, x + w - 132, y + 13, x + 20, y + 13,
                    x + 44, y + 54, x + 30, y + 54 };
    poly_g(c, b, 4, band, 3, 255);
    poly_g(c, f, 16, CHROME, 4, 255);
    outline(c, f, 16, 1, 0x3C4450, 200);
    text(c, x + 62, y + 35, title, size, WHITE, NUI_BOLD, 1.22f, AL, 1, w - 190);
}

static void panel(NuiCanvas *c, float x0, float y0, float x1, float y1, int opacity, int teal)
{
    const float k = 14;
    float p[10] = { x0, y0, x1 - k, y0, x1, y0 + k, x1, y1, x0, y1 };
    float wing[8] = { x1 + 3, y0 + k + 4, x1 + 10, y0 + k + 12, x1 + 10, y1 - 26, x1 + 3, y1 - 18 };
    float y;
    poly2(c, p, 5, teal ? TEAL0 : P->panel0, teal ? TEAL1 : P->panel1, opacity);
    for (y = y0 + 6; y < y1 - 2; y += 7)                     /* the game's scan-line stripes */
        line(c, x0 + 2, y, x1 - 2, y, 1.2f, P->stripe, 17 * P->stripe_a / 100);
    outline(c, p, 5, 1.4f, EDGE, 255);
    poly_g(c, wing, 4, CHROME, 4, 255);
}

/* An Xbox button as the game draws it. key: 'A' 'B' 'X' 'Y', 0 = the black button. */
static void pad(NuiCanvas *c, float cx, float cy, char key, float r)
{
    uint32_t col = key == 'A' ? 0x58B034 : key == 'B' ? 0xBE2A28 : key == 'X' ? 0x2C58BE : key == 'Y' ? 0xDEB220
                   : 0x161618;
    float p[64];
    char s[2] = { key, 0 };
    circle_pts(p, 32, cx + 1, cy + 2, r + 1);
    poly(c, p, 32, 0x000000, 140);
    circle_pts(p, 32, cx, cy, r + 1.2f);
    poly(c, p, 32, 0x080A0C, 255);
    circle_pts(p, 32, cx, cy, r);
    poly2(c, p, 32, mix(col, 0xFFFFFF, 0.28f), mix(col, 0x000000, 0.33f), 255);
    if (key)
        text(c, cx, cy + 0.3f, s, r * 1.35f, key == 'A' || key == 'Y' ? 0x0C2808 : 0xFAFAFA, NUI_BOLD, 1, AC, 0, 0);
    else {
        circle_pts(p, 16, cx - r * .3f, cy - r * .35f, r * .22f);
        poly(c, p, 16, 0xBEC3CD, 170);
    }
}

/* The chrome button-hint bar. */
static void footer_bar(NuiCanvas *c, float x, float y, float w)
{
    float in[8] = { x + 26, y + 6, x + w - 130, y + 6, x + w - 150, y + 32, x, y + 32 };
    float f[24] = { x + 24, y, x + w, y, x + w, y + 8, x + 30, y + 8, x + 10, y + 30, x + w - 150, y + 30,
                    x + w - 120, y + 14, x + w, y + 14, x + w, y + 40, x + w - 160, y + 40, x + w - 166, y + 36,
                    x - 6, y + 36 };
    poly2(c, in, 4, P->foot0, P->foot1, 255);
    poly_g(c, f, 12, CHROME, 4, 255);
    outline(c, f, 12, 1, 0x3C4450, 200);
}

static void selbar(NuiCanvas *c, float x0, float y0, float x1, float y1)
{
    static const Stop g[] = { { 0, CRIMSON0 }, { .55f, 0x700E2C }, { 1, CRIMSON1 } };
    float p[8] = { x0, y0, x1, y0, x1 - 9, y1, x0, y1 };
    poly_g(c, p, 4, g, 3, 255);
    line(c, x0, y0, x1, y0, 1, 0xE66E82, 190);
}

static void triangle(NuiCanvas *c, float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgb)
{
    float p[6] = { x0, y0, x1, y1, x2, y2 };
    poly(c, p, 3, rgb, 255);
}

/* A setting: label, then its value between two arrows. */
static void row(NuiCanvas *c, NuiHits *hits, int id, float x0, float y, float x1, float h, const NuiRow *r, int sel)
{
    float mid = y + h / 2, bx0 = x1 - (x1 - x0) * .44f, bx1 = x1 - 20, lw;
    uint32_t col = sel ? GOLD : r->disabled ? DIM : FG;
    if (sel) {
        selbar(c, x0 + 18, y + 2, x1 - 8, y + h - 2);
        pad(c, x0 + 20, mid, 'A', 13);
        triangle(c, x0 + 14, y - 1, x0 + 26, y - 1, x0 + 20, y - 7, P->tick);
        triangle(c, x0 + 14, y + h + 1, x0 + 26, y + h + 1, x0 + 20, y + h + 7, P->tick);
    } else
        rect(c, x0 + 40, y + 2, x1 - 12, y + h - 2, P->row, P->row_a);
    lw = text(c, x0 + 48, mid, r->label, 17, col, NUI_SEMI, 1.14f, AL, 1,
              (r->value ? bx0 : x1) - x0 - 60);
    if (r->note && !r->value) {
        /* a line that only shows something (the ONLINE tab's address and status): the whole row, in text colour */
        float nx = x0 + 48 + lw + 24 > x0 + 230 ? x0 + 48 + lw + 24 : x0 + 230;
        text(c, nx, mid + 1, r->note, 14.5f, TEXT, NUI_SEMI, 1, AL, 0, x1 - nx - 20);
    } else if (r->note && x0 + 48 + lw + 16 < bx0 - 20) {
        float nx = x0 + 150 > x0 + 48 + lw + 16 ? x0 + 150 : x0 + 48 + lw + 16;
        text(c, nx, mid + 1, r->note, 12.5f, sel ? 0xCCDCEA : DIM, NUI_REG, 1, AL, 0, bx0 - nx - 8);
    }
    hit(c, hits, NUI_HIT_ROW, id, 0, x0, y, x1, y + h);
    if (r->value) {
        float p[8];
        slant(p, bx0, y + 4, bx1, y + h - 4, 0);
        p[4] = bx1 - 7;
        /* the selected box is dark on both palettes: it sits in the crimson bar */
        poly(c, p, 4, sel ? PAL_DARK.well : WELL, sel ? 210 : P->well_a);
        outline(c, p, 4, 1, sel ? GOLD : WELLEDGE, 255);
        if (!r->disabled) {
            uint32_t a = sel ? GOLD : EDGE;
            triangle(c, bx0 + 9, mid, bx0 + 17, mid - 6, bx0 + 17, mid + 6, a);
            triangle(c, bx1 - 14, mid, bx1 - 22, mid - 6, bx1 - 22, mid + 6, a);
            hit(c, hits, NUI_HIT_PREV, id, 0, bx0, y, bx0 + 30, y + h);
            hit(c, hits, NUI_HIT_NEXT, id, 0, bx0 + 30, y, bx1, y + h);
        }
        text(c, (bx0 + bx1) / 2 - 3, mid, r->value, 15, col, NUI_SEMI, 1, AC, 1, bx1 - bx0 - 52);
    }
}

static void button(NuiCanvas *c, NuiHits *hits, int id, float x0, float y0, float x1, float y1, const char *label,
                   int crimson, int sel)
{
    float p[8];
    slant(p, x0, y0, x1, y1, 10);
    if (crimson) poly2(c, p, 4, CRIMSON0, CRIMSON1, 255);
    else poly2(c, p, 4, sel ? 0x3C96DC : 0x246CA4, sel ? 0x145082 : 0x0A2A52, 255);
    outline(c, p, 4, sel ? 2.4f : 1.2f, sel ? GOLD : crimson ? 0xEC8296 : EDGE, 255);
    text(c, (x0 + x1) / 2, (y0 + y1) / 2, label, 15, sel || crimson ? GOLD : WHITE, NUI_BOLD, 1.14f, AC, 1,
         x1 - x0 - 20);
    hit(c, hits, NUI_HIT_BUTTON, id, 0, x0, y0, x1, y1);
}

static void section(NuiCanvas *c, float x0, float y, float x1, const char *s)
{
    float n = text(c, x0, y, s, 14, FG, NUI_BOLD, 1.2f, AL, 1, 0);
    line(c, x0 + n + 12, y + 1, x1, y + 1, 1.4f, EDGE, 180);
}

static float tabs(NuiCanvas *c, NuiHits *hits, float x, float y, const NuiSettings *s)
{
    int i;
    for (i = 0; i < s->ntabs; i++) {
        float w = tw(c, s->tabs[i], 15, NUI_BOLD, 1.18f) + 40, p[8];
        slant(p, x, y, x + w, y + 30, 12);
        if (i == s->tab) {
            poly_g(c, p, 4, CHROME, 4, 255);
            outline(c, p, 4, s->sel < 0 ? 2.6f : 1, s->sel < 0 ? GOLD : WHITE, 255);
            text(c, x + w / 2, y + 15, s->tabs[i], 15, 0x0A1C3C, NUI_BOLD, 1.18f, AC, 0, 0);
        } else {
            poly2(c, p, 4, P->tab0, P->tab1, 220);
            outline(c, p, 4, 1, P->tabedge, 255);
            text(c, x + w / 2, y + 15, s->tabs[i], 15, P->tabtext, NUI_SEMI, 1.18f, AC, 1, 0);
        }
        hit(c, hits, NUI_HIT_TAB, i, 0, x, y, x + w, y + 30);
        x += w + 4;
    }
    return x;
}

/* ---- the controls page ----------------------------------------------------------------------------- */
/* Screen order: the left panel top to bottom, then the right. Values are NHL_KEYMAP indices. */
const int nui_key_order[NUI_KEYS] = {
    16, 17, 18, 19,   20, 21, 22, 23,   0, 1, 2, 3,                 /* move, stick handle, coaching */
    8, 10, 9, 11, 15, 14, 7, 6,         4, 5, 12, 13 };             /* on the ice, menus */

typedef struct {
    const char *section;      /* starts a group */
    const char *badge;        /* a button disc ("A") or a chrome tag, right panel only */
    const char *label;        /* with the puck (manual, Default Controls) */
    const char *without;      /* without the puck */
} KeyText;

static const KeyText KEYTEXT[NUI_KEYS] = {
    { "MOVE", NULL, "Move up", NULL }, { NULL, NULL, "Move down", NULL },
    { NULL, NULL, "Move left", NULL }, { NULL, NULL, "Move right", NULL },
    { "STICK HANDLE", NULL, "Stick up", NULL }, { NULL, NULL, "Stick down", NULL },
    { NULL, NULL, "Stick left", NULL }, { NULL, NULL, "Stick right", NULL },
    { "COACHING", NULL, "D-pad up", NULL }, { NULL, NULL, "D-pad down", NULL },
    { NULL, NULL, "D-pad left", NULL }, { NULL, NULL, "D-pad right", NULL },
    { "ON THE ICE", "A", "Pass", "Select player" }, { NULL, "X", "Shoot", "Stick check" },
    { NULL, "B", "Guard puck", "Body check" }, { NULL, "Y", "Deke", NULL },
    { NULL, "R", "Turbo", NULL }, { NULL, "L", "Dump puck", "Block puck" },
    { NULL, "RS", "Alternate shot", NULL }, { NULL, "LS", "Left stick click", NULL },
    { "MENUS", "ST", "Pause menu", NULL }, { NULL, "BK", "Player lock", NULL },
    { NULL, "W", "White button", NULL }, { NULL, "BL", "Black / help", NULL } };

static void keyslot(NuiCanvas *c, float x0, float y, float x1, const char *s, int sel, int listening)
{
    float p[8];
    slant(p, x0, y, x1, y + 19, 5);
    if (sel) poly2(c, p, 4, CRIMSON0, CRIMSON1, 255);
    else poly(c, p, 4, WELL, P->light ? P->well_a : 170);
    outline(c, p, 4, sel ? 1.6f : 1, sel ? GOLD : WELLEDGE, 255);
    if (listening) s = "Press a key";
    text(c, (x0 + x1) / 2, y + 9.5f, *s ? s : "-", 12.5f, sel ? GOLD : *s ? FG : DIM, NUI_SEMI, 1, AC, 0,
         x1 - x0 - 10);
}

static void page_controls(NuiCanvas *c, const NuiSettings *s, NuiHits *hits)
{
    float y = 164;
    int i, k;
    panel(c, 22, 150, 442, 546, 205, 0);
    panel(c, 466, 150, 924, 546, 205, 0);
    for (i = 0; i < NUI_KEYS; i++) {
        const KeyText *t = &KEYTEXT[i];
        int right = i >= 12, act = nui_key_order[i];
        if (i == 12) y = 164;
        if (t->section) {
            if (i == 4 || i == 8 || i == 20) y += 9;
            section(c, right ? 482.f : 38.f, y, right ? 910.f : 428.f, t->section);
            if (i == 0) {
                text(c, 264, y + 16, "KEY", 9.5f, DIM, NUI_BOLD, 1, AC, 0, 0);
                text(c, 373, y + 16, "ALTERNATE", 9.5f, DIM, NUI_BOLD, 1, AC, 0, 0);
            }
            if (i == 12) {
                text(c, 666, y + 16, "WITH PUCK / ", 9.5f, FG, NUI_BOLD, 1, AR, 0, 0);
                text(c, 668, y + 16, "WITHOUT", 9.5f, P->accent, NUI_BOLD, 1, AL, 0, 0);
            }
            y += 23;
        }
        if (!right)
            text(c, 46, y + 9.5f, t->label, 14.5f, s->sel == i ? P->accent : FG, NUI_SEMI, 1.05f, AL, 1, 160);
        else {
            float n, end;
            if (t->badge[1] == 0 && strchr("ABXY", t->badge[0]))
                pad(c, 494, y + 9.5f, t->badge[0], 9);
            else {
                float p[8];
                slant(p, 483, y + 2, 506, y + 17, 3);
                poly_g(c, p, 4, CHROME, 4, 255);
                text(c, 494, y + 9.5f, t->badge, 9.5f, 0x0C182C, NUI_BOLD, 1, AC, 0, 0);
            }
            n = text(c, 514, y + 9.5f, t->label, 14.5f, s->sel == i ? P->accent : FG, NUI_SEMI, 1.05f, AL, 1, 200);
            end = 514 + n + 7;
            if (t->without)
                text(c, end, y + 10, t->without, 12.5f, P->accent, NUI_SEMI, 1, AL, 1, 718 - end);
        }
        for (k = 0; k < 2; k++) {
            float x0 = right ? (k ? 820.f : 724.f) : (k ? 322.f : 214.f);
            float x1 = right ? (k ? 906.f : 812.f) : (k ? 424.f : 314.f);
            char name[24];
            int sel = s->sel == i && s->col == k;
            nui_key_name(s->keys ? s->keys[act][k] : 0, name, sizeof name);
            keyslot(c, x0, y, x1, name, sel, sel && s->listening);
            hit(c, hits, NUI_HIT_KEY, i, k, x0, y - 2, x1, y + 21);
        }
        y += 23;
    }
}

/* ---- the screens ----------------------------------------------------------------------------------- */
static void page_rows(NuiCanvas *c, const NuiSettings *s, NuiHits *hits)
{
    int i;
    if (s->page == NUI_PAGE_NOPACK) {
        panel(c, 150, 150, 810, 480, 205, 0);
        section(c, 186, 196, 774, "HI-RES TEXTURES");
        for (i = 0; i < s->nrows; i++)
            text(c, 186, 236.f + i * 26, s->rows[i].label, 14.5f, TEXT, NUI_REG, 1, AL, 1, 590);
        button(c, hits, NUI_BUTTON_DOWNLOAD, 330, 390, 630, 426, "DOWNLOAD THE PACK", 1, s->sel == 0);
        return;
    }
    if (s->page == NUI_PAGE_TEXTURES) {
        panel(c, 150, 150, 810, 500, 205, 0);
        for (i = 0; i < s->nrows; i++) {
            float y = i == 0 ? 164.f : 250.f + (i - 1) * 40;
            row(c, hits, i, 162, y, 800, i == 0 ? 36.f : 34.f, &s->rows[i], s->sel == i);
        }
        section(c, 186, 232, 786, "WHICH TEXTURES");
        return;
    }
    panel(c, 150, 150, 810, s->f1 ? 562.f : s->nrows > 8 ? 168.f + s->nrows * 38 : 480.f, 205, 0);
    for (i = 0; i < s->nrows; i++)
        row(c, hits, i, 162, 160.f + i * 38, 800, 34, &s->rows[i], s->sel == i);
}

static void footer(NuiCanvas *c, const NuiSettings *s, NuiHits *hits)
{
    footer_bar(c, 22, 580, 916);
    if (s->f1) {
        /* in the game the buttons are part of the page; the bar has the pad hints */
        float x = 78;
        pad(c, x, 600, 'A', 11);
        x += 18 + text(c, x + 18, 599, "Change", 15, WHITE, NUI_SEMI, 1.12f, AL, 1, 0) + 36;
        pad(c, x, 600, 'B', 11);
        text(c, x + 18, 599, "Close", 15, WHITE, NUI_SEMI, 1.12f, AL, 1, 0);
        text(c, 920 - 175, 599, s->help, 12.5f, TEXT, NUI_REG, 1, AR, 0, 440);
    } else {
        pad(c, 78, 600, 0, 11);
        text(c, 98, 599, s->help, 13.5f, TEXT, NUI_REG, 1, AL, 0, 414);
    }
}

void nui_settings(NuiCanvas *c, const NuiSettings *s, NuiHits *hits)
{
    float ox = c->ox, oy = c->oy;
    int i;
    if (hits) hits->n = 0;
    P = s->light && !s->f1 ? &PAL_LIGHT : &PAL_DARK;
    if (s->f1) { c->ox += 6 * c->s; c->oy += 6 * c->s; }
    background(c);
    titlebar(c, 16, 22, 928, "SETTINGS", 30);
    tabs(c, hits, s->page == NUI_PAGE_CONTROLS ? 22.f : 150.f, 104, s);
    if (s->page == NUI_PAGE_CONTROLS) page_controls(c, s, hits);
    else page_rows(c, s, hits);
    footer(c, s, hits);
    if (s->f1) {
        /* the in-game buttons sit under the rows (video) or in the footer (controls) */
        int first = s->page == NUI_PAGE_CONTROLS ? NUI_KEYS : s->nrows;
        if (s->page == NUI_PAGE_VIDEO)
            for (i = 0; i < s->nbuttons; i++)
                button(c, hits, i, 480.f - (s->nbuttons * 190 - 20) / 2.f + i * 190, 510,   /* centred: 2 or 3 */
                       650.f - (s->nbuttons * 190 - 20) / 2.f + i * 190, 546, s->buttons[i], 0,
                       s->sel == first + i);
    } else {
        int first = s->page == NUI_PAGE_CONTROLS ? NUI_KEYS : s->page == NUI_PAGE_NOPACK ? 1 : s->nrows;
        static const float X[3][2] = { { 522, 640 }, { 650, 746 }, { 756, 852 } };
        for (i = 0; i < s->nbuttons && i < 3; i++)
            button(c, hits, i, X[i][0], 586, X[i][1], 620, s->buttons[i], i == s->primary, s->sel == first + i);
    }
    c->ox = ox; c->oy = oy;
    if (s->f1) {
        /* cut the two corners, then lay the chrome rim over the screen's edge */
        float rim[12] = { 26, 0, 972, 0, 972, 626, 946, 652, 0, 652, 0, 26 };
        float ring_pts[28];
        int y, x;
        for (y = 0; y < c->h; y++) {
            float ly = (y + 0.5f - c->oy) / c->s;
            for (x = 0; x < c->w; x++) {
                float lx = (x + 0.5f - c->ox) / c->s;
                if (lx + ly < 26 || (972 - lx) + (652 - ly) < 26 || lx < 0 || ly < 0 || lx > 972 || ly > 652)
                    c->px[(size_t)y * c->w + x] = 0;
            }
        }
        /* outer contour closed, a bridge, inner contour closed: even-odd leaves the ring */
        memcpy(ring_pts, rim, 12 * sizeof *rim);
        ring_pts[12] = 26; ring_pts[13] = 0;
        ring_pts[14] = 28; ring_pts[15] = 6;
        ring_pts[16] = 6;  ring_pts[17] = 28;
        ring_pts[18] = 6;  ring_pts[19] = 646;
        ring_pts[20] = 944; ring_pts[21] = 646;
        ring_pts[22] = 966; ring_pts[23] = 624;
        ring_pts[24] = 966; ring_pts[25] = 6;
        ring_pts[26] = 28; ring_pts[27] = 6;
        poly_g(c, ring_pts, 14, CHROME, 4, 255);
    }
}

void nui_quit(NuiCanvas *c, int sel, NuiHits *hits)
{
    float plate[12] = { 66, 6, 454, 6, 498, 48, 454, 90, 66, 90, 22, 48 };
    float sub[8] = { 86, 58, 434, 58, 452, 84, 68, 84 };
    static const char *const label[2] = { "No, keep playing", "Yes, quit" };
    int i;
    if (hits) hits->n = 0;
    P = &PAL_DARK;
    poly_g(c, plate, 6, CHROME, 4, 255);                      /* the pause menu's silver plate */
    outline(c, plate, 6, 2, 0x282E38, 255);
    text(c, 260, 33, "Quit Game", 30, WHITE, NUI_BOLD, 1.18f, AC, 1, 360);
    poly2(c, sub, 4, 0x1E6E82, 0x0A3244, 255);
    text(c, 260, 71, "NHL Hitz Pro", 16, WHITE, NUI_SEMI, 1.12f, AC, 1, 0);
    panel(c, 40, 104, 470, 262, 238, 1);
    text(c, 255, 134, "Do you want to quit?", 19, TEALTXT, NUI_SEMI, 1.14f, AC, 1, 400);
    for (i = 0; i < 2; i++) {
        NuiRow r;
        memset(&r, 0, sizeof r);
        r.label = label[i];
        row(c, hits, i, 110, 162.f + i * 44, 404, 36, &r, sel == i);
    }
    rect(c, 214, 282, 452, 312, 0x0A101A, 200);
    pad(c, 238, 297, 'A', 12);
    text(c, 256, 296, "Select", 16, WHITE, NUI_SEMI, 1.14f, AL, 1, 0);
    pad(c, 352, 297, 'B', 12);
    text(c, 370, 296, "Back", 16, WHITE, NUI_SEMI, 1.14f, AL, 1, 0);
}

/* "Preparing shaders" (NUI_BUILD_W x NUI_BUILD_H, transparent around it): done of total, with a bar. */
void nui_build(NuiCanvas *c, int done, int total)
{
    float plate[12] = { 66, 6, 454, 6, 498, 48, 454, 90, 66, 90, 22, 48 };
    float sub[8] = { 86, 58, 434, 58, 452, 84, 68, 84 };
    float well[8] = { 70, 168, 450, 168, 450, 192, 70, 192 };
    char line[64];
    float x1;
    P = &PAL_DARK;
    if (total < 1) total = 1;
    if (done < 0) done = 0;
    if (done > total) done = total;
    poly_g(c, plate, 6, CHROME, 4, 255);
    outline(c, plate, 6, 2, 0x282E38, 255);
    text(c, 260, 33, "Preparing Shaders", 30, WHITE, NUI_BOLD, 1.18f, AC, 1, 400);
    poly2(c, sub, 4, 0x1E6E82, 0x0A3244, 255);
    text(c, 260, 71, "NHL Hitz Pro", 16, WHITE, NUI_SEMI, 1.12f, AC, 1, 0);
    panel(c, 40, 104, 470, 262, 238, 1);
    text(c, 255, 136, "Building shaders for smooth play", 18, TEALTXT, NUI_SEMI, 1.12f, AC, 1, 380);
    poly(c, well, 4, WELL, 255);
    x1 = 72 + (446 - 72) * (float)done / (float)total;
    if (x1 > 73) rect(c, 72, 170, x1, 190, 0x8CD2FF, 255);
    if (x1 > 73) rect(c, 72, 170, x1, 178, 0xD2F0FF, 110);
    outline(c, well, 4, 1.4f, WELLEDGE, 255);
    snprintf(line, sizeof line, "%d of %d", done, total);
    text(c, 260, 212, line, 17, WHITE, NUI_SEMI, 1.12f, AC, 1, 0);
    text(c, 255, 240, "First start only - the game goes on by itself", 14, TEXT, NUI_REG, 1.08f, AC, 1, 380);
    rect(c, 150, 282, 370, 312, 0x0A101A, 200);
    pad(c, 176, 297, 'B', 12);
    text(c, 194, 296, "Play now (Esc)", 16, WHITE, NUI_SEMI, 1.14f, AL, 1, 0);
}

/* The in-game update prompt: the quit prompt's plate and teal panel, three rows or a bar. */
void nui_update(NuiCanvas *c, const NuiUpdate *u, NuiHits *hits)
{
    float plate[12] = { 66, 6, 454, 6, 498, 48, 454, 90, 66, 90, 22, 48 };
    float sub[8] = { 86, 58, 434, 58, 452, 84, 68, 84 };
    float well[8] = { 70, 182, 450, 182, 450, 206, 70, 206 };
    static const char *const offer[3] = { "Update now", "Not now", "Skip this version" };
    char line[96];
    int i;
    P = &PAL_DARK;
    if (hits) hits->n = 0;
    poly_g(c, plate, 6, CHROME, 4, 255);
    outline(c, plate, 6, 2, 0x282E38, 255);
    text(c, 260, 33, u->stage == NUI_UPD_FAILED ? "Update Failed" : u->stage == NUI_UPD_OFFER ? "Update Available"
                     : "Updating", 30, WHITE, NUI_BOLD, 1.18f, AC, 1, 400);
    poly2(c, sub, 4, 0x1E6E82, 0x0A3244, 255);
    text(c, 260, 71, "NHL Hitz Pro", 16, WHITE, NUI_SEMI, 1.12f, AC, 1, 0);
    panel(c, 40, 104, 470, 312, 238, 1);
    if (u->stage == NUI_UPD_OFFER) {
        snprintf(line, sizeof line, "Version %s is ready", u->version);
        text(c, 255, 128, line, 19, TEALTXT, NUI_SEMI, 1.14f, AC, 1, 400);
        snprintf(line, sizeof line, "You have %s. Saves and settings stay.", u->have);
        text(c, 255, 152, line, 13.5f, TEXT, NUI_REG, 1.04f, AC, 1, 400);
        for (i = 0; i < 3; i++) {
            NuiRow r;
            memset(&r, 0, sizeof r);
            r.label = offer[i];
            row(c, hits, i, 110, 172.f + i * 44, 404, 36, &r, u->sel == i);
        }
    } else if (u->stage == NUI_UPD_FAILED) {
        NuiRow r;
        text(c, 255, 134, "The update could not be finished", 18, TEALTXT, NUI_SEMI, 1.12f, AC, 1, 400);
        text(c, 255, 166, u->msg ? u->msg : "", 13.5f, TEXT, NUI_REG, 1.04f, AC, 1, 410);
        text(c, 255, 190, "It asks again tomorrow.", 13.5f, TEXT, NUI_REG, 1.04f, AC, 1, 410);
        memset(&r, 0, sizeof r);
        r.label = "Keep playing";
        row(c, hits, 0, 110, 236, 404, 36, &r, 1);
    } else {
        float x1;
        snprintf(line, sizeof line, u->stage == NUI_UPD_INSTALL ? "Installing %s" : "Downloading %s", u->version);
        text(c, 255, 140, line, 19, TEALTXT, NUI_SEMI, 1.14f, AC, 1, 400);
        poly(c, well, 4, WELL, 255);
        x1 = 72 + (446 - 72) * (u->total > 0 ? (float)((double)u->done / (double)u->total) : 0);
        if (u->stage == NUI_UPD_INSTALL) x1 = 446;
        if (x1 > 446) x1 = 446;
        if (x1 > 73) rect(c, 72, 184, x1, 204, 0x8CD2FF, 255);
        if (x1 > 73) rect(c, 72, 184, x1, 192, 0xD2F0FF, 110);
        outline(c, well, 4, 1.4f, WELLEDGE, 255);
        if (u->stage == NUI_UPD_DOWNLOAD && u->total > 0)
            snprintf(line, sizeof line, "%.1f of %.1f MB", u->done / 1048576.0, u->total / 1048576.0);
        else
            snprintf(line, sizeof line, "%s", u->stage == NUI_UPD_INSTALL ? "Almost done" : "Starting");
        text(c, 260, 228, line, 17, WHITE, NUI_SEMI, 1.12f, AC, 1, 0);
        text(c, 255, 262, "The game closes and starts again by itself", 14, TEXT, NUI_REG, 1.08f, AC, 1, 400);
    }
    if (u->stage == NUI_UPD_INSTALL) return;
    if (u->stage == NUI_UPD_OFFER) rect(c, 136, 332, 374, 362, 0x0A101A, 200);
    else rect(c, 150, 332, 370, 362, 0x0A101A, 200);
    if (u->stage == NUI_UPD_OFFER) {
        pad(c, 160, 347, 'A', 12);
        text(c, 178, 346, "Select", 16, WHITE, NUI_SEMI, 1.14f, AL, 1, 0);
        pad(c, 274, 347, 'B', 12);
        text(c, 292, 346, "Not now", 16, WHITE, NUI_SEMI, 1.14f, AL, 1, 0);
    } else if (u->stage == NUI_UPD_DOWNLOAD) {
        pad(c, 176, 347, 'B', 12);
        text(c, 194, 346, "Cancel (Esc)", 16, WHITE, NUI_SEMI, 1.14f, AL, 1, 0);
    } else {
        pad(c, 176, 347, 'A', 12);
        text(c, 194, 346, "Keep playing (Enter)", 16, WHITE, NUI_SEMI, 1.14f, AL, 1, 0);
    }
}

/* ---- keys ------------------------------------------------------------------------------------------ */
int nui_key_rows(void) { return NUI_KEYS; }

void nui_key_name(int vk, char *out, size_t n)
{
    static const struct { int vk; const char *name; } T[] = {
        { 0x08, "Bksp" }, { 0x09, "Tab" }, { 0x0D, "Enter" }, { 0x10, "Shift" }, { 0x11, "Ctrl" }, { 0x12, "Alt" },
        { 0x13, "Pause" }, { 0x14, "Caps Lock" }, { 0x1B, "Esc" }, { 0x20, "Space" }, { 0x21, "Page Up" },
        { 0x22, "Page Down" }, { 0x23, "End" }, { 0x24, "Home" }, { 0x25, "Left" }, { 0x26, "Up" },
        { 0x27, "Right" }, { 0x28, "Down" }, { 0x2D, "Insert" }, { 0x2E, "Delete" }, { 0x6A, "Num *" },
        { 0x6B, "Num +" }, { 0x6D, "Num -" }, { 0x6E, "Num ." }, { 0x6F, "Num /" }, { 0x90, "Num Lock" },
        { 0x91, "Scroll Lock" }, { 0xBA, ";" }, { 0xBB, "=" }, { 0xBC, "," }, { 0xBD, "-" }, { 0xBE, "." },
        { 0xBF, "/" }, { 0xC0, "`" }, { 0xDB, "[" }, { 0xDC, "\\" }, { 0xDD, "]" }, { 0xDE, "'" } };
    size_t i;
    if (!n) return;
    out[0] = 0;
    if (!vk) return;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { snprintf(out, n, "%c", vk); return; }
    if (vk >= 0x60 && vk <= 0x69) { snprintf(out, n, "Num %d", vk - 0x60); return; }
    if (vk >= 0x70 && vk <= 0x87) { snprintf(out, n, "F%d", vk - 0x6F); return; }
    for (i = 0; i < sizeof T / sizeof T[0]; i++)
        if (T[i].vk == vk) { snprintf(out, n, "%s", T[i].name); return; }
    snprintf(out, n, "Key %d", vk);
}

int nui_key_reserved(int vk)
{
    /* Esc, F1, F8 (Linux: textures), F11, Alt, the Windows keys */
    return vk == 0x1B || vk == 0x70 || vk == 0x77 || vk == 0x7A || vk == 0x12 || vk == 0x5B || vk == 0x5C;
}

int nui_key_assign(unsigned char (*keys)[2], int action, int slot, int vk)
{
    int i, s, from = -1;
    for (i = 0; i < NUI_KEYS; i++)             /* a key drives one action: take it from the old one */
        for (s = 0; s < 2; s++)
            if (keys[i][s] == vk && !(i == action && s == slot)) { keys[i][s] = 0; from = i; }
    keys[action][slot] = (unsigned char)vk;
    return from;
}

void nui_key_move(int *sel, int *col, int dx, int dy, int nbuttons)
{
    int i = *sel;
    if (i < 0) {                               /* the tab row: Down enters the page */
        if (dy > 0) { *sel = 0; *col = 0; }
        return;
    }
    if (i >= NUI_KEYS) {                       /* the buttons */
        if (dy < 0) *sel = NUI_KEYS - 1;
        else if (dx && i + dx >= NUI_KEYS && i + dx < NUI_KEYS + nbuttons) *sel = i + dx;
        return;
    }
    if (dy < 0) *sel = (i == 0 || i == 12) ? -1 : i - 1;
    else if (dy > 0) {
        if (i == 11 || i == NUI_KEYS - 1) *sel = nbuttons ? NUI_KEYS : i;
        else *sel = i + 1;
    } else if (dx > 0) {
        if (*col == 0) *col = 1;
        else if (i < 12) { *sel = i + 12; *col = 0; }
    } else if (dx < 0) {
        if (*col == 1) *col = 0;
        else if (i >= 12) { *sel = i - 12; *col = 1; }
    }
}
