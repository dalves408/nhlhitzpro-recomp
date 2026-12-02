/* nhl_ui_gdi.h -- Windows side of nhl_ui.h, shared by config.exe and the D3D11 overlays: a DIB the menus are
 * drawn into (text through GDI, in Bahnschrift) and the keymap.ini reader / writer. */
#ifndef NHL_UI_GDI_H
#define NHL_UI_GDI_H

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "nhl_ui.h"
#include "../overrides/nhl_data_dir.h"
#include "../overrides/nhl_keymap.h"

#define NUI_FONTS 48
typedef struct {
    NuiCanvas c;
    HDC dc;
    HBITMAP bm;
    HGDIOBJ oldbm, oldfont;
    struct { int px, style, wide; HFONT f; } font[NUI_FONTS];
    int nfont;
} NuiGdi;

static int CALLBACK nui_face_cb(const LOGFONTA *lf, const TEXTMETRICA *tm, DWORD type, LPARAM l)
{
    (void)lf; (void)tm; (void)type;
    *(int *)l = 1;
    return 0;
}

static const char *nui_face(HDC dc)
{
    static const char *pick;
    if (!pick) {
        LOGFONTA lf;
        int found = 0;
        memset(&lf, 0, sizeof lf);
        lf.lfCharSet = DEFAULT_CHARSET;
        strcpy(lf.lfFaceName, "Bahnschrift");      /* Windows 10 and later */
        EnumFontFamiliesExA(dc, &lf, nui_face_cb, (LPARAM)&found, 0);
        pick = found ? "Bahnschrift" : "Segoe UI";
    }
    return pick;
}

static HFONT nui_gdi_font(NuiGdi *g, int px, int style, int wide)
{
    int i, weight = style == NUI_BOLD ? FW_BOLD : style == NUI_SEMI ? FW_SEMIBOLD : FW_NORMAL, avg = 0;
    const char *face = nui_face(g->dc);
    HFONT f;
    for (i = 0; i < g->nfont; i++)
        if (g->font[i].px == px && g->font[i].style == style && g->font[i].wide == wide) return g->font[i].f;
    if (wide != 100) {                      /* the extended look: the same font with a wider average */
        TEXTMETRICA tm;
        HGDIOBJ o;
        f = CreateFontA(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, 0, ANTIALIASED_QUALITY, 0, face);
        o = SelectObject(g->dc, f);
        if (GetTextMetricsA(g->dc, &tm)) avg = (tm.tmAveCharWidth * wide + 50) / 100;
        SelectObject(g->dc, o);
        DeleteObject(f);
    }
    f = CreateFontA(-px, avg, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, 0, ANTIALIASED_QUALITY, 0, face);
    if (g->nfont == NUI_FONTS) {            /* a resize made many sizes: start again */
        SelectObject(g->dc, g->oldfont);
        for (i = 0; i < g->nfont; i++) DeleteObject(g->font[i].f);
        g->nfont = 0;
    }
    g->font[g->nfont].px = px; g->font[g->nfont].style = style; g->font[g->nfont].wide = wide;
    g->font[g->nfont++].f = f;
    return f;
}

static float nui_gdi_text(NuiCanvas *c, const char *s, float x, float cy, float size, int style, float wide,
                          uint32_t rgb, int draw)
{
    NuiGdi *g = (NuiGdi *)c->ctx;
    int px = (int)(size + 0.5f), n = (int)strlen(s), ix, iy, rx, ry, rw, rh;
    HGDIOBJ prev;
    SIZE sz = { 0, 0 };
    static unsigned char alpha[4096 * 96];
    if (px < 6) px = 6;
    prev = SelectObject(g->dc, nui_gdi_font(g, px, style, (int)(wide * 100 + 0.5f)));
    if (!g->oldfont) g->oldfont = prev;
    GetTextExtentPoint32A(g->dc, s, n, &sz);
    if (!draw) return (float)sz.cx;
    ix = (int)(x + 0.5f);
    iy = (int)(cy - sz.cy / 2.0f + 0.5f);
    /* GDI clears the alpha byte of what it draws on: keep it */
    rx = ix - 2; ry = iy; rw = sz.cx + 4; rh = sz.cy;
    if (rx < 0) { rw += rx; rx = 0; }
    if (ry < 0) { rh += ry; ry = 0; }
    if (rx + rw > c->w) rw = c->w - rx;
    if (ry + rh > c->h) rh = c->h - ry;
    if (rw > 0 && rh > 0 && (size_t)rw * rh <= sizeof alpha) {
        int u, v;
        GdiFlush();
        for (v = 0; v < rh; v++)
            for (u = 0; u < rw; u++)
                alpha[v * rw + u] = (unsigned char)(c->px[(size_t)(ry + v) * c->w + rx + u] >> 24);
        SetBkMode(g->dc, TRANSPARENT);
        SetTextColor(g->dc, RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255));
        TextOutA(g->dc, ix, iy, s, n);
        GdiFlush();
        for (v = 0; v < rh; v++)
            for (u = 0; u < rw; u++) {
                uint32_t *p = &c->px[(size_t)(ry + v) * c->w + rx + u];
                *p = (*p & 0xFFFFFFu) | ((uint32_t)alpha[v * rw + u] << 24);
            }
    }
    return (float)sz.cx;
}

/* A w x h canvas, cleared to transparent. 0 on failure. */
static int nui_gdi_begin(NuiGdi *g, HDC ref, int w, int h)
{
    BITMAPINFO bi;
    void *bits = NULL;
    memset(g, 0, sizeof *g);
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g->dc = CreateCompatibleDC(ref);
    g->bm = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!g->dc || !g->bm || !bits) {
        if (g->bm) DeleteObject(g->bm);
        if (g->dc) DeleteDC(g->dc);
        return 0;
    }
    g->oldbm = SelectObject(g->dc, g->bm);
    memset(bits, 0, (size_t)w * h * 4);
    g->c.px = (uint32_t *)bits;
    g->c.w = w;
    g->c.h = h;
    g->c.s = 1;
    g->c.ctx = g;
    g->c.text = nui_gdi_text;
    return 1;
}

static void nui_gdi_end(NuiGdi *g)
{
    int i;
    if (g->oldfont) SelectObject(g->dc, g->oldfont);
    for (i = 0; i < g->nfont; i++) DeleteObject(g->font[i].f);
    SelectObject(g->dc, g->oldbm);
    DeleteObject(g->bm);
    DeleteDC(g->dc);
}

/* ---- keymap.ini (read by overrides/keyboard.c) --------------------------------------------------- */
static const char *const NUI_KEY_ID[NHL_KEYMAP_COUNT] = {
#define X(id, label, k0, k1) #id,
    NHL_KEYMAP(X)
#undef X
};
static const unsigned char NUI_KEY_DEFAULT[NHL_KEYMAP_COUNT][2] = {
#define X(id, label, k0, k1) { k0, k1 },
    NHL_KEYMAP(X)
#undef X
};

static void nui_keys_load(unsigned char (*keys)[2])
{
    char path[MAX_PATH], key[48];
    int i, s, have = nhl_data_path(path, sizeof path, "keymap.ini") != 0;
    for (i = 0; i < NHL_KEYMAP_COUNT; i++)
        for (s = 0; s < 2; s++) {
            int k = -1;
            snprintf(key, sizeof key, "%s%s", NUI_KEY_ID[i], s ? "_alt" : "");
            if (have) k = (int)GetPrivateProfileIntA("keys", key, -1, path);
            keys[i][s] = (unsigned char)(k >= 0 && k < 256 ? k : NUI_KEY_DEFAULT[i][s]);
        }
}

static int nui_keys_save(unsigned char (*keys)[2])
{
    char path[MAX_PATH], key[48], val[16];
    int i, s, ok = 1;
    if (!nhl_data_path(path, sizeof path, "keymap.ini")) return 0;
    for (i = 0; i < NHL_KEYMAP_COUNT; i++)
        for (s = 0; s < 2; s++) {
            snprintf(key, sizeof key, "%s%s", NUI_KEY_ID[i], s ? "_alt" : "");
            snprintf(val, sizeof val, "%d", keys[i][s]);
            ok &= WritePrivateProfileStringA("keys", key, val, path) != 0;
        }
    return ok;
}

#endif
