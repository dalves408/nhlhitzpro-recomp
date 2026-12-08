/*
 * Direct3D 11 render back end for the NV2A executor (nv2a_backend.h).
 *
 * Project code, not toolkit. Registered from main.c only when RECOMP_D3D11=1;
 * the default stays the executor's own software rasteriser.
 *
 * Everything here runs on the NV2A poll thread, so the window and the device
 * are created lazily on the first callback and window messages are pumped in
 * flip().
 *
 * Environment (all optional):
 *   RECOMP_D3D11_VSYNC=1       present with vsync (default: the settings.ini choice, VSync on if none)
 *   RECOMP_D3D11_LOG=1         log every distinct render surface and state seen
 *   RECOMP_FB_DUMP=<prefix>    with RECOMP_FB_WINDOW_DUMP_EVERY=<n>: dump the
 *                              presented image as <prefix>d3d_<k>.bmp
 *
 * Render targets: a title renders into several surfaces (two display buffers,
 * offscreen targets). Each distinct colour address gets its own D3D11 texture;
 * flip() presents the largest one used since the previous flip.
 */
#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "../ui/nhl_ui_gdi.h"
#include "nhl_data_dir.h"   /* overrides/: the portable data folder */
#include <tlhelp32.h>
#include <dbghelp.h>      /* types only (RECOMP_FLIPTIME_PROF); dbghelp.dll is loaded at run time */
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wincodec.h>     /* texture replacement pack (WIC decodes the PNG/BMP files) */
#include <ctype.h>
#include <pdh.h>          /* title-bar GPU %: types only; pdh.dll is loaded at run time */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"
#include "nv2a_pbx.h"        /* project: combiner state for batches that have it */
#include "widescreen.h"
#include "online_menu.h"   /* the F1 menu's ONLINE tab */

/* Graphics thread (RECOMP_GFX_THREAD, on by default): the executor only records each draw, clear, flip and
 * blit; this back end's own thread replays them. s_async says so; while a recorded draw is replayed the
 * batch's extra state is s_wx (the executor's copy is overwritten as soon as it moves on). */
static int s_async;
static volatile LONG s_dev_ready;     /* the graphics thread has made the window and device */
static const Nv2aBatchExt *s_wx;
static const Nv2aBatchExt *pbx_cur(void) { return s_async ? s_wx : (nv2a_pbx_current)(); }
#define nv2a_pbx_current() pbx_cur()

/* keyboard.h (toolkit input library): keys reach the title through these. */
extern void xbox_InputKeySet(int vk, int down);
extern void xbox_InputKeysClear(void);

#define MAX_RT 16

typedef struct {
    uint32_t va, w, h, zeta_va;
    ID3D11Texture2D        *tex;
    ID3D11RenderTargetView *rtv;
    uint32_t uses;               /* clears + draws since the last flip */
    uint32_t bare;               /* holds only a non-black clear, nothing drawn on it since */
    ID3D11Texture2D        *dtex;    /* depth/stencil, created on first use */
    ID3D11DepthStencilView *dsv;
    ID3D11ShaderResourceView *srv;   /* when sampled as a texture */
    ID3D11Texture2D        *mtex;    /* F1 anti-aliasing: the multisampled surface that is drawn to; */
    ID3D11RenderTargetView *mrtv;    /*   tex above is its resolved, single-sample copy */
    uint8_t ms, dirty;               /* drawn with MSAA / drawn to since the last resolve */
} RenderTarget;
static void rt_resolve(RenderTarget *r);

/* Small cache of D3D11 state objects keyed by a memcmp-able struct. */
#define MAX_STATES 256
typedef struct {
    int n;
    struct { uint8_t key[48]; void *obj; } e[MAX_STATES];
} StateCache;

static struct {
    int inited, failed;
    HWND hwnd;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGISwapChain *swap;
    ID3D11Texture2D *back;
    uint32_t swap_w, swap_h;
    RenderTarget rt[MAX_RT];
    int nrt;
    int vsync, log;
    uint32_t last_clear;
    ID3D11VertexShader *vs;
    ID3D11PixelShader  *ps;
    ID3D11InputLayout  *layout;
    ID3D11Buffer       *vb, *cb;
    uint32_t vb_off;
    /* register-combiner path (d3d11_rc.hlsl): opt-in: RECOMP_D3D11_RC=1 turns it on */
    ID3D11VertexShader *vs_rc;
    ID3D11PixelShader  *ps_rc;
    ID3D11InputLayout  *layout_rc;
    ID3D11Buffer       *xvb, *cb_rc;
    ID3D11ShaderResourceView *white;
    uint32_t xvb_off, rc_draws;
    int rc_ok;
    StateCache blend, depth, raster;
    uint32_t draws, tris, zlog;
    uint32_t flips;
    int      hash_every_use;
    DWORD t0;
    const char *dump_prefix;
    uint32_t dump_every, dump_n;
} g;

#ifdef NHL_DEBUGLOG
uint64_t nhl_flip_count(void) { return (uint64_t)g.flips; }   /* debug_report.c: frames presented */
#endif

/* Milliseconds since the process started, for the start-up log lines. */
static unsigned long since_start_ms(void)
{
    FILETIME c, e, k, u, now;
    ULARGE_INTEGER a, b;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0;
    GetSystemTimeAsFileTime(&now);
    a.LowPart = c.dwLowDateTime; a.HighPart = c.dwHighDateTime;
    b.LowPart = now.dwLowDateTime; b.HighPart = now.dwHighDateTime;
    return (unsigned long)((b.QuadPart - a.QuadPart) / 10000u);
}

static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("[D3D11] ", stderr);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

#ifdef NHL_DEBUGLOG
extern void nhl_debug_note_exit(const char *why);
extern void nhl_debug_mark(void);                               /* DEL: a graphical problem is here (debug_report.c) */
extern int nhl_debug_capture_due(char *path, size_t n);         /* a screenshot path to write now, if one is due */
#define NHL_NOTE_EXIT(w) nhl_debug_note_exit(w)
#else
#define NHL_NOTE_EXIT(w) ((void)0)
#endif

/* RECOMP_KEYLOG: every key press and release in the game window, with the
 * seconds since the process started and the pad button it stands for (the
 * keyboard map in tools/xboxrecomp/src/input/keyboard.c). A person's play
 * session then becomes timings for scripted runs (RECOMP_PAD_LIVE lines). */
static const char *keylog_button(int vk)
{
    switch (vk) {
    case VK_RETURN: return "start";  case VK_BACK: return "back";
    case VK_UP: return "up";         case VK_DOWN: return "down";
    case VK_LEFT: return "left";     case VK_RIGHT: return "right";
    case 'Z': return "a"; case 'X': return "b"; case 'C': return "x"; case 'V': return "y";
    case 'Q': return "white"; case 'E': return "black";
    case '1': return "lt"; case '3': return "rt";
    case 'W': return "lup"; case 'S': return "ldown"; case 'A': return "lleft"; case 'D': return "lright";
    case 'I': return "rup"; case 'K': return "rdown"; case 'J': return "rleft"; case 'L': return "rright";
    default: return "-";
    }
}

static void keylog(int vk, int down)
{
    static int on = -1;
    FILETIME created, x1, x2, x3, now;
    if (on < 0)
        on = getenv("RECOMP_KEYLOG") != NULL;
    if (!on)
        return;
    GetProcessTimes(GetCurrentProcess(), &created, &x1, &x2, &x3);
    GetSystemTimeAsFileTime(&now);
    {
        ULARGE_INTEGER c, n;
        c.LowPart = created.dwLowDateTime; c.HighPart = created.dwHighDateTime;
        n.LowPart = now.dwLowDateTime;     n.HighPart = now.dwHighDateTime;
        fprintf(stderr, "[KEYLOG] t=%.3f %s vk=0x%02X pad=%s\n",
                (double)(n.QuadPart - c.QuadPart) / 1e7, down ? "down" : "up  ",
                vk, keylog_button(vk));
        fflush(stderr);
    }
}

static int aspect_on(void);
static int s_fs;                    /* borderless fullscreen is on */
static int f11_on(void);
static void toggle_fullscreen(HWND h);
static void user_toggle_fullscreen(HWND h);
static int want_fullscreen_at_start(void);
static void aspect_on_size(void);
static void aspect_auto_refresh(void);
static int aspect_window(void);
static void aspect_sizing(HWND h, int edge, RECT *rc);
static void aspect_minmax(HWND h, MINMAXINFO *mm);
static void aspect_poschanging(HWND h, WINDOWPOS *p);

/* ---- ESC: "Do you want to quit?" overlay ----------------------------------
 * A layered, non-activating popup owned by the game window, sized to its client
 * area: the game keeps drawing underneath, dimmed. While it is up the keyboard
 * goes to the overlay, not the game. ESC opens it (and closes it again); the arrows
 * or Tab choose, Enter or Space confirms, Y quits, N closes; a click works too, and
 * controller 1 does the same. Both menus are drawn by ../ui/nhl_ui.c, like config.exe. */
static int s_q_active, s_q_sel;            /* sel: 0 = No (default), 1 = Yes */
static HWND s_q_hwnd;
static NuiHits s_q_hits;                   /* what can be clicked, relative to the panel at s_q_px, s_q_py */
static int s_q_px, s_q_py;
static int s_q_cw, s_q_ch, s_q_ox, s_q_oy; /* what was last drawn */
/* The overlay is normally drawn into the game's own picture (present_aspect), not shown as the layered
 * window: in fullscreen Windows may send the game's image to the screen without composing other windows
 * over it (fullscreen optimisations, independent flip), and the game then paused with no menu. The
 * layered window is kept as the fallback (and RECOMP_OVERLAY_WINDOW=1 forces it). */
static uint32_t *s_ov_px;                  /* the overlay picture, s_ov_w x s_ov_h, premultiplied BGRA */
static int s_ov_w, s_ov_h, s_ov_dirty, s_ov_swap;
static int ov_gpu_ready(void);
static volatile int s_build_active, s_build_skip;   /* the "Preparing Shaders" screen (build_screen) */
static int s_build_done, s_build_total;
static float s_ov_fade = 1.0f;              /* the shader screen's opacity: it fades in and out */
static ID3D11RenderTargetView *s_asp_rtv;  /* defined with present_aspect */
/* The update menu (nhl_update.h, release builds): another mode of the same overlay and the same pause. It opens
 * by itself once, when the background check finds a newer version; Up/Down and Enter (or the pad) choose. */
static int s_upd_active, s_upd_sel, s_upd_offered, s_upd_drawn;
static long long s_upd_step;               /* the progress last drawn, in 256 KB steps */
static DWORD s_upd_installing;             /* when the "Installing" picture went up (0: not yet) */
/* The online connection screen (netplay.c netplay_conn_screen): another mode of the same overlay. It opens by itself
 * when the game has waited a second for the other player, and when the other player has left; the game is held in
 * netplay.c meanwhile, so the graphics thread draws it from its idle loop (net_idle). */
static int s_net_active, s_net_sel, s_net_stage, s_net_waited, s_net_left;
static char s_net_name[40];
static RenderTarget *s_net_pic;            /* the last picture shown */
#ifdef NHL_RELEASE
#include "nhl_update.h"
static void upd_fill(NuiUpdate *u)
{
    int st = nhl_update_state();
    memset(u, 0, sizeof *u);
    u->stage = st == NHL_UPD_DOWNLOADING ? NUI_UPD_DOWNLOAD : st == NHL_UPD_READY ? NUI_UPD_INSTALL
             : st == NHL_UPD_FAILED ? NUI_UPD_FAILED : NUI_UPD_OFFER;
    u->sel = s_upd_sel;
    u->version = nhl_update_version();
    u->have = nhl_update_have();
    u->msg = nhl_update_error();
    nhl_update_progress(&u->done, &u->total);
}
#endif

/* ---- F1: settings menu ------------------------------------------------------
 * The same layered overlay window as the quit prompt, in another mode, and the same pause
 * (clocks, vblank thread, flips and sound all stop while it is open). Two pages: VIDEO and
 * CONTROLS (the key map, as in config.exe). Up/Down choose a line, Left/Right (or Enter)
 * change it, Tab or Up from the first line reaches the page tabs, Esc or F1 close it; a
 * click works too. Choices are saved at once in <install folder>\data\settings.ini, [display]:
 *   resolution_scale = 1..5   internal resolution, a multiple of the Xbox's 640x480
 *   vsync, anisotropy (1, 2, 4, 8, 16), fullscreen (see want_fullscreen_at_start),
 *   aspect = 0..3 (4:3, 16:9, 16:10, 21:9; see widescreen.h) */
static int s_scale = 1;           /* internal resolution: 1..5 x the Xbox's 640x480 */
static int s_scale_applied = 1;   /* the scale the render targets in g.rt were made at */
static int s_aniso = 1;           /* anisotropic filtering: 1 (off), 2, 4, 8, 16 */
static int s_set_active, s_set_sel, s_set_armed;
extern volatile int nhl_input_block;           /* usb_gamepad.c override: the game sees neutral pads */
static int s_pad_valid, s_unblock_wait;   /* controller 1 driving the overlay / waiting for its buttons to be released */
static DWORD s_unblock_t;
static int s_page;             /* 0 VIDEO, 1 CONTROLS, 2 ONLINE (online_menu.c) */
static int s_col, s_listen;    /* controls page: key slot, and whether it waits for a key */
static unsigned char s_keys[NHL_KEYMAP_COUNT][2];
static char s_set_msg[96];
extern void nhl_keymap_reload(void);       /* keyboard.c override */
static int s_ztex_flush;          /* zeta_as_texture: drop its cached copies */
static void rt_reset_all(void);
static int s_smaa_on;                /* F1 "SMAA anti-aliasing": SMAA 1x Ultra on the presented image (d3d11_smaa.inc) */
static int s_stretch;             /* F1 "Stretch image": fill the window instead of keeping the picture's shape */
static int s_fpsi;                /* F1 "Frame Rate": index into SET_FPS_HZ */
static int s_hires = 1;           /* F1 "Hi-res textures" (settings.ini [textures] enabled) */
static int s_cat_on[5] = { 1, 1, 1, 1, 1 };   /* texture pack folders rink, logos, jerseys, glow, other (config.exe Textures tab) */
static int s_tex_flush;           /* re-check every cached texture against the pack */
static unsigned s_pack_hits[5];   /* replacements loaded per kind (log) */
/* Bytes per 4x4 block for block-compressed formats, 0 for the 32-bit uncompressed ones, -1 unsupported. */
static int dds_block_bytes(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_BC1_UNORM: return 8;
    case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC7_UNORM: return 16;
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM: return 0;
    default: return -1;
    }
}

static size_t dds_level(DXGI_FORMAT f, uint32_t w, uint32_t h, UINT *pitch)
{
    int bb = dds_block_bytes(f);
    if (bb > 0) {
        *pitch = ((w + 3) / 4) * (UINT)bb;
        return (size_t)*pitch * ((h + 3) / 4);
    }
    *pitch = w * 4;
    return (size_t)*pitch * h;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* Load DDS levels directly into a shader resource. Validate the header and
 * mip footprint before allocating or reading the payload. */
static int pack_load_dds(const char *path, ID3D11Texture2D **tex, ID3D11ShaderResourceView **srv)
{
    uint8_t header[148];
    D3D11_TEXTURE2D_DESC td = {0};
    D3D11_SUBRESOURCE_DATA levels[15] = {0};
    FILE *f = fopen(path, "rb");
    uint8_t *data = NULL;
    uint32_t w, h, max_mips, i;
    size_t offset = 128, size = 0;
    long file_size;
    HRESULT hr = E_FAIL;

    if (!f) return 0;
    if (fread(header, 1, 128, f) != 128 || memcmp(header, "DDS ", 4) ||
        rd32(header + 4) != 124 || rd32(header + 76) != 32 ||
        (rd32(header + 112) & 0x0020FE00u)) goto out; /* cubemaps and volumes */
    td.Height = rd32(header + 12);
    td.Width = rd32(header + 16);
    td.MipLevels = rd32(header + 28);
    if (!td.MipLevels) td.MipLevels = 1;
    if (!td.Width || !td.Height || td.Width > 16384 || td.Height > 16384) goto out;
    for (w = td.Width > td.Height ? td.Width : td.Height, max_mips = 0; w; w >>= 1) max_mips++;
    if (td.MipLevels > max_mips) goto out;

    if (rd32(header + 80) & 4) {
        if (!memcmp(header + 84, "DX10", 4)) {
            if (fread(header + 128, 1, 20, f) != 20 || rd32(header + 132) != 3 ||
                (rd32(header + 136) & 4) || rd32(header + 140) != 1) goto out;
            td.Format = (DXGI_FORMAT)rd32(header + 128);
            offset = 148;
        } else if (!memcmp(header + 84, "DXT1", 4)) td.Format = DXGI_FORMAT_BC1_UNORM;
        else if (!memcmp(header + 84, "DXT3", 4)) td.Format = DXGI_FORMAT_BC2_UNORM;
        else if (!memcmp(header + 84, "DXT5", 4)) td.Format = DXGI_FORMAT_BC3_UNORM;
    } else if ((rd32(header + 80) & 0x40) && rd32(header + 88) == 32 &&
               rd32(header + 96) == 0xFF00 && rd32(header + 104) == 0xFF000000u) {
        if (rd32(header + 92) == 0xFF0000 && rd32(header + 100) == 0xFF)
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        else if (rd32(header + 92) == 0xFF && rd32(header + 100) == 0xFF0000)
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    if (dds_block_bytes(td.Format) < 0) goto out;
    if (dds_block_bytes(td.Format) && ((td.Width & 3) || (td.Height & 3))) goto out;

    for (i = 0, w = td.Width, h = td.Height; i < td.MipLevels; i++) {
        levels[i].SysMemSlicePitch = (UINT)dds_level(td.Format, w, h, &levels[i].SysMemPitch);
        size += levels[i].SysMemSlicePitch;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    if (fseek(f, 0, SEEK_END) || (file_size = ftell(f)) < 0 ||
        offset + size > (size_t)file_size || fseek(f, (long)offset, SEEK_SET)) goto out;
    data = (uint8_t *)malloc(size);
    if (!data || fread(data, 1, size, f) != size) goto out;
    for (i = 0, offset = 0; i < td.MipLevels; i++) {
        levels[i].pSysMem = data + offset;
        offset += levels[i].SysMemSlicePitch;
    }

    td.ArraySize = 1;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    hr = ID3D11Device_CreateTexture2D(g.dev, &td, levels, tex);
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)*tex, NULL, srv);
        if (FAILED(hr)) { ID3D11Texture2D_Release(*tex); *tex = NULL; }
        else {
            static unsigned logged;
            if (g.log && logged++ < 8)
                logf_("DDS replacement %ux%u fmt %u, %u mips: %s\n",
                      td.Width, td.Height, td.Format, td.MipLevels, path);
        }
    }
out:
    free(data);
    fclose(f);
    return SUCCEEDED(hr);
}

static void pack_init(void);
static int pack_installed(void);
static const unsigned SET_FPS_HZ[5] = { 30, 60, 120, 144, 240 };   /* no "uncapped": 360 measured slower than 240 (Origin, 2026-12) */
extern void xbox_set_vblank_hz(unsigned hz);   /* kernel_bridge.c override: the display rate the game sees */


#define SET_ITEMS 11
enum { IT_RES, IT_FS, IT_ASPECT, IT_STRETCH, IT_VSYNC, IT_FPS, IT_AA, IT_ANISO, IT_HIRES, IT_CLOSE, IT_QUIT };

static int cfg_path(char *out, size_t n)
{
    return nhl_data_path(out, n, "settings.ini");
}

static int cfg_get(const char *key, int def)
{
    char path[MAX_PATH];
    return cfg_path(path, sizeof path) ? (int)GetPrivateProfileIntA("display", key, def, path) : def;
}

static void cfg_put(const char *key, int v)
{
    char path[MAX_PATH], val[16];
    if (!cfg_path(path, sizeof path)) return;
    snprintf(val, sizeof val, "%d", v);
    WritePrivateProfileStringA("display", key, val, path);
}

static int cfg_get_s(const char *sec, const char *key, int def)
{
    char path[MAX_PATH];
    return cfg_path(path, sizeof path) ? (int)GetPrivateProfileIntA(sec, key, def, path) : def;
}

static void cfg_put_s(const char *sec, const char *key, int v)
{
    char path[MAX_PATH], val[16];
    if (!cfg_path(path, sizeof path)) return;
    snprintf(val, sizeof val, "%d", v);
    WritePrivateProfileStringA(sec, key, val, path);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Aspect ratio setting: 0..3 a fixed shape (widescreen.h), NHL_WS_AUTO (the default, also when the
 * key is missing) the shape closest to the monitor the game window is on. */
static int s_aspect_cfg = NHL_WS_AUTO;

static int aspect_detect(void)
{
    MONITORINFO mi;
    POINT o = { 0, 0 };
    HMONITOR mon = g.hwnd ? MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST)
                          : MonitorFromPoint(o, MONITOR_DEFAULTTOPRIMARY);
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!mon || !GetMonitorInfoA(mon, &mi)) return 0;
    return nhl_ws_mode_for(mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top);
}

static int aspect_wanted(void) { return s_aspect_cfg == NHL_WS_AUTO ? aspect_detect() : s_aspect_cfg; }

static void settings_load(void)
{
    const char *e = getenv("RECOMP_D3D11_SCALE");
    int a;
    s_scale = clampi(cfg_get("resolution_scale", 1), 1, 5);
    if (e && *e) s_scale = clampi(atoi(e), 1, 5);
    s_scale_applied = s_scale;
    /* smaa=0/1; an older settings.ini has msaa=1 (off), 2, 4 or 8 instead: any MSAA reads as SMAA on */
    a = cfg_get("smaa", -1);
    s_smaa_on = a >= 0 ? a != 0 : cfg_get("msaa", 1) > 1;
    s_stretch = cfg_get("stretch", 0) != 0;
    {
        int a = cfg_get("aspect", NHL_WS_AUTO);
        s_aspect_cfg = a >= 0 && a < NHL_WS_MODES ? a : NHL_WS_AUTO;
        nhl_ws_set(aspect_wanted());       /* no window yet: Auto measures the primary monitor */
    }
    {   /* the game's frame rate is the rate of the display it is told it has; saved as that number of hertz */
        int hz = cfg_get("frame_rate", 60), i, best = 0, bd = 1 << 30;
        if (hz <= 0 || hz > 240) hz = 240;   /* the old "Uncapped" (360 here, 0 on Linux) */
        for (i = 0; i < 5; i++)
            if (abs((int)SET_FPS_HZ[i] - hz) < bd) { bd = abs((int)SET_FPS_HZ[i] - hz); best = i; }
        s_fpsi = best;
        if (SET_FPS_HZ[best] != 60) xbox_set_vblank_hz(SET_FPS_HZ[best]);
    }
    a = cfg_get("anisotropy", 1);
    s_aniso = a >= 16 ? 16 : a >= 8 ? 8 : a >= 4 ? 4 : a >= 2 ? 2 : 1;
    if (!getenv("RECOMP_D3D11_VSYNC")) {
        /* A new install (no settings.ini yet) starts with VSync on: without it the game's own 60 fps timer
         * beats against the screen and a fast camera pan judders. An existing settings file is left alone. */
        char sp[MAX_PATH];
        if (cfg_path(sp, sizeof sp) && GetFileAttributesA(sp) == INVALID_FILE_ATTRIBUTES)
            cfg_put("vsync", 1);
        g.vsync = cfg_get("vsync", 1) != 0;   /* on unless the player turned it off */
    }
    {   /* hi-res texture pack: the master switch and one switch per kind of texture */
        static const char *const k[5] = { "rink", "logos", "jerseys", "glow", "other" };
        int i;
        s_hires = cfg_get_s("textures", "enabled", 1) != 0;
        for (i = 0; i < 5; i++) s_cat_on[i] = cfg_get_s("textures", k[i], 1) != 0;
        pack_init();
    }
    om_init(cfg_path, NULL);   /* [online]; NULL: online_menu.c restarts the game itself */
}

static const char *const SET_LABEL[SET_ITEMS] = {
    "Render scale", "Fullscreen", "Aspect ratio", "Stretch image", "VSync", "Frame rate", "SMAA anti-aliasing", "Anisotropic filter", "Hi-res textures", "CLOSE MENU", "QUIT GAME" };
static const char *const SET_RES[5] = {
    "1x  640x480 (Native)", "2x  1280x960", "3x  1920x1440",
    "4x  2560x1920", "5x  3200x2400" };
static const char *const SET_OFFON[2] = { "Off", "On" };
static const char *const SET_ANISO[5] = { "Off", "2x", "4x", "8x", "16x" };
static const char *const SET_STRETCH[2] = { "Off (keeps shape)", "On (fills window)" };
static const char *const SET_ASPECT[NHL_WS_MODES] = { "4:3 (original)", "16:9 widescreen", "16:10 widescreen", "21:9 ultrawide" };   /* menu rows 1..4; row 0 is Auto */
static const char *const SET_FPS[5] = { "30", "60 (original)", "120", "144", "240" };

/* Hi-res textures cannot be used without a pack, or at Render Scale 1x (native): that row is dark and skipped */
static int set_disabled(int i)
{
    return i == IT_HIRES && (!pack_installed() || s_scale < 2);
}

static int set_count(int i)
{
    switch (i) {
    case IT_RES: case IT_ANISO: return 5;
    case IT_FPS: return 5;
    case IT_ASPECT: return NHL_WS_MODES + 1;
    case IT_FS: case IT_STRETCH: case IT_VSYNC: case IT_AA: return 2;
    case IT_HIRES: return set_disabled(IT_HIRES) ? 0 : 2;
    }
    return 0;
}

static int set_get(int i)
{
    switch (i) {
    case IT_RES: return s_scale - 1;
    case IT_FS: return s_fs ? 1 : 0;
    case IT_ASPECT: return s_aspect_cfg == NHL_WS_AUTO ? 0 : s_aspect_cfg + 1;
    case IT_STRETCH: return s_stretch ? 1 : 0;
    case IT_VSYNC: return g.vsync ? 1 : 0;
    case IT_HIRES: return s_hires ? 1 : 0;
    case IT_FPS: return s_fpsi;
    case IT_AA: return s_smaa_on ? 1 : 0;
    case IT_ANISO: return s_aniso >= 16 ? 4 : s_aniso >= 8 ? 3 : s_aniso >= 4 ? 2 : s_aniso >= 2 ? 1 : 0;
    }
    return 0;
}

static const char *set_text(int i)
{
    int v = set_get(i);
    switch (i) {
    case IT_RES: return SET_RES[v];
    case IT_ASPECT:
        if (v == 0) {                     /* Auto shows the shape it picked */
            static char buf[32];
            snprintf(buf, sizeof buf, "Auto (%s)", nhl_ws_short(nhl_ws_mode()));
            return buf;
        }
        return SET_ASPECT[v - 1];
    case IT_STRETCH: return SET_STRETCH[v];
    case IT_FPS: return SET_FPS[v];
    case IT_ANISO: return SET_ANISO[v];
    case IT_FS: case IT_VSYNC: case IT_AA: return SET_OFFON[v];
    case IT_HIRES: return !pack_installed() ? "Not installed" : s_scale < 2 ? "Needs 2x or higher" : SET_OFFON[v];
    }
    return "";
}

static void aspect_on_size(void);
static void aspect_reshape(void);

static void set_put(int i, int v)
{
    switch (i) {
    case IT_RES:
        if ((s_scale >= 2) != (v + 1 >= 2)) s_tex_flush = 1;      /* the pack starts or stops being used */
        s_scale = v + 1; cfg_put("resolution_scale", s_scale); break;   /* applied by the next draw */
    case IT_FS: user_toggle_fullscreen(g.hwnd); break;
    case IT_ASPECT: s_aspect_cfg = v ? v - 1 : NHL_WS_AUTO; cfg_put("aspect", s_aspect_cfg); nhl_ws_set(aspect_wanted()); aspect_reshape(); break;
    case IT_STRETCH:
        s_stretch = v; cfg_put("stretch", v);
        if (!s_stretch && !s_fs) aspect_on_size();      /* back to the picture's window shape */
        break;
    case IT_VSYNC: g.vsync = v; cfg_put("vsync", v); break;
    case IT_FPS: s_fpsi = v; cfg_put("frame_rate", (int)SET_FPS_HZ[v]); xbox_set_vblank_hz(SET_FPS_HZ[v]); break;
    case IT_AA: s_smaa_on = v; cfg_put("smaa", v); break;          /* applied by the next present */
    case IT_ANISO: s_aniso = v ? 1 << v : 1; cfg_put("anisotropy", s_aniso); break;
    case IT_HIRES: s_hires = v; cfg_put_s("textures", "enabled", v); s_tex_flush = 1; break;   /* cached textures are re-made */
    }
}

/* A panel_w x panel_h menu (nhl_ui.c), as large as fits in the window's mw x mh share, centred over the
 * dimmed game and shown in the layered window. Both directions use one scale. */
static void overlay_show(int panel_w, int panel_h, float mw, float mh, int quit)
{
    RECT cr;
    POINT o = { 0, 0 }, p0 = { 0, 0 };
    NuiGdi back, panel;
    BLENDFUNCTION bf;
    SIZE sz;
    HDC sdc;
    float sc, sy;
    int cw, ch, pw, ph, x, y, i;

    if ((!s_q_hwnd && !s_ov_swap) || !g.hwnd || IsIconic(g.hwnd)) return;
    GetClientRect(g.hwnd, &cr);
    ClientToScreen(g.hwnd, &o);
    cw = cr.right; ch = cr.bottom;
    if (cw <= 0 || ch <= 0) return;
    sc = cw * mw / panel_w;
    sy = ch * mh / panel_h;
    if (sy < sc) sc = sy;
    pw = (int)(panel_w * sc + 0.5f); ph = (int)(panel_h * sc + 0.5f);
    if (pw < 1 || ph < 1 || pw > cw || ph > ch) return;
    sdc = GetDC(NULL);
    if (!nui_gdi_begin(&back, sdc, cw, ch)) { ReleaseDC(NULL, sdc); return; }
    if (!nui_gdi_begin(&panel, sdc, pw, ph)) { nui_gdi_end(&back); ReleaseDC(NULL, sdc); return; }
    panel.c.s = sc;
    if (quit == 2) {
        nui_build(&panel.c, s_build_done, s_build_total);
#ifdef NHL_RELEASE
    } else if (quit == 3) {
        NuiUpdate u;
        upd_fill(&u);
        nui_update(&panel.c, &u, &s_q_hits);
#endif
    } else if (quit == 4) {
        NuiNetLost u;
        memset(&u, 0, sizeof u);
        u.stage = s_net_stage; u.sel = s_net_sel; u.name = s_net_name;
        u.waited = s_net_waited; u.left = s_net_left;
        nui_netlost(&panel.c, &u, &s_q_hits);
    } else if (quit) {
        nui_quit(&panel.c, s_q_sel, &s_q_hits);
    } else {
        NuiSettings u;
        memset(&u, 0, sizeof u);
        u.f1 = 1;
        u.tabs[0] = "VIDEO"; u.tabs[1] = "CONTROLS"; u.tabs[2] = "ONLINE";
        u.ntabs = 3;
        u.tab = s_page;
        u.page = s_page == 1 ? NUI_PAGE_CONTROLS : NUI_PAGE_VIDEO;
        u.sel = s_set_sel;
        u.col = s_col;
        u.listening = s_listen;
        u.keys = (const unsigned char (*)[2])s_keys;
        if (!s_page) {
            for (i = 0; i < IT_CLOSE; i++) {
                u.rows[i].label = SET_LABEL[i];
                u.rows[i].value = set_text(i);
                u.rows[i].disabled = set_disabled(i);
            }
            u.nrows = IT_CLOSE;
            u.buttons[0] = SET_LABEL[IT_CLOSE];
            u.buttons[1] = s_set_armed ? "PRESS AGAIN" : SET_LABEL[IT_QUIT];
            u.nbuttons = 2;
        }
        u.help = s_set_msg[0] ? s_set_msg
               : s_page ? "Enter picks a slot, Del clears  -  F1 or Esc closes"
                        : "F1 or Esc closes  -  saved at once";
        if (s_page == 2) om_fill(&u);   /* rows, buttons, selection and help */
        nui_settings(&panel.c, &u, &s_q_hits);
    }
    GdiFlush();
    s_q_px = (cw - pw) / 2; s_q_py = (ch - ph) / 2;
    for (i = 0; i < cw * ch; i++) back.c.px[i] = 0x96000000u;          /* dim: black, alpha 150 */
    for (y = 0; y < ph; y++)
        for (x = 0; x < pw; x++) {                                      /* premultiplied "over" */
            uint32_t src = panel.c.px[(size_t)y * pw + x], *d = &back.c.px[(size_t)(y + s_q_py) * cw + x + s_q_px];
            uint32_t a = src >> 24, ia = 255 - a;
            if (a == 255) *d = src;
            else if (a) *d = src + (((a ? 150u : 0u) * ia / 255) << 24);
        }
    if (cw != s_ov_w || ch != s_ov_h || !s_ov_px) {
        uint32_t *n = (uint32_t *)realloc(s_ov_px, (size_t)cw * ch * 4);
        if (n) { s_ov_px = n; s_ov_w = cw; s_ov_h = ch; }
    }
    if (s_ov_px && cw == s_ov_w && ch == s_ov_h) {
        memcpy(s_ov_px, back.c.px, (size_t)cw * ch * 4);
        s_ov_dirty = 1;
    }
    bf.BlendOp = AC_SRC_OVER; bf.BlendFlags = 0; bf.AlphaFormat = AC_SRC_ALPHA;
    bf.SourceConstantAlpha = (BYTE)(s_build_active ? (int)(s_ov_fade * 255.0f + 0.5f) : 255);
    sz.cx = cw; sz.cy = ch;
    if (!s_ov_swap) UpdateLayeredWindow(s_q_hwnd, sdc, &o, &sz, back.dc, &p0, 0, &bf, ULW_ALPHA);
    s_q_cw = cw; s_q_ch = ch; s_q_ox = o.x; s_q_oy = o.y;
    nui_gdi_end(&panel);
    nui_gdi_end(&back);
    ReleaseDC(NULL, sdc);
}

static void set_draw(void) { overlay_show(NUI_F1_W, NUI_F1_H, 0.97f, 0.94f, 0); }

static void quit_close(void);
static int quit_key(WPARAM w, LPARAM l, int down);

/* Left/Right/Enter on line i. */
static void set_change(int i, int dir)
{
    int n = set_count(i);
    if (n) {
        int v = (set_get(i) + dir + n) % n;
        if (i == IT_FS) v = !s_fs;
        set_put(i, v);
        s_set_armed = 0;
    } else if (dir == 0) {
        if (i == IT_CLOSE) quit_close();
        else if (i == IT_QUIT) {
            if (s_set_armed) { NHL_NOTE_EXIT("quit chosen in the settings overlay"); TerminateProcess(GetCurrentProcess(), 0); }
            s_set_armed = 1;
        }
    }
    set_draw();
}

static void set_page(int page)
{
    s_page = (page + 3) % 3;
    if (s_set_sel >= 0) s_set_sel = 0;
    if (s_page == 2) { om_open(); if (s_set_sel < 0) om_set_sel(-1); }
    s_col = 0; s_listen = 0; s_set_armed = 0; s_set_msg[0] = 0;
}

static void keys_changed(void)
{
    if (!nui_keys_save(s_keys)) snprintf(s_set_msg, sizeof s_set_msg, "The keys could not be saved.");
    nhl_keymap_reload();
}

/* The key pressed while a slot waits for one; Esc cancels. */
static void set_listen_key(int vk)
{
    char n[24];
    if (vk == VK_ESCAPE) { s_listen = 0; s_set_msg[0] = 0; set_draw(); return; }
    nui_key_name(vk, n, sizeof n);
    if (nui_key_reserved(vk) || vk > 255) {
        snprintf(s_set_msg, sizeof s_set_msg, "%s is used by the game itself. Press another key.", n);
    } else if (s_set_sel >= 0 && s_set_sel < NUI_KEYS) {
        nui_key_assign(s_keys, nui_key_order[s_set_sel], s_col, vk);
        s_listen = 0; s_set_msg[0] = 0;
        keys_changed();
    }
    set_draw();
}

static void listen_start(void)
{
    s_listen = 1;
    snprintf(s_set_msg, sizeof s_set_msg, "Press the new key  (Esc cancels)");
}

/* The ONLINE tab (online_menu.c): arrows, Enter, Backspace / Del, typing and Ctrl+V on the address and port. */
static void online_after(int r)
{
    if (r == OM_CLOSE) { quit_close(); return; }
    if (om_sel() < 0) { s_set_sel = -1; om_set_sel(0); }
    set_draw();
}

static void online_paste(void)
{
    if (!OpenClipboard(g.hwnd)) return;
    {
        HANDLE h = GetClipboardData(CF_TEXT);
        const char *t = h ? (const char *)GlobalLock(h) : NULL;
        if (t) { char b[128]; snprintf(b, sizeof b, "%s", t); GlobalUnlock(h); om_paste(b); }
    }
    CloseClipboard();
}

static void online_key(WPARAM w, int repeat)
{
    int ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0, ch = 0;
    if (om_typing() && !ctrl && w != VK_UP && w != VK_DOWN && w != VK_LEFT && w != VK_RIGHT && w != VK_RETURN &&
        w != VK_BACK && w != VK_DELETE) {             /* the lobby's Message row: the character this key makes */
        BYTE ks[256];
        WCHAR u[4];
        if (GetKeyboardState(ks) && ToUnicode((UINT)w, MapVirtualKeyW((UINT)w, MAPVK_VK_TO_VSC), ks, u, 4, 0) == 1 &&
            u[0] >= 32 && u[0] < 127) { om_char((int)u[0]); set_draw(); }
        return;
    }
    switch (w) {
    case VK_UP: online_after(om_action(OM_UP)); return;
    case VK_DOWN: online_after(om_action(OM_DOWN)); return;
    case VK_LEFT: online_after(om_action(OM_LEFT)); return;
    case VK_RIGHT: online_after(om_action(OM_RIGHT)); return;
    case VK_RETURN: case VK_SPACE: if (!repeat) online_after(om_action(OM_ENTER)); return;
    case VK_BACK: online_after(om_action(OM_BACKSPACE)); return;
    case VK_DELETE: online_after(om_action(OM_CLEAR)); return;
    }
    if (ctrl && w == 'V') { if (!repeat) { online_paste(); set_draw(); } return; }
    if (!om_editing() || ctrl) return;
    if (w >= '0' && w <= '9' && !shift) ch = (int)w;
    else if (w >= VK_NUMPAD0 && w <= VK_NUMPAD9) ch = '0' + (int)(w - VK_NUMPAD0);
    else if (w >= 'A' && w <= 'Z') ch = (int)w + 32;
    else if (w == VK_OEM_PERIOD || w == VK_DECIMAL) ch = '.';
    else if (w == VK_OEM_MINUS || w == VK_SUBTRACT) ch = '-';
    else if (w == VK_OEM_1 && shift) ch = ':';
    if (ch) { om_char(ch); set_draw(); }
}

static int set_key(WPARAM w, LPARAM l, int down)
{
    int repeat = (l & (1L << 30)) != 0;
    if (!down) return 1;
    if (w == VK_ESCAPE || w == VK_F1) { if (!repeat) quit_close(); return 1; }
    if (w == VK_TAB) { if (!repeat) set_page(s_page + 1); set_draw(); return 1; }
    s_set_msg[0] = 0;
    if (s_set_sel < 0) {                                     /* the tab row */
        if (w == VK_LEFT) { if (s_page > 0) set_page(s_page - 1); }
        else if (w == VK_RIGHT) { if (s_page < 2) set_page(s_page + 1); }
        else if (w == VK_DOWN || w == VK_RETURN || w == VK_SPACE) { s_set_sel = 0; if (s_page == 2) om_set_sel(0); }
        else if (s_page == 2 && om_chat() && ((w >= 'A' && w <= 'Z') || (w >= '0' && w <= '9'))) {
            s_set_sel = 0; om_set_sel(0); online_key(w, repeat);          /* the chat: typing goes to the message */
        }
        set_draw();
    } else if (s_page == 2) {                                /* ONLINE */
        online_key(w, repeat);
    } else if (s_page) {                                     /* CONTROLS */
        if (w == VK_UP || w == VK_DOWN || w == VK_LEFT || w == VK_RIGHT)
            nui_key_move(&s_set_sel, &s_col, w == VK_LEFT ? -1 : w == VK_RIGHT ? 1 : 0,
                         w == VK_UP ? -1 : w == VK_DOWN ? 1 : 0, 0);
        else if ((w == VK_RETURN || w == VK_SPACE) && !repeat) listen_start();
        else if (w == VK_DELETE) { s_keys[nui_key_order[s_set_sel]][s_col] = 0; keys_changed(); }
        set_draw();
    } else if (w == VK_UP) {
        s_set_armed = 0;
        do s_set_sel--; while (s_set_sel >= 0 && set_disabled(s_set_sel));
        set_draw();
    } else if (w == VK_DOWN) {
        s_set_armed = 0;
        do { if (s_set_sel < SET_ITEMS - 1) s_set_sel++; } while (set_disabled(s_set_sel));
        set_draw();
    } else if (w == VK_LEFT || w == VK_RIGHT) {
        if (s_set_sel >= IT_CLOSE) {                         /* the two buttons are side by side */
            s_set_sel = w == VK_LEFT ? IT_CLOSE : IT_QUIT;
            s_set_armed = 0;
            set_draw();
        } else set_change(s_set_sel, w == VK_LEFT ? -1 : +1);
    } else if ((w == VK_RETURN || w == VK_SPACE) && !repeat)
        set_change(s_set_sel, set_count(s_set_sel) ? +1 : 0);
    return 1;
}

/* A click on the game window while a menu is open (the overlay window lets it through). */
static void overlay_click(int x, int y, int right)
{
    const NuiHit *h = nui_hit(&s_q_hits, x - s_q_px, y - s_q_py);
    if (s_set_active && s_listen) { s_listen = 0; s_set_msg[0] = 0; if (!h) set_draw(); }
    if (!h) return;
    if (!s_set_active) {                                     /* the quit prompt */
        if (right || h->kind != NUI_HIT_ROW) return;
        if (s_upd_active) s_upd_sel = h->id; else s_q_sel = h->id;
        quit_key(VK_RETURN, 0, 1);
        return;
    }
    s_set_msg[0] = 0;
    if (s_page == 2 && h->kind != NUI_HIT_TAB) {             /* ONLINE */
        s_set_sel = 0;
        online_after(om_click(h->kind, h->id, right));
        return;
    }
    switch (h->kind) {
    case NUI_HIT_TAB: set_page(h->id); break;
    case NUI_HIT_ROW: if (!set_disabled(h->id)) s_set_sel = h->id; s_set_armed = 0; break;
    case NUI_HIT_PREV: case NUI_HIT_NEXT:
        s_set_sel = h->id;
        set_change(h->id, h->kind == NUI_HIT_PREV || right ? -1 : +1);
        return;
    case NUI_HIT_KEY:
        s_set_sel = h->id; s_col = h->sub;
        if (right) { s_keys[nui_key_order[h->id]][h->sub] = 0; keys_changed(); }
        else listen_start();
        break;
    case NUI_HIT_BUTTON:
        if (right) return;
        s_set_sel = IT_CLOSE + h->id;
        set_change(s_set_sel, 0);
        return;
    }
    set_draw();
}

/* 1 when the player chose a GPU for this game in Windows' Settings > Display > Graphics (stored per exe). */
static int user_gpu_choice(void)
{
    wchar_t exe[MAX_PATH], val[128];
    DWORD n = sizeof val;
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", exe, RRF_RT_REG_SZ, NULL, val, &n)
        != ERROR_SUCCESS) return 0;
    return wcsstr(val, L"GpuPreference=1;") || wcsstr(val, L"GpuPreference=2;");   /* 0 = let Windows decide */
}

static void quit_draw(void);
static void quit_close(void);
extern void xbox_time_pause_begin(void);   /* kernel_hal.c override */
extern void xbox_time_pause_end(void);
extern void xa2_set_muted(int muted);      /* apu_xaudio2.c override */
extern int netplay_on(void);               /* netplay.c */
/* 1 while an overlay holds the game. Online (netplay) the game runs on under the menu instead: the other
 * player's game waits for this one's input every frame, so a pause here would stop both, and after 10 s the
 * other game ends the session. This player's controllers read neutral meanwhile (nhl_input_block). */
static int s_q_paused;

static LRESULT CALLBACK quit_wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    /* The overlays are driven by the keyboard and controller 1 only: the window takes no mouse. */
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcA(h, m, w, l);
}

static void quit_draw(void)
{
    if (s_set_active) { set_draw(); return; }
    if (s_net_active) { overlay_show(NUI_NETLOST_W, NUI_NETLOST_H, 0.92f, NUI_NETLOST_H / 576.0f, 4); return; }
    if (s_upd_active) { overlay_show(NUI_UPDATE_W, NUI_UPDATE_H, 0.92f, NUI_UPDATE_H / 576.0f, 3); return; }
    overlay_show(NUI_QUIT_W, NUI_QUIT_H, 0.92f, NUI_QUIT_H / 576.0f, 1);
}

/* The layered overlay window, owned by the game window (made again if that changed). 0: none. */
static int ov_window(void)
{
    if (s_q_hwnd && (!IsWindow(s_q_hwnd) || GetWindow(s_q_hwnd, GW_OWNER) != g.hwnd)) {
        if (IsWindow(s_q_hwnd)) DestroyWindow(s_q_hwnd);
        s_q_hwnd = NULL;
    }
    if (!s_q_hwnd) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = quit_wndproc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.lpszClassName = "NhlQuitOverlay";
        RegisterClassA(&wc);
        s_q_hwnd = CreateWindowExA(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT, wc.lpszClassName, "",
                                   WS_POPUP, 0, 0, 1, 1, g.hwnd, NULL, wc.hInstance, NULL);
        if (!s_q_hwnd) return 0;
    }
    return 1;
}

static void quit_open(void)
{
    /* The overlay window is owned by the game window; if that is not this window any more (or the
     * handle is gone) it can never show, so it is made again. */
    if (!ov_window()) return;
    xbox_InputKeysClear();            /* nothing the game saw as held stays held */
    nhl_input_block = 1; s_unblock_wait = 0; s_pad_valid = 0;     /* the game sees neutral pads while this is up */
    s_q_sel = 0; s_q_active = 1;
    s_q_paused = !netplay_on();
    if (s_q_paused) {
        xbox_time_pause_begin();      /* the game's clocks stop; present() holds below */
        xa2_set_muted(1);
    }
    s_ov_swap = ov_gpu_ready();
    {   static int said = -1;
        if (said != s_ov_swap) { said = s_ov_swap; logf_("overlay: %s\n", s_ov_swap ? "drawn into the game picture" : "layered window"); }
    }
    quit_draw();
    if (!s_ov_swap) ShowWindow(s_q_hwnd, SW_SHOWNOACTIVATE);
#ifdef NHL_DEBUGLOG
    {   /* overlay diagnostics: did the overlay window really come up? */
        RECT wr;
        GetWindowRect(s_q_hwnd, &wr);
        fprintf(stderr, "[OVERLAY] open: hwnd=%p valid=%d visible=%d owner_ok=%d rect=%ld,%ld-%ld,%ld game_hwnd=%p fg=%d tid=%lu\n",
                (void *)s_q_hwnd, IsWindow(s_q_hwnd) != 0, IsWindowVisible(s_q_hwnd) != 0,
                GetWindow(s_q_hwnd, GW_OWNER) == g.hwnd, wr.left, wr.top, wr.right, wr.bottom,
                (void *)g.hwnd, GetForegroundWindow() == g.hwnd, (unsigned long)GetCurrentThreadId());
    }
#endif
}

static void quit_close(void)
{
#ifdef NHL_DEBUGLOG
    fprintf(stderr, "[OVERLAY] close: active=%d set_active=%d hwnd=%p\n", s_q_active, s_set_active, (void *)s_q_hwnd);
#endif
    if (s_q_active) {
        if (s_q_paused) { xa2_set_muted(0); xbox_time_pause_end(); }
        s_q_paused = 0;
        s_unblock_wait = 1; s_unblock_t = GetTickCount();         /* neutral until the buttons are released */
    }
    s_q_active = 0;
    s_set_active = 0; s_set_armed = 0; s_listen = 0;
    s_upd_active = 0;
    s_net_active = 0;
    if (s_q_hwnd) ShowWindow(s_q_hwnd, SW_HIDE);
}

#ifdef NHL_RELEASE
/* The update menu's keys (the pad arrives here as keys too). */
static int upd_key(WPARAM w, LPARAM l, int down)
{
    int repeat = (l & (1L << 30)) != 0, st = nhl_update_state();
    if (!down) return 1;
    if (st == NHL_UPD_OFFER) {
        if ((w == VK_UP || w == 'W') && s_upd_sel > 0) { s_upd_sel--; quit_draw(); }
        else if ((w == VK_DOWN || w == 'S') && s_upd_sel < 2) { s_upd_sel++; quit_draw(); }
        else if (w == VK_TAB) { s_upd_sel = (s_upd_sel + 1) % 3; quit_draw(); }
        else if (!repeat && (w == VK_RETURN || w == VK_SPACE)) {
            if (s_upd_sel == 0) { nhl_update_download(); quit_draw(); return 1; }
            if (s_upd_sel == 2) nhl_update_skip(); else nhl_update_later();
            quit_close();
        } else if (!repeat && w == VK_ESCAPE) { nhl_update_later(); quit_close(); }
    } else if (st == NHL_UPD_DOWNLOADING) {
        if (!repeat && w == VK_ESCAPE) nhl_update_cancel();      /* upd_tick closes the menu when it has stopped */
    } else if (st == NHL_UPD_FAILED) {
        if (!repeat && (w == VK_RETURN || w == VK_SPACE || w == VK_ESCAPE)) { nhl_update_later(); quit_close(); }
    }
    return 1;
}

/* Per frame while the update menu is up: progress, the end of a cancelled download, and the install. */
static void upd_tick(void)
{
    int st = nhl_update_state();
    long long done = 0, total = 0;
    if (st == NHL_UPD_NONE) { quit_close(); return; }
    if (st == NHL_UPD_READY) {
        if (!s_upd_installing) { s_upd_installing = GetTickCount() | 1; quit_draw(); return; }
        if (GetTickCount() - s_upd_installing < 400) return;      /* the "Installing" picture is seen first */
        if (nhl_update_install()) {
            NHL_NOTE_EXIT("update: Setup started, it starts the game again");
            TerminateProcess(GetCurrentProcess(), 0);
        }
        s_upd_installing = 0;
        st = nhl_update_state();                                   /* FAILED */
    }
    nhl_update_progress(&done, &total);
    if (st != s_upd_drawn || (done >> 18) != s_upd_step) { s_upd_drawn = st; s_upd_step = done >> 18; quit_draw(); }
}

/* Once per frame while no overlay is up: the background check found a newer version, so the menu opens. */
static void upd_open_poll(void)
{
    if (s_q_active || s_build_active || s_upd_offered || nhl_update_state() != NHL_UPD_OFFER) return;
    if (netplay_on()) return;                                     /* not in the middle of an online game */
    s_upd_offered = 1;
    s_upd_sel = 0; s_upd_drawn = NHL_UPD_OFFER; s_upd_step = 0; s_upd_installing = 0;
    s_upd_active = 1;
    quit_open();
}
#else
static int upd_key(WPARAM w, LPARAM l, int down) { (void)w; (void)l; (void)down; return 1; }
static void upd_tick(void) {}
static void upd_open_poll(void) {}
#endif

extern int netplay_conn_screen(char *name, size_t n, int *waited, int *left);   /* netplay.c */
extern void netplay_conn_choice(int c);
extern void netplay_shutdown(void);
/* Opens, refreshes and closes the connection screen as netplay.c's state says. Per flip and per idle tick. */
static void net_poll(void)
{
    char nm[40];
    int w = 0, l = 0, st = netplay_conn_screen(nm, sizeof nm, &w, &l);
    if (!st) { if (s_net_active) quit_close(); return; }
    if (!s_net_active) {
        if (st == 1 && s_set_active) return;         /* waiting: the F1 menu the player opened stays */
        if (s_q_active) quit_close();                 /* any other menu gives way */
        s_net_active = 1; s_net_sel = 0; s_net_stage = st; s_net_waited = w; s_net_left = l;
        snprintf(s_net_name, sizeof s_net_name, "%s", nm);
        logf_("connection screen: %s\n", st == 2 ? "the other player left" : "waiting for the other player");
        quit_open();
        return;
    }
    if (st != s_net_stage || w != s_net_waited || l != s_net_left) {
        if (st != s_net_stage) s_net_sel = 0;
        s_net_stage = st; s_net_waited = w; s_net_left = l;
        quit_draw();
    }
}
/* Its keys (the pad arrives here as keys too): Up / Down choose, Enter or Space picks. */
static int net_key(WPARAM w, LPARAM l, int down)
{
    int repeat = (l & (1L << 30)) != 0;
    if (!down) return 1;
    if ((w == VK_UP || w == 'W') && s_net_sel > 0) { s_net_sel--; quit_draw(); }
    else if ((w == VK_DOWN || w == 'S') && s_net_sel < 1) { s_net_sel++; quit_draw(); }
    else if (w == VK_TAB) { s_net_sel ^= 1; quit_draw(); }
    else if (!repeat && (w == VK_RETURN || w == VK_SPACE)) {
        if (s_net_stage == 2 && s_net_sel == 1) {
            netplay_shutdown();
            NHL_NOTE_EXIT("quit on the connection screen (the other player left)");
            TerminateProcess(GetCurrentProcess(), 0);
        }
        netplay_conn_choice(s_net_sel == 0 ? 1 : 2);
        logf_("connection screen: %s\n", s_net_stage == 2 ? "play on alone" : s_net_sel == 0 ? "keep waiting" : "stop waiting");
    }
    return 1;
}

/* Controller 1 (XInput slot 0) moves through the overlays like the keyboard: D-pad or left stick
 * to choose and change, A to confirm, B or Start to close. Other controllers do nothing. */
typedef struct { DWORD pkt; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } NhlPadState;
extern DWORD WINAPI XInputGetState(DWORD user, void *state);
#ifdef NHL_SDL3
/* Controller 1 may be an SDL3 pad (overrides/xinput_device.c): ask the input layer, in XInput's layout. */
extern int hitz_PadPeek(DWORD port, WORD *buttons, BYTE *lt, BYTE *rt, SHORT *lx, SHORT *ly, SHORT *rx, SHORT *ry);
static DWORD nhl_pad0(NhlPadState *st)
{
    st->pkt = 0;
    return hitz_PadPeek(0, &st->buttons, &st->lt, &st->rt, &st->lx, &st->ly, &st->rx, &st->ry) ? 0 : 1;
}
extern int hitz_PadPeekNow(DWORD port, WORD *buttons, BYTE *lt, BYTE *rt, SHORT *lx, SHORT *ly, SHORT *rx, SHORT *ry);
static DWORD nhl_pad0_now(NhlPadState *st)     /* never waits (see hitz_PadPeekNow) */
{
    st->pkt = 0;
    return hitz_PadPeekNow(0, &st->buttons, &st->lt, &st->rt, &st->lx, &st->ly, &st->rx, &st->ry) ? 0 : 1;
}
#else
static DWORD nhl_pad0(NhlPadState *st) { return XInputGetState(0, st); }
static DWORD nhl_pad0_now(NhlPadState *st) { return nhl_pad0(st); }
#endif
static WORD s_pad_prev;
static DWORD s_pad_rep;
#ifdef NHL_SDL3
extern int hitz_PadStyle(DWORD port);
#else
static int hitz_PadStyle(DWORD port) { (void)port; return 0; }
#endif

static void pad_overlay_poll(void)
{
    NhlPadState st;
    WORD b, press, dirs;
    DWORD now = GetTickCount();
    if (!s_q_active) return;
    if (nhl_pad0(&st) != 0) { s_pad_prev = 0; s_pad_valid = 1; return; }
    b = st.buttons;
    if (st.lx < -16000) b |= 0x0004;
    if (st.lx > 16000)  b |= 0x0008;
    if (st.ly > 16000)  b |= 0x0001;
    if (st.ly < -16000) b |= 0x0002;
    if (!s_pad_valid) { s_pad_prev = b; s_pad_valid = 1; return; }   /* what was held when it opened is not a press */
    {   /* the menus draw the buttons of the pad in use (Xbox, PlayStation, Nintendo) */
        static int style = -2;
        int sty = hitz_PadStyle(0);
        if (sty != -2 && sty != style) { style = sty; nui_pad_style(sty); if (s_set_active) set_draw(); }
    }
    if (s_set_active && s_page == 2 && s_set_sel >= 0) {          /* ONLINE: the letter dial takes the pad */
        int r = om_pad(st.buttons, st.lx, st.ly, st.rx, st.ry, st.lt, st.rt);
        if (r & OM_PAD_USED) { if (r & OM_PAD_REDRAW) set_draw(); s_pad_prev = b; return; }
    }
    press = (WORD)(b & ~s_pad_prev);
    dirs = (WORD)(b & 0x000F);
    if (s_set_active && s_listen) {
        if (press & 0x2010) set_listen_key(VK_ESCAPE);            /* B or Start: cancel */
        s_pad_prev = b;
        return;
    }
    if (s_set_active && s_page == 2 && s_set_sel >= 0) {          /* ONLINE: A adds a character, X deletes one */
        if (press & 0x1000) { online_after(om_action(OM_PAD_A)); press &= (WORD)~0x1000; }
        if (press & 0x4000) online_after(om_action(OM_BACKSPACE));
    }
    if (press & 0x1000) quit_key(VK_RETURN, 0, 1);                /* A */
    if (press & 0x2000) quit_key(VK_ESCAPE, 0, 1);                /* B */
    else if (press & 0x0010) quit_key(VK_ESCAPE, 0, 1);           /* Start */
    if (s_q_active) {
        WORD fire = 0;
        if (press & 0x000F) { fire = (WORD)(press & 0x000F); s_pad_rep = now + 350; }
        else if (dirs && now >= s_pad_rep) { fire = dirs; s_pad_rep = now + 110; }   /* held: repeat */
        if (fire & 0x0001) quit_key(VK_UP, 0, 1);
        else if (fire & 0x0002) quit_key(VK_DOWN, 0, 1);
        else if (fire & 0x0004) quit_key(VK_LEFT, 0, 1);
        else if (fire & 0x0008) quit_key(VK_RIGHT, 0, 1);
    }
    s_pad_prev = b;
}

/* After an overlay closes, the game keeps seeing neutral pads until the buttons are let go, so the
 * press that closed it is not also a press in the game. */
static void pad_unblock_tick(void)
{
    NhlPadState st;
    if (!s_unblock_wait) return;
    if (nhl_pad0(&st) != 0 || (st.buttons == 0 && st.lx > -16000 && st.lx < 16000 &&
                                        st.ly > -16000 && st.ly < 16000) ||
        GetTickCount() - s_unblock_t > 2000) {
        nhl_input_block = 0;
        s_unblock_wait = 0;
    }
}

static void set_open(void)
{
    s_set_active = 1; s_set_sel = 0; s_set_armed = 0;
    s_col = 0; s_listen = 0; s_set_msg[0] = 0;
    if (s_page == 2) om_open();
    nui_keys_load(s_keys);
    quit_open();
}

/* Hold Back and press Start on controller 1: the settings menu (like F1). Called once per frame while no
 * overlay is open. The game never sees that Start (usb_gamepad.c hides Start while Back is held). */
static void pad_open_poll(void)
{
    static WORD prev;
    NhlPadState st;
    WORD b;
    if (s_q_active) return;
    if (nhl_pad0(&st) != 0) { prev = 0; return; }
    b = st.buttons;
    if ((b & 0x0020) && (b & 0x0010) && !(prev & 0x0010)) {
        prev = b;
        set_open();
        return;
    }
    prev = b;
}

/* Per frame: follow the game window when it moves or is resized. */
static void quit_tick(void)
{
    RECT cr;
    POINT o = { 0, 0 };
    om_poll();                                         /* the lobby: the host started the game */
    net_poll();                                        /* online: waiting for the other player, or they left */
    if (!s_q_active || !g.hwnd) return;
    if (s_upd_active) { upd_tick(); if (!s_q_active) return; }
    if (IsIconic(g.hwnd)) return;
    if (s_set_active && s_page == 2 && om_tick()) set_draw();   /* the ONLINE tab's status line */
    if (s_q_hwnd && !s_ov_swap && !IsWindowVisible(s_q_hwnd)) {   /* hidden behind our back: show it again, on top, redrawn */
        ShowWindow(s_q_hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(s_q_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        s_q_cw = 0;                                    /* forces the redraw below */
    }
    GetClientRect(g.hwnd, &cr);
    ClientToScreen(g.hwnd, &o);
    if (cr.right != s_q_cw || cr.bottom != s_q_ch || o.x != s_q_ox || o.y != s_q_oy) quit_draw();
}

/* A key message for the game window; 1 when the overlay took it. */
static int quit_key(WPARAM w, LPARAM l, int down)
{
    int repeat = (l & (1L << 30)) != 0;
#ifdef NHL_DEBUGLOG
    if (w == VK_DELETE) {                 /* debug build: mark a graphical problem, the game does not see the key */
        if (down && !repeat) nhl_debug_mark();
        return 1;
    }
#endif
    if (s_q_active && s_net_active) return net_key(w, l, down);
    if (s_q_active && s_set_active) return set_key(w, l, down);
    if (s_q_active && s_upd_active) return upd_key(w, l, down);
    if (w == VK_ESCAPE) {
        if (down && !repeat) { if (s_q_active) quit_close(); else quit_open(); }
        return 1;
    }
    if (!s_q_active) return 0;
    if (down && (w == VK_LEFT || w == VK_RIGHT || w == VK_UP || w == VK_DOWN || w == VK_TAB ||
                 w == 'A' || w == 'D' || w == 'W' || w == 'S')) {
        s_q_sel = (w == VK_LEFT || w == VK_UP || w == 'A' || w == 'W') ? 0 : w == VK_TAB ? !s_q_sel : 1;
        quit_draw();
    } else if (down && !repeat && (w == VK_RETURN || w == VK_SPACE)) {
        if (s_q_sel) { NHL_NOTE_EXIT("quit chosen in the Esc menu"); TerminateProcess(GetCurrentProcess(), 0); }
        quit_close();
    } else if (down && !repeat && w == 'Y') {
        NHL_NOTE_EXIT("quit chosen in the Esc menu");
        TerminateProcess(GetCurrentProcess(), 0);
    } else if (down && !repeat && w == 'N') {
        quit_close();
    }
    return 1;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE:
        if (aspect_on() && w != SIZE_MINIMIZED) aspect_on_size();
        break;
    case WM_SIZING:                 /* RECOMP_ASPECT_4_3, windowed: the dragged frame stays 4:3 */
        if (aspect_window()) { aspect_sizing(h, (int)w, (RECT *)l); return TRUE; }
        break;
    case WM_GETMINMAXINFO:          /* ... and so does the maximised window */
        if (aspect_window()) { aspect_minmax(h, (MINMAXINFO *)l); return 0; }
        break;
    case WM_WINDOWPOSCHANGING:      /* ... and any other resize (SetWindowPos, snapping) */
        if (aspect_window()) aspect_poschanging(h, (WINDOWPOS *)l);
        break;
    case WM_DISPLAYCHANGE:          /* Auto aspect: screen resolution changed */
    case WM_EXITSIZEMOVE:           /* ... or the window was dragged to another monitor */
        aspect_auto_refresh();
        break;
    case WM_CLOSE:
    case WM_DESTROY:
        /* The guest threads keep running; ExitProcess can wait on them. */
        NHL_NOTE_EXIT("the game window was closed");
        TerminateProcess(GetCurrentProcess(), 0);
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (s_set_active && s_listen) {     /* the F1 controls page is waiting for this key */
            if (!(l & (1L << 30))) set_listen_key((int)w);
            return 0;
        }
        if (w == VK_F11 && f11_on()) {  /* RECOMP_F11_FULLSCREEN: ours, never the game's */
            if (!(l & (1L << 30))) user_toggle_fullscreen(h);
            return 0;
        }
        if (w == VK_RETURN && (l & (1L << 29)) && f11_on()) {   /* Alt+Enter, like F11 */
            if (!(l & (1L << 30))) user_toggle_fullscreen(h);
            return 0;
        }
        if (s_build_active) {              /* "Preparing Shaders": Esc, Enter or Space plays at once */
            if (!(l & (1L << 30)) && (w == VK_ESCAPE || w == VK_RETURN || w == VK_SPACE)) s_build_skip = 1;
            return 0;
        }
        if (w == VK_F1) {                  /* settings menu */
#ifdef NHL_DEBUGLOG
            fprintf(stderr, "[OVERLAY] F1 key: q_active=%d set_active=%d repeat=%d\n", s_q_active, s_set_active, (l & (1L << 30)) != 0);
#endif
            if (!(l & (1L << 30))) { if (!s_q_active) set_open(); else if (s_set_active) quit_close(); }
            return 0;
        }
        if (quit_key(w, l, 1)) return 0;   /* ESC quit overlay */
        if (!(l & (1L << 30)))          /* not an auto-repeat */
            keylog((int)w, 1);
        xbox_InputKeySet((int)w, 1);
        return 0;
    case WM_KEYUP: case WM_SYSKEYUP:
        if (s_build_active) return 0;
        if (w == VK_F11 && f11_on()) return 0;
        if (w == VK_RETURN && m == WM_SYSKEYUP && f11_on()) return 0;   /* the Alt+Enter release */
        if (w == VK_F1) return 0;
        if (quit_key(w, l, 0)) return 0;
        keylog((int)w, 0);
        xbox_InputKeySet((int)w, 0);
        return 0;
    case WM_SETCURSOR:              /* borderless fullscreen: no mouse pointer over the game, except in a menu */
        if (s_fs && LOWORD(l) == HTCLIENT) {
            SetCursor(s_q_active ? LoadCursorA(NULL, IDC_ARROW) : NULL);
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN:
        if (s_build_active) { s_build_skip = 1; return 0; }
        if (s_q_active) { overlay_click((short)LOWORD(l), (short)HIWORD(l), m == WM_RBUTTONDOWN); return 0; }
        break;
    case WM_KILLFOCUS:
        xbox_InputKeysClear();
        break;
    }
    return DefWindowProcA(h, m, w, l);
}

static int init_pipeline(void);

static void build_screen_early(void);
static int s_build_early;   /* the "Preparing Shaders" panel is already up, from build_screen_early */
static void pump_messages(void);
static DWORD WINAPI pipeline_thread(LPVOID arg) { *(int *)arg = init_pipeline(); return 0; }
/* With the panel up, the base shaders (seconds of compiling on a first start, on a slow PC) are made
 * on a helper thread while this one keeps the window answering, so Windows never draws it as a
 * frozen "Not responding" window over the panel. */
static int init_pipeline_pumped(void)
{
    int ok = 0;
    HANDLE h;
    if (!s_build_early || !(h = CreateThread(NULL, 0, pipeline_thread, &ok, 0, NULL))) return init_pipeline();
    while (MsgWaitForMultipleObjects(1, &h, FALSE, 50, QS_ALLINPUT) != WAIT_OBJECT_0) pump_messages();
    CloseHandle(h);
    return ok;
}
static int init_window_and_device(void)
{
    WNDCLASSA wc;
    D3D_FEATURE_LEVEL fl, want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                     D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr;
    UINT flags = 0;

    if (g.inited) return !g.failed;
    g.inited = 1;
    g.vsync = getenv("RECOMP_D3D11_VSYNC") && getenv("RECOMP_D3D11_VSYNC")[0] == '1';
    settings_load();
    g.log   = getenv("RECOMP_D3D11_LOG") != NULL;
    g.hash_every_use = getenv("RECOMP_D3D11_HASH_EVERY_USE") != NULL;
    g.dump_prefix = getenv("RECOMP_FB_DUMP");
    if (getenv("RECOMP_FB_WINDOW_DUMP_EVERY"))
        g.dump_every = (uint32_t)atoi(getenv("RECOMP_FB_WINDOW_DUMP_EVERY"));
    g.t0 = GetTickCount();

    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = LoadIconA(wc.hInstance, MAKEINTRESOURCEA(1));   /* resources/nhl_hitz_pro.rc */
    wc.lpszClassName = "NhlD3D11Backend";
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);   /* never a white window before the first picture */
    RegisterClassA(&wc);
    g.hwnd = CreateWindowExA(0, wc.lpszClassName, 
#ifdef NHL_RELEASE
        "NHL Hitz Pro",
#else
        "NHL Hitz Pro - D3D11 back end",
#endif

                             WS_OVERLAPPEDWINDOW, 100, 100, 656, 519,
                             NULL, NULL, wc.hInstance, NULL);
    if (!g.hwnd) { logf_("CreateWindow failed (%lu)\n", GetLastError()); g.failed = 1; return 0; }
    /* Hidden until it has its final shape: fullscreen opens straight to a black screen, with no small
     * window first. */
    if (f11_on() && want_fullscreen_at_start()) toggle_fullscreen(g.hwnd);
    ShowWindow(g.hwnd, SW_SHOW);
    SetForegroundWindow(g.hwnd);
    UpdateWindow(g.hwnd);
    aspect_auto_refresh();                /* Auto: the monitor the window really opened on */
    logf_("aspect: %s%s\n", s_aspect_cfg == NHL_WS_AUTO ? "auto -> " : "", nhl_ws_short(nhl_ws_mode()));

    if (getenv("RECOMP_D3D11_DEBUG")) flags |= D3D11_CREATE_DEVICE_DEBUG;
    {   /* RECOMP_D3D11_ADAPTER=<n> (testing, dropped in release builds): the DXGI adapter by index, so the two cards
         * of a hybrid laptop can be compared; otherwise the default one (the high-performance one, main.c exports). */
        const char *ae = getenv("RECOMP_D3D11_ADAPTER");
        IDXGIFactory1 *fac = NULL;
        IDXGIAdapter1 *ad = NULL;
        hr = E_FAIL;
        if (ae && *ae && SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac))) {
            if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(fac, (UINT)atoi(ae), &ad))) {
                hr = D3D11CreateDevice((IDXGIAdapter *)ad, D3D_DRIVER_TYPE_UNKNOWN, NULL, flags, want, 3,
                                       D3D11_SDK_VERSION, &g.dev, &fl, &g.ctx);
                IDXGIAdapter1_Release(ad);
            }
            IDXGIFactory1_Release(fac);
        }
        if (FAILED(hr) && !(ae && *ae) && !user_gpu_choice()) {
            /* Laptops with two GPUs: the high-performance one. The NVIDIA / AMD exports (main.c) already ask
             * their drivers; this also covers the rest (Intel Arc, Windows' own hybrid switching). A GPU picked
             * for the game in Windows' Graphics settings wins (user_gpu_choice). */
            IDXGIFactory6 *f6 = NULL;
            if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory6, (void **)&f6))) {
                if (SUCCEEDED(IDXGIFactory6_EnumAdapterByGpuPreference(f6, 0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                                       &IID_IDXGIAdapter1, (void **)&ad))) {
                    DXGI_ADAPTER_DESC1 d1;
                    if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &d1)) && !(d1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                        hr = D3D11CreateDevice((IDXGIAdapter *)ad, D3D_DRIVER_TYPE_UNKNOWN, NULL, flags, want, 3,
                                               D3D11_SDK_VERSION, &g.dev, &fl, &g.ctx);
                    IDXGIAdapter1_Release(ad);
                }
                IDXGIFactory6_Release(f6);
            }
        }
        if (FAILED(hr))
            hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, want, 3,
                                   D3D11_SDK_VERSION, &g.dev, &fl, &g.ctx);
    }
    if (FAILED(hr)) {
        logf_("D3D11CreateDevice failed 0x%08lX\n", (unsigned long)hr);
        g.failed = 1;
        return 0;
    }
    logf_("device up, feature level 0x%X (%lu ms after start)\n", (unsigned)fl, since_start_ms());
    {   /* which graphics card the game got (hybrid laptops pick one of two) */
        IDXGIDevice *dxd = NULL;
        IDXGIAdapter *ad = NULL;
        if (SUCCEEDED(ID3D11Device_QueryInterface(g.dev, &IID_IDXGIDevice, (void **)&dxd)) && SUCCEEDED(IDXGIDevice_GetAdapter(dxd, &ad))) {
            DXGI_ADAPTER_DESC desc;
            if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &desc)))
                logf_("adapter: %ls (vendor 0x%04X, device 0x%04X, %u MB dedicated video memory)\n", desc.Description, desc.VendorId,
                      desc.DeviceId, (unsigned)(desc.DedicatedVideoMemory >> 20));
            IDXGIAdapter_Release(ad);
        }
        if (dxd) IDXGIDevice_Release(dxd);
    }
    build_screen_early();
    if (!init_pipeline_pumped()) { g.failed = 1; return 0; }
    return 1;
}

/* (Re)create the swap chain for a w x h presentation. */
static int s_fs;                    /* borderless fullscreen is on (defined with toggle_fullscreen) */

/* The window's DPI as a percentage of 96 (the process is per-monitor DPI aware). */
static int dpi_pct(HWND h)
{
    typedef UINT (WINAPI *get_dpi_fn)(HWND);
    HMODULE u32 = GetModuleHandleA("user32.dll");
    get_dpi_fn f = u32 ? (get_dpi_fn)(void *)GetProcAddress(u32, "GetDpiForWindow") : NULL;
    UINT d = f ? f(h) : 96;
    return d ? (int)(d * 100 / 96) : 100;
}

/* The window's client width for an image of this size: the chosen widescreen shape, else the image's. */
static uint32_t image_client_w(uint32_t w, uint32_t h)
{
    int n, d;
    if (!nhl_ws_mode()) return w;
    nhl_ws_ratio(&n, &d);
    return (h * (uint32_t)n + (uint32_t)d / 2) / (uint32_t)d;
}

static void st_reset(void);   /* the draw state filter (below): forget what is bound */

static int ensure_swap(uint32_t w, uint32_t h)
{
    st_reset();                          /* binds state of its own: be_draw_impl sets everything again */
    HRESULT hr;

    if (g.swap && g.swap_w == w && g.swap_h == h) return 1;
    if (g.swap) {
        int pct = aspect_on() ? dpi_pct(g.hwnd) : 100;
        RECT r = { 0, 0, (LONG)(image_client_w(w, h) * pct / 100), (LONG)(h * pct / 100) };
        if (s_asp_rtv) {                /* the window-sized path's view of the old buffer goes too */
            ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
            ID3D11RenderTargetView_Release(s_asp_rtv); s_asp_rtv = NULL;
        }
        if (g.back) { ID3D11Texture2D_Release(g.back); g.back = NULL; }
        ID3D11DeviceContext_Flush(g.ctx);
        hr = IDXGISwapChain_ResizeBuffers(g.swap, 0, w, h, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) { logf_("ResizeBuffers 0x%08lX\n", (unsigned long)hr); return 0; }
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        if (!s_fs)                  /* fullscreen keeps the monitor-sized window */
            SetWindowPos(g.hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                         SWP_NOMOVE | SWP_NOZORDER);
    } else {
        IDXGIDevice *dxd = NULL;
        IDXGIAdapter *ad = NULL;
        IDXGIFactory *fac = NULL;
        DXGI_SWAP_CHAIN_DESC sd;
        int pct = aspect_on() ? dpi_pct(g.hwnd) : 100;
        RECT r = { 0, 0, (LONG)(image_client_w(w, h) * pct / 100), (LONG)(h * pct / 100) };

        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        if (!s_fs)                  /* fullscreen keeps the monitor-sized window */
            SetWindowPos(g.hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                         SWP_NOMOVE | SWP_NOZORDER);
        memset(&sd, 0, sizeof sd);
        sd.BufferDesc.Width = w;
        sd.BufferDesc.Height = h;
        sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 1;
        sd.OutputWindow = g.hwnd;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        hr = ID3D11Device_QueryInterface(g.dev, &IID_IDXGIDevice, (void **)&dxd);
        if (SUCCEEDED(hr)) hr = IDXGIDevice_GetAdapter(dxd, &ad);
        if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void **)&fac);
        if (SUCCEEDED(hr)) hr = IDXGIFactory_CreateSwapChain(fac, (IUnknown *)g.dev, &sd, &g.swap);
        if (SUCCEEDED(hr)) IDXGIFactory_MakeWindowAssociation(fac, g.hwnd, DXGI_MWA_NO_ALT_ENTER);
        if (fac) IDXGIFactory_Release(fac);
        if (ad) IDXGIAdapter_Release(ad);
        if (dxd) IDXGIDevice_Release(dxd);
        if (FAILED(hr)) { logf_("CreateSwapChain 0x%08lX\n", (unsigned long)hr); g.failed = 1; return 0; }
    }
    hr = IDXGISwapChain_GetBuffer(g.swap, 0, &IID_ID3D11Texture2D, (void **)&g.back);
    if (FAILED(hr)) { logf_("GetBuffer 0x%08lX\n", (unsigned long)hr); g.failed = 1; return 0; }
    g.swap_w = w;
    g.swap_h = h;
    logf_("swap chain %ux%u\n", w, h);
    return 1;
}

static RenderTarget *get_rt(const Nv2aSurface *s)
{
    RenderTarget *r;
    int i;
    D3D11_TEXTURE2D_DESC td;
    HRESULT hr;

    if (s->bytes_per_pixel != 4) return NULL;      /* 16-bit surfaces: not handled yet */
    for (i = 0; i < g.nrt; i++)
        if (g.rt[i].va == s->color_va && g.rt[i].w == s->width && g.rt[i].h == s->height)
            return &g.rt[i];
    if (g.nrt >= MAX_RT) {
        /* Drop the least used entry. */
        int worst = 0;
        for (i = 1; i < g.nrt; i++) if (g.rt[i].uses < g.rt[worst].uses) worst = i;
        ID3D11RenderTargetView_Release(g.rt[worst].rtv);
        if (g.rt[worst].mrtv) ID3D11RenderTargetView_Release(g.rt[worst].mrtv);
        if (g.rt[worst].mtex) ID3D11Texture2D_Release(g.rt[worst].mtex);
        ID3D11Texture2D_Release(g.rt[worst].tex);
        if (g.rt[worst].srv) ID3D11ShaderResourceView_Release(g.rt[worst].srv);
        if (g.rt[worst].dsv) ID3D11DepthStencilView_Release(g.rt[worst].dsv);
        if (g.rt[worst].dtex) ID3D11Texture2D_Release(g.rt[worst].dtex);
        g.rt[worst] = g.rt[--g.nrt];
    }
    r = &g.rt[g.nrt];
    memset(r, 0, sizeof *r);
    memset(&td, 0, sizeof td);
    td.Width = s->width * (UINT)s_scale;       /* internal resolution: a multiple of the Xbox's */
    td.Height = s->height * (UINT)s_scale;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    hr = ID3D11Device_CreateTexture2D(g.dev, &td, NULL, &r->tex);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateRenderTargetView(g.dev, (ID3D11Resource *)r->tex, NULL, &r->rtv);
    if (FAILED(hr)) {
        logf_("render target %ux%u failed 0x%08lX\n", s->width, s->height, (unsigned long)hr);
        if (r->tex) ID3D11Texture2D_Release(r->tex);
        return NULL;
    }
    {   /* a new surface starts black: D3D11 leaves its contents undefined, and some drivers (AMD's
         * legacy one) hand back white or old memory, which showed as a white frame at start-up */
        const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        ID3D11DeviceContext_ClearRenderTargetView(g.ctx, r->rtv, black);
        if (r->mrtv) ID3D11DeviceContext_ClearRenderTargetView(g.ctx, r->mrtv, black);
    }
    r->va = s->color_va;
    r->w = s->width;
    r->h = s->height;
    g.nrt++;
    if (g.log)
        logf_("new render surface #%d va=0x%08X %ux%u pitch=%u aa=%ux%u\n", g.nrt,
              s->color_va, s->width, s->height, s->pitch, s->aa_sx, s->aa_sy);
    return r;
}

/* ---- shaders, buffers and state objects ----------------------------------
 *
 * One vertex format, taken straight from Nv2aVertex (28 bytes). The vertex
 * shader turns surface pixels into clip space and puts w = 1/rhw back so the
 * rasteriser interpolates colour and texel UVs perspective-correct.
 */
#define VB_BYTES (8u * 1024u * 1024u)

typedef struct {
    float    surf_w, surf_h, zscale, aref;     /* aref 0..255 */
    uint32_t atest, afunc, textured, pad0;
    float    inv_w, inv_h, pad1, pad2;         /* 1/texture size: UVs arrive in texels */
} DrawConsts;

static const char k_hlsl[] =
    "cbuffer C : register(b0) { float2 surf; float zscale; float aref;\n"
    "                           uint atest; uint afunc; uint textured; uint pad0;\n"
    "                           float2 isz; float2 pad1; };\n"
    "Texture2D tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct VI { float3 p : POSITION; float rhw : RHW; float4 c : COLOR;\n"
    "            float2 uv : TEXCOORD0; };\n"
    "struct VO { float4 pos : SV_Position; float4 c : COLOR; float2 uv : TEXCOORD0; };\n"
    "VO vs_main(VI i) {\n"
    "  VO o;\n"
    "  float w = (i.rhw > 1e-12) ? 1.0 / i.rhw : 1.0;\n"
    "  float cx = i.p.x / surf.x * 2.0 - 1.0;\n"
    "  float cy = 1.0 - i.p.y / surf.y * 2.0;\n"
    "  float cz = saturate(i.p.z * zscale);\n"
    "  o.pos = float4(cx * w, cy * w, cz * w, w);\n"
    "  o.c = i.c; o.uv = i.uv;\n"
    "  return o;\n"
    "}\n"
    "float4 ps_main(VO i) : SV_Target {\n"
    "  float4 c = i.c;\n"
    "  if (textured) c *= tex0.Sample(smp0, i.uv * isz);\n"
    "  if (atest) {\n"
    "    int a = (int)(c.a * 255.0 + 0.5); int r = (int)(aref + 0.5);\n"
    "    bool ok = true;\n"
    "    if (afunc == 0) ok = false;\n"
    "    else if (afunc == 1) ok = a < r;\n"
    "    else if (afunc == 2) ok = a == r;\n"
    "    else if (afunc == 3) ok = a <= r;\n"
    "    else if (afunc == 4) ok = a > r;\n"
    "    else if (afunc == 5) ok = a != r;\n"
    "    else if (afunc == 6) ok = a >= r;\n"
    "    if (!ok) discard;\n"
    "  }\n"
    "  return c;\n"
    "}\n";

static uint32_t s_cmp_n, s_cmp_vs_n;       /* RECOMP_FLIPTIME: compiles, of which vertex shaders */
static double   s_cmp_ms, s_cmp_vs_ms;

/* RECOMP_D3D11_SHADERCACHE=1: on-disk cache of compiled shader bytecode. One file per
 * (source, entry, target, compiler settings) in <exe dir>\shadercache (or
 * RECOMP_D3D11_SHADERCACHE_DIR). A file is: magic, format, two independent 64-bit hashes of
 * the key text, source length, blob size, blob checksum, blob. Anything that does not match
 * exactly is ignored and recompiled; files are written to a temp name and renamed. */
#define SC_MAGIC  0x31434853u            /* "SHC1" */
#define SC_FORMAT 3u                     /* bump when the file layout or compile flags change */
typedef struct { uint32_t magic, format; uint64_t h1, h2; uint32_t srclen, size; uint64_t sum; } ScHdr;

static uint32_t s_sc_hit, s_sc_miss, s_sc_store;
static double   s_sc_ms;

static uint64_t sc_hash(const void *p, size_t n, uint64_t h)
{
    const unsigned char *s = (const unsigned char *)p;
    size_t i;
    for (i = 0; i < n; i++) { h ^= s[i]; h *= 1099511628211ull; }
    return h;
}

static int sc_enabled(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("RECOMP_D3D11_SHADERCACHE") != NULL;
    return on;
}

static const char *sc_dir(void)
{
    static char dir[MAX_PATH];
    static int done;
    if (!done) {
        const char *e = getenv("RECOMP_D3D11_SHADERCACHE_DIR");
        if (e && e[0])
            snprintf(dir, sizeof dir, "%s", e);
        else {
            char *sl;
            GetModuleFileNameA(NULL, dir, sizeof dir);
            sl = strrchr(dir, '\\');
            if (sl) *sl = 0;
            strncat(dir, "\\shadercache", sizeof dir - strlen(dir) - 1);
        }
        CreateDirectoryA(dir, NULL);
        done = 1;
    }
    return dir;
}

static void sc_key(const char *src, size_t len, const char *entry, const char *target,
                   uint64_t *h1, uint64_t *h2, char *path, size_t pathcap)
{
    char tag[96];
    int tl = snprintf(tag, sizeof tag, "|%s|%s|opt3|d3dcompiler%d|f%u", entry, target,
                      (int)D3D_COMPILER_VERSION, SC_FORMAT);
    *h1 = sc_hash(tag, (size_t)tl, sc_hash(src, len, 14695981039346656037ull));
    *h2 = sc_hash(src, len, sc_hash(tag, (size_t)tl, 0x9E3779B97F4A7C15ull));
    snprintf(path, pathcap, "%s\\%s_%016llx.bin", sc_dir(), target, (unsigned long long)*h1);
}

static ID3DBlob *sc_load(const char *path, uint64_t h1, uint64_t h2, size_t srclen)
{
    FILE *f = fopen(path, "rb");
    ScHdr h;
    ID3DBlob *blob = NULL;

    if (!f) return NULL;
    if (fread(&h, sizeof h, 1, f) == 1 && h.magic == SC_MAGIC && h.format == SC_FORMAT
        && h.h1 == h1 && h.h2 == h2 && h.srclen == (uint32_t)srclen && h.size && h.size < (64u << 20)
        && SUCCEEDED(D3DCreateBlob(h.size, &blob))) {
        void *p = ID3D10Blob_GetBufferPointer(blob);
        if (fread(p, 1, h.size, f) != h.size || sc_hash(p, h.size, 14695981039346656037ull) != h.sum) {
            ID3D10Blob_Release(blob);
            blob = NULL;
        }
    }
    fclose(f);
    return blob;
}

static void sc_store(const char *path, uint64_t h1, uint64_t h2, size_t srclen, ID3DBlob *blob)
{
    static volatile LONG seq;
    char tmp[MAX_PATH + 32];
    ScHdr h;
    FILE *f;
    size_t n = ID3D10Blob_GetBufferSize(blob);
    const void *p = ID3D10Blob_GetBufferPointer(blob);

    snprintf(tmp, sizeof tmp, "%s.%lu.%ld.tmp", path, GetCurrentThreadId(), (long)InterlockedIncrement(&seq));
    f = fopen(tmp, "wb");
    if (!f) return;
    h.magic = SC_MAGIC; h.format = SC_FORMAT; h.h1 = h1; h.h2 = h2;
    h.srclen = (uint32_t)srclen; h.size = (uint32_t)n;
    h.sum = sc_hash(p, n, 14695981039346656037ull);
    if (fwrite(&h, sizeof h, 1, f) == 1 && fwrite(p, 1, n, f) == n && fclose(f) == 0) {
        if (MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING))
            InterlockedIncrement((volatile LONG *)&s_sc_store);
        else
            DeleteFileA(tmp);
    } else {
        fclose(f);
        DeleteFileA(tmp);
    }
}

static ID3DBlob *compile_hlsl_src(const char *src, size_t len, const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    LARGE_INTEGER q0, q1, qf;
    HRESULT hr;
    uint64_t k1 = 0, k2 = 0;
    char cpath[MAX_PATH + 64];
    double ms;
    int use_cache = sc_enabled();

    QueryPerformanceCounter(&q0);
    QueryPerformanceFrequency(&qf);
    if (use_cache) {
        sc_key(src, len, entry, target, &k1, &k2, cpath, sizeof cpath);
        code = sc_load(cpath, k1, k2, len);
        if (code) {
            QueryPerformanceCounter(&q1);
            ms = 1000.0 * (double)(q1.QuadPart - q0.QuadPart) / (double)qf.QuadPart;
            InterlockedIncrement((volatile LONG *)&s_sc_hit);
            s_sc_ms += ms;
            s_cmp_n++;
            s_cmp_ms += ms;
            if (target[0] == 'v') { s_cmp_vs_n++; s_cmp_vs_ms += ms; }
            return code;
        }
        InterlockedIncrement((volatile LONG *)&s_sc_miss);
    }
    hr = D3DCompile(src, len, "d3d11_backend.hlsl", NULL, NULL,
                    entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    QueryPerformanceCounter(&q1);
    ms = 1000.0 * (double)(q1.QuadPart - q0.QuadPart) / (double)qf.QuadPart;
    s_cmp_n++;
    s_cmp_ms += ms;
    if (target[0] == 'v') {
        s_cmp_vs_n++;
        s_cmp_vs_ms += ms;
    }
    if (FAILED(hr)) {
        logf_("D3DCompile %s failed 0x%08lX: %s\n", entry, (unsigned long)hr,
              err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
        code = NULL;
    } else if (use_cache && code) {
        sc_store(cpath, k1, k2, len, code);
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

static ID3DBlob *compile_hlsl(const char *entry, const char *target)
{
    return compile_hlsl_src(k_hlsl, sizeof k_hlsl - 1, entry, target);
}

/* ---- register-combiner path ---- */
#include "d3d11_rc_hlsl.h"

typedef struct {
    uint32_t hdr[4], hdr2[4];
    float    fogc[4];
    float    uvs[4][4];
    uint32_t stg[16][4];
} RcConsts;

#define XVB_BYTES ((VB_BYTES / (uint32_t)sizeof(Nv2aVertex)) * (uint32_t)sizeof(Nv2aVertexExt))

/* One pixel shader per distinct combiner program (the words become literals; see SPEC in the
   hlsl). The generic dynamic shader (g.ps_rc) is the fallback if a specialisation fails. */
/* `building`: the entry is reserved and its shader is being compiled (the shader prebuild
   runs on worker threads, d3d11_shader_keys.inc); until then draws use g.ps_rc. Entries are
   only added under s_spec_cs and published by the s_nspec increment, so lookups need no lock. */
typedef struct { uint64_t key; ID3D11PixelShader *ps; volatile LONG building; } RcSpec;
#define RC_SPEC_MAX 4096
static RcSpec s_spec[RC_SPEC_MAX];
static volatile uint32_t s_nspec;
static uint32_t s_spec_fail;
static uint64_t s_spec_ms;
static CRITICAL_SECTION s_spec_cs;
static volatile LONG s_spec_cs_state;
static void spec_lock(int on)
{
    if (s_spec_cs_state != 2) {
        if (InterlockedCompareExchange(&s_spec_cs_state, 1, 0) == 0) {
            InitializeCriticalSection(&s_spec_cs);
            InterlockedExchange(&s_spec_cs_state, 2);
        }
        while (s_spec_cs_state != 2) Sleep(0);
    }
    if (on) EnterCriticalSection(&s_spec_cs); else LeaveCriticalSection(&s_spec_cs);
}

static ID3D11PixelShader *rc_get_ps_x(const RcConsts *c, int *created)
{
    uint32_t n = c->hdr[0] & 255u, i, at;
    uint64_t h = 1469598103934665603ull;
    char *src;
    size_t cap, len;
    ID3DBlob *blob;
    ID3D11PixelShader *ps = NULL;
    DWORD t0;

    if (created) *created = 0;
    if (n > 8u) n = 8u;
    for (i = 0; i < 4; i++) { h ^= c->hdr[i]; h *= 1099511628211ull; }
    for (i = 0; i < n; i++) {
        uint32_t k;
        for (k = 0; k < 4; k++) { h ^= c->stg[2 * i][k]; h *= 1099511628211ull; }
    }
    for (i = 0; i < s_nspec; i++)
        if (s_spec[i].key == h) return (!s_spec[i].building && s_spec[i].ps) ? s_spec[i].ps : g.ps_rc;
    spec_lock(1);
    for (; i < s_nspec; i++)                      /* added by another thread meanwhile */
        if (s_spec[i].key == h) { spec_lock(0); return (!s_spec[i].building && s_spec[i].ps) ? s_spec[i].ps : g.ps_rc; }
    if (s_nspec >= RC_SPEC_MAX) { spec_lock(0); return g.ps_rc; }
    at = s_nspec;
    s_spec[at].key = h; s_spec[at].ps = NULL; s_spec[at].building = 1;
    MemoryBarrier();
    s_nspec = at + 1;
    spec_lock(0);
    if (created) *created = 1;
    cap = sizeof k_hlsl_rc + 2048;
    src = (char *)malloc(cap);
    if (!src) { s_spec_fail++; MemoryBarrier(); s_spec[at].building = 0; return g.ps_rc; }
    len = (size_t)snprintf(src, 2048, "#define SPEC 1\n#define SPEC_H0 %uu\n#define SPEC_H1 %uu\n"
                           "#define SPEC_H2 %uu\n#define SPEC_H3 %uu\n#define SPEC_N %uu\n#define SPEC_WORDS ",
                           c->hdr[0], c->hdr[1], c->hdr[2], c->hdr[3], n);
    for (i = 0; i < 8; i++)
        len += (size_t)snprintf(src + len, 2048 - len, "%suint4(%uu,%uu,%uu,%uu)", i ? "," : "",
                                i < n ? c->stg[2 * i][0] : 0u, i < n ? c->stg[2 * i][1] : 0u,
                                i < n ? c->stg[2 * i][2] : 0u, i < n ? c->stg[2 * i][3] : 0u);
    len += (size_t)snprintf(src + len, 2048 - len, "\n");
    memcpy(src + len, k_hlsl_rc, sizeof k_hlsl_rc - 1);
    len += sizeof k_hlsl_rc - 1;
    t0 = GetTickCount();
    blob = compile_hlsl_src(src, len, "ps_rc", "ps_4_0");
    free(src);
    if (blob) {
        if (FAILED(ID3D11Device_CreatePixelShader(g.dev, ID3D10Blob_GetBufferPointer(blob),
                                                  ID3D10Blob_GetBufferSize(blob), NULL, &ps)))
            ps = NULL;
        ID3D10Blob_Release(blob);
    }
    if (!ps) s_spec_fail++;
    s_spec[at].ps = ps;
    MemoryBarrier();
    s_spec[at].building = 0;
    s_spec_ms += GetTickCount() - t0;
    return ps ? ps : g.ps_rc;
}
static ID3D11PixelShader *rc_get_ps(const RcConsts *c) { return rc_get_ps_x(c, NULL); }

static void init_rc_pipeline(void)
{
    static const D3D11_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "RHW",      0, DXGI_FORMAT_R32_FLOAT,       0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_B8G8R8A8_UNORM,  0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 64, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 6, DXGI_FORMAT_R32_FLOAT,          1, 80, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ID3DBlob *vsb, *psb;
    D3D11_BUFFER_DESC bd;
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA sd;
    ID3D11Texture2D *wt = NULL;
    uint32_t white = 0xFFFFFFFFu;
    HRESULT hr;

    if (!getenv("RECOMP_D3D11_RC")) { logf_("combiner path off (set RECOMP_D3D11_RC=1 to enable)\n"); return; }
    vsb = compile_hlsl_src(k_hlsl_rc, sizeof k_hlsl_rc - 1, "vs_rc", "vs_4_0");
    psb = compile_hlsl_src(k_hlsl_rc, sizeof k_hlsl_rc - 1, "ps_rc", "ps_4_0");
    if (!vsb || !psb) { logf_("combiner shaders did not compile: path off\n"); return; }
    hr = ID3D11Device_CreateVertexShader(g.dev, ID3D10Blob_GetBufferPointer(vsb),
                                         ID3D10Blob_GetBufferSize(vsb), NULL, &g.vs_rc);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreatePixelShader(g.dev, ID3D10Blob_GetBufferPointer(psb),
                                            ID3D10Blob_GetBufferSize(psb), NULL, &g.ps_rc);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateInputLayout(g.dev, el, 10, ID3D10Blob_GetBufferPointer(vsb),
                                            ID3D10Blob_GetBufferSize(vsb), &g.layout_rc);
    ID3D10Blob_Release(vsb);
    ID3D10Blob_Release(psb);
    if (FAILED(hr)) { logf_("combiner shader/layout creation 0x%08lX: path off\n", (unsigned long)hr); return; }
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = XVB_BYTES;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = ID3D11Device_CreateBuffer(g.dev, &bd, NULL, &g.xvb);
    if (SUCCEEDED(hr)) {
        bd.ByteWidth = sizeof(RcConsts);
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        hr = ID3D11Device_CreateBuffer(g.dev, &bd, NULL, &g.cb_rc);
    }
    memset(&td, 0, sizeof td);
    td.Width = td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    sd.pSysMem = &white; sd.SysMemPitch = 4; sd.SysMemSlicePitch = 0;
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateTexture2D(g.dev, &td, &sd, &wt);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)wt, NULL, &g.white);
    if (wt) ID3D11Texture2D_Release(wt);
    if (FAILED(hr)) { logf_("combiner buffers 0x%08lX: path off\n", (unsigned long)hr); return; }
    g.rc_ok = 1;
    logf_("combiner path ready (ps_4_0)\n");
}

static void k_note_vs(const Nv2aGpuVs *e);   /* d3d11_shader_keys.inc */
/* What be_draw_impl and gvs_draw last bound, so a draw sets only what changed: most draws repeat the last one's
 * render target, blend, depth, raster and viewport state and its shaders, and each set call costs driver time (AMD's
 * most of all). Anything else that binds state (the present, the overlay, zeta copies, stream-out checks, swap
 * chain changes) calls st_reset(), after which everything is set again. RECOMP_D3D11_STATEFILTER=0 turns it off. */
#define ST_UNSET(T) ((T)(intptr_t)-1)
static struct {
    int valid;
    ID3D11RenderTargetView *rtv; ID3D11DepthStencilView *dsv;
    ID3D11BlendState *bs; float bf[4];
    ID3D11DepthStencilState *ds; UINT sref;
    ID3D11RasterizerState *rs; D3D11_VIEWPORT vp;
    ID3D11InputLayout *il; int topo;
    ID3D11VertexShader *vs; ID3D11PixelShader *ps;
    ID3D11Buffer *vscb0, *vscb2, *pscb[2]; int npscb;
    ID3D11ShaderResourceView *pssrv[4], *vssrv0;
    ID3D11SamplerState *pssmp[4];
} s_st;
static int s_st_on = -1;
static void st_reset(void) { s_st.valid = 0; }
static int st_use(void)
{
    int k;
    if (s_st_on < 0) { const char *e = getenv("RECOMP_D3D11_STATEFILTER"); s_st_on = !(e && e[0] == '0'); }
    if (!s_st_on) return 0;
    if (!s_st.valid) {
        memset(&s_st, 0, sizeof s_st);
        s_st.valid = 1;
        s_st.rtv = ST_UNSET(ID3D11RenderTargetView *);
        s_st.bs = ST_UNSET(ID3D11BlendState *);
        s_st.ds = ST_UNSET(ID3D11DepthStencilState *); s_st.sref = ~0u;
        s_st.rs = ST_UNSET(ID3D11RasterizerState *); s_st.vp.Width = -1.0f;
        s_st.il = ST_UNSET(ID3D11InputLayout *); s_st.topo = -1;
        s_st.vs = ST_UNSET(ID3D11VertexShader *); s_st.ps = ST_UNSET(ID3D11PixelShader *);
        s_st.vscb0 = s_st.vscb2 = ST_UNSET(ID3D11Buffer *); s_st.npscb = -1;
        s_st.vssrv0 = ST_UNSET(ID3D11ShaderResourceView *);
        for (k = 0; k < 4; k++) { s_st.pssrv[k] = ST_UNSET(ID3D11ShaderResourceView *); s_st.pssmp[k] = ST_UNSET(ID3D11SamplerState *); }
    }
    return 1;
}
/* Render target and depth view. A change first unbinds the pixel shader's textures: never sample what is drawn to. */
static void st_om_targets(ID3D11RenderTargetView *rtv, ID3D11DepthStencilView *dsv)
{
    ID3D11ShaderResourceView *nos4[4] = { NULL, NULL, NULL, NULL };
    int on = st_use(), k;
    if (on && s_st.rtv == rtv && s_st.dsv == dsv) return;
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 4, nos4);
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 1, &rtv, dsv);
    if (on) { s_st.rtv = rtv; s_st.dsv = dsv; for (k = 0; k < 4; k++) s_st.pssrv[k] = NULL; }
}
static void st_om_blend(ID3D11BlendState *bs, const float bf[4])
{
    int on = st_use();
    if (on && s_st.bs == bs && !memcmp(s_st.bf, bf, sizeof s_st.bf)) return;
    ID3D11DeviceContext_OMSetBlendState(g.ctx, bs, bf, 0xFFFFFFFFu);
    if (on) { s_st.bs = bs; memcpy(s_st.bf, bf, sizeof s_st.bf); }
}
static void st_om_depth(ID3D11DepthStencilState *ds, UINT ref)
{
    int on = st_use();
    if (on && s_st.ds == ds && s_st.sref == ref) return;
    ID3D11DeviceContext_OMSetDepthStencilState(g.ctx, ds, ref);
    if (on) { s_st.ds = ds; s_st.sref = ref; }
}
static void st_rs(ID3D11RasterizerState *rs, const D3D11_VIEWPORT *vp)
{
    int on = st_use();
    if (!on || s_st.rs != rs) { ID3D11DeviceContext_RSSetState(g.ctx, rs); if (on) s_st.rs = rs; }
    if (!on || memcmp(&s_st.vp, vp, sizeof *vp)) { ID3D11DeviceContext_RSSetViewports(g.ctx, 1, vp); if (on) s_st.vp = *vp; }
}
static void st_ia(ID3D11InputLayout *il, int topo)
{
    int on = st_use();
    if (!on || s_st.il != il) { ID3D11DeviceContext_IASetInputLayout(g.ctx, il); if (on) s_st.il = il; }
    if (!on || s_st.topo != topo) { ID3D11DeviceContext_IASetPrimitiveTopology(g.ctx, (D3D11_PRIMITIVE_TOPOLOGY)topo); if (on) s_st.topo = topo; }
}
static void st_vs(ID3D11VertexShader *vs, ID3D11Buffer *cb0)
{
    int on = st_use();
    if (!on || s_st.vs != vs) { ID3D11DeviceContext_VSSetShader(g.ctx, vs, NULL, 0); if (on) s_st.vs = vs; }
    if (!on || s_st.vscb0 != cb0) { ID3D11DeviceContext_VSSetConstantBuffers(g.ctx, 0, 1, &cb0); if (on) s_st.vscb0 = cb0; }
}
static void st_vs_gvs(ID3D11Buffer *cb2, ID3D11ShaderResourceView *srv0)
{
    int on = st_use();
    if (!on || s_st.vscb2 != cb2) { ID3D11DeviceContext_VSSetConstantBuffers(g.ctx, 2, 1, &cb2); if (on) s_st.vscb2 = cb2; }
    if (!on || s_st.vssrv0 != srv0) { ID3D11DeviceContext_VSSetShaderResources(g.ctx, 0, 1, &srv0); if (on) s_st.vssrv0 = srv0; }
}
static void st_ps(ID3D11PixelShader *ps, ID3D11Buffer *const *cb, int ncb)
{
    int on = st_use();
    if (!on || s_st.ps != ps) { ID3D11DeviceContext_PSSetShader(g.ctx, ps, NULL, 0); if (on) s_st.ps = ps; }
    if (!on || s_st.npscb != ncb || s_st.pscb[0] != cb[0] || (ncb > 1 && s_st.pscb[1] != cb[1])) {
        ID3D11DeviceContext_PSSetConstantBuffers(g.ctx, 0, (UINT)ncb, cb);
        if (on) { s_st.npscb = ncb; s_st.pscb[0] = cb[0]; s_st.pscb[1] = ncb > 1 ? cb[1] : NULL; }
    }
}
/* Pixel shader textures and samplers, slots 0..n-1. */
static void st_ps_tex(ID3D11ShaderResourceView *const *srv, ID3D11SamplerState *const *smp, int n)
{
    int on = st_use(), k, ds = 0, dm = 0;
    for (k = 0; k < n; k++) { if (!on || s_st.pssrv[k] != srv[k]) ds = 1; if (!on || s_st.pssmp[k] != smp[k]) dm = 1; }
    if (ds) { ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, (UINT)n, srv); if (on) for (k = 0; k < n; k++) s_st.pssrv[k] = srv[k]; }
    if (dm) { ID3D11DeviceContext_PSSetSamplers(g.ctx, 0, (UINT)n, smp); if (on) for (k = 0; k < n; k++) s_st.pssmp[k] = smp[k]; }
}

#include "d3d11_gvs.inc"
#include "d3d11_shader_keys.inc"

static int init_pipeline(void)
{
    static const D3D11_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "RHW",      0, DXGI_FORMAT_R32_FLOAT,       0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_B8G8R8A8_UNORM,  0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ID3DBlob *vsb, *psb;
    D3D11_BUFFER_DESC bd;
    HRESULT hr;

    vsb = compile_hlsl("vs_main", "vs_4_0");
    psb = compile_hlsl("ps_main", "ps_4_0");
    if (!vsb || !psb) return 0;
    hr = ID3D11Device_CreateVertexShader(g.dev, ID3D10Blob_GetBufferPointer(vsb),
                                         ID3D10Blob_GetBufferSize(vsb), NULL, &g.vs);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreatePixelShader(g.dev, ID3D10Blob_GetBufferPointer(psb),
                                            ID3D10Blob_GetBufferSize(psb), NULL, &g.ps);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateInputLayout(g.dev, el, 4, ID3D10Blob_GetBufferPointer(vsb),
                                            ID3D10Blob_GetBufferSize(vsb), &g.layout);
    ID3D10Blob_Release(vsb);
    ID3D10Blob_Release(psb);
    if (FAILED(hr)) { logf_("shader/layout creation 0x%08lX\n", (unsigned long)hr); return 0; }

    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = VB_BYTES;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = ID3D11Device_CreateBuffer(g.dev, &bd, NULL, &g.vb);
    if (SUCCEEDED(hr)) {
        bd.ByteWidth = sizeof(DrawConsts);
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        hr = ID3D11Device_CreateBuffer(g.dev, &bd, NULL, &g.cb);
    }
    if (FAILED(hr)) { logf_("buffer creation 0x%08lX\n", (unsigned long)hr); return 0; }
    init_rc_pipeline();
    return 1;
}

static void *cache_get(StateCache *c, const void *key, size_t n)
{
    int i;
    for (i = 0; i < c->n; i++)
        if (!memcmp(c->e[i].key, key, n)) return c->e[i].obj;
    return NULL;
}

static void cache_put(StateCache *c, const void *key, size_t n, void *obj)
{
    if (c->n >= MAX_STATES) { logf_("state cache full\n"); return; }
    memset(c->e[c->n].key, 0, sizeof c->e[c->n].key);
    memcpy(c->e[c->n].key, key, n);
    c->e[c->n].obj = obj;
    c->n++;
}

static D3D11_BLEND blend_rgb(uint32_t gl)
{
    switch (gl) {
    case 0:      return D3D11_BLEND_ZERO;
    case 1:      return D3D11_BLEND_ONE;
    case 0x300:  return D3D11_BLEND_SRC_COLOR;
    case 0x301:  return D3D11_BLEND_INV_SRC_COLOR;
    case 0x302:  return D3D11_BLEND_SRC_ALPHA;
    case 0x303:  return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x304:  return D3D11_BLEND_DEST_ALPHA;
    case 0x305:  return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x306:  return D3D11_BLEND_DEST_COLOR;
    case 0x307:  return D3D11_BLEND_INV_DEST_COLOR;
    case 0x308:  return D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
    default:     return D3D11_BLEND_ONE;
    }
}

static D3D11_BLEND blend_alpha(D3D11_BLEND b)       /* alpha channel takes no _COLOR factors */
{
    switch (b) {
    case D3D11_BLEND_SRC_COLOR:      return D3D11_BLEND_SRC_ALPHA;
    case D3D11_BLEND_INV_SRC_COLOR:  return D3D11_BLEND_INV_SRC_ALPHA;
    case D3D11_BLEND_DEST_COLOR:     return D3D11_BLEND_DEST_ALPHA;
    case D3D11_BLEND_INV_DEST_COLOR: return D3D11_BLEND_INV_DEST_ALPHA;
    default:                         return b;
    }
}

static D3D11_BLEND_OP blend_op(uint32_t gl)
{
    switch (gl) {
    case 0x800A: return D3D11_BLEND_OP_SUBTRACT;
    case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 0x8007: return D3D11_BLEND_OP_MIN;
    case 0x8008: return D3D11_BLEND_OP_MAX;
    default:     return D3D11_BLEND_OP_ADD;
    }
}

static D3D11_STENCIL_OP stencil_op(uint32_t gl)
{
    switch (gl) {
    case 0:      return D3D11_STENCIL_OP_ZERO;
    case 0x1E01: return D3D11_STENCIL_OP_REPLACE;
    case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT;
    case 0x150A: return D3D11_STENCIL_OP_INVERT;
    case 0x8507: return D3D11_STENCIL_OP_INCR;
    case 0x8508: return D3D11_STENCIL_OP_DECR;
    default:     return D3D11_STENCIL_OP_KEEP;
    }
}

static D3D11_COMPARISON_FUNC cmp_func(uint32_t gl)
{
    return (D3D11_COMPARISON_FUNC)((gl & 7u) + 1u);     /* GL_NEVER..GL_ALWAYS = 0x200..0x207 */
}

static ID3D11BlendState *get_blend(const Nv2aRenderState *rs)
{
    uint32_t key[5] = { 0 };
    ID3D11BlendState *o;
    D3D11_BLEND_DESC d;
    UINT8 mask = 0;

    if (rs->color_mask & 0x00010000u) mask |= D3D11_COLOR_WRITE_ENABLE_RED;
    if (rs->color_mask & 0x00000100u) mask |= D3D11_COLOR_WRITE_ENABLE_GREEN;
    if (rs->color_mask & 0x00000001u) mask |= D3D11_COLOR_WRITE_ENABLE_BLUE;
    if (rs->color_mask & 0x01000000u) mask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
    key[0] = rs->blend_enable ? 1 : 0;
    if (key[0]) { key[1] = rs->blend_src; key[2] = rs->blend_dst; key[3] = rs->blend_eq; }
    key[4] = mask;
    o = (ID3D11BlendState *)cache_get(&g.blend, key, sizeof key);
    if (o) return o;
    memset(&d, 0, sizeof d);
    d.RenderTarget[0].BlendEnable = key[0] ? TRUE : FALSE;
    d.RenderTarget[0].SrcBlend = blend_rgb(key[1]);
    d.RenderTarget[0].DestBlend = blend_rgb(key[2]);
    d.RenderTarget[0].BlendOp = blend_op(key[3]);
    d.RenderTarget[0].SrcBlendAlpha = blend_alpha(d.RenderTarget[0].SrcBlend);
    d.RenderTarget[0].DestBlendAlpha = blend_alpha(d.RenderTarget[0].DestBlend);
    d.RenderTarget[0].BlendOpAlpha = d.RenderTarget[0].BlendOp;
    d.RenderTarget[0].RenderTargetWriteMask = mask;
    if (!key[0]) {
        d.RenderTarget[0].SrcBlend = d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        d.RenderTarget[0].DestBlend = d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        d.RenderTarget[0].BlendOp = d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    }
    if (FAILED(ID3D11Device_CreateBlendState(g.dev, &d, &o))) { logf_("CreateBlendState failed\n"); return NULL; }
    cache_put(&g.blend, key, sizeof key, o);
    return o;
}

static ID3D11DepthStencilState *get_depth(const Nv2aRenderState *rs, int has_depth)
{
    uint32_t key[11] = { 0 };
    ID3D11DepthStencilState *o;
    D3D11_DEPTH_STENCIL_DESC d;

    key[0] = has_depth;
    if (has_depth) {
        key[1] = rs->depth_test_enable ? 1 : 0;
        key[2] = rs->depth_func;
        key[3] = rs->depth_write ? 1 : 0;
        key[4] = rs->stencil_enable ? 1 : 0;
        if (key[4]) {
            key[5] = rs->stencil_func; key[6] = rs->stencil_func_mask & 0xFF;
            key[7] = rs->stencil_write_mask & 0xFF; key[8] = rs->stencil_fail;
            key[9] = rs->stencil_zfail; key[10] = rs->stencil_zpass;
        }
    }
    o = (ID3D11DepthStencilState *)cache_get(&g.depth, key, sizeof key);
    if (o) return o;
    memset(&d, 0, sizeof d);
    if (has_depth) {
        /* The NV2A's z test and z write are independent; D3D11's enable gates
         * both, so "write without test" becomes enable + ALWAYS. */
        d.DepthEnable = (key[1] || key[3]) ? TRUE : FALSE;
        d.DepthFunc = key[1] ? cmp_func(key[2]) : D3D11_COMPARISON_ALWAYS;
        d.DepthWriteMask = key[3] ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        d.StencilEnable = key[4] ? TRUE : FALSE;
        d.StencilReadMask = (UINT8)key[6];
        d.StencilWriteMask = (UINT8)key[7];
        d.FrontFace.StencilFunc = d.BackFace.StencilFunc = cmp_func(key[5]);
        d.FrontFace.StencilFailOp = d.BackFace.StencilFailOp = stencil_op(key[8]);
        d.FrontFace.StencilDepthFailOp = d.BackFace.StencilDepthFailOp = stencil_op(key[9]);
        d.FrontFace.StencilPassOp = d.BackFace.StencilPassOp = stencil_op(key[10]);
    }
    if (!key[4]) {
        d.FrontFace.StencilFunc = d.BackFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
        d.FrontFace.StencilFailOp = d.BackFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
        d.FrontFace.StencilDepthFailOp = d.BackFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
        d.FrontFace.StencilPassOp = d.BackFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
    }
    if (FAILED(ID3D11Device_CreateDepthStencilState(g.dev, &d, &o))) { logf_("CreateDepthStencilState failed\n"); return NULL; }
    cache_put(&g.depth, key, sizeof key, o);
    return o;
}

static ID3D11RasterizerState *get_raster(const Nv2aRenderState *rs, int depth_clip)
{
    /* RECOMP_D3D11_CULL=1 enables culling; the software renderer does not
     * cull and the winding mapping below is unverified, so it is off by default. */
    static int cull_ok = -1;
    uint32_t key[3] = { 0 };
    ID3D11RasterizerState *o;
    D3D11_RASTERIZER_DESC d;

    key[2] = depth_clip ? 1u : 0u;   /* GPU vertex shaders: z < 0 must be clipped like the CPU near clip */
    if (cull_ok < 0) cull_ok = getenv("RECOMP_D3D11_CULL") && getenv("RECOMP_D3D11_CULL")[0] == '1';
    if (cull_ok && rs->cull_enable && (rs->cull_face == 0x404 || rs->cull_face == 0x405)) {
        key[0] = rs->cull_face; key[1] = rs->front_face;
    }
    o = (ID3D11RasterizerState *)cache_get(&g.raster, key, sizeof key);
    if (o) return o;
    memset(&d, 0, sizeof d);
    d.FillMode = D3D11_FILL_SOLID;
    d.CullMode = !key[0] ? D3D11_CULL_NONE : (key[0] == 0x404 ? D3D11_CULL_FRONT : D3D11_CULL_BACK);
    d.FrontCounterClockwise = (key[1] == 0x901) ? TRUE : FALSE;
    d.DepthClipEnable = key[2] ? TRUE : FALSE;
    if (FAILED(ID3D11Device_CreateRasterizerState(g.dev, &d, &o))) { logf_("CreateRasterizerState failed\n"); return NULL; }
    cache_put(&g.raster, key, sizeof key, o);
    return o;
}

/* ---- textures -------------------------------------------------------------
 *
 * Textures are decoded from guest memory by nv2a_backend_decode_texture() into
 * 0xAARRGGBB (== DXGI B8G8R8A8_UNORM) and cached by (offset, format, size,
 * pitch). Titles rewrite textures in place, so every use hashes the texture's
 * bytes and re-decodes + re-uploads when the hash changed. A texture whose
 * address is a render surface we drew into is sampled straight from that
 * surface instead (render-to-texture).
 */
extern ptrdiff_t xbox_GetMemoryOffset(void);

#define MAX_TEX 768

typedef struct {
    uint32_t off, color, w, h, pitch;
    uint64_t hash;
    uint32_t hash_flip;              /* flip count when the texture was last checked */
    uint64_t sample;                 /* cheap sampled hash */
    uint64_t full_us;                /* time of the last full hash */
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
    uint32_t last_use;
    uint8_t mips;                    /* made with a mip chain (anisotropic filtering on) */
    uint8_t repl;                    /* the GPU texture is a replacement-pack image (a different size) */
} TexEntry;

static TexEntry s_tex[MAX_TEX];
static int s_ntex;
/* Where each texture was last found, by a hash of its address and shape: get_texture runs for every texture of
 * every draw, and walking up to 768 entries each time was most of its cost. A slot is only a hint, checked
 * against the entry, so a stale one just falls back to the walk. */
#define TEX_HINTS 2048
static int16_t s_tex_hint[TEX_HINTS];
static unsigned tex_hint_slot(const Nv2aTexture *t)
{
    uint32_t h = t->offset * 0x9E3779B1u ^ (t->color << 24) ^ (t->width << 12) ^ t->height ^ (t->pitch * 0x85EBCA6Bu);
    h ^= h >> 15;
    return (h * 0x2C1B3C6Du >> 16) & (TEX_HINTS - 1);
}

/* The F1 anisotropic filter needs mip levels to work from: with it on, guest textures are
 * made with a full mip chain (built on the GPU from level 0 after each upload); with it off
 * they stay single-level, exactly as before. A change of the setting remakes the cache. */
static int s_tex_mips;
static int tex_want_mips(void) { return s_aniso > 1; }
static void tex_flush_if_changed(void)
{
    int i;
    if (s_tex_mips == tex_want_mips()) return;
    for (i = 0; i < s_ntex; i++) {
        if (s_tex[i].srv) ID3D11ShaderResourceView_Release(s_tex[i].srv);
        if (s_tex[i].tex) ID3D11Texture2D_Release(s_tex[i].tex);
    }
    memset(s_tex, 0, sizeof s_tex[0] * (size_t)s_ntex);
    s_ntex = 0;
    s_tex_mips = tex_want_mips();
}
static uint32_t *s_scratch;
static size_t s_scratch_cap;
static StateCache s_samp;
static uint64_t s_dec_us, s_hash_us, s_dec_n, s_up_n;

static uint64_t qpc_us(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)(c.QuadPart * 1000000ull / f.QuadPart);
}

/* ~512 words spread over the span plus the first/last: far cheaper than a full hash. */
static uint64_t sample_span(const uint8_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    size_t words = n / 8, step, i;
    if (words == 0) return 0;
    step = words / 512 ? words / 512 : 1;
    for (i = 0; i < words; i += step) {
        uint64_t v;
        memcpy(&v, p + i * 8, 8);
        h = (h ^ v) * 1099511628211ull;
        h ^= h >> 29;
    }
    {
        uint64_t v;
        memcpy(&v, p + (words - 1) * 8, 8);
        h = (h ^ v) * 1099511628211ull;
    }
    return h;
}

static uint64_t hash_span(const uint8_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    size_t i;
    for (i = 0; i + 8 <= n; i += 8) {
        uint64_t v;
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 1099511628211ull;
        h ^= h >> 29;
    }
    return h;
}

/* Bytes of guest memory a texture occupies (level 0), over-estimated for 16-bit
 * formats; 0 if the span is not guest memory. */
static size_t tex_span(const Nv2aTexture *t)
{
    size_t n;
    const uint64_t ram = 64ull * 1024 * 1024, base = 0x80000000ull;
    if (t->pitch) n = (size_t)t->pitch * t->height;
    else if (t->color == 0x0C) n = (size_t)t->width * t->height / 2;
    else if (t->color == 0x0E || t->color == 0x0F) n = (size_t)t->width * t->height;
    else n = (size_t)t->width * t->height * 4;
    if ((uint64_t)t->offset + n <= ram) return n;
    if (t->offset >= base && (uint64_t)t->offset + n <= base + ram) return n;
    return 0;
}

/* RECOMP_D3D11_TEXDUMP=<hex guest offset as shown by FRAME_TRACE>: write the decoded texture (rgb and alpha) to <RECOMP_FB_DUMP>tex_<off>_<n>[_a].bmp each time it is (re)decoded. */
static void dump_bgra(const uint32_t *px, uint32_t w, uint32_t h, const char *path, int alpha_only)
{
    FILE *f = fopen(path, "wb");
    uint32_t x, y, rb = (w * 3 + 3) & ~3u, isz = rb * h, v;
    uint8_t hdr[54] = { 'B', 'M' }, *row = (uint8_t *)malloc(rb);
    if (!f || !row) { if (f) fclose(f); free(row); return; }
    v = 54 + isz; memcpy(hdr + 2, &v, 4);
    v = 54; memcpy(hdr + 10, &v, 4);
    v = 40; memcpy(hdr + 14, &v, 4);
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24; memcpy(hdr + 34, &isz, 4);
    fwrite(hdr, 1, 54, f);
    for (y = h; y-- > 0; ) {
        memset(row, 0, rb);
        for (x = 0; x < w; x++) {
            uint32_t p = px[(size_t)y * w + x];
            if (alpha_only) row[x * 3] = row[x * 3 + 1] = row[x * 3 + 2] = (uint8_t)(p >> 24);
            else { row[x * 3] = (uint8_t)p; row[x * 3 + 1] = (uint8_t)(p >> 8); row[x * 3 + 2] = (uint8_t)(p >> 16); }
        }
        fwrite(row, 1, rb, f);
    }
    fclose(f); free(row);
}

/* TEXDUMP accepts a comma-separated list of hex offsets. */
static int td_match(const char *list, uint32_t off)
{
    const char *s = list;
    while (*s) {
        char *e;
        unsigned long v = strtoul(s, &e, 16);
        if (e != s && (uint32_t)v == off) return 1;
        s = (*e == ',') ? e + 1 : (*e ? e + 1 : e);
    }
    return 0;
}


/* Hash of the decoded picture (size and pixels). The hash of the texture's memory region is not stable from run
 * to run (it can reach into neighbouring memory), so dump file names and replacement packs use this one:
 * CRC-32 in the high half, Adler-32 in the low half, both over the width and height followed by the BGRA pixels. */
static uint64_t px_hash(uint32_t w, uint32_t hh, const uint32_t *px)
{
    static uint32_t tab[256]; static int init;
    uint32_t crc = 0xFFFFFFFFu, a = 1, b = 0;
    uint8_t wh[8];
    const uint8_t *p = (const uint8_t *)px;
    size_t n = (size_t)w * hh * 4, i, k;
    if (!init) {
        for (i = 0; i < 256; i++) { uint32_t c = (uint32_t)i; int j; for (j = 0; j < 8; j++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; }
        init = 1;
    }
    memcpy(wh, &w, 4); memcpy(wh + 4, &hh, 4);
    for (i = 0; i < 8; i++) { crc = tab[(crc ^ wh[i]) & 0xFF] ^ (crc >> 8); a += wh[i]; b += a; }
    a %= 65521u; b %= 65521u;
    for (i = 0; i < n; ) {
        size_t m = n - i < 5552 ? n - i : 5552;
        for (k = 0; k < m; k++) { uint8_t c = p[i + k]; crc = tab[(crc ^ c) & 0xFF] ^ (crc >> 8); a += c; b += a; }
        a %= 65521u; b %= 65521u; i += m;
    }
    return ((uint64_t)(crc ^ 0xFFFFFFFFu) << 32) | ((b << 16) | a);
}

/* ---- texture replacement pack ----
 * Files named <16 hex digits of the texture's content hash>*.dds|png|bmp (as written by RECOMP_TEXDUMP_ALL) in the
 * folder RECOMP_TEXPACK, or <install folder>\data\texture_pack, are used in place of the decoded texture.
 * The replacement may be any size; the game's texture coordinates are scaled by the original size, so
 * a 4x image simply samples sharper. Pack textures always get a mip chain. */
typedef struct {
    uint64_t hash;
    uint8_t cat, dds_cat;
    char path[MAX_PATH], dds_path[MAX_PATH];
} PackFile;   /* cat: 0 rink, 1 logos, 2 jerseys, 3 glow, 4 other */
static PackFile *s_pack;
static int s_npack, s_pack_init;
static uint32_t *s_pack_px;
static size_t s_pack_cap;

static void pack_scan(const char *dir, int depth, int cat)
{
    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH + 8];
    HANDLE h;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char full[MAX_PATH];
        size_t n = strlen(fd.cFileName);
        int dds = n > 20 && !_stricmp(fd.cFileName + n - 4, ".dds");
        if (fd.cFileName[0] == '.') continue;
        snprintf(full, sizeof full, "%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 3) {
                int c = cat;
                if (depth == 0) {      /* the pack's folders are its kinds of texture */
                    static const char *const nm[5] = { "rink", "logos", "jerseys", "glow", "other" };
                    int k;
                    c = 4;
                    for (k = 0; k < 5; k++) if (!_stricmp(fd.cFileName, nm[k])) c = k;
                }
                pack_scan(full, depth + 1, c);
            }
            continue;
        }
        if (dds || (n > 20 && (!_stricmp(fd.cFileName + n - 4, ".png") || !_stricmp(fd.cFileName + n - 4, ".bmp")))) {
            char hx[17];
            int i, ok = 1;
            uint64_t v;
            memcpy(hx, fd.cFileName, 16); hx[16] = 0;
            for (i = 0; i < 16; i++) if (!isxdigit((unsigned char)hx[i])) ok = 0;
            if (!ok) continue;
            v = _strtoui64(hx, NULL, 16);
            for (i = 0; i < s_npack; i++) if (s_pack[i].hash == v) break;
            if (i == s_npack) {
                if ((s_npack & 255) == 0) {
                    PackFile *grown = (PackFile *)realloc(s_pack, sizeof *s_pack * (size_t)(s_npack + 256));
                    if (!grown) break;
                    s_pack = grown;
                }
                memset(&s_pack[i], 0, sizeof s_pack[i]);
                s_pack[i].hash = v;
                s_npack++;
            }
            /* Keep the first path of each type and retain the image fallback. */
            if (dds && !s_pack[i].dds_path[0]) {
                snprintf(s_pack[i].dds_path, MAX_PATH, "%s", full);
                s_pack[i].dds_cat = (uint8_t)cat;
            } else if (!dds && !s_pack[i].path[0]) {
                snprintf(s_pack[i].path, MAX_PATH, "%s", full);
                s_pack[i].cat = (uint8_t)cat;
            }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* Decode a PNG/BMP file to 32-bit BGRA with Windows Imaging Component; returns pixels in s_pack_px. */
static const uint32_t *pack_load(const char *path, uint32_t *w, uint32_t *hh)
{
    IWICImagingFactory *fac = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICFormatConverter *cv = NULL;
    WCHAR wp[MAX_PATH];
    UINT W = 0, H = 0;
    const uint32_t *ret = NULL;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MultiByteToWideChar(CP_ACP, 0, path, -1, wp, MAX_PATH);
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&fac))) return NULL;
    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(fac, wp, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) goto out;
    if (FAILED(IWICBitmapDecoder_GetFrame(dec, 0, &fr))) goto out;
    if (FAILED(IWICBitmapFrameDecode_GetSize(fr, &W, &H)) || !W || !H || W > 16384 || H > 16384) goto out;
    if (FAILED(IWICImagingFactory_CreateFormatConverter(fac, &cv))) goto out;
    if (FAILED(IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)fr, &GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) goto out;
    if ((size_t)W * H > s_pack_cap) {
        free(s_pack_px);
        s_pack_px = (uint32_t *)malloc((size_t)W * H * 4);
        s_pack_cap = s_pack_px ? (size_t)W * H : 0;
        if (!s_pack_px) goto out;
    }
    if (FAILED(IWICFormatConverter_CopyPixels(cv, NULL, W * 4, W * H * 4, (BYTE *)s_pack_px))) goto out;
    *w = W; *hh = H; ret = s_pack_px;
out:
    if (cv) IWICFormatConverter_Release(cv);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    IWICImagingFactory_Release(fac);
    return ret;
}

static void pack_init(void)
{
    char dir[MAX_PATH];
    const char *e = getenv("RECOMP_TEXPACK");
    if (s_pack_init) return;
    s_pack_init = 1;
    if (e && *e) {
        snprintf(dir, sizeof dir, "%s", e);
        pack_scan(dir, 0, 4);
    } else {
        /* The user's folder first (a file found there wins), then the pack the installer put
           next to the exe. */
        if (nhl_data_path(dir, sizeof dir - 32, "texture_pack")) {
            pack_scan(dir, 0, 4);
        }
        if (GetModuleFileNameA(NULL, dir, sizeof dir - 32)) {
            char *sl = strrchr(dir, '\\');
            if (sl) { strcpy(sl, "\\texture_pack"); pack_scan(dir, 0, 4); }
        }
    }
    if (s_npack) fprintf(stderr, "[D3D11] texture pack: %d replacement(s) (last folder %s)\n", s_npack, dir);
}

static int pack_installed(void)
{
    pack_init();
    return s_npack > 0;
}

static const PackFile *pack_lookup(uint64_t hash)
{
    int i;
    if (!hash || !s_hires || s_scale < 2) return NULL;
    pack_init();
    for (i = 0; i < s_npack; i++)
        if (s_pack[i].hash == hash) return &s_pack[i];
    return NULL;
}

static TexEntry *get_texture(const Nv2aTexture *t)
{
    TexEntry *e = NULL;
    int i;
    if (s_tex_flush) {                    /* F1 Hi-res textures switched: every cached texture is checked again */
        s_tex_flush = 0;
        for (i = 0; i < s_ntex; i++) { s_tex[i].hash = ~0ull; s_tex[i].sample = ~0ull; s_tex[i].full_us = 0; s_tex[i].hash_flip = ~g.flips; }
    }
    uint64_t h = 0, t0, ph = 0;
    size_t span, need;
    const PackFile *pack;
    const uint32_t *rp = NULL;
    ID3D11Texture2D *dds_tex = NULL;
    ID3D11ShaderResourceView *dds_srv = NULL;
    uint32_t rw_ = 0, rh_ = 0;
    int remake = 0;

    if (!t->width || !t->height || t->width > 4096 || t->height > 4096) return NULL;
    {
        static int hint_on = -1;     /* RECOMP_D3D11_TEXHINT=0: always walk the list (for comparisons) */
        unsigned hs = tex_hint_slot(t);
        if (hint_on < 0) { const char *ev = getenv("RECOMP_D3D11_TEXHINT"); hint_on = !(ev && ev[0] == '0'); }
        i = hint_on ? s_tex_hint[hs] - 1 : -1;
        if (i >= 0 && i < s_ntex && s_tex[i].off == t->offset && s_tex[i].color == t->color && s_tex[i].w == t->width
            && s_tex[i].h == t->height && s_tex[i].pitch == t->pitch) e = &s_tex[i];
        else {
            for (i = 0; i < s_ntex; i++)
                if (s_tex[i].off == t->offset && s_tex[i].color == t->color && s_tex[i].w == t->width
                    && s_tex[i].h == t->height && s_tex[i].pitch == t->pitch) { e = &s_tex[i]; break; }
            if (e) s_tex_hint[hs] = (int16_t)(i + 1);
        }
    }
    /* Hash once per presented frame unless RECOMP_D3D11_HASH_EVERY_USE=1: titles
     * rewrite textures between frames, rarely between two draws of one frame. */
    if (e && !g.hash_every_use && e->hash_flip == g.flips && e->srv) { e->last_use = g.flips; return e; }
    t0 = qpc_us();
    span = tex_span(t);
    if (e && span && !g.hash_every_use) {
        /* Full hashes of 300+ textures every presented frame cost more than the
         * rendering. Check a sample every frame; take the full hash only when the
         * sample moved or the last full hash is older than 500 ms. */
        uint64_t sh = sample_span((const uint8_t *)xbox_GetMemoryOffset() + t->offset, span);
        if (sh == e->sample && t0 - e->full_us < 500000) {
            s_hash_us += qpc_us() - t0;
            e->hash_flip = g.flips; e->last_use = g.flips;
            return e;
        }
    }
    if (span) h = hash_span((const uint8_t *)xbox_GetMemoryOffset() + t->offset, span);
    s_hash_us += qpc_us() - t0;
    if (e && e->hash == h) {
        e->sample = span ? sample_span((const uint8_t *)xbox_GetMemoryOffset() + t->offset, span) : 0;
        e->full_us = t0; e->hash_flip = g.flips; e->last_use = g.flips;
        return e;
    }

    need = (size_t)t->width * t->height;
    if (need > s_scratch_cap) {
        free(s_scratch);
        s_scratch = (uint32_t *)malloc(need * 4);
        s_scratch_cap = s_scratch ? need : 0;
        if (!s_scratch) return NULL;
    }
    t0 = qpc_us();
    if (!nv2a_backend_decode_texture(t, s_scratch)) {
        if (g.log) logf_("texture decode failed: off 0x%08X fmt 0x%X %ux%u pitch %u\n",
                         t->offset, t->color, t->width, t->height, t->pitch);
        return NULL;
    }
    s_dec_us += qpc_us() - t0;
    s_dec_n++;
    ph = px_hash(t->width, t->height, s_scratch);
    {
        static const char *td_off; static int td_init, td_n;
        if (!td_init) { td_init = 1; td_off = getenv("RECOMP_D3D11_TEXDUMP"); }
        if (td_off && g.dump_prefix && td_match(td_off, t->offset) && td_n < 40) {
            char pth[640];
            snprintf(pth, sizeof pth, "%stex_%08X_%02d.bmp", g.dump_prefix, t->offset, td_n);
            dump_bgra(s_scratch, t->width, t->height, pth, 0);
            snprintf(pth, sizeof pth, "%stex_%08X_%02d_a.bmp", g.dump_prefix, t->offset, td_n);
            dump_bgra(s_scratch, t->width, t->height, pth, 1);
            {   /* the raw guest bytes too, to find the same texture in a xemu RAM dump */
                size_t rs = tex_span(t);
                FILE *rf;
                snprintf(pth, sizeof pth, "%stex_%08X_%02d.bin", g.dump_prefix, t->offset, td_n);
                rf = rs ? fopen(pth, "wb") : NULL;
                if (rf) { fwrite((const uint8_t *)xbox_GetMemoryOffset() + t->offset, 1, rs, rf); fclose(rf); }
            }
            td_n++;
        }
    }
    {   /* RECOMP_TEXDUMP_ALL=<dir>: write every distinct decoded texture once, as a 32-bit BMP with its alpha,
         * named <content hash>_<w>x<h>_f<format>_fl<first flip>.bmp (for texture replacement packs) */
        static const char *dir; static int init; static uint64_t seen[65536]; static int nseen;
        if (!init) {
            init = 1; dir = getenv("RECOMP_TEXDUMP_ALL");
            if (dir) {   /* textures already in the folder (earlier runs) are not written again */
                WIN32_FIND_DATAA fd; char pat[MAX_PATH + 8]; HANDLE fh;
                snprintf(pat, sizeof pat, "%s/*.bmp", dir);
                fh = FindFirstFileA(pat, &fd);
                if (fh != INVALID_HANDLE_VALUE) {
                    do {
                        char hx[17]; int i, ok = strlen(fd.cFileName) > 16;
                        for (i = 0; ok && i < 16; i++) if (!isxdigit((unsigned char)fd.cFileName[i])) ok = 0;
                        if (!ok || nseen >= 65536) continue;
                        memcpy(hx, fd.cFileName, 16); hx[16] = 0;
                        seen[nseen++] = _strtoui64(hx, NULL, 16);
                    } while (FindNextFileA(fh, &fd));
                    FindClose(fh);
                }
            }
            fprintf(stderr, "[TEXDUMP] dir=%s (%d already there)\n", dir ? dir : "(none)", nseen);
        }
        if (dir && ph) {
            int k, dup = 0;
            for (k = 0; k < nseen; k++) if (seen[k] == ph) { dup = 1; break; }
            if (!dup && nseen < 65536) {
                char pth[640];
                FILE *f;
                seen[nseen++] = ph;
                snprintf(pth, sizeof pth, "%s/%016llX_%ux%u_f%02X_fl%u.bmp", dir, (unsigned long long)ph, t->width, t->height, t->color, (unsigned)g.flips);
                f = fopen(pth, "wb");
                if (f) {
                    uint8_t hdr[54] = { 'B', 'M' };
                    uint32_t isz = t->width * t->height * 4, v;
                    int32_t nh = -(int32_t)t->height;
                    v = 54 + isz; memcpy(hdr + 2, &v, 4);
                    v = 54; memcpy(hdr + 10, &v, 4);
                    v = 40; memcpy(hdr + 14, &v, 4);
                    memcpy(hdr + 18, &t->width, 4); memcpy(hdr + 22, &nh, 4);
                    hdr[26] = 1; hdr[28] = 32; memcpy(hdr + 34, &isz, 4);
                    fwrite(hdr, 1, 54, f);
                    fwrite(s_scratch, 4, (size_t)t->width * t->height, f);
                    fclose(f);
                }
            }
        }
    }

    pack = pack_lookup(ph);
    if (pack) {
        if (pack->dds_path[0] && s_cat_on[pack->dds_cat] &&
            pack_load_dds(pack->dds_path, &dds_tex, &dds_srv)) {
            s_pack_hits[pack->dds_cat]++;
        } else if (pack->path[0] && s_cat_on[pack->cat]) {
            rp = pack_load(pack->path, &rw_, &rh_);
            if (rp) s_pack_hits[pack->cat]++;
        }
    }
    if (e && (dds_tex || rp || e->repl)) {                          /* size changes: remake the GPU texture */
        if (e->srv) ID3D11ShaderResourceView_Release(e->srv);
        if (e->tex) ID3D11Texture2D_Release(e->tex);
        memset(e, 0, sizeof *e);
        remake = 1;
    }
    if (!e || remake) {
        D3D11_TEXTURE2D_DESC td;
        D3D11_SUBRESOURCE_DATA sd;
        HRESULT hr;
        const uint32_t *up = rp ? rp : s_scratch;
        uint32_t uw = rp ? rw_ : t->width, uh = rp ? rh_ : t->height;
        if (remake) { /* keep the slot */ }
        else if (s_ntex < MAX_TEX) e = &s_tex[s_ntex++];
        else {                                           /* evict the least recently used */
            int w = 0;
            for (i = 1; i < MAX_TEX; i++) if (s_tex[i].last_use < s_tex[w].last_use) w = i;
            e = &s_tex[w];
            if (e->srv) ID3D11ShaderResourceView_Release(e->srv);
            if (e->tex) ID3D11Texture2D_Release(e->tex);
        }
        memset(e, 0, sizeof *e);
        memset(&td, 0, sizeof td);
        td.Width = uw; td.Height = uh; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        sd.pSysMem = up; sd.SysMemPitch = uw * 4; sd.SysMemSlicePitch = 0;
        if (dds_tex) {
            e->tex = dds_tex;
            e->srv = dds_srv;
            hr = S_OK;
        } else if ((tex_want_mips() || rp) && uw >= 4 && uh >= 4) {
            td.MipLevels = 0;                                    /* the full chain */
            td.BindFlags |= D3D11_BIND_RENDER_TARGET;            /* GenerateMips needs it */
            td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
            hr = ID3D11Device_CreateTexture2D(g.dev, &td, NULL, &e->tex);
            if (SUCCEEDED(hr)) {
                ID3D11DeviceContext_UpdateSubresource(g.ctx, (ID3D11Resource *)e->tex, 0, NULL,
                                                      up, uw * 4, 0);
                hr = ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)e->tex, NULL, &e->srv);
                if (SUCCEEDED(hr)) {
                    ID3D11DeviceContext_GenerateMips(g.ctx, e->srv);
                    e->mips = 1;
                    { static int n; if (g.log && n++ < 3) logf_("mip chain built for %ux%u texture (aniso %dx)\n", t->width, t->height, s_aniso); }
                }
            }
        } else {
            hr = ID3D11Device_CreateTexture2D(g.dev, &td, &sd, &e->tex);
            if (SUCCEEDED(hr))
                hr = ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)e->tex, NULL, &e->srv);
        }
        if (FAILED(hr)) {
            logf_("texture %ux%u failed 0x%08lX\n", t->width, t->height, (unsigned long)hr);
            if (e->tex) ID3D11Texture2D_Release(e->tex);
            if (e == &s_tex[s_ntex - 1]) s_ntex--;
            else memset(e, 0, sizeof *e);
            return NULL;
        }
        e->off = t->offset; e->color = t->color; e->w = t->width; e->h = t->height;
        e->pitch = t->pitch;
        e->repl = dds_tex != NULL || rp != NULL;
        s_tex_hint[tex_hint_slot(t)] = (int16_t)(e - s_tex + 1);
        if (g.log && s_ntex <= 40)
            logf_("new texture off 0x%08X fmt 0x%X %ux%u pitch %u\n", t->offset, t->color,
                  t->width, t->height, t->pitch);
    } else {
        ID3D11DeviceContext_UpdateSubresource(g.ctx, (ID3D11Resource *)e->tex, 0, NULL,
                                              s_scratch, t->width * 4, 0);
        if (e->mips) ID3D11DeviceContext_GenerateMips(g.ctx, e->srv);
    }
    s_up_n++;
    e->hash = h;
    e->sample = span ? sample_span((const uint8_t *)xbox_GetMemoryOffset() + t->offset, span) : 0;
    e->full_us = t0;
    e->hash_flip = g.flips;
    e->last_use = g.flips;
    return e;
}

static ID3D11SamplerState *get_sampler(const Nv2aTexture *t)
{
    uint32_t key[4] = { 0 };
    ID3D11SamplerState *o;
    D3D11_SAMPLER_DESC d;
    uint32_t mn = (t->filter >> 16) & 0xFF, mg = (t->filter >> 24) & 0x0F;
    D3D11_TEXTURE_ADDRESS_MODE am[2];
    int k;

    key[0] = t->addr_u; key[1] = t->addr_v;
    key[2] = (mn == 1 && mg == 1) ? 0 : 1;               /* NEAREST both: point, else linear */
    key[3] = (uint32_t)s_aniso;                          /* F1 menu: anisotropic filtering */
    o = (ID3D11SamplerState *)cache_get(&s_samp, key, sizeof key);
    if (o) return o;
    for (k = 0; k < 2; k++) {
        switch (key[k]) {
        case 1:  am[k] = D3D11_TEXTURE_ADDRESS_WRAP; break;
        case 2:  am[k] = D3D11_TEXTURE_ADDRESS_MIRROR; break;
        case 4:  am[k] = D3D11_TEXTURE_ADDRESS_BORDER; break;
        default: am[k] = D3D11_TEXTURE_ADDRESS_CLAMP; break;     /* 3 clamp, 5 clamp-to-edge */
        }
    }
    memset(&d, 0, sizeof d);
    d.Filter = key[2] ? (s_aniso > 1 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR)
                      : D3D11_FILTER_MIN_MAG_MIP_POINT;
    d.AddressU = am[0]; d.AddressV = am[1]; d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    d.MaxAnisotropy = (UINT)(key[2] ? s_aniso : 1);
    d.ComparisonFunc = D3D11_COMPARISON_NEVER;
    d.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(ID3D11Device_CreateSamplerState(g.dev, &d, &o))) { logf_("CreateSamplerState failed\n"); return NULL; }
    if (g.log && d.Filter == D3D11_FILTER_ANISOTROPIC) { static int n; if (n++ < 2) logf_("anisotropic sampler %ux\n", d.MaxAnisotropy); }
    cache_put(&s_samp, key, sizeof key, o);
    return o;
}

static void dump_tex(ID3D11Texture2D *srct, const char *name, int alpha_only);
extern void nv2a_blit_register(void (*fn)(uint32_t, uint32_t, uint32_t, uint32_t));

/* A render surface we own whose guest address is this texture's: sample it directly. */
static ID3D11ShaderResourceView *rt_as_texture(const Nv2aTexture *t, RenderTarget **out)
{
    int i;
    for (i = 0; i < g.nrt; i++)
        if (g.rt[i].va == t->offset && g.rt[i].w == t->width && g.rt[i].h == t->height) {
            {   /* RECOMP_D3D11_RTDUMP=2: also write each RT the moment it is first sampled (up to 8 per RT per dump frame) */
                static int on = -1;
                static uint32_t dfl[16], dn[16];
                if (on < 0) on = getenv("RECOMP_D3D11_RTDUMP") && getenv("RECOMP_D3D11_RTDUMP")[0] == '2';
                if (on && g.dump_prefix && g.dump_every && (g.flips % g.dump_every) == 0 && i < 16) {
                    if (dfl[i] != g.flips + 1) { dfl[i] = g.flips + 1; dn[i] = 0; }
                    if (dn[i] < 8) {
                        char nm[96];
                        snprintf(nm, sizeof nm, "s%u_%08X_%u", g.flips, g.rt[i].va, dn[i]++);
                        dump_tex(g.rt[i].tex, nm, 0);
                        strcat(nm, "_a");
                        dump_tex(g.rt[i].tex, nm, 1);
                    }
                }
            }
            if (!g.rt[i].srv &&
                FAILED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)g.rt[i].tex,
                                                             NULL, &g.rt[i].srv)))
                return NULL;
            rt_resolve(&g.rt[i]);
            *out = &g.rt[i];
            return g.rt[i].srv;
        }
    return NULL;
}

static struct { uint32_t va, w, h; ID3D11Texture2D *dtex; ID3D11DepthStencilView *dsv; uint8_t ms; } zpool[8];
static int zpool_n, zpool_want;
static RenderTarget *s_asp_last;

/* The internal resolution changed: drop every render surface (and the depth buffers they
 * share); the next draw makes them again at the new scale. */
static void rt_resolve(RenderTarget *r)
{
    if (r && r->ms && r->dirty) {
        ID3D11DeviceContext_ResolveSubresource(g.ctx, (ID3D11Resource *)r->tex, 0,
                                               (ID3D11Resource *)r->mtex, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
        r->dirty = 0;
    }
}

static void rt_reset_all(void)
{
    int i;
    for (i = 0; i < g.nrt; i++) {
        if (g.rt[i].rtv) ID3D11RenderTargetView_Release(g.rt[i].rtv);
        if (g.rt[i].mrtv) ID3D11RenderTargetView_Release(g.rt[i].mrtv);
        if (g.rt[i].mtex) ID3D11Texture2D_Release(g.rt[i].mtex);
        if (g.rt[i].tex) ID3D11Texture2D_Release(g.rt[i].tex);
        if (g.rt[i].srv) ID3D11ShaderResourceView_Release(g.rt[i].srv);
        if (g.rt[i].dsv) ID3D11DepthStencilView_Release(g.rt[i].dsv);
        if (g.rt[i].dtex) ID3D11Texture2D_Release(g.rt[i].dtex);
    }
    g.nrt = 0;
    for (i = 0; i < zpool_n; i++) {
        if (zpool[i].dsv) ID3D11DepthStencilView_Release(zpool[i].dsv);
        if (zpool[i].dtex) ID3D11Texture2D_Release(zpool[i].dtex);
    }
    zpool_n = 0;
    s_asp_last = NULL;
    s_ztex_flush = 1;
    s_scale_applied = s_scale;
    logf_("internal resolution %dx (%dx%d)\n", s_scale, 640 * s_scale, 480 * s_scale);
}

/* RECOMP_D3D11_ZTEX=1 (2 = also dump): a texture whose guest address is the zeta buffer reads the depth
 * buffer. On the NV2A the zeta surface is ordinary memory: a Z24S8 word (Z << 8 | S) per
 * pixel, so a 32-bit linear colour texture at that address sees byte 0 = stencil,
 * byte 1..3 = Z low, mid, high. Our depth lives only in a D3D depth buffer and that guest
 * memory stays zero, so such reads (the entrance cutscene's depth-of-field pass samples
 * zeta 0x00C04000 as LIN_A8B8G8R8) saw Z = 0. Rebuild the bytes from the D3D depth
 * buffer into a colour texture and sample that instead. */
/* RECOMP_D3D11_CLIPPLANE=1: honour texture-stage mode 5 (CLIPPLANE) in the combiner shader --
 * the pixel is killed when a texture coordinate of that stage fails its SET_SHADER_CLIP_PLANE_MODE
 * test (xemu psh.c, and the software path's rc_stage_fetch). Off: the stage reads zero and
 * nothing is killed (old behaviour). */
static int clipplane_enabled(void)
{
    static int on = -1;
    if (on < 0) on = getenv("RECOMP_D3D11_CLIPPLANE") ? atoi(getenv("RECOMP_D3D11_CLIPPLANE")) : 0;
    return on;
}

static int ztex_enabled(void)
{
    static int on = -1;
    if (on < 0) on = getenv("RECOMP_D3D11_ZTEX") ? atoi(getenv("RECOMP_D3D11_ZTEX")) : 0;
    return on;
}

static const char k_hlsl_ztex[] =
"Texture2D<float> zd : register(t0);\n"
"Texture2D<uint2> zs : register(t1);\n"
"float4 vs_z(uint id : SV_VertexID) : SV_Position {\n"
"  float2 p = float2((id << 1) & 2, id & 2);\n"
"  return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
"float4 zbytes(float4 pos) {\n"
"  int3 q = int3(int2(pos.xy), 0);\n"
"  uint z = (uint)(saturate(zd.Load(q)) * 16777215.0 + 0.5);\n"
"  uint s = zs.Load(q).g;\n"
"  return float4(s, z & 255u, (z >> 8) & 255u, z >> 16) / 255.0; }\n"
"float4 ps_z_abgr(float4 pos : SV_Position) : SV_Target { return zbytes(pos); }\n"
"float4 ps_z_argb(float4 pos : SV_Position) : SV_Target { float4 b = zbytes(pos); return float4(b.b, b.g, b.r, b.a); }\n";

static int s_ztex_flush;

/* The same pass for a multisampled depth buffer: sample 0 of each pixel. */
static const char k_hlsl_ztex_ms[] =
"Texture2DMS<float> zd : register(t0);\n"
"Texture2DMS<uint2> zs : register(t1);\n"
"float4 vs_z(uint id : SV_VertexID) : SV_Position {\n"
"  float2 p = float2((id << 1) & 2, id & 2);\n"
"  return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
"float4 zbytes(float4 pos) {\n"
"  int2 q = int2(pos.xy);\n"
"  uint z = (uint)(saturate(zd.Load(q, 0)) * 16777215.0 + 0.5);\n"
"  uint s = zs.Load(q, 0).g;\n"
"  return float4(s, z & 255u, (z >> 8) & 255u, z >> 16) / 255.0; }\n"
"float4 ps_z_abgr(float4 pos : SV_Position) : SV_Target { return zbytes(pos); }\n"
"float4 ps_z_argb(float4 pos : SV_Position) : SV_Target { float4 b = zbytes(pos); return float4(b.b, b.g, b.r, b.a); }\n";

static ID3D11ShaderResourceView *zeta_as_texture(const Nv2aTexture *t)
{
    st_reset();                          /* binds state of its own: be_draw_impl sets everything again */
    static ID3D11VertexShader *vs;
    static ID3D11PixelShader *ps[2];
    static int init_failed;
    static struct {
        ID3D11Texture2D *dtex; uint32_t fmt;
        ID3D11ShaderResourceView *dsrv, *ssrv, *srv;
        ID3D11Texture2D *ctex; ID3D11RenderTargetView *rtv;
    } zc[4];
    static int nzc, nlog;
    RenderTarget *zr = NULL;
    int i, argb;
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *sv[2];

    if (s_ztex_flush) {                     /* the render targets were remade: drop the old copies */
        for (i = 0; i < nzc; i++) {
            if (zc[i].srv) ID3D11ShaderResourceView_Release(zc[i].srv);
            if (zc[i].dsrv) ID3D11ShaderResourceView_Release(zc[i].dsrv);
            if (zc[i].ssrv) ID3D11ShaderResourceView_Release(zc[i].ssrv);
            if (zc[i].rtv) ID3D11RenderTargetView_Release(zc[i].rtv);
            if (zc[i].ctex) ID3D11Texture2D_Release(zc[i].ctex);
            if (zc[i].dtex) ID3D11Texture2D_Release(zc[i].dtex);
        }
        nzc = 0;
        s_ztex_flush = 0;
        if (vs) { ID3D11VertexShader_Release(vs); vs = NULL; }          /* recompiled for the new sample count */
        if (ps[0]) { ID3D11PixelShader_Release(ps[0]); ps[0] = NULL; }
        if (ps[1]) { ID3D11PixelShader_Release(ps[1]); ps[1] = NULL; }
    }
    if (!ztex_enabled() || init_failed) return NULL;
    if (t->color != 0x3F && t->color != 0x12) return NULL;   /* LIN_A8B8G8R8, LIN_A8R8G8B8 */
    if (t->pitch && t->pitch != t->width * 4) return NULL;
    for (i = 0; i < g.nrt; i++)
        if (g.rt[i].dtex && g.rt[i].zeta_va &&
            (g.rt[i].zeta_va & 0x03FFFFFFu) == (t->offset & 0x03FFFFFFu) &&
            g.rt[i].w == t->width && g.rt[i].h == t->height) { zr = &g.rt[i]; break; }
    if (!zr) return NULL;
    argb = t->color == 0x12;
    if (!vs) {
        const char *zsrc = zr->ms ? k_hlsl_ztex_ms : k_hlsl_ztex;
        size_t zlen = zr->ms ? sizeof k_hlsl_ztex_ms - 1 : sizeof k_hlsl_ztex - 1;
        const char *zprof = zr->ms ? "4_1" : "4_0";
        char tv[8], tp[8];
        ID3DBlob *b0, *b1, *b2;
        snprintf(tv, sizeof tv, "vs_%s", zprof); snprintf(tp, sizeof tp, "ps_%s", zprof);
        b0 = compile_hlsl_src(zsrc, zlen, "vs_z", tv);
        b1 = compile_hlsl_src(zsrc, zlen, "ps_z_abgr", tp);
        b2 = compile_hlsl_src(zsrc, zlen, "ps_z_argb", tp);
        if (b0 && b1 && b2 &&
            SUCCEEDED(ID3D11Device_CreateVertexShader(g.dev, ID3D10Blob_GetBufferPointer(b0), ID3D10Blob_GetBufferSize(b0), NULL, &vs)) &&
            SUCCEEDED(ID3D11Device_CreatePixelShader(g.dev, ID3D10Blob_GetBufferPointer(b1), ID3D10Blob_GetBufferSize(b1), NULL, &ps[0])) &&
            SUCCEEDED(ID3D11Device_CreatePixelShader(g.dev, ID3D10Blob_GetBufferPointer(b2), ID3D10Blob_GetBufferSize(b2), NULL, &ps[1]))) {
        } else {
            init_failed = 1;
            logf_("ZTEX: shader setup failed\n");
        }
        if (b0) ID3D10Blob_Release(b0);
        if (b1) ID3D10Blob_Release(b1);
        if (b2) ID3D10Blob_Release(b2);
        if (init_failed) return NULL;
    }
    for (i = 0; i < nzc; i++)
        if (zc[i].dtex == zr->dtex && zc[i].fmt == t->color) break;
    if (i == nzc) {
        D3D11_TEXTURE2D_DESC td;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd;
        if (nzc >= 4) return NULL;
        memset(&zc[i], 0, sizeof zc[i]);
        memset(&sd, 0, sizeof sd);
        sd.ViewDimension = zr->ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        if (FAILED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)zr->dtex, &sd, &zc[i].dsrv))) {
            if (nlog++ < 3) logf_("ZTEX: zeta 0x%08X is not readable (created before RECOMP_D3D11_ZTEX?)\n", zr->zeta_va);
            return NULL;
        }
        sd.Format = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
        if (FAILED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)zr->dtex, &sd, &zc[i].ssrv))) {
            ID3D11ShaderResourceView_Release(zc[i].dsrv);
            return NULL;
        }
        memset(&td, 0, sizeof td);
        td.Width = t->width * (UINT)s_scale; td.Height = t->height * (UINT)s_scale; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g.dev, &td, NULL, &zc[i].ctex)) ||
            FAILED(ID3D11Device_CreateRenderTargetView(g.dev, (ID3D11Resource *)zc[i].ctex, NULL, &zc[i].rtv)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)zc[i].ctex, NULL, &zc[i].srv))) {
            logf_("ZTEX: %ux%u copy texture failed\n", t->width, t->height);
            return NULL;
        }
        ID3D11Texture2D_AddRef(zr->dtex);
        zc[i].dtex = zr->dtex; zc[i].fmt = t->color;
        nzc++;
        logf_("ZTEX: zeta 0x%08X %ux%u sampled as fmt 0x%X (flip %u)\n",
                         zr->zeta_va, t->width, t->height, t->color, g.flips);
    }
    /* Copy now: the depth buffer as it stands at this draw. Unbind it as depth first. */
    {
        ID3D11ShaderResourceView *nos[2] = { NULL, NULL };
        ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 2, nos);
    }
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 1, &zc[i].rtv, NULL);
    ID3D11DeviceContext_OMSetBlendState(g.ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(g.ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(g.ctx, NULL);
    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width = (float)(t->width * (uint32_t)s_scale); vp.Height = (float)(t->height * (uint32_t)s_scale);
    vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(g.ctx, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(g.ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(g.ctx, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g.ctx, ps[argb], NULL, 0);
    sv[0] = zc[i].dsrv; sv[1] = zc[i].ssrv;
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 2, sv);
    ID3D11DeviceContext_Draw(g.ctx, 3, 0);
    sv[0] = sv[1] = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 2, sv);
    if (ztex_enabled() == 2 && g.dump_prefix && g.dump_every && (g.flips % g.dump_every) == 0) {
        char nm[64];   /* RECOMP_D3D11_ZTEX=2: also write the rebuilt bytes on dump frames */
        snprintf(nm, sizeof nm, "ztex_%u", g.flips);
        dump_tex(zc[i].ctex, nm, 0);
        strcat(nm, "_a");
        dump_tex(zc[i].ctex, nm, 1);
    }
    return zc[i].srv;
}

/* Depth/stencil surface for a render target, created on first use. */
static void ensure_depth(RenderTarget *r, const Nv2aRenderState *rs)
{
    D3D11_TEXTURE2D_DESC td;
    HRESULT hr;

    if (!rs || !rs->zeta_va) return;
    if (r->dsv && r->zeta_va == rs->zeta_va) return;
    /* a multisampled colour surface needs a depth buffer with the same sample count */
    if (r->dsv) { ID3D11DepthStencilView_Release(r->dsv); r->dsv = NULL; }
    if (r->dtex) { ID3D11Texture2D_Release(r->dtex); r->dtex = NULL; }
    /* RECOMP_D3D11_SHAREZ=1: the title has ONE zeta buffer that every pass (display buffer and
     * the offscreen render targets) tests against; it clears it with the display buffer only.
     * Give all render targets of one size and zeta address the same D3D depth buffer. */
    {
        static int share = -1;
        if (share < 0) share = getenv("RECOMP_D3D11_SHAREZ") && getenv("RECOMP_D3D11_SHAREZ")[0] == '1';
        if (share) {
            int k;
            for (k = 0; k < zpool_n; k++)
                if (zpool[k].va == rs->zeta_va && zpool[k].w == r->w && zpool[k].h == r->h && zpool[k].ms == r->ms) {
                    r->dtex = zpool[k].dtex; r->dsv = zpool[k].dsv;
                    ID3D11Texture2D_AddRef(r->dtex); ID3D11DepthStencilView_AddRef(r->dsv);
                    r->zeta_va = rs->zeta_va;
                    return;
                }
            zpool_want = 1;
        }
    }
    memset(&td, 0, sizeof td);
    td.Width = r->w * (UINT)s_scale; td.Height = r->h * (UINT)s_scale; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.SampleDesc.Count = r->ms ? r->ms : 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (ztex_enabled()) {   /* typeless so zeta_as_texture can read it back */
        td.Format = DXGI_FORMAT_R24G8_TYPELESS;
        td.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    }
    hr = ID3D11Device_CreateTexture2D(g.dev, &td, NULL, &r->dtex);
    if (SUCCEEDED(hr)) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dd;
        memset(&dd, 0, sizeof dd);
        dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dd.ViewDimension = r->ms ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
        hr = ID3D11Device_CreateDepthStencilView(g.dev, (ID3D11Resource *)r->dtex, &dd, &r->dsv);
    }
    if (FAILED(hr)) {
        logf_("depth buffer %ux%u failed 0x%08lX\n", r->w, r->h, (unsigned long)hr);
        if (r->dtex) { ID3D11Texture2D_Release(r->dtex); r->dtex = NULL; }
        return;
    }
    r->zeta_va = rs->zeta_va;
    if (zpool_want && zpool_n < 8) {
        zpool[zpool_n].va = rs->zeta_va; zpool[zpool_n].w = r->w; zpool[zpool_n].h = r->h;
        zpool[zpool_n].dtex = r->dtex; zpool[zpool_n].dsv = r->dsv; zpool[zpool_n].ms = r->ms;
        ID3D11Texture2D_AddRef(r->dtex); ID3D11DepthStencilView_AddRef(r->dsv);
        zpool_n++;
    }
    zpool_want = 0;
    if (g.log) logf_("depth buffer for surface 0x%08X: zeta 0x%08X\n", r->va, r->zeta_va);
}

static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    RenderTarget *r;

    if (!init_window_and_device()) return;
    if (s_scale_applied != s_scale) rt_reset_all();
    tex_flush_if_changed();
    r = get_rt(s);
    if (!r) return;
    r->uses++;
    if (g.log && (flags & 0xF0u) && argb != g.last_clear) {
        logf_("clear colour 0x%08X flags 0x%X surface 0x%08X flip %u\n", argb, flags, s->color_va, g.flips);
        g.last_clear = argb;
    }
    if (flags & 0xF0u) {
        float c[4];
        c[0] = ((argb >> 16) & 0xFF) / 255.0f;
        c[1] = ((argb >> 8) & 0xFF) / 255.0f;
        c[2] = (argb & 0xFF) / 255.0f;
        c[3] = ((argb >> 24) & 0xFF) / 255.0f;
        ID3D11DeviceContext_ClearRenderTargetView(g.ctx, r->ms ? r->mrtv : r->rtv, c);
        r->dirty = 1;
        r->bare = (argb & 0x00FFFFFFu) != 0;
    }
    if ((flags & 3u) && rs && rs->zeta_va) {
        ensure_depth(r, rs);
        if (r->dsv) {
            UINT f = 0;
            if (flags & 1u) f |= D3D11_CLEAR_DEPTH;
            if (flags & 2u) f |= D3D11_CLEAR_STENCIL;
            ID3D11DeviceContext_ClearDepthStencilView(g.ctx, r->dsv, f,
                                                      (zstencil >> 8) / 16777215.0f,
                                                      (UINT8)(zstencil & 0xFF));
        }
    }
}

static uint32_t s_sched_di;
static uint64_t s_draw_us;   /* time inside be_draw, for RECOMP_FLIPTIME */
/* The last contents uploaded to a per-draw constant buffer. Consecutive draws often carry the same constants, and
 * a WRITE_DISCARD map per draw (two per draw, every draw) is a large part of the driver's time on AMD; an unchanged
 * buffer is left as it is. Only be_draw_impl writes these buffers. */
typedef struct { ID3D11Buffer *buf; size_t n; uint8_t d[1024]; } CbLast;
static CbLast s_cb_last, s_cbrc_last;
static int cb_same(const CbLast *c, ID3D11Buffer *buf, const void *p, size_t n)
{
    static int on = -1;                  /* RECOMP_D3D11_CBDEDUP=0: upload every draw (for comparisons) */
    if (on < 0) { const char *e = getenv("RECOMP_D3D11_CBDEDUP"); on = !(e && e[0] == '0'); }
    return on && c->buf == buf && c->n == n && !memcmp(c->d, p, n);
}
static void cb_note(CbLast *c, ID3D11Buffer *buf, const void *p, size_t n)
{
    if (n > sizeof c->d) { c->buf = NULL; return; }
    c->buf = buf; c->n = n; memcpy(c->d, p, n);
}

static void be_draw_impl(const Nv2aSurface *s, const Nv2aBatch *b)
{
    const Nv2aRenderState *rs;
    RenderTarget *r;
    D3D11_VIEWPORT vp;
    D3D11_MAPPED_SUBRESOURCE m;
    DrawConsts dc;
    float bf[4], zscale;
    uint32_t count, bytes, i, stride = (uint32_t)sizeof(Nv2aVertex);
    ID3D11RenderTargetView *rtv;
    UINT off = 0, str = stride;
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11SamplerState *smp = NULL;
    ID3D11ShaderResourceView *nosrv = NULL;
    float isz_w = 0.0f, isz_h = 0.0f;
    const Nv2aBatchExt *x = NULL;
    ID3D11ShaderResourceView *rc_srv[4] = { NULL, NULL, NULL, NULL };
    ID3D11SamplerState *rc_smp[4] = { NULL, NULL, NULL, NULL };
    RcConsts rcc;
    int gpu = 0;                      /* GPU vertex-program batch: no CPU vertices (d3d11_gvs.inc) */

    if (!b || !b->count || !b->state || !init_window_and_device()) return;
    {   const Nv2aBatchExt *x0 = nv2a_pbx_current();
        gpu = g.rc_ok && x0 && x0->gpu;
    }
    if (!gpu && !b->vertices) return;
    {   /* RECOMP_D3D11_DLOG=<fromflip>,<toflip>: diagnostic. On dump flips (flips % dump_every == 0) in [fromflip,toflip) print every draw of the frame (index counted before any bisect drop): target, count, textures, blend, depth, combiner. */
        static int don = -1; static uint32_t dl0, dl1, dlast = 0xFFFFFFFFu, ddi;
        if (don < 0) {
            const char *e = getenv("RECOMP_D3D11_DLOG"); unsigned a = 0, c = 0;
            don = (e && sscanf(e, "%u,%u", &a, &c) == 2) ? 1 : 0; dl0 = a; dl1 = c;
        }
        if (don && g.dump_every) {
            uint32_t di2;
            if (g.flips != dlast) { dlast = (uint32_t)g.flips; ddi = 0; }
            di2 = ddi++;
            if ((g.flips % g.dump_every) == 0 && g.flips >= dl0 && g.flips < dl1) {
                const Nv2aBatchExt *xd = nv2a_pbx_current();
                const Nv2aRenderState *rd = b->state;
                int st;
                fprintf(stderr, "[DLOG] f %u d %u rt %08X %ux%u n %u gpu %d bl %u %X/%X eq %X bc %08X z %u/%X/%u at %u/%X/%u cm %X | t", (unsigned)g.flips, di2, s->color_va, s->width, s->height, b->count, gpu,
                        rd->blend_enable, rd->blend_src, rd->blend_dst, rd->blend_eq, rd->blend_color, rd->depth_test_enable, rd->depth_func, rd->depth_write,
                        rd->alpha_test_enable, rd->alpha_func, rd->alpha_ref, rd->color_mask);
                if (b->texture) fprintf(stderr, " T%08X/%ux%u/%02X", b->texture->offset, b->texture->width, b->texture->height, b->texture->color);
                if (xd) for (st = 0; st < 4; st++) if (xd->tex_valid[st]) fprintf(stderr, " %d:%08X/%ux%u/%02X", st, xd->tex[st].offset, xd->tex[st].width, xd->tex[st].height, xd->tex[st].color);
                if (xd && xd->rc) {
                    const Nv2aCombiner *rcd = xd->rc;
                    fprintf(stderr, " | rc ctl %08X prog %05X fin %08X %08X fc %08X %08X", rcd->control, rcd->stage_program, rcd->final0, rcd->final1, rcd->final_c0, rcd->final_c1);
                    for (st = 0; st < (int)(rcd->control & 0xFF) && st < 8; st++)
                        fprintf(stderr, " | s%d %08X %08X %08X %08X c %08X %08X", st, rcd->color_icw[st], rcd->alpha_icw[st], rcd->color_ocw[st], rcd->alpha_ocw[st], rcd->factor0[st], rcd->factor1[st]);
                }
                if (b->vertices) fprintf(stderr, " | v0 %.1f,%.1f z %g diff %08X", b->vertices[0].x, b->vertices[0].y, b->vertices[0].z, (unsigned)b->vertices[0].diffuse);
                if (b->vertices) { uint32_t vi, mx[4] = {0, 0, 0, 0}; for (vi = 0; vi < b->count; vi++) { uint32_t dv = (uint32_t)b->vertices[vi].diffuse; int k; for (k = 0; k < 4; k++) if (((dv >> (8 * k)) & 0xFF) > mx[k]) mx[k] = (dv >> (8 * k)) & 0xFF; } fprintf(stderr, " dmax %02X%02X%02X%02X", mx[3], mx[2], mx[1], mx[0]); }
                fputc(10, stderr);
            }
        }
    }
    {   /* RECOMP_D3D11_SKIPSCHED=<chunk>: bisect aid. Per dump interval k=(flips/dump_every)%9, drop the frame's draws [k*chunk,(k+1)*chunk) (k=8: none). */
        static int chunk = -1;
        if (chunk < 0) chunk = getenv("RECOMP_D3D11_SKIPSCHED") ? atoi(getenv("RECOMP_D3D11_SKIPSCHED")) : 0;
        if (chunk > 0 && g.dump_every) {
            uint32_t seg = (g.flips / g.dump_every) % 9, di = s_sched_di++;
            static uint32_t base = 0xFFFFFFFFu;
            if (base == 0xFFFFFFFFu) base = getenv("RECOMP_D3D11_SKIPBASE") ? (uint32_t)atoi(getenv("RECOMP_D3D11_SKIPBASE")) : 0;
            if (seg < 8 && di >= base + seg * (uint32_t)chunk && di < base + (seg + 1) * (uint32_t)chunk) return;
        }
    }
    {   /* RECOMP_D3D11_CUTOFF=<start>,<step>: bisect aid. Per dump interval seg=(flips/dump_every)%9 (seg<8) drop every draw of the frame with index >= start+seg*step, so the picture shows the frame up to that draw (seg 8: nothing dropped). */
        static int con = -1; static uint32_t cs, cst, lastflip = 0xFFFFFFFFu, cdi;
        if (con < 0) {
            const char *e = getenv("RECOMP_D3D11_CUTOFF"); unsigned a = 0, st2 = 0;
            con = (e && sscanf(e, "%u,%u", &a, &st2) == 2) ? 1 : 0; cs = a; cst = st2;
        }
        if (con && g.dump_every) {
            uint32_t seg = (g.flips / g.dump_every) % 9, di;
            if (g.flips != lastflip) { lastflip = (uint32_t)g.flips; cdi = 0; }
            di = cdi++;
            if (seg < 8 && di >= cs + seg * cst) return;
        }
    }
    {   /* RECOMP_D3D11_SKIPTEX=<hex>[,<hex>...]: experiment, drop draws that sample these texture offsets */
        static uint32_t sk[8]; static int nsk = -1;
        if (nsk < 0) {
            const char *e = getenv("RECOMP_D3D11_SKIPTEX");
            nsk = 0;
            while (e && *e && nsk < 8) { char *end; sk[nsk++] = (uint32_t)strtoul(e, &end, 16); if (end == e) { nsk--; break; } e = (*end == ',') ? end + 1 : end; }
        }
        if (nsk) {
            const Nv2aBatchExt *x1 = nv2a_pbx_current();
            int k, st, hit = 0, k0 = 0, k1 = nsk;
            static int rot = -1;
            if (rot < 0) rot = getenv("RECOMP_D3D11_SKIPROT") ? atoi(getenv("RECOMP_D3D11_SKIPROT")) : 0;
            if (rot && g.dump_every) {   /* SKIPROT=1: per dump interval kk=(flips/dump_every)%(nsk+1) drop only draws sampling sk[kk] (kk==nsk: none) */
                int kk = (int)((g.flips / g.dump_every) % (uint32_t)(nsk + 1));
                k0 = kk; k1 = kk + 1;
                if (kk >= nsk) k1 = k0;
            }
            for (k = k0; k < k1 && !hit; k++) {
                if (b->texture && b->texture->offset == sk[k]) hit = 1;
                if (x1) for (st = 0; st < 4; st++) if (x1->tex_valid[st] && x1->tex[st].offset == sk[k]) hit = 1;
            }
            {   /* RECOMP_D3D11_SKIPTEX_ADD=1: only drop additive (ONE/ONE) draws */
                static int oa = -1;
                if (oa < 0) oa = getenv("RECOMP_D3D11_SKIPTEX_ADD") && getenv("RECOMP_D3D11_SKIPTEX_ADD")[0] == '1';
                if (hit && oa && !(b->state->blend_enable && b->state->blend_src == 1 && b->state->blend_dst == 1)) hit = 0;
            }
            if (hit) { static int nh; if (nh++ < 5) fprintf(stderr, "[D3D11] SKIPTEX dropped draw (flip %u)\n", (unsigned)g.flips); return; }
        }
    }
    rs = b->state;
    {   /* RECOMP_D3D11_VTXLOG=<hex>: diagnostic, log the CPU-transformed vertices of draws sampling this texture offset: all with a screen bbox over 150 px, plus the first 5 */
        static uint32_t vt = 1; static int nl;
        if (vt == 1) { const char *e = getenv("RECOMP_D3D11_VTXLOG"); vt = e ? (uint32_t)strtoul(e, NULL, 16) : 0; }
        if (vt && b->texture && b->texture->offset == vt && b->vertices && nl < 6000 && g.dump_every && (g.flips % g.dump_every) == 0) {
            uint32_t q, n = b->count - b->count % 3; float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, w0 = 1e30f, w1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
            for (q = 0; q < n; q++) {
                const Nv2aVertex *v = &b->vertices[q];
                if (v->x < x0) x0 = v->x; if (v->x > x1) x1 = v->x;
                if (v->y < y0) y0 = v->y; if (v->y > y1) y1 = v->y;
                if (v->rhw < w0) w0 = v->rhw; if (v->rhw > w1) w1 = v->rhw;
                if (v->z < z0) z0 = v->z; if (v->z > z1) z1 = v->z;
            }
            {
                nl++;
                fprintf(stderr, "[D3D11] VTXLOG flip %u n %u bbox x %.1f..%.1f y %.1f..%.1f rhw %g..%g z %g..%g v0 (%.1f,%.1f,%g,%g) diff %08X uv %.1f,%.1f\n", (unsigned)g.flips, n, x0, x1, y0, y1, w0, w1, z0, z1,
                        b->vertices[0].x, b->vertices[0].y, b->vertices[0].z, b->vertices[0].rhw, (unsigned)b->vertices[0].diffuse, b->vertices[0].u, b->vertices[0].v);
                { uint32_t m2; fprintf(stderr, "[D3D11] VTXLOG   cols"); for (m2 = 0; m2 < n && m2 < 12; m2++) fprintf(stderr, " %08X@(%.0f,%.0f,%.3f)", (unsigned)b->vertices[m2].diffuse, b->vertices[m2].x, b->vertices[m2].y, b->vertices[m2].rhw); fputc(10, stderr); }
            }
        }
    }
    {   /* RECOMP_D3D11_SKIPADD=1|2: experiment, drop purely additive (ONE,ONE) draws; 2 = only when (flips/dump_every) is odd, for A/B in one run */
        static int sa = -1;
        if (sa < 0) sa = getenv("RECOMP_D3D11_SKIPADD") ? atoi(getenv("RECOMP_D3D11_SKIPADD")) : 0;
        if (sa && rs->blend_enable && rs->blend_src == 1 && rs->blend_dst == 1 &&
            (sa == 1 || (g.dump_every && ((g.flips / g.dump_every) & 1)))) {
            static int nhit; if (nhit < 5 || (++nhit % 20000) == 0) fprintf(stderr, "[D3D11] SKIPADD dropped draw (flip %u, %ux%u)\n", (unsigned)g.flips, 0u, 0u);
            nhit++; return;
        }
    }
    if (s_scale_applied != s_scale) rt_reset_all();
    tex_flush_if_changed();
    r = get_rt(s);
    if (!r) return;
    r->uses++;
    r->bare = 0;
    ensure_depth(r, rs);

    count = b->count - b->count % 3;
    if (count > (VB_BYTES / stride) / 3 * 3) count = (VB_BYTES / stride) / 3 * 3;
    if (!count) return;
    bytes = count * stride;

    /* z as the title produced it: scaled to 0..1 by the clip range's top. */
    zscale = (rs->depth_max > 1.0f) ? 1.0f / rs->depth_max : 1.0f;
    if (g.log && g.zlog < 16 && !gpu) {
        float zmin = 1e30f, zmax = -1e30f;
        for (i = 0; i < count; i++) {
            if (b->vertices[i].z < zmin) zmin = b->vertices[i].z;
            if (b->vertices[i].z > zmax) zmax = b->vertices[i].z;
        }
        logf_("batch %u verts: z %.3f..%.3f clip %.3f..%.3f ztest %u func 0x%X zwrite %u zeta 0x%08X blend %u (0x%X,0x%X) tex %s\n",
              count, zmin, zmax, rs->depth_min, rs->depth_max, rs->depth_test_enable,
              rs->depth_func, rs->depth_write, rs->zeta_va, rs->blend_enable, rs->blend_src,
              rs->blend_dst, b->texture ? "yes" : "no");
        g.zlog++;
    }

    if (!gpu) {
    if (g.vb_off + bytes > VB_BYTES) g.vb_off = 0, i = D3D11_MAP_WRITE_DISCARD;
    else i = g.vb_off ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD;
    if (FAILED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)g.vb, 0, (D3D11_MAP)i, 0, &m))) return;
    memcpy((uint8_t *)m.pData + g.vb_off, b->vertices, bytes);
    ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)g.vb, 0);
    }

    if (b->texture) {
        RenderTarget *src = NULL;
        srv = rt_as_texture(b->texture, &src);
        if (src == r) srv = NULL;
        if (!srv && !src) srv = zeta_as_texture(b->texture);
        if (!srv && !src) {
            TexEntry *e = get_texture(b->texture);
            if (e) srv = e->srv;
        }
        if (srv) {
            smp = get_sampler(b->texture);
            isz_w = 1.0f / (float)b->texture->width;
            isz_h = 1.0f / (float)b->texture->height;
        }
    }

    if (g.rc_ok) x = nv2a_pbx_current();
    if (x && (x->ext || x->gpu) && x->rc) {
        static const Nv2aTexture dummy = { 0, 1, 1, 0, 0, 1, 1, 1, 0 };
        const Nv2aCombiner *rc = x->rc;
        uint32_t st, k;
        memset(&rcc, 0, sizeof rcc);
        rcc.hdr[0] = rc->control; rcc.hdr[1] = rc->stage_program;
        rcc.hdr[2] = rc->final0;  rcc.hdr[3] = rc->final1;
        rcc.hdr2[0] = rc->final_c0; rcc.hdr2[1] = rc->final_c1;
        if (clipplane_enabled()) {
            rcc.hdr2[2] = x->clip_plane_mode; rcc.hdr2[3] = 1;
            {   static uint32_t lm = 0xFFFFFFFFu; static int nlog;
                uint32_t cs2;
                for (cs2 = 0; cs2 < 4; cs2++)
                    if (((rc->stage_program >> (cs2 * 5)) & 0x1F) == 5 && (x->clip_plane_mode != lm) && nlog < 8) {
                        lm = x->clip_plane_mode; nlog++;
                        fprintf(stderr, "[D3D11] CLIPPLANE stage %u mode %08X prog %05X (flip %u)\n", cs2, lm, rc->stage_program, (unsigned)g.flips);
                    }
            }
        }
        for (k = 0; k < 4; k++) rcc.fogc[k] = x->fog_color[k];
        for (st = 0; st < 8; st++) {
            rcc.stg[2 * st][0] = rc->color_icw[st]; rcc.stg[2 * st][1] = rc->alpha_icw[st];
            rcc.stg[2 * st][2] = rc->color_ocw[st]; rcc.stg[2 * st][3] = rc->alpha_ocw[st];
            rcc.stg[2 * st + 1][0] = rc->factor0[st]; rcc.stg[2 * st + 1][1] = rc->factor1[st];
        }
        for (st = 0; st < 4; st++) {
            ID3D11ShaderResourceView *sv = NULL;
            if (x->tex_valid[st] && !x->tex_cube[st] && ((rc->stage_program >> (st * 5)) & 0x1F) != 0) {
                RenderTarget *src = NULL;
                sv = rt_as_texture(&x->tex[st], &src);
                if (src == r) sv = NULL;
                if (!sv && !src) sv = zeta_as_texture(&x->tex[st]);
                if (!sv && !src) {
                    TexEntry *e = get_texture(&x->tex[st]);
                    if (e) sv = e->srv;
                }
            }
            if (sv) {
                rc_smp[st] = get_sampler(&x->tex[st]);
                rcc.uvs[st][2] = rc_smp[st] ? 1.0f : 0.0f;
                if (x->tex_sized[st]) { rcc.uvs[st][0] = rcc.uvs[st][1] = 1.0f; }
                else {
                    rcc.uvs[st][0] = 1.0f / (float)x->tex[st].width;
                    rcc.uvs[st][1] = 1.0f / (float)x->tex[st].height;
                }
            }
            if (!sv || !rc_smp[st]) {
                sv = g.white;
                rc_smp[st] = get_sampler(&dummy);
                rcc.uvs[st][0] = rcc.uvs[st][1] = 1.0f; rcc.uvs[st][2] = 0.0f;
            }
            rc_srv[st] = sv;
        }
    } else {
        x = NULL;
    }

    memset(&dc, 0, sizeof dc);
    dc.textured = (srv && smp) ? 1 : 0;
    dc.inv_w = isz_w; dc.inv_h = isz_h;
    dc.surf_w = (float)r->w; dc.surf_h = (float)r->h; dc.zscale = zscale;
    dc.aref = (float)(rs->alpha_ref & 0xFF);
    dc.atest = rs->alpha_test_enable ? 1 : 0;
    dc.afunc = rs->alpha_func & 7u;
    if (!cb_same(&s_cb_last, g.cb, &dc, sizeof dc) &&
        SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)g.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, &dc, sizeof dc);
        ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)g.cb, 0);
        cb_note(&s_cb_last, g.cb, &dc, sizeof dc);
    }

    {   /* blend constant: 0xAARRGGBB; the constant-alpha factors broadcast alpha */
        uint32_t c = rs->blend_color;
        int ca = (rs->blend_src == 0x8003 || rs->blend_src == 0x8004 ||
                  rs->blend_dst == 0x8003 || rs->blend_dst == 0x8004) &&
                 !(rs->blend_src == 0x8001 || rs->blend_src == 0x8002 ||
                   rs->blend_dst == 0x8001 || rs->blend_dst == 0x8002);
        float a = ((c >> 24) & 0xFF) / 255.0f;
        bf[0] = ca ? a : ((c >> 16) & 0xFF) / 255.0f;
        bf[1] = ca ? a : ((c >> 8) & 0xFF) / 255.0f;
        bf[2] = ca ? a : (c & 0xFF) / 255.0f;
        bf[3] = a;
    }

    rtv = r->ms ? r->mrtv : r->rtv;
    r->dirty = 1;
    (void)nosrv;
    {   /* RECOMP_D3D11_NOZRT=<va>[,<va>...] (diagnostic): draw to these render targets with no depth buffer */
        static char *nz = (char *)-1;
        int usez = (rs->zeta_va && r->dsv) ? 1 : 0;
        if (nz == (char *)-1) nz = getenv("RECOMP_D3D11_NOZRT");
        if (nz && usez) {
            char hx[12]; snprintf(hx, sizeof hx, "%08X", s->color_va);
            if (strstr(nz, hx)) usez = 0;
        }
        st_om_targets(rtv, usez ? r->dsv : NULL);                 /* unbinds the textures first when it changes */
        st_om_blend(get_blend(rs), bf);
        st_om_depth(get_depth(rs, usez), rs->stencil_ref & 0xFF);
    }
    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width = (float)(r->w * (uint32_t)s_scale); vp.Height = (float)(r->h * (uint32_t)s_scale);
    vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    st_rs(get_raster(rs, gpu), &vp);
    if (x && x->gpu) {                    /* the vertex program runs on the GPU */
        if (cb_same(&s_cbrc_last, g.cb_rc, &rcc, sizeof rcc))
            gvs_draw(x->gpu, &rcc, rc_srv, rc_smp);
        else if (SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)g.cb_rc, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            memcpy(m.pData, &rcc, sizeof rcc);
            ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)g.cb_rc, 0);
            cb_note(&s_cbrc_last, g.cb_rc, &rcc, sizeof rcc);
            gvs_draw(x->gpu, &rcc, rc_srv, rc_smp);
        }
        return;
    }
    if (x) {
        D3D11_MAPPED_SUBRESOURCE xm;
        ID3D11Buffer *vbs[2];
        UINT strs[2], offs[2];
        uint32_t xb = count * (uint32_t)sizeof(Nv2aVertexExt), xmode;
        if (g.xvb_off + xb > XVB_BYTES) g.xvb_off = 0, xmode = D3D11_MAP_WRITE_DISCARD;
        else xmode = g.xvb_off ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)g.xvb, 0, (D3D11_MAP)xmode, 0, &xm))) {
            memcpy((uint8_t *)xm.pData + g.xvb_off, x->ext, xb);
            ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)g.xvb, 0);
            if (cb_same(&s_cbrc_last, g.cb_rc, &rcc, sizeof rcc) ||
                (SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)g.cb_rc, 0,
                                                  D3D11_MAP_WRITE_DISCARD, 0, &m)) &&
                 (memcpy(m.pData, &rcc, sizeof rcc), ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)g.cb_rc, 0),
                  cb_note(&s_cbrc_last, g.cb_rc, &rcc, sizeof rcc), 1))) {
                ID3D11Buffer *pcb[2];
                vbs[0] = g.vb; vbs[1] = g.xvb;
                strs[0] = stride; strs[1] = (UINT)sizeof(Nv2aVertexExt);
                offs[0] = g.vb_off; offs[1] = g.xvb_off;
                pcb[0] = g.cb; pcb[1] = g.cb_rc;
                st_ia(g.layout_rc, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ID3D11DeviceContext_IASetVertexBuffers(g.ctx, 0, 2, vbs, strs, offs);
                st_vs(g.vs_rc, g.cb);
                {   int created = 0;
                    ID3D11PixelShader *ps = rc_get_ps_x(&rcc, &created);
                    if (created) k_note_ps(&rcc, x->gpu);    /* shader keys: this PC's list and the log */
                    st_ps(ps, pcb, 2);
                }
                st_ps_tex(rc_srv, rc_smp, 4);
                ID3D11DeviceContext_Draw(g.ctx, count, 0);
                g.xvb_off += xb;
                g.vb_off += bytes;
                g.draws++;
                g.rc_draws++;
                g.tris += count / 3;
                return;
            }
        }
        /* a buffer would not map: fall through to the stage-0 draw */
    }
    st_ia(g.layout, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(g.ctx, 0, 1, &g.vb, &str, &off);
    st_vs(g.vs, g.cb);
    st_ps(g.ps, &g.cb, 1);
    if (dc.textured)
        st_ps_tex(&srv, &smp, 1);
    ID3D11DeviceContext_Draw(g.ctx, count, g.vb_off / stride);
    g.vb_off += bytes;
    g.draws++;
    g.tris += count / 3;
}

static void pump_messages(void)
{
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

static void dump_tex(ID3D11Texture2D *srct, const char *name, int alpha_only)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *st = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    char path[600];
    FILE *f;
    uint32_t x, y;
    uint64_t sum[3] = {0, 0, 0}, nonblack = 0;
    uint8_t *row;

    ID3D11Texture2D_GetDesc(srct, &td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(g.dev, &td, NULL, &st))) return;
    ID3D11DeviceContext_CopyResource(g.ctx, (ID3D11Resource *)st, (ID3D11Resource *)srct);
    if (FAILED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        ID3D11Texture2D_Release(st);
        return;
    }
    if (name) snprintf(path, sizeof path, "%s%s.bmp", g.dump_prefix, name);
    else snprintf(path, sizeof path, "%sd3d_%05u.bmp", g.dump_prefix, g.dump_n++);
    f = fopen(path, "wb");
    row = (uint8_t *)malloc((size_t)td.Width * 3 + 4);
    if (f && row) {
        uint32_t rowbytes = (td.Width * 3 + 3) & ~3u, imgsize = rowbytes * td.Height;
        uint8_t hdr[54] = { 'B', 'M' };
        uint32_t v;
        v = 54 + imgsize; memcpy(hdr + 2, &v, 4);
        v = 54;           memcpy(hdr + 10, &v, 4);
        v = 40;           memcpy(hdr + 14, &v, 4);
        v = td.Width;     memcpy(hdr + 18, &v, 4);
        v = td.Height;    memcpy(hdr + 22, &v, 4);
        hdr[26] = 1; hdr[28] = 24;
        memcpy(hdr + 34, &imgsize, 4);
        fwrite(hdr, 1, 54, f);
        for (y = td.Height; y-- > 0; ) {
            const uint8_t *p = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
            memset(row, 0, rowbytes);
            for (x = 0; x < td.Width; x++) {          /* source B,G,R,A -> BMP B,G,R */
                if (alpha_only) row[x * 3 + 0] = row[x * 3 + 1] = row[x * 3 + 2] = p[x * 4 + 3];
                else {
                row[x * 3 + 0] = p[x * 4 + 0];
                row[x * 3 + 1] = p[x * 4 + 1];
                row[x * 3 + 2] = p[x * 4 + 2];
                }
                sum[0] += p[x * 4 + 2]; sum[1] += p[x * 4 + 1]; sum[2] += p[x * 4 + 0];
                if (p[x * 4] | p[x * 4 + 1] | p[x * 4 + 2]) nonblack++;
            }
            fwrite(row, 1, rowbytes, f);
        }
        {
            uint64_t n = (uint64_t)td.Width * td.Height;
            logf_("dump %s flip %u mean RGB %.1f,%.1f,%.1f nonblack %.1f%%\n", path, (unsigned)g.flips,
                  (double)sum[0] / n, (double)sum[1] / n, (double)sum[2] / n,
                  100.0 * (double)nonblack / n);
        }
    }
    if (f) fclose(f);
    free(row);
    ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)st, 0);
    ID3D11Texture2D_Release(st);
}

/* ---- title-bar GPU %: process GPU utilisation from the Windows "GPU Engine"
 * performance counters (the same data Task Manager shows), read through pdh.dll
 * loaded at run time so there is no link dependency. A background thread, started
 * lazily by the first be_flip, samples once a second; be_flip only reads the result,
 * so nothing here can stall the executor. s_gpu_pct: -1 not yet known, -2 n/a. ---- */
#ifndef PDH_MORE_DATA
#define PDH_MORE_DATA ((PDH_STATUS)0x800007D2L)
#endif
#ifndef PDH_CSTATUS_VALID_DATA
#define PDH_CSTATUS_VALID_DATA 0x00000000L
#endif
static volatile LONG s_gpu_pct = -1;
static volatile LONG s_gpu_started;

typedef PDH_STATUS (WINAPI *pfn_open)(LPCWSTR, DWORD_PTR, PDH_HQUERY *);
typedef PDH_STATUS (WINAPI *pfn_addeng)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER *);
typedef PDH_STATUS (WINAPI *pfn_collect)(PDH_HQUERY);
typedef PDH_STATUS (WINAPI *pfn_fmtarr)(PDH_HCOUNTER, DWORD, LPDWORD, LPDWORD, PDH_FMT_COUNTERVALUE_ITEM_W *);
typedef PDH_STATUS (WINAPI *pfn_close)(PDH_HQUERY);

static DWORD WINAPI gpu_pct_thread(LPVOID unused)
{
    HMODULE m;
    pfn_open p_open; pfn_addeng p_add; pfn_collect p_col; pfn_fmtarr p_fmt; pfn_close p_close;
    PDH_HQUERY q = NULL;
    PDH_HCOUNTER h = NULL;
    wchar_t path[96];
    PDH_FMT_COUNTERVALUE_ITEM_W *buf = NULL;
    DWORD bufsz = 0;
    int fails = 0;
    (void)unused;

    m = LoadLibraryA("pdh.dll");
    if (!m) goto na;
    p_open  = (pfn_open)GetProcAddress(m, "PdhOpenQueryW");
    p_add   = (pfn_addeng)GetProcAddress(m, "PdhAddEnglishCounterW");
    p_col   = (pfn_collect)GetProcAddress(m, "PdhCollectQueryData");
    p_fmt   = (pfn_fmtarr)GetProcAddress(m, "PdhGetFormattedCounterArrayW");
    p_close = (pfn_close)GetProcAddress(m, "PdhCloseQuery");
    if (!p_open || !p_add || !p_col || !p_fmt || !p_close) goto na;
    if (p_open(NULL, 0, &q) != ERROR_SUCCESS) goto na;
    /* Every engine instance of this process; the trailing '_' stops pid 123
     * matching pid 1234. */
    _snwprintf(path, 96, L"\\GPU Engine(pid_%lu_*)\\Utilization Percentage",
               (unsigned long)GetCurrentProcessId());
    path[95] = 0;
    if (p_add(q, path, 0, &h) != ERROR_SUCCESS) goto na;
    p_col(q);                                   /* rate counters need two samples */
    for (;;) {
        DWORD sz = 0, cnt = 0, i;
        double sum[16]; wchar_t typ[16][24]; int ntyp = 0, k;
        double best = 0.0;
        PDH_STATUS st;

        Sleep(1000);
        if (p_col(q) != ERROR_SUCCESS) { if (++fails > 10) goto na; continue; }
        st = p_fmt(h, PDH_FMT_DOUBLE, &sz, &cnt, NULL);
        if (st == PDH_MORE_DATA && sz) {
            if (sz > bufsz) {
                free(buf);
                buf = (PDH_FMT_COUNTERVALUE_ITEM_W *)malloc(sz);
                bufsz = buf ? sz : 0;
            }
            if (!buf) continue;
            st = p_fmt(h, PDH_FMT_DOUBLE, &sz, &cnt, buf);
        } else if (st == ERROR_SUCCESS) {
            cnt = 0;                                /* no instances (yet): 0 % */
        } else {
            if (++fails > 10) goto na;
            continue;
        }
        if (st != ERROR_SUCCESS && cnt) { if (++fails > 10) goto na; continue; }
        fails = 0;
        for (i = 0; i < cnt; i++) {
            const wchar_t *nm = buf[i].szName, *e;
            wchar_t key[24];
            int j, found = -1;
            if (buf[i].FmtValue.CStatus != ERROR_SUCCESS &&
                buf[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
            e = wcsstr(nm, L"engtype_");
            if (!e) continue;
            _snwprintf(key, 24, L"%ls", e + 8);
            key[23] = 0;
            for (j = 0; j < ntyp; j++)
                if (wcscmp(typ[j], key) == 0) { found = j; break; }
            if (found < 0 && ntyp < 16) {
                found = ntyp++;
                wcscpy(typ[found], key);
                sum[found] = 0.0;
            }
            if (found >= 0) sum[found] += buf[i].FmtValue.doubleValue;
        }
        /* Like Task Manager: the busiest engine type (3D, Copy, Compute...). */
        for (k = 0; k < ntyp; k++) if (sum[k] > best) best = sum[k];
        if (best > 100.0) best = 100.0;
        InterlockedExchange(&s_gpu_pct, (LONG)(best + 0.5));
    }
na:
    if (q && p_close) p_close(q);
    InterlockedExchange(&s_gpu_pct, -2);
    return 0;
}

static void dump_back(void)
{
    dump_tex(g.back, NULL, 0);
}

/* RECOMP_D3D11_RTDUMP=1: with the window dump, also write every render target used this frame
 * (rt<flip>_<va>_<w>x<h>.bmp, and _a.bmp with alpha as grey) so offscreen passes can be viewed. */
static void dump_rts(void)
{
    int i;
    char nm[96];
    for (i = 0; i < g.nrt; i++) {
        if (!g.rt[i].uses) continue;
        snprintf(nm, sizeof nm, "rt%u_%08X_%ux%u", g.flips, g.rt[i].va, g.rt[i].w, g.rt[i].h);
        dump_tex(g.rt[i].tex, nm, 0);
        strcat(nm, "_a");
        dump_tex(g.rt[i].tex, nm, 1);
    }
}

/* RECOMP_FLIPTIME helper: CPU time (ms) of every thread of this process, by thread id. */
#define TS_MAX 128
typedef struct { DWORD tid; uint64_t cpu100ns; } ThreadCpu;
static int thread_cpu_snapshot(ThreadCpu *out)
{
    int n = 0;
    HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te;
    DWORD pid = GetCurrentProcessId();

    if (sn == INVALID_HANDLE_VALUE) return 0;
    te.dwSize = sizeof te;
    if (Thread32First(sn, &te)) do {
        if (te.th32OwnerProcessID == pid && n < TS_MAX) {
            HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
            FILETIME cr, ex, kr, us;
            if (h) {
                if (GetThreadTimes(h, &cr, &ex, &kr, &us)) {
                    out[n].tid = te.th32ThreadID;
                    out[n].cpu100ns = (((uint64_t)kr.dwHighDateTime << 32) | kr.dwLowDateTime)
                                    + (((uint64_t)us.dwHighDateTime << 32) | us.dwLowDateTime);
                    n++;
                }
                CloseHandle(h);
            }
        }
    } while (Thread32Next(sn, &te));
    CloseHandle(sn);
    return n;
}

/* RECOMP_FLIPTIME helper: a poor man's sampling profiler. A thread suspends every
 * other thread of the process every few ms, reads RIP and stores (tid, rip); the
 * flip thread resolves the samples of a long interval to function names (DbgHelp,
 * loaded at run time) and prints the top ones per busy thread. */
#define SMP_MAX 60000
typedef struct { DWORD tid; uint64_t rip, caller[2]; } Sample;
/* Two frames up from a suspended thread's context (x64 unwind data; leaf functions have none). */
static void sampler_unwind(CONTEXT *cx, uint64_t out[2])
{
    int i;
    out[0] = out[1] = 0;
    __try {
        for (i = 0; i < 2; i++) {
            DWORD64 img = 0, est = 0;
            PVOID hd = NULL;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(cx->Rip, &img, NULL);
            if (rf) RtlVirtualUnwind(UNW_FLAG_NHANDLER, img, cx->Rip, rf, cx, &hd, &est, NULL);
            else { cx->Rip = *(DWORD64 *)(uintptr_t)cx->Rsp; cx->Rsp += 8; }
            if (!cx->Rip) return;
            out[i] = cx->Rip;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { }
}
static Sample s_smp[SMP_MAX];
static volatile LONG s_smp_n;
static volatile LONG s_smp_run;
typedef BOOL (WINAPI *PFN_SymInit)(HANDLE, PCSTR, BOOL);
typedef DWORD (WINAPI *PFN_SymSetOpt)(DWORD);
typedef BOOL (WINAPI *PFN_SymFromAddr)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFO);
static PFN_SymFromAddr s_SymFromAddr;

static DWORD WINAPI sampler_main(LPVOID arg)
{
    DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    (void)arg;
    for (;;) {
        HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te;
        if (sn != INVALID_HANDLE_VALUE) {
            te.dwSize = sizeof te;
            if (Thread32First(sn, &te)) do {
                if (te.th32OwnerProcessID == pid && te.th32ThreadID != me) {
                    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION,
                                          FALSE, te.th32ThreadID);
                    if (h) {
                        if (SuspendThread(h) != (DWORD)-1) {
                            CONTEXT cx;
                            memset(&cx, 0, sizeof cx);
                            cx.ContextFlags = CONTEXT_FULL;
                            if (GetThreadContext(h, &cx)) {
                                LONG k = s_smp_n;
                                if (k < SMP_MAX) {
                                    s_smp[k].tid = te.th32ThreadID;
                                    s_smp[k].rip = cx.Rip;
                                    sampler_unwind(&cx, s_smp[k].caller);
                                    s_smp_n = k + 1;
                                }
                            }
                            ResumeThread(h);
                        }
                        CloseHandle(h);
                    }
                }
            } while (Thread32Next(sn, &te));
            CloseHandle(sn);
        }
        Sleep(10);
    }
    return 0;
}

static void sampler_start(void)
{
    HMODULE dh = LoadLibraryA("dbghelp.dll");
    PFN_SymInit si; PFN_SymSetOpt so;
    if (s_smp_run) return;
    s_smp_run = 1;
    if (dh) {
        si = (PFN_SymInit)GetProcAddress(dh, "SymInitialize");
        so = (PFN_SymSetOpt)GetProcAddress(dh, "SymSetOptions");
        s_SymFromAddr = (PFN_SymFromAddr)GetProcAddress(dh, "SymFromAddr");
        if (so) so(0x2 /*SYMOPT_UNDNAME*/ | 0x10 /*SYMOPT_LOAD_LINES off*/ | 0x4 /*DEFERRED_LOADS*/);
        if (si) si(GetCurrentProcess(), NULL, TRUE);
    }
    CreateThread(NULL, 0, sampler_main, NULL, 0, NULL);
}

/* RECOMP_PROF_DUMP=<file> (profiling builds): the sampler runs from the first frame; creating
 * <file>.reset empties it, creating <file>.go writes every thread's sample counts per function
 * (or per module where there is no symbol), busiest first, to <file>. */
static void smp_name(uint64_t addr, char *name, size_t cap)
{
    union { SYMBOL_INFO si; char pad[sizeof(SYMBOL_INFO) + 128]; } u;
    DWORD64 disp = 0;
    HMODULE m = NULL;
    char mod[MAX_PATH] = "";
    snprintf(name, cap, "?");
    if (!addr) { snprintf(name, cap, "-"); return; }
    memset(&u, 0, sizeof u);
    u.si.SizeOfStruct = sizeof(SYMBOL_INFO);
    u.si.MaxNameLen = 127;
    if (s_SymFromAddr && s_SymFromAddr(GetCurrentProcess(), addr, &disp, &u.si) && u.si.NameLen && disp < (1u << 20)) {
        snprintf(name, cap, "%s", u.si.Name);
        return;
    }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(uintptr_t)addr, &m) && GetModuleFileNameA(m, mod, sizeof mod)) {
        const char *b = strrchr(mod, '\\');
        snprintf(name, cap, "[%s]", b ? b + 1 : mod);
    }
}
/* Leaf <- caller <- caller's caller, per thread, for the busiest threads. */
static void sampler_dump_chains(FILE *f, const DWORD *tids, int ntid)
{
    typedef struct { DWORD tid; int n; char s[200]; } Chain;
    static Chain ch[8192];
    int nc = 0, i, j, t;
    LONG n = s_smp_n, k;
    for (k = 0; k < n; k++) {
        char a[64], b[64], c[64], s[200];
        for (t = 0; t < ntid && tids[t] != s_smp[k].tid; t++) ;
        if (t == ntid) continue;
        smp_name(s_smp[k].rip, a, sizeof a);
        if (strstr(a, "Wait") || strstr(a, "DelayExecution")) continue;
        smp_name(s_smp[k].caller[0], b, sizeof b);
        smp_name(s_smp[k].caller[1], c, sizeof c);
        snprintf(s, sizeof s, "%s <- %s <- %s", a, b, c);
        for (i = 0; i < nc && !(ch[i].tid == s_smp[k].tid && !strcmp(ch[i].s, s)); i++) ;
        if (i == nc) { if (nc == 8192) continue; ch[nc].tid = s_smp[k].tid; ch[nc].n = 0; snprintf(ch[nc].s, sizeof ch[nc].s, "%s", s); nc++; }
        ch[i].n++;
    }
    for (i = 0; i < nc; i++) for (j = i + 1; j < nc; j++) if (ch[j].n > ch[i].n) { Chain x = ch[i]; ch[i] = ch[j]; ch[j] = x; }
    for (t = 0; t < ntid; t++) {
        int shown = 0;
        fprintf(f, "\n== chains, thread %lu\n", (unsigned long)tids[t]);
        for (i = 0; i < nc && shown < 30; i++)
            if (ch[i].tid == tids[t]) { fprintf(f, "%6d  %s\n", ch[i].n, ch[i].s); shown++; }
    }
}
static void sampler_dump(const char *path)
{
    typedef struct { DWORD tid; uint64_t fn; int n; char name[120]; } Agg;
    static Agg agg[8192];
    struct { DWORD tid; int n; } th[64];
    int na = 0, nth = 0, i, j, t;
    LONG n = s_smp_n, k;
    FILE *f;
    for (k = 0; k < n; k++) {
        union { SYMBOL_INFO si; char pad[sizeof(SYMBOL_INFO) + 128]; } u;
        DWORD64 disp = 0, fn = s_smp[k].rip;
        char name[120] = "?";
        memset(&u, 0, sizeof u);
        u.si.SizeOfStruct = sizeof(SYMBOL_INFO);
        u.si.MaxNameLen = 127;
        if (s_SymFromAddr && s_SymFromAddr(GetCurrentProcess(), s_smp[k].rip, &disp, &u.si) && u.si.NameLen && disp < (1u << 20)) {
            fn = u.si.Address;
            snprintf(name, sizeof name, "%s", u.si.Name);
        } else {
            HMODULE m = NULL;
            char mod[MAX_PATH] = "";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCSTR)(uintptr_t)s_smp[k].rip, &m) && GetModuleFileNameA(m, mod, sizeof mod)) {
                const char *b = strrchr(mod, '\\');
                snprintf(name, sizeof name, "[%s]", b ? b + 1 : mod);
                fn = (uint64_t)(uintptr_t)m;
            }
        }
        for (t = 0; t < nth && th[t].tid != s_smp[k].tid; t++) ;
        if (t == nth && nth < 64) { th[nth].tid = s_smp[k].tid; th[nth].n = 0; nth++; }
        if (t < nth) th[t].n++;
        for (i = 0; i < na && !(agg[i].tid == s_smp[k].tid && agg[i].fn == fn); i++) ;
        if (i == na) {
            if (na == 8192) continue;
            agg[na].tid = s_smp[k].tid; agg[na].fn = fn; agg[na].n = 0;
            snprintf(agg[na].name, sizeof agg[na].name, "%s", name);
            na++;
        }
        agg[i].n++;
    }
    /* rank threads by samples outside wait functions (every thread gets one sample per pass) */
    for (t = 0; t < nth; t++) {
        int busy = 0;
        for (i = 0; i < na; i++)
            if (agg[i].tid == th[t].tid && !strstr(agg[i].name, "Wait") && !strstr(agg[i].name, "DelayExecution")
                && !strstr(agg[i].name, "RemoveIoCompletion") && !strstr(agg[i].name, "SignalAndWait"))
                busy += agg[i].n;
        th[t].n = busy;
    }
    for (i = 0; i < nth; i++) for (j = i + 1; j < nth; j++) if (th[j].n > th[i].n) { int tn = th[i].n; DWORD td = th[i].tid; th[i] = th[j]; th[j].n = tn; th[j].tid = td; }
    for (i = 0; i < na; i++) for (j = i + 1; j < na; j++) if (agg[j].n > agg[i].n) { Agg x = agg[i]; agg[i] = agg[j]; agg[j] = x; }
    f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "samples %ld, threads %d\n", (long)n, nth);
    for (t = 0; t < nth && t < 8; t++) {
        int shown = 0;
        fprintf(f, "\n== thread %lu: %d samples\n", (unsigned long)th[t].tid, th[t].n);
        for (i = 0; i < na && shown < 40; i++)
            if (agg[i].tid == th[t].tid) { fprintf(f, "%6.2f%%  %6d  %s\n", 100.0 * agg[i].n / th[t].n, agg[i].n, agg[i].name); shown++; }
    }
    {   DWORD tids[6]; int nt = nth < 6 ? nth : 6;
        for (t = 0; t < nt; t++) tids[t] = th[t].tid;
        sampler_dump_chains(f, tids, nt);
    }
    fclose(f);
}
static void sampler_dump_poll(void)
{
    static int on = -1;
    static const char *path;
    static DWORD chk;
    char p[MAX_PATH + 16];
    DWORD now;
    if (on < 0) { path = getenv("RECOMP_PROF_DUMP"); on = path && *path; }
    if (!on) return;
    if (!s_smp_run) sampler_start();
    now = GetTickCount();
    if (now - chk < 250) return;
    chk = now;
    snprintf(p, sizeof p, "%s.reset", path);
    if (DeleteFileA(p)) s_smp_n = 0;
    snprintf(p, sizeof p, "%s.go", path);
    if (DeleteFileA(p)) sampler_dump(path);
}

/* Print the top functions of every thread that has samples in [from, to). */
static void sampler_report(LONG from, LONG to, const ThreadCpu *busy, int nbusy)
{
    int a;
    for (a = 0; a < nbusy; a++) {
        struct { uint64_t fn; int n; char name[96]; } top[6];
        int nt = 0;
        LONG i;
        for (i = from; i < to; i++) {
            union { SYMBOL_INFO si; char pad[sizeof(SYMBOL_INFO) + 128]; } u;
            DWORD64 disp = 0, fn = s_smp[i].rip;
            int t;
            if (s_smp[i].tid != busy[a].tid) continue;
            memset(&u, 0, sizeof u);
            u.si.SizeOfStruct = sizeof(SYMBOL_INFO);
            u.si.MaxNameLen = 127;
            if (s_SymFromAddr && s_SymFromAddr(GetCurrentProcess(), s_smp[i].rip, &disp, &u.si))
                fn = u.si.Address;
            for (t = 0; t < nt; t++) if (top[t].fn == fn) break;
            if (t == nt) {
                if (nt == 6) continue;
                top[nt].fn = fn; top[nt].n = 0;
                snprintf(top[nt].name, sizeof top[nt].name, "%s",
                         (s_SymFromAddr && u.si.NameLen) ? u.si.Name : "?");
                nt++;
            }
            top[t].n++;
        }
        {
            int t, tot = 0;
            for (i = from; i < to; i++) if (s_smp[i].tid == busy[a].tid) tot++;
            logf_("FLIPT   thread %lu samples %d:", (unsigned long)busy[a].tid, tot);
            for (t = 0; t < nt; t++) logf_("  [%d] %s @%llX", top[t].n, top[t].name, (unsigned long long)top[t].fn);
            logf_("\n");
        }
    }
}

/* RECOMP_ASPECT_4_3=1 (or a widescreen mode): keep the picture's shape (4:3, or the chosen
 * widescreen one) whatever the window size. The swap chain
 * follows the window's client size (ResizeBuffers when it changes, polled every flip and on
 * WM_SIZE), and the game image is drawn, filtered, into the largest centred 4:3 rectangle, with
 * black bars elsewhere. Off: the 640x480 back buffer is copied and DXGI stretches it to the
 * window (old behaviour). The FB dumps (frame_d3d_*) still write the game image itself. */
static int aspect_on(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("RECOMP_ASPECT_4_3"); on = e && e[0] == '1'; }
    return on || nhl_ws_mode();
}

/* RECOMP_F11_FULLSCREEN=1: F11 toggles borderless fullscreen on the window's monitor (a WS_POPUP
 * window covering it; no DXGI exclusive mode) and back to the saved style and placement. F11 is
 * not passed to the game's keyboard mapping. */
static int f11_on(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("RECOMP_F11_FULLSCREEN"); on = e && e[0] == '1'; }
    return on;
}

static int s_fs;
static LONG s_fs_style;
static WINDOWPLACEMENT s_fs_wp;

static void toggle_fullscreen(HWND h)
{
    if (!s_fs) {
        MONITORINFO mi;
        memset(&mi, 0, sizeof mi);
        mi.cbSize = sizeof mi;
        memset(&s_fs_wp, 0, sizeof s_fs_wp);
        s_fs_wp.length = sizeof s_fs_wp;
        if (!GetWindowPlacement(h, &s_fs_wp) ||
            !GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi))
            return;
        s_fs_style = GetWindowLongA(h, GWL_STYLE);
        s_fs = 1;
        SetWindowLongA(h, GWL_STYLE, (s_fs_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        logf_("F11: borderless fullscreen %ldx%ld (%lu ms after start)\n", (long)(mi.rcMonitor.right - mi.rcMonitor.left),
              (long)(mi.rcMonitor.bottom - mi.rcMonitor.top), since_start_ms());
    } else {
        s_fs = 0;
        SetWindowLongA(h, GWL_STYLE, s_fs_style);
        SetWindowPlacement(h, &s_fs_wp);
        SetWindowPos(h, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        logf_("F11: windowed\n");
    }
}

/* The player build starts fullscreen and remembers the last mode in
 * <install folder>\data\settings.ini ("fullscreen=1" or "fullscreen=0"). */
#ifdef NHL_RELEASE
static int settings_path(char *out, size_t n)
{
    return nhl_data_path(out, n, "settings.ini");
}

static int want_fullscreen_at_start(void)
{
    char path[MAX_PATH];
    {   /* RecompLauncher in Big Picture mode: always fullscreen, whatever the saved setting is (not saved); "desktop" or no launcher: the saved setting */
        const char *m = getenv("RECOMPLAUNCHER_MODE");
        if (m && _stricmp(m, "bigpicture") == 0) return 1;
    }
    if (!settings_path(path, sizeof path)) return 1;
    return GetPrivateProfileIntA("display", "fullscreen", 1, path) != 0;
}

static void save_fullscreen_setting(int fs)
{
    char path[MAX_PATH];
    if (settings_path(path, sizeof path))
        WritePrivateProfileStringA("display", "fullscreen", fs ? "1" : "0", path);
}
#else
static int want_fullscreen_at_start(void) { return 0; }
static void save_fullscreen_setting(int fs) { (void)fs; }
#endif

/* F11 or Alt+Enter: switch, and remember the choice. */
static void user_toggle_fullscreen(HWND h)
{
    static DWORD last;
    DWORD now = GetTickCount();
    if (now - last < 400) return;          /* a switch still settling: ignore the extra press */
    last = now;
    toggle_fullscreen(h);
    save_fullscreen_setting(s_fs);
    aspect_auto_refresh();
    if (s_q_active && s_q_hwnd) {          /* an open overlay is shown again over the new window */
        if (!s_ov_swap) {
            ShowWindow(s_q_hwnd, SW_SHOWNOACTIVATE);
            SetWindowPos(s_q_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        s_q_cw = 0;
        quit_draw();
    }
}

/* RECOMP_ASPECT_4_3, windowed: the window itself keeps a 4:3 client area, so there are no
 * bars; they appear only in F11 fullscreen, where the monitor's shape is fixed. */
static int aspect_window(void)
{
    return aspect_on() && !s_fs && !s_stretch;
}

/* Width and height the frame (borders, title bar) adds to the client area. */
static void aspect_frame(HWND h, int *fw, int *fh, RECT *ins)
{
    RECT r = { 0, 0, 0, 0 };
    AdjustWindowRectEx(&r, (DWORD)GetWindowLongA(h, GWL_STYLE), FALSE,
                       (DWORD)GetWindowLongA(h, GWL_EXSTYLE));
    *fw = r.right - r.left;
    *fh = r.bottom - r.top;
    if (ins) *ins = r;
}

#define ASP_MIN_W 320   /* smallest client: 320x240 */

static int asp_h_of(int cw) { int n, d; nhl_ws_ratio(&n, &d); return (cw * d + n / 2) / n; }
static int asp_w_of(int ch) { int n, d; nhl_ws_ratio(&n, &d); return (ch * n + d / 2) / d; }
/* Is a cw x ch client at least as wide as the picture's shape? */
static int asp_wider(int cw, int ch) { int n, d; nhl_ws_ratio(&n, &d); return cw * d >= ch * n; }

/* Keep a client of the picture's shape no bigger than Windows lets a window be (SM_C?MAXTRACK), so the clamp
 * Windows applies afterwards never cuts one side off. */
static void asp_cap(int fw, int fh, int *cw, int *ch)
{
    int mw = GetSystemMetrics(SM_CXMAXTRACK) - fw, mh = GetSystemMetrics(SM_CYMAXTRACK) - fh;
    if (*cw > mw) { *cw = mw; *ch = asp_h_of(*cw); }
    if (*ch > mh) { *ch = mh; *cw = asp_w_of(*ch); }
}

/* WM_SIZING: fix the dragged rectangle so its client area is 4:3. Side edges set the height
 * from the width (growing down), top/bottom edges the width from the height (growing right),
 * corners follow whichever dimension the drag asks more of; the edges opposite the one being
 * dragged stay put. */
static void aspect_sizing(HWND h, int edge, RECT *rc)
{
    int fw, fh, cw, ch, top, left;
    aspect_frame(h, &fw, &fh, NULL);
    cw = (rc->right - rc->left) - fw;
    ch = (rc->bottom - rc->top) - fh;
    if (cw < ASP_MIN_W) cw = ASP_MIN_W;
    if (ch < asp_h_of(ASP_MIN_W)) ch = asp_h_of(ASP_MIN_W);
    switch (edge) {
    case WMSZ_LEFT: case WMSZ_RIGHT:
        ch = asp_h_of(cw); break;
    case WMSZ_TOP: case WMSZ_BOTTOM:
        cw = asp_w_of(ch); break;
    default:                                        /* corners */
        if (asp_wider(cw, ch)) ch = asp_h_of(cw); else cw = asp_w_of(ch);
        break;
    }
    asp_cap(fw, fh, &cw, &ch);                      /* within the max track size */
    top = (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT);
    left = (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT);
    if (top) rc->top = rc->bottom - (ch + fh); else rc->bottom = rc->top + ch + fh;
    if (left) rc->left = rc->right - (cw + fw); else rc->right = rc->left + cw + fw;
}

/* WM_GETMINMAXINFO: maximise to the largest 4:3 client area that fits the monitor's work
 * area under the title bar, centred (the side borders hang off-screen as usual), and keep
 * the minimum track size at a 320x240 client. */
static void aspect_minmax(HWND h, MINMAXINFO *mm)
{
    MONITORINFO mi;
    RECT ins;
    int fw, fh, ww, wh, cap, cw, ch;
    aspect_frame(h, &fw, &fh, &ins);
    mm->ptMinTrackSize.x = ASP_MIN_W + fw;
    mm->ptMinTrackSize.y = asp_h_of(ASP_MIN_W) + fh;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
    ww = mi.rcWork.right - mi.rcWork.left;
    wh = mi.rcWork.bottom - mi.rcWork.top;
    cap = -ins.top - ins.bottom;                    /* title bar (top inset minus border) */
    ch = wh - cap;
    cw = asp_w_of(ch);
    if (cw > ww) { cw = ww; ch = asp_h_of(cw); }
    if (cw < 1 || ch < 1) return;
    /* ptMaxPosition is relative to the work area's origin. */
    mm->ptMaxSize.x = cw + fw;
    mm->ptMaxSize.y = ch + fh;
    mm->ptMaxPosition.x = (ww - cw) / 2 + ins.left;
    mm->ptMaxPosition.y = -ins.bottom;
    if (mm->ptMaxTrackSize.x < mm->ptMaxSize.x) mm->ptMaxTrackSize.x = mm->ptMaxSize.x;
    if (mm->ptMaxTrackSize.y < mm->ptMaxSize.y) mm->ptMaxTrackSize.y = mm->ptMaxSize.y;
}

/* WM_WINDOWPOSCHANGING: a resize that did not come through a drag (SetWindowPos, Aero snap,
 * restore) gets the largest 4:3 client area inside the size asked for, top-left kept. */
static void aspect_poschanging(HWND h, WINDOWPOS *p)
{
    int fw, fh, cw, ch;
    if (p->flags & SWP_NOSIZE) return;
    if (IsIconic(h) || IsZoomed(h)) return;         /* minimised; maximised uses MINMAXINFO */
    if (GetWindowLongA(h, GWL_STYLE) & WS_POPUP) return;
    aspect_frame(h, &fw, &fh, NULL);
    cw = p->cx - fw;
    ch = p->cy - fh;
    if (cw <= 0 || ch <= 0) return;
    if (abs(cw - asp_w_of(ch)) <= 1) return;        /* already that shape (to rounding) */
    if (asp_wider(cw, ch)) cw = asp_w_of(ch); else ch = asp_h_of(cw);
    asp_cap(fw, fh, &cw, &ch);
    p->cx = cw + fw;
    p->cy = ch + fh;
}

/* The shape was changed in the F1 menu: a normal window keeps its height and takes the new
 * width (less height if that does not fit the screen). Fullscreen, maximised and stretched
 * windows keep their size and the picture is fitted into them. */
static void aspect_reshape(void);
/* Auto: the game window may now be on another monitor (moved, fullscreen, display settings changed). */
static void aspect_auto_refresh(void)
{
    int m;
    if (s_aspect_cfg != NHL_WS_AUTO || !g.hwnd) return;
    m = aspect_detect();
    if (m == nhl_ws_mode()) return;
    nhl_ws_set(m);
    logf_("aspect: auto -> %s\n", nhl_ws_short(nhl_ws_mode()));
    aspect_reshape();
    if (s_q_active) quit_draw();          /* the F1 row shows the new shape */
}

static void aspect_reshape(void)
{
    RECT cr;
    int fw, fh, cw, ch;
    if (g.hwnd && !s_fs && !s_stretch && !IsZoomed(g.hwnd) && !IsIconic(g.hwnd) && GetClientRect(g.hwnd, &cr)) {
        aspect_frame(g.hwnd, &fw, &fh, NULL);
        ch = cr.bottom - cr.top;
        cw = asp_w_of(ch);
        asp_cap(fw, fh, &cw, &ch);
        SetWindowPos(g.hwnd, NULL, 0, 0, cw + fw, ch + fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    aspect_on_size();
}

static ID3D11VertexShader *s_asp_vs;
static ID3D11PixelShader *s_asp_ps;
static ID3D11SamplerState *s_asp_smp;
static int s_asp_fail, s_asp_busy;
static RenderTarget *s_asp_last;     /* the last presented game image (valid between flips) */

/* The game image is drawn at the F1 resolution (up to 5x) and shown at whatever size the window is.
 * Shrinking it with one bilinear tap throws most of those pixels away, so a high resolution would look
 * no better than a low one (and shimmer). Instead each output pixel averages the block of source
 * pixels it covers (a box filter): cb = { source width, source height, source pixels per output
 * pixel across, and down }. When the image is shown at or above its own size this is one tap, as before. */
static const char k_hlsl_aspect[] =
"Texture2D t0 : register(t0);\n"
"SamplerState s0 : register(s0);\n"
"cbuffer C : register(b0) { float4 src; };\n"
"struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };\n"
"V vs_a(uint id : SV_VertexID) { V o; float2 p = float2((id << 1) & 2, id & 2);\n"
"  o.uv = p; o.p = float4(p * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
"float4 ps_a(V i) : SV_Target {\n"
"  float2 r = max(src.zw, 1.0);\n"
"  int nx = (int)min(ceil(r.x), 8.0), ny = (int)min(ceil(r.y), 8.0);\n"
"  float3 sum = 0; float2 c = i.uv * src.xy;\n"
"  for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++) {\n"
"    float2 o = ((float2(x, y) + 0.5) / float2(nx, ny) - 0.5) * r;\n"
"    sum += t0.Sample(s0, (c + o) / src.xy).rgb; }\n"
"  return float4(sum / (nx * ny), 1.0); }\n"
"float4 ps_o(V i) : SV_Target { return t0.Sample(s0, i.uv) * src.x; }\n";
static ID3D11Buffer *s_asp_cb;

static int aspect_init(void)
{
    ID3DBlob *b0, *b1;
    D3D11_SAMPLER_DESC d;

    if (s_asp_vs) return 1;
    if (s_asp_fail) return 0;
    s_asp_fail = 1;
    b0 = compile_hlsl_src(k_hlsl_aspect, sizeof k_hlsl_aspect - 1, "vs_a", "vs_4_0");
    b1 = compile_hlsl_src(k_hlsl_aspect, sizeof k_hlsl_aspect - 1, "ps_a", "ps_4_0");
    memset(&d, 0, sizeof d);
    d.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    d.MaxLOD = D3D11_FLOAT32_MAX;
    if (b0 && b1 &&
        SUCCEEDED(ID3D11Device_CreateVertexShader(g.dev, ID3D10Blob_GetBufferPointer(b0), ID3D10Blob_GetBufferSize(b0), NULL, &s_asp_vs)) &&
        SUCCEEDED(ID3D11Device_CreatePixelShader(g.dev, ID3D10Blob_GetBufferPointer(b1), ID3D10Blob_GetBufferSize(b1), NULL, &s_asp_ps)) &&
        SUCCEEDED(ID3D11Device_CreateSamplerState(g.dev, &d, &s_asp_smp))) {
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (SUCCEEDED(ID3D11Device_CreateBuffer(g.dev, &bd, NULL, &s_asp_cb)))
            s_asp_fail = 0;
    }
    if (b0) ID3D10Blob_Release(b0);
    if (b1) ID3D10Blob_Release(b1);
    if (s_asp_fail) { logf_("4:3: shader setup failed: stretching instead\n"); s_asp_vs = NULL; }
    return !s_asp_fail;
}

/* The F1/Esc overlay, drawn over the game picture in the back buffer (see s_ov_swap). */
static ID3D11PixelShader *s_ov_ps;
static ID3D11BlendState *s_ov_blend;
static ID3D11Texture2D *s_ov_tex;
static ID3D11ShaderResourceView *s_ov_srv;
static int s_ov_tw, s_ov_th, s_ov_fail;

static int ov_gpu_ready(void)
{
    const char *e = getenv("RECOMP_OVERLAY_WINDOW");
    if (e && e[0] == '1') return 0;
    if (!g.dev || s_ov_fail || !aspect_init()) return 0;
    if (!s_ov_ps) {
        ID3DBlob *b = compile_hlsl_src(k_hlsl_aspect, sizeof k_hlsl_aspect - 1, "ps_o", "ps_4_0");
        D3D11_BLEND_DESC d;
        memset(&d, 0, sizeof d);
        d.RenderTarget[0].BlendEnable = TRUE;        /* premultiplied "over" */
        d.RenderTarget[0].SrcBlend = d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        d.RenderTarget[0].DestBlend = d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        d.RenderTarget[0].BlendOp = d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (!b || FAILED(ID3D11Device_CreatePixelShader(g.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_ov_ps))
            || FAILED(ID3D11Device_CreateBlendState(g.dev, &d, &s_ov_blend))) {
            if (s_ov_ps) { ID3D11PixelShader_Release(s_ov_ps); s_ov_ps = NULL; }
            s_ov_fail = 1;
            logf_("overlay: GPU setup failed, using the layered window\n");
        }
        if (b) ID3D10Blob_Release(b);
        if (s_ov_fail) return 0;
    }
    return 1;
}

/* Over the back buffer bound to rtv (cw x ch): the overlay picture, when it has that size. */
static void ov_gpu_draw(ID3D11RenderTargetView *rtv, uint32_t cw, uint32_t ch)
{
    st_reset();                          /* binds state of its own: be_draw_impl sets everything again */
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *nos = NULL;
    if (!(s_q_active || s_build_active) || !s_ov_swap || !s_ov_px || (uint32_t)s_ov_w != cw || (uint32_t)s_ov_h != ch) return;
    if (!s_ov_tex || s_ov_tw != s_ov_w || s_ov_th != s_ov_h) {
        D3D11_TEXTURE2D_DESC td;
        if (s_ov_srv) { ID3D11ShaderResourceView_Release(s_ov_srv); s_ov_srv = NULL; }
        if (s_ov_tex) { ID3D11Texture2D_Release(s_ov_tex); s_ov_tex = NULL; }
        memset(&td, 0, sizeof td);
        td.Width = (UINT)s_ov_w; td.Height = (UINT)s_ov_h; td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g.dev, &td, NULL, &s_ov_tex))) { s_ov_tex = NULL; return; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)s_ov_tex, NULL, &s_ov_srv))) {
            ID3D11Texture2D_Release(s_ov_tex); s_ov_tex = NULL; s_ov_srv = NULL; return;
        }
        s_ov_tw = s_ov_w; s_ov_th = s_ov_h; s_ov_dirty = 1;
    }
    if (s_ov_dirty) {
        ID3D11DeviceContext_UpdateSubresource(g.ctx, (ID3D11Resource *)s_ov_tex, 0, NULL, s_ov_px, (UINT)s_ov_w * 4, 0);
        s_ov_dirty = 0;
    }
    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width = (float)cw; vp.Height = (float)ch;
    vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(g.ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(g.ctx, s_ov_blend, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_VSSetShader(g.ctx, s_asp_vs, NULL, 0);
    {   /* premultiplied: scaling all four channels fades it */
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)s_asp_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) {
            float c[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
            c[0] = s_build_active ? s_ov_fade : 1.0f;
            memcpy(mp.pData, c, sizeof c);
            ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)s_asp_cb, 0);
        }
        ID3D11DeviceContext_PSSetConstantBuffers(g.ctx, 0, 1, &s_asp_cb);
    }
    ID3D11DeviceContext_PSSetShader(g.ctx, s_ov_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &s_ov_srv);
    ID3D11DeviceContext_PSSetSamplers(g.ctx, 0, 1, &s_asp_smp);
    ID3D11DeviceContext_Draw(g.ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &nos);
    ID3D11DeviceContext_OMSetBlendState(g.ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* The chat pop-up (online_menu.c om_toast): the friend's message in a card at the top of the picture for a few
 * seconds, over the running game; drawn into the back buffer like the overlay, never taking input. */
static uint32_t *s_ts_px;
static int s_ts_w, s_ts_h, s_ts_id, s_ts_dirty, s_ts_on;
static ULONGLONG s_ts_t0;
static float s_ts_alpha;
static ID3D11Texture2D *s_ts_tex;
static ID3D11ShaderResourceView *s_ts_srv;
static int s_ts_tw, s_ts_th;

/* Per presented frame: 1 when a pop-up is to be drawn (present_aspect then draws it). */
static int toast_tick(void)
{
    char nm[40], tx[80];
    RECT cr;
    int id = 0, pw, ph;
    float sc;
    ULONGLONG age;
    s_ts_on = 0;
    if (!s_q_active && !s_build_active) id = om_toast(nm, sizeof nm, tx, sizeof tx);
    if (!id || !g.hwnd || !GetClientRect(g.hwnd, &cr) || cr.bottom <= 0 || !ov_gpu_ready()) { s_ts_id = 0; return 0; }
    sc = cr.bottom / 720.0f;
    if (sc < 0.6f) sc = 0.6f;
    pw = (int)(NUI_TOAST_W * sc + 0.5f); ph = (int)(NUI_TOAST_H * sc + 0.5f);
    if (pw > cr.right) return 0;
    if (id != s_ts_id || pw != s_ts_w || ph != s_ts_h) {
        NuiGdi gd;
        HDC sdc = GetDC(NULL);
        if (!nui_gdi_begin(&gd, sdc, pw, ph)) { ReleaseDC(NULL, sdc); return 0; }
        gd.c.s = sc;
        nui_toast(&gd.c, nm, tx);
        GdiFlush();
        if (pw != s_ts_w || ph != s_ts_h || !s_ts_px) {
            uint32_t *n = (uint32_t *)realloc(s_ts_px, (size_t)pw * ph * 4);
            if (n) { s_ts_px = n; s_ts_w = pw; s_ts_h = ph; }
        }
        if (s_ts_px && s_ts_w == pw && s_ts_h == ph) { memcpy(s_ts_px, gd.c.px, (size_t)pw * ph * 4); s_ts_dirty = 1; }
        nui_gdi_end(&gd);
        ReleaseDC(NULL, sdc);
        if (id != s_ts_id) { s_ts_t0 = GetTickCount64(); logf_("chat: pop-up \"%s\"\n", tx); }
        s_ts_id = id;
    }
    if (!s_ts_px || s_ts_w != pw) return 0;
    age = GetTickCount64() - s_ts_t0;                  /* in over 0.2 s, out over the last 0.5 s of 5 */
    s_ts_alpha = age < 200 ? age / 200.0f : age > 4500 ? (5000 - (float)(age > 5000 ? 5000 : age)) / 500.0f : 1.0f;
    s_ts_on = 1;
    return 1;
}

static void ts_gpu_draw(ID3D11RenderTargetView *rtv, uint32_t cw, uint32_t ch)
{
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *nos = NULL;
    if (!s_ts_on || !s_ts_px || !s_ov_ps || (uint32_t)s_ts_w > cw || (uint32_t)s_ts_h > ch) return;
    st_reset();
    if (!s_ts_tex || s_ts_tw != s_ts_w || s_ts_th != s_ts_h) {
        D3D11_TEXTURE2D_DESC td;
        if (s_ts_srv) { ID3D11ShaderResourceView_Release(s_ts_srv); s_ts_srv = NULL; }
        if (s_ts_tex) { ID3D11Texture2D_Release(s_ts_tex); s_ts_tex = NULL; }
        memset(&td, 0, sizeof td);
        td.Width = (UINT)s_ts_w; td.Height = (UINT)s_ts_h; td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g.dev, &td, NULL, &s_ts_tex))) { s_ts_tex = NULL; return; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)s_ts_tex, NULL, &s_ts_srv))) {
            ID3D11Texture2D_Release(s_ts_tex); s_ts_tex = NULL; s_ts_srv = NULL; return;
        }
        s_ts_tw = s_ts_w; s_ts_th = s_ts_h; s_ts_dirty = 1;
    }
    if (s_ts_dirty) {
        ID3D11DeviceContext_UpdateSubresource(g.ctx, (ID3D11Resource *)s_ts_tex, 0, NULL, s_ts_px, (UINT)s_ts_w * 4, 0);
        s_ts_dirty = 0;
    }
    vp.TopLeftX = (float)((cw - (uint32_t)s_ts_w) / 2u);
    vp.TopLeftY = (float)(ch / 28u);
    vp.Width = (float)s_ts_w; vp.Height = (float)s_ts_h;
    vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(g.ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(g.ctx, s_ov_blend, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_IASetInputLayout(g.ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(g.ctx, s_asp_vs, NULL, 0);
    {
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)s_asp_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) {
            float c[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
            c[0] = s_ts_alpha;
            memcpy(mp.pData, c, sizeof c);
            ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)s_asp_cb, 0);
        }
        ID3D11DeviceContext_PSSetConstantBuffers(g.ctx, 0, 1, &s_asp_cb);
    }
    ID3D11DeviceContext_PSSetShader(g.ctx, s_ov_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &s_ts_srv);
    ID3D11DeviceContext_PSSetSamplers(g.ctx, 0, 1, &s_asp_smp);
    ID3D11DeviceContext_Draw(g.ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &nos);
    ID3D11DeviceContext_OMSetBlendState(g.ctx, NULL, NULL, 0xFFFFFFFFu);
}

#include "d3d11_smaa.inc"

/* Draw r's image, in the chosen shape, into the window-sized back buffer and present. 0: not presented. */
/* Every present but the pause menu's. While an online game races through its startup screens (netplay.c) only every
 * 8th frame is shown, without waiting for the display: vsync would hold the race to 60 frames a second. */
static void nhl_present(void)
{
    extern int netplay_fast(void);
    static unsigned k;
    if (netplay_fast()) { if ((++k & 7) == 0) IDXGISwapChain_Present(g.swap, 0, 0); return; }
    IDXGISwapChain_Present(g.swap, g.vsync ? 1 : 0, 0);
}
static int present_aspect(RenderTarget *r)
{
    st_reset();                          /* binds state of its own: be_draw_impl sets everything again */
    static int nfail;
    ID3D11ShaderResourceView *src;
    RECT cr;
    uint32_t cw, ch, vw, vh;
    D3D11_VIEWPORT vp;
    const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    ID3D11ShaderResourceView *nos = NULL;
    HRESULT hr;

    if (!g.swap && !ensure_swap(r->w, r->h)) return 0;   /* first frame: window sized to the image */
    if (!aspect_init()) return 0;
    if (!GetClientRect(g.hwnd, &cr)) return 0;
    cw = (uint32_t)(cr.right - cr.left); ch = (uint32_t)(cr.bottom - cr.top);
    if (!cw || !ch) return 0;                              /* minimised */
    if (cw != g.swap_w || ch != g.swap_h || !g.back) {
        ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
        if (s_asp_rtv) { ID3D11RenderTargetView_Release(s_asp_rtv); s_asp_rtv = NULL; }
        if (g.back) { ID3D11Texture2D_Release(g.back); g.back = NULL; }
        ID3D11DeviceContext_Flush(g.ctx);
        hr = IDXGISwapChain_ResizeBuffers(g.swap, 0, cw, ch, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) { if (nfail++ < 5) logf_("4:3: ResizeBuffers %ux%u 0x%08lX\n", cw, ch, (unsigned long)hr); return 0; }
        hr = IDXGISwapChain_GetBuffer(g.swap, 0, &IID_ID3D11Texture2D, (void **)&g.back);
        if (FAILED(hr)) { g.back = NULL; if (nfail++ < 5) logf_("4:3: GetBuffer 0x%08lX\n", (unsigned long)hr); return 0; }
        g.swap_w = cw; g.swap_h = ch;
        logf_("4:3: swap chain %ux%u\n", cw, ch);
    }
    if (!s_asp_rtv && FAILED(ID3D11Device_CreateRenderTargetView(g.dev, (ID3D11Resource *)g.back, NULL, &s_asp_rtv)))
        { s_asp_rtv = NULL; return 0; }
    if (!r->srv && FAILED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)r->tex, NULL, &r->srv)))
        { r->srv = NULL; return 0; }
    src = s_smaa_on ? smaa_apply(r->srv, r->w * (uint32_t)s_scale, r->h * (uint32_t)s_scale) : NULL;
    if (!src) src = r->srv;                               /* SMAA off, or it could not run */
    vh = ch; vw = (uint32_t)asp_w_of((int)ch);            /* largest rectangle of that shape that fits */
    if (vw > cw) { vw = cw; vh = (uint32_t)asp_h_of((int)cw); }
    if (s_stretch) { vw = cw; vh = ch; }                  /* F1 "Stretch image": fill the window */
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 1, &s_asp_rtv, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(g.ctx, s_asp_rtv, black);
    ID3D11DeviceContext_OMSetBlendState(g.ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(g.ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(g.ctx, NULL);
    vp.TopLeftX = (float)((cw - vw) / 2u); vp.TopLeftY = (float)((ch - vh) / 2u);
    vp.Width = (float)vw; vp.Height = (float)vh;
    vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(g.ctx, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(g.ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(g.ctx, s_asp_vs, NULL, 0);
    ID3D11DeviceContext_GSSetShader(g.ctx, NULL, NULL, 0);
    {   /* source size and how many source pixels one output pixel covers */
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)s_asp_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) {
            float c[4];
            c[0] = (float)(r->w * (uint32_t)s_scale); c[1] = (float)(r->h * (uint32_t)s_scale);
            c[2] = c[0] / (float)vw; c[3] = c[1] / (float)vh;
            memcpy(mp.pData, c, sizeof c);
            ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)s_asp_cb, 0);
        }
        ID3D11DeviceContext_PSSetConstantBuffers(g.ctx, 0, 1, &s_asp_cb);
    }
    ID3D11DeviceContext_PSSetShader(g.ctx, s_asp_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &src);
    ID3D11DeviceContext_PSSetSamplers(g.ctx, 0, 1, &s_asp_smp);
    ID3D11DeviceContext_Draw(g.ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &nos);
    ov_gpu_draw(s_asp_rtv, cw, ch);
    ts_gpu_draw(s_asp_rtv, cw, ch);
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
    nhl_present();
    s_asp_last = r;
    return 1;
}

/* WM_SIZE (resize, maximise, F11): redraw the last image at the new size straight away. */
static void aspect_on_size(void)
{
    if (!g.swap || !s_asp_last || s_asp_busy) return;
    s_asp_busy = 1;
    present_aspect(s_asp_last);
    s_asp_busy = 0;
}

/* "Preparing Shaders": on a first start (or the first after a release grew shader_keys.txt) the
 * prebuild has real compiling to do, and done behind a running game it made the intro movie stutter.
 * Then the game opens on this screen instead of its first picture: it fades in from black, a progress
 * bar runs while every core builds, and it fades back to black, where the game's own boot starts, so
 * it reads as part of starting up. Esc, Enter, B, Start or a click plays at once and leaves the rest
 * to the background workers, as before. Once per run; later starts never show it. */
#define BUILD_FADE_MS 300
/* The panel is the layered overlay window, drawn by Windows over the still-black game window, and the
 * game presents nothing meanwhile: on some drivers (AMD's legacy one) creating shaders holds up every
 * frame of the device for seconds, so a panel drawn by our own GPU did not appear until the build was
 * done. Its opacity is the fade. */
static void build_fade_out(void)
{   /* back to black, where the game's boot begins */
    DWORD f0 = GetTickCount(), now;
    float from = s_ov_fade;
    while ((now = GetTickCount()) - f0 < BUILD_FADE_MS) {
        s_ov_fade = from * (1.0f - (float)(now - f0) / BUILD_FADE_MS);
        overlay_show(NUI_BUILD_W, NUI_BUILD_H, 0.92f, NUI_BUILD_H / 576.0f, 2);
        Sleep(16);
        pump_messages();
    }
    ShowWindow(s_q_hwnd, SW_HIDE);
}

/* Between the device and the game's first frame lie the base shaders and the game's own boot, about
 * five seconds on a first start on a slow laptop, which were a black screen. On a first start the
 * panel goes up as soon as the device is, at 0 built, and build_screen carries on from it. */
static void build_screen_early(void)
{
    DWORD t0, now;
    int total;
    if (!k_first_start_ahead(&total) || !ov_window()) return;
    s_ov_swap = 0;
    s_build_skip = 0; s_build_active = 1; s_build_early = 1; s_ov_fade = 0.0f;
    s_build_done = 0; s_build_total = total;
    overlay_show(NUI_BUILD_W, NUI_BUILD_H, 0.92f, NUI_BUILD_H / 576.0f, 2);
    ShowWindow(s_q_hwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(s_q_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    t0 = GetTickCount();
    while ((now = GetTickCount()) - t0 < BUILD_FADE_MS) {
        s_ov_fade = (float)(now - t0) / BUILD_FADE_MS;
        overlay_show(NUI_BUILD_W, NUI_BUILD_H, 0.92f, NUI_BUILD_H / 576.0f, 2);
        Sleep(16);
        pump_messages();
    }
    s_ov_fade = 1.0f;
    overlay_show(NUI_BUILD_W, NUI_BUILD_H, 0.92f, NUI_BUILD_H / 576.0f, 2);
    logf_("shaders: first start, the screen is up (%lu ms after start)\n", since_start_ms());
}

static void build_screen(RenderTarget *best)
{
    static int checked;
    DWORD t0, shown = 0;
    int done, total, last = -1, pressed = 0, early = s_build_early;
    NhlPadState st;

    if (checked || !best) return;
    checked = 1;
    s_build_early = 0;
    if (!k_first_start() || !k_progress(&done, &total) || !ov_window()) {
        if (early) {                     /* up early, but nothing to build after all */
            build_fade_out();
            s_build_active = 0; s_build_skip = 0; s_ov_fade = 1.0f;
        }
        return;
    }
    s_ov_swap = 0;
    logf_("shaders: preparing %d of %d (game paused, %lu ms after start)\n", total - done, total, since_start_ms());
    xbox_InputKeysClear();
    nhl_input_block = 1; s_unblock_wait = 0;
    xbox_time_pause_begin();
    xa2_set_muted(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   /* the panel keeps moving */
    k_hurry_on();
    if (!early) { s_build_skip = 0; s_ov_fade = 0.0f; }   /* early: Esc may already have been pressed */
    s_build_active = 1;
    s_build_done = done; s_build_total = total;
    overlay_show(NUI_BUILD_W, NUI_BUILD_H, 0.92f, NUI_BUILD_H / 576.0f, 2);
    ShowWindow(s_q_hwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(s_q_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (nhl_pad0_now(&st) == 0 && (st.buttons & 0x3010)) pressed = 1;   /* held already: not a press */
    t0 = GetTickCount();
    while (k_progress(&done, &total) && !s_build_skip) {
        DWORD now = GetTickCount();
        int fading = !early && now - t0 < BUILD_FADE_MS;
        s_ov_fade = fading ? (float)(now - t0) / BUILD_FADE_MS : 1.0f;   /* fade in */
        if (fading || done != last || now - shown > 250) {
            s_build_done = done; s_build_total = total; last = done; shown = now;
            overlay_show(NUI_BUILD_W, NUI_BUILD_H, 0.92f, NUI_BUILD_H / 576.0f, 2);
        }
        Sleep(16);
        pump_messages();
        if (nhl_pad0_now(&st) == 0) {                                  /* B, Start or A: play now */
            int down = (st.buttons & 0x3010) != 0;
            if (down && !pressed) s_build_skip = 1;
            pressed = down;
        }
    }
    s_build_done = s_build_skip ? done : total;
    build_fade_out();                    /* still paused */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    s_build_active = 0; s_ov_fade = 1.0f;
    if (s_build_skip) {
        k_hurry_off();
        k_progress(&done, &total);
        logf_("shaders: the player went on after %.1f s, %d of %d built, the rest builds in the background\n",
              (GetTickCount() - t0) / 1000.0, done, total);
    } else
        logf_("shaders: prepared in %.1f s\n", (GetTickCount() - t0) / 1000.0);
    xa2_set_muted(0);
    xbox_time_pause_end();
    s_unblock_wait = 1; s_unblock_t = GetTickCount();     /* neutral pads until the buttons are let go */
}

static void be_flip(void)
{
    RenderTarget *best = NULL;
    int i;

    s_sched_di = 0;

    if (!init_window_and_device()) return;
    k_start();                           /* once: shader keys and the background prebuild */
    sampler_dump_poll();                 /* RECOMP_PROF_DUMP (profiling builds) */
    for (i = 0; i < g.nrt; i++) {
        RenderTarget *r = &g.rt[i];
        if (!r->uses) continue;
        if (!best || (uint64_t)r->w * r->h > (uint64_t)best->w * best->h
            || ((uint64_t)r->w * r->h == (uint64_t)best->w * best->h && r->uses > best->uses))
            best = r;
    }
    s_asp_last = NULL;
    rt_resolve(best);
    build_screen(best);                  /* first start: before the first picture */
    s_asp_last = NULL;
    /* During the boot the game clears a screen to white and flips it with nothing drawn, right after
     * it sets the video mode; a real Xbox's output is still blank then, so it was never seen. Here it
     * was a white flash: keep the last picture instead. */
    if (best && best->bare && g.flips < 600) {
        static int said;
        if (!said++) logf_("a bare cleared screen at flip %u kept off the display\n", g.flips);
        best = NULL;
    }
#ifdef NHL_DEBUGLOG
    if (best) {                          /* screenshots of the game image for a DEL mark (bmp, beside the log) */
        char cap[MAX_PATH];
        while (nhl_debug_capture_due(cap, sizeof cap)) {
            const char *keep = g.dump_prefix;
            g.dump_prefix = "";
            dump_tex(best->tex, cap, 0);
            g.dump_prefix = keep;
        }
    }
#endif
    if (best) s_net_pic = best;                       /* the connection screen is drawn over it while the game is held */
    toast_tick();                                     /* the chat pop-up: drawn by present_aspect */
    if (best && (aspect_on() || s_scale > 1 || s_stretch || s_smaa_on || (s_q_active && s_ov_swap) || s_ts_on) && !s_asp_fail) {   /* online the menu is drawn over live frames */
        s_asp_busy = 1;
        if (g.dump_prefix && g.dump_every && (g.flips % g.dump_every) == 0)
            dump_tex(best->tex, NULL, 0);                 /* the game image, as without the switch */
        if (g.dump_prefix && g.dump_every && (g.flips % g.dump_every) == 0 && getenv("RECOMP_D3D11_RTDUMP") && getenv("RECOMP_D3D11_RTDUMP")[0] == '1')
            dump_rts();
        present_aspect(best);
        s_asp_busy = 0;
    } else if (best && ensure_swap(best->w, best->h) && g.back) {
        ID3D11DeviceContext_CopyResource(g.ctx, (ID3D11Resource *)g.back,
                                         (ID3D11Resource *)best->tex);
        if (g.dump_prefix && g.dump_every && (g.flips % g.dump_every) == 0)
            dump_back();
        if (g.dump_prefix && g.dump_every && (g.flips % g.dump_every) == 0 && getenv("RECOMP_D3D11_RTDUMP") && getenv("RECOMP_D3D11_RTDUMP")[0] == '1')
            dump_rts();
        nhl_present();
    }
    {   /* RECOMP_FLIPTIME=<ms>: log every flip-to-flip interval longer than this, with the
         * draws and triangles it carried (diagnostic for stalls). */
        static int thr = -2; static LARGE_INTEGER pf, last; static uint32_t d_last, t_last; static uint64_t du_last, hu_last, eu_last, dn_last, un_last; static ThreadCpu cur[TS_MAX], prev[TS_MAX]; static int cur_n, prev_n; static LONG smp_mark; static uint32_t cn_last, cvn_last; static double cm_last, cvm_last;
        LARGE_INTEGER now;
        if (thr == -2) { const char *e = getenv("RECOMP_FLIPTIME"); thr = e ? atoi(e) : -1; QueryPerformanceFrequency(&pf); }
        if (thr >= 0) {
            QueryPerformanceCounter(&now);
            cur_n = thread_cpu_snapshot(cur);
            if (getenv("RECOMP_FLIPTIME_PROF") && !s_smp_run) sampler_start();
            if (last.QuadPart) {
                double ms = 1000.0 * (double)(now.QuadPart - last.QuadPart) / (double)pf.QuadPart;
                if (ms > thr)
                    logf_("FLIPT flip %u dt %.1f ms draws %u tris %u nrt %d | in be_draw %.1f ms (tex hash %.1f decode %.1f ms, %u decodes, %u uploads)\n",
                          (unsigned)g.flips, ms, (unsigned)(g.draws - d_last), (unsigned)(g.tris - t_last), g.nrt,
                          (double)(s_draw_us - du_last) / 1000.0, (double)(s_hash_us - hu_last) / 1000.0,
                          (double)(s_dec_us - eu_last) / 1000.0, (unsigned)(s_dec_n - dn_last), (unsigned)(s_up_n - un_last));
                if (ms > thr) {
                    logf_("FLIPT   D3DCompile this interval: %u shaders %.1f ms (vertex shaders %u, %.1f ms)\n",
                          (unsigned)(s_cmp_n - cn_last), s_cmp_ms - cm_last, (unsigned)(s_cmp_vs_n - cvn_last),
                          s_cmp_vs_ms - cvm_last);
                    if (sc_enabled())
                        logf_("FLIPT   shader cache totals: %u hits (%.1f ms), %u misses, %u stored\n",
                              (unsigned)s_sc_hit, s_sc_ms, (unsigned)s_sc_miss, (unsigned)s_sc_store);
                }
                if (ms > thr) {
                    int a, p, nb = 0;
                    ThreadCpu busy[16];
                    for (a = 0; a < cur_n; a++) {
                        uint64_t prev0 = 0;
                        for (p = 0; p < prev_n; p++) if (prev[p].tid == cur[a].tid) { prev0 = prev[p].cpu100ns; break; }
                        if (prev0 && cur[a].cpu100ns - prev0 > 200000)       /* > 20 ms of CPU */
                        {
                            logf_("FLIPT   thread %lu cpu %.1f ms\n", (unsigned long)cur[a].tid,
                                  (double)(cur[a].cpu100ns - prev0) / 10000.0);
                            if (nb < 16) busy[nb++] = cur[a];
                        }
                    }
                    if (s_smp_run) sampler_report(smp_mark, s_smp_n, busy, nb);
                }
            }
            last = now; d_last = g.draws; t_last = g.tris;
            memcpy(prev, cur, sizeof(ThreadCpu) * (size_t)cur_n); prev_n = cur_n;
            smp_mark = s_smp_n;
            cn_last = s_cmp_n; cvn_last = s_cmp_vs_n; cm_last = s_cmp_ms; cvm_last = s_cmp_vs_ms;
            if (s_smp_n > SMP_MAX - 2000) { s_smp_n = 0; smp_mark = 0; }
            du_last = s_draw_us; hu_last = s_hash_us; eu_last = s_dec_us; dn_last = s_dec_n; un_last = s_up_n;
        }
    }
    for (i = 0; i < g.nrt; i++) g.rt[i].uses = 0;
    g.flips++;
#ifndef NHL_RELEASE
    {
        /* FPS in the title bar, once a second: presented flips per second, which is
         * what the toolkit's own window title and its "[GPU] fps" line count. */
        static ULONGLONG t_last, cpu_last;
        static uint32_t f_last, d_last;
        static DWORD ncpu;
        ULONGLONG now = GetTickCount64();
        if (!t_last) {
            FILETIME c, e, k, u;
            t_last = now; f_last = g.flips; d_last = g.draws;
            ncpu = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
            if (!ncpu) ncpu = 1;
            if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
                cpu_last = (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) +
                           (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime);
            if (!InterlockedExchange(&s_gpu_started, 1)) {
                HANDLE th = CreateThread(NULL, 0, gpu_pct_thread, NULL, 0, NULL);
                if (th) CloseHandle(th); else s_gpu_pct = -2;
            }
        }
        else if (now - t_last >= 1000) {
            char tb[160], gb[16];
            double secs = (double)(now - t_last) / 1000.0;
            int cpu_pct = -1;
            LONG gp = s_gpu_pct;
            FILETIME c, e, k, u;
            /* CPU %: this process's kernel+user time over wall time, divided by the
             * logical processor count (100 % = every logical processor busy). */
            if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
                ULONGLONG cpu = (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) +
                                (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime);
                double v = (double)(cpu - cpu_last) / (secs * 1e7 * (double)ncpu) * 100.0;
                cpu_pct = (int)(v + 0.5);
                if (cpu_pct > 100) cpu_pct = 100;
                cpu_last = cpu;
            }
            if (gp >= 0) snprintf(gb, sizeof gb, "%ld%%", (long)gp);
            else snprintf(gb, sizeof gb, "%s", gp == -2 ? "n/a" : "...");
            snprintf(tb, sizeof tb, "NHL Hitz Pro - D3D11 | FPS: %.1f | CPU: %d%% | GPU: %s | draws/frame: %.0f",
                     (g.flips - f_last) / secs, cpu_pct, gb,
                     (g.flips - f_last) ? (double)(g.draws - d_last) / (g.flips - f_last) : 0.0);
            SetWindowTextA(g.hwnd, tb);
            if (g.log) logf_("title: %s\n", tb);
            t_last = now; f_last = g.flips; d_last = g.draws;
        }
    }
#endif
    pump_messages();
    quit_tick();
    /* Paused: the flip does not return, so the game stops here until the overlay closes. */
    pad_unblock_tick();
    pad_open_poll();
    upd_open_poll();
    if (s_q_active && !s_q_paused) pad_overlay_poll();            /* online: the game runs on under the menu */
    while (s_q_active && s_q_paused) {
        Sleep(8); pump_messages(); quit_tick(); pad_overlay_poll();
        /* Keep presenting the last image while paused. In borderless fullscreen Windows can scan the game's
         * buffer out directly (independent flip, "optimizations for windowed games"); the overlay window is
         * then only composited after the game presents again, so without this the game pauses with no menu. */
        if (s_q_active && best && g.swap) {
            if (s_asp_last || s_ov_swap) {   /* the overlay is drawn by present_aspect, at the window's size */
                if (!s_asp_busy) { s_asp_busy = 1; present_aspect(s_asp_last ? s_asp_last : best); s_asp_busy = 0; }
            } else if (ensure_swap(best->w, best->h) && g.back) {
                ID3D11DeviceContext_CopyResource(g.ctx, (ID3D11Resource *)g.back, (ID3D11Resource *)best->tex);
                IDXGISwapChain_Present(g.swap, g.vsync ? 1 : 0, 0);
            }
        }
    }
    if (g.log && (g.flips % 300) == 0) {
        logf_("flips=%u t=%.1fs rcdraws=%u specs=%u specfail=%u spec_ms=%llu draws=%u tris=%u textures=%d decodes=%llu uploads=%llu decode_ms=%llu hash_ms=%llu\n",
              g.flips, (GetTickCount() - g.t0) / 1000.0, g.rc_draws, s_nspec, s_spec_fail, (unsigned long long)s_spec_ms, g.draws, g.tris, s_ntex,
              (unsigned long long)s_dec_n, (unsigned long long)s_up_n,
              (unsigned long long)(s_dec_us / 1000), (unsigned long long)(s_hash_us / 1000));
        logf_("pack_hits rink=%u logos=%u jerseys=%u glow=%u other=%u (hires=%d)\n", s_pack_hits[0], s_pack_hits[1], s_pack_hits[2], s_pack_hits[3], s_pack_hits[4], s_hires);
    }
    if (g.log && s_gstate > 0 && (g.flips % 300) == 0)
        logf_("gpuvs: draws=%lu verts=%lu MB=%lu programs=%u failed=%u compile_ms=%u mapfail=%lu\n",
              s_gdraws, s_gverts, s_gbytes >> 20, s_ngspec, s_gspec_fail, s_gspec_ms, s_gmapfail);
}

static void be_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    uint64_t t0 = qpc_us();
    be_draw_impl(s, b);
    s_draw_us += qpc_us() - t0;
    {   /* RECOMP_D3D11_SNAP=<fromflip>,<toflip>,<step>[,<rtva hex>[,<first>]]: diagnostic. On dump flips in [fromflip,toflip)
         * write render target <rtva> (default 809AC000) after every <step>-th draw of the frame, as
         * snap_<flip>_<draw>.bmp, so one frame can be watched being built (draw index as in DLOG);
         * from draw <first> on, after every draw (<first> < 0: that many draws before the end of the previous flip). */
        static int on = -1; static unsigned f0, f1, stp, va; static int first = 0x7FFFFFFF; static uint32_t lastf = 0xFFFFFFFFu, di, prevn;
        if (on < 0) {
            const char *e = getenv("RECOMP_D3D11_SNAP");
            va = 0x809AC000u;
            on = (e && sscanf(e, "%u,%u,%u,%x,%d", &f0, &f1, &stp, &va, &first) >= 3 && stp) ? 1 : 0;
        }
        if (on && b && b->count && g.dump_prefix && g.dump_every) {
            uint32_t k = 0;
            if (g.flips != lastf) { lastf = (uint32_t)g.flips; prevn = di; di = 0; }
            k = di++;
            if ((g.flips % g.dump_every) == 0 && g.flips >= f0 && g.flips < f1 &&
                ((k % stp) == stp - 1 || (int64_t)k >= (first < 0 ? (int64_t)prevn + first : (int64_t)first))) {
                int i;
                for (i = 0; i < g.nrt; i++)
                    if (g.rt[i].va == va && g.rt[i].tex) {
                        char nm[64];
                        snprintf(nm, sizeof nm, "snap_%u_%04u", (unsigned)g.flips, (unsigned)k);
                        dump_tex(g.rt[i].tex, nm, 0);
                        break;
                    }
            }
        }
    }
}

static const Nv2aBackend s_backend = { be_clear, be_draw, be_flip };

/* ---- the graphics thread ----
 * A single-producer single-consumer ring of records. The executor thread parses the push buffer and copies
 * everything a draw reads (state, vertices or the GPU vertex block, combiner, texture description) into the
 * ring; the graphics thread replays the records through be_clear/be_draw/be_flip/be_blit unchanged. Textures
 * are still read from guest memory at replay time, which is safe because a flip waits for the ring to drain:
 * the guest never gets to rewrite a texture while a frame that uses it is still queued. */
enum { Q_PAD, Q_CLEAR, Q_DRAW, Q_FLIP, Q_BLIT };
#define Q_BYTES (24u << 20)
typedef struct { uint32_t type, size; } QHdr;
typedef struct { QHdr h; Nv2aSurface s; Nv2aRenderState rs; uint32_t flags, argb, zst; } QClear;
typedef struct { QHdr h; uint32_t a, b, c, d; } QBlit;
typedef struct {
    QHdr h; Nv2aSurface s; Nv2aRenderState rs; Nv2aTexture tex; Nv2aBatchExt x; Nv2aCombiner rc; Nv2aGpuVs gv;
    uint32_t count, has_tex, has_x, has_rc, has_gv, nverts, next, block_bytes;
} QDraw;

static uint8_t *q_buf;
static volatile LONG64 q_head, q_tail;          /* bytes since start; head is the producer's, tail the consumer's */
static volatile LONG q_cons_sleep, q_prod_sleep;
static volatile LONG q_flips_posted, q_flips_done;
static HANDLE q_ev_data, q_ev_space, q_ev_done;

static size_t q_al(size_t n) { return (n + 15u) & ~(size_t)15u; }

/* A sleeping consumer is woken when a worthwhile amount is queued (a syscall per record cost the executor
 * a tenth of its time), and always at the end of a frame or when the ring is full; it also wakes by itself
 * after a millisecond. */
static void q_wake_consumer(int force)
{
    if (q_cons_sleep && (force || q_head - q_tail >= (64 << 10))) SetEvent(q_ev_data);
}

/* Room for n bytes at the producer's head, without wrapping inside the record. */
static uint8_t *q_reserve(size_t n)
{
    for (;;) {
        LONG64 head = q_head, tail = q_tail;
        size_t off = (size_t)(head % Q_BYTES);
        size_t pad = (off + n > Q_BYTES) ? Q_BYTES - off : 0;
        if ((size_t)(Q_BYTES - (head - tail)) >= pad + n) {
            if (pad) {
                QHdr *p = (QHdr *)(q_buf + off);
                p->type = Q_PAD; p->size = (uint32_t)pad;
                InterlockedExchange64(&q_head, head + (LONG64)pad);
                q_wake_consumer(1);
                off = 0;
            }
            return q_buf + off;
        }
        q_wake_consumer(1);
        InterlockedExchange(&q_prod_sleep, 1);
        if ((size_t)(Q_BYTES - (q_head - q_tail)) < pad + n)
            WaitForSingleObject(q_ev_space, 1);
        InterlockedExchange(&q_prod_sleep, 0);
    }
}

static void q_commit(size_t n, int force)
{
    InterlockedExchange64(&q_head, q_head + (LONG64)n);
    q_wake_consumer(force);
}

static void ab_clear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t flags, uint32_t argb, uint32_t zst)
{
    QClear *r = (QClear *)q_reserve(q_al(sizeof *r));
    r->h.type = Q_CLEAR; r->h.size = (uint32_t)q_al(sizeof *r);
    r->s = *s; r->rs = *rs; r->flags = flags; r->argb = argb; r->zst = zst;
    q_commit(r->h.size, 0);
}

/* In-place GPU vertex blocks (nv2a_gvs_exec.inc): the executor packs a draw's block straight
 * into the record ab_draw is about to commit, instead of packing it elsewhere for ab_draw to
 * copy. Only the executor thread reserves and commits, and nothing else is queued between the
 * reserve and the draw it belongs to; an abandoned reserve is simply reused. */
static uint8_t *s_q_inplace;
static size_t s_q_inplace_cap;
static void *ab_gpuvs_reserve(size_t bytes)
{
    size_t hdr = q_al(sizeof(QDraw)), total = hdr + q_al(bytes);
    uint8_t *r;
    if (total > Q_BYTES / 4) { s_q_inplace = NULL; return NULL; }
    r = q_reserve(total);
    s_q_inplace = r + hdr;
    s_q_inplace_cap = bytes;
    return s_q_inplace;
}

static void ab_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    const Nv2aBatchExt *x = (nv2a_pbx_current)();
    int gpu = x && x->gpu && x->gpu->block;
    int inplace;
    size_t vb = 0, eb = 0, bb = 0, total;
    QDraw *r;
    uint8_t *p;

    if (!b || !b->count || !b->state) { s_q_inplace = NULL; return; }
    if (!gpu && !b->vertices) { s_q_inplace = NULL; return; }
    inplace = gpu && s_q_inplace && x->gpu->block == s_q_inplace && x->gpu->block_bytes <= s_q_inplace_cap;
    if (!gpu) {
        vb = q_al((size_t)b->count * sizeof(Nv2aVertex));
        if (x && x->ext) eb = q_al((size_t)b->count * sizeof(Nv2aVertexExt));
    } else
        bb = q_al(x->gpu->block_bytes);
    total = q_al(sizeof *r) + vb + eb + bb;
    r = inplace ? (QDraw *)(s_q_inplace - q_al(sizeof *r)) : (QDraw *)q_reserve(total);
    s_q_inplace = NULL;
    p = (uint8_t *)r + q_al(sizeof *r);
    r->h.type = Q_DRAW; r->h.size = (uint32_t)total;
    r->s = *s; r->rs = *b->state; r->count = b->count;
    r->has_tex = b->texture != NULL;
    if (r->has_tex) r->tex = *b->texture;
    r->has_x = x != NULL; r->has_rc = 0; r->has_gv = gpu; r->nverts = (uint32_t)(vb != 0); r->next = (uint32_t)(eb != 0);
    r->block_bytes = 0;
    if (x) {
        r->x = *x;
        if (x->rc) { r->rc = *x->rc; r->has_rc = 1; }
    }
    if (vb) { memcpy(p, b->vertices, (size_t)b->count * sizeof(Nv2aVertex)); p += vb; }
    if (eb) { memcpy(p, x->ext, (size_t)b->count * sizeof(Nv2aVertexExt)); p += eb; }
    if (gpu) {   /* the program text stays behind: the probe already made the shader, and the replay finds it by hash */
        const Nv2aGpuVs *g0 = x->gpu;
        r->gv.nslots = 0; r->gv.hash = g0->hash; r->gv.input_mask = g0->input_mask; r->gv.nidx = g0->nidx;
        r->gv.aa_sx = g0->aa_sx; r->gv.aa_sy = g0->aa_sy; r->gv.fog_mode = g0->fog_mode;
        r->gv.fog_px = g0->fog_px; r->gv.fog_py = g0->fog_py; r->gv.block_bytes = g0->block_bytes;
        r->gv.const_shared = g0->const_shared;
        {   extern volatile uint32_t nv2a_gvs_queued; nv2a_gvs_queued++; }   /* the executor's constant sharing */
        r->block_bytes = g0->block_bytes;
        if (!inplace) memcpy(p, g0->block, g0->block_bytes);   /* in place: already there */
    }
    q_commit(total, 0);
}

static void ab_flip(void)
{
    QHdr *h = (QHdr *)q_reserve(16);
    LONG want = InterlockedIncrement(&q_flips_posted);
    h->type = Q_FLIP; h->size = 16;
    q_commit(16, 1);
    while ((LONG)(q_flips_done - want) < 0)
        WaitForSingleObject(q_ev_done, 1);
}

static void ab_blit(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    QBlit *r = (QBlit *)q_reserve(q_al(sizeof *r));
    r->h.type = Q_BLIT; r->h.size = (uint32_t)q_al(sizeof *r);
    r->a = a; r->b = b; r->c = c; r->d = d;
    q_commit(r->h.size, 1);
}

static void be_blit(uint32_t src_va, uint32_t dst_va, uint32_t w, uint32_t h);

static void q_replay_draw(QDraw *r)
{
    Nv2aBatch b;
    uint8_t *p = (uint8_t *)r + q_al(sizeof *r);

    memset(&b, 0, sizeof b);
    b.count = r->count; b.state = &r->rs; b.texture = r->has_tex ? &r->tex : NULL;
    if (r->nverts) { b.vertices = (const Nv2aVertex *)p; p += q_al((size_t)r->count * sizeof(Nv2aVertex)); }
    if (r->has_x) {
        r->x.ext = NULL; r->x.rc = r->has_rc ? &r->rc : NULL; r->x.gpu = NULL;
        if (r->next) { r->x.ext = (const Nv2aVertexExt *)p; p += q_al((size_t)r->count * sizeof(Nv2aVertexExt)); }
        if (r->has_gv) {
            r->gv.block = p; r->gv.verify_out = NULL; r->gv.verify = 0; r->x.gpu = &r->gv;
            if (!r->gv.const_shared) {                 /* the table later blocks may share: kept whether or not this one draws */
                memcpy(s_gcs_copy, p + GVS_OFF_CONST, GVS_OFF_ATTR);
                s_gcs_have = 1;
                s_gcs_epoch = ~0u;                     /* not in the ring until gvs_draw writes it */
            }
        }
        s_wx = &r->x;
    } else
        s_wx = NULL;
    be_draw(&r->s, &b);
    s_wx = NULL;
}

static DWORD s_idle_pump, s_net_idle;
/* The graphics thread with nothing to draw: an online game held for the other player (netplay.c). The connection
 * screen is kept up to date, the pad read, and the last picture shown again with the screen over it. */
static void net_idle(void)
{
    quit_tick();
    if (!s_net_active) return;
    pad_overlay_poll();
    if (s_net_active && s_net_pic && g.swap) {
        if (s_asp_last || s_ov_swap) {
            if (!s_asp_busy) { s_asp_busy = 1; present_aspect(s_asp_last ? s_asp_last : s_net_pic); s_asp_busy = 0; }
        } else if (ensure_swap(s_net_pic->w, s_net_pic->h) && g.back) {
            ID3D11DeviceContext_CopyResource(g.ctx, (ID3D11Resource *)g.back, (ID3D11Resource *)s_net_pic->tex);
            IDXGISwapChain_Present(g.swap, g.vsync ? 1 : 0, 0);
        }
    }
}
static HANDLE s_perf_pb_thread, s_perf_gfx_thread;
static void perf_note_pb_thread(void)
{
    s_perf_pb_thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId());
}
static int perf_cycles(uint64_t *pb, uint64_t *gfx)
{
    ULONG64 a = 0, b = 0;
    if (!s_perf_pb_thread || !s_perf_gfx_thread) return 0;
    QueryThreadCycleTime(s_perf_pb_thread, &a);
    QueryThreadCycleTime(s_perf_gfx_thread, &b);
    *pb = a; *gfx = b;
    return 1;
}

static DWORD WINAPI gfx_thread_main(LPVOID unused)
{
    int spin = 0, spin_max = 20000;
    (void)unused;
    s_perf_gfx_thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId());
    {   extern void (*nv2a_perf_note_pb_hook)(void); extern int (*nv2a_perf_cycles_hook)(uint64_t *, uint64_t *);
        nv2a_perf_note_pb_hook = perf_note_pb_thread; nv2a_perf_cycles_hook = perf_cycles;
    }
    {   const char *e = getenv("RECOMP_GFX_SPIN");   /* profiling builds: how long to spin for work before sleeping */
        if (e) spin_max = atoi(e);
    }
    init_window_and_device();
    MemoryBarrier();
    InterlockedExchange(&s_dev_ready, 1);
    for (;;) {
        LONG64 tail = q_tail, head = q_head;
        QHdr *h;
        if (tail == head) {
            if (++spin < spin_max) { YieldProcessor(); continue; }
            InterlockedExchange(&q_cons_sleep, 1);
            if (q_head == q_tail) MsgWaitForMultipleObjects(1, &q_ev_data, FALSE, 1, QS_ALLINPUT);
            InterlockedExchange(&q_cons_sleep, 0);
            spin = 0;
            /* Waiting for the game (it is loading): keep answering the window, or Windows marks it "not
             * responding" after 5 s, shows the taskbar over it and swaps in a white ghost window. */
            if (GetTickCount() - s_idle_pump > 15) { s_idle_pump = GetTickCount(); pump_messages(); }
            if (GetTickCount() - s_net_idle > 30) { s_net_idle = GetTickCount(); net_idle(); }
            continue;
        }
        spin = 0;
        h = (QHdr *)(q_buf + (size_t)(tail % Q_BYTES));
        switch (h->type) {
        case Q_CLEAR: { QClear *c = (QClear *)h; be_clear(&c->s, &c->rs, c->flags, c->argb, c->zst); } break;
        case Q_DRAW:  q_replay_draw((QDraw *)h); break;
        case Q_BLIT:  { QBlit *c = (QBlit *)h; be_blit(c->a, c->b, c->c, c->d); } break;
        case Q_FLIP:
            be_flip();
            InterlockedIncrement(&q_flips_done);
            SetEvent(q_ev_done);
            break;
        default: break;
        }
        InterlockedExchange64(&q_tail, tail + (LONG64)h->size);
        if (q_prod_sleep) SetEvent(q_ev_space);
    }
    return 0;
}

static const Nv2aBackend s_backend_async = { ab_clear, ab_draw, ab_flip };

static int gfx_thread_start(void)
{
    const char *e = getenv("RECOMP_GFX_THREAD");
    if ((e && e[0] == '0') || getenv("RECOMP_GPUVS_VERIFY")) return 0;
    q_buf = (uint8_t *)VirtualAlloc(NULL, Q_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    q_ev_data = CreateEventA(NULL, FALSE, FALSE, NULL);
    q_ev_space = CreateEventA(NULL, FALSE, FALSE, NULL);
    q_ev_done = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!q_buf || !q_ev_data || !q_ev_space || !q_ev_done) return 0;
    s_async = 1;
    if (!CreateThread(NULL, 0, gfx_thread_main, NULL, 0, NULL)) { s_async = 0; return 0; }
    {   extern void *(*nv2a_gpuvs_ring_reserve_hook)(size_t);   /* nv2a_gvs_exec.inc: pack blocks in place */
        nv2a_gpuvs_ring_reserve_hook = ab_gpuvs_reserve;
    }
    return 1;
}

/* Image blit of a whole render surface into a texture's address (RECOMP_NV_BLIT=1): keep
 * a GPU copy as a render surface with the destination's address, so a draw that samples
 * that texture finds it (rt_as_texture) instead of the never-written guest bytes. */
static void be_blit(uint32_t src_va, uint32_t dst_va, uint32_t w, uint32_t h)
{
    int i;
    RenderTarget *s = NULL, *d;
    Nv2aSurface fake;

    for (i = 0; i < g.nrt; i++)
        if (g.rt[i].va == src_va && g.rt[i].w == w && g.rt[i].h == h) { s = &g.rt[i]; break; }
    if (!s) { logf_("blit 0x%08X -> 0x%08X %ux%u: no such source surface\n", src_va, dst_va, w, h); return; }
    memset(&fake, 0, sizeof fake);
    fake.color_va = dst_va; fake.width = w; fake.height = h; fake.pitch = w * 4;
    fake.bytes_per_pixel = 4; fake.aa_sx = fake.aa_sy = 1;
    d = get_rt(&fake);
    if (!d) return;
    s = NULL;
    for (i = 0; i < g.nrt; i++)
        if (g.rt[i].va == src_va && g.rt[i].w == w && g.rt[i].h == h) { s = &g.rt[i]; break; }
    if (!s) return;
    rt_resolve(s);
    ID3D11DeviceContext_CopyResource(g.ctx, (ID3D11Resource *)d->tex, (ID3D11Resource *)s->tex);
    d->uses = 1;    /* keep it out of the eviction of unused entries */
    d->bare = s->bare;
    logf_("blit 0x%08X -> 0x%08X %ux%u flip %u\n", src_va, dst_va, w, h, g.flips);
}

/* Called from main.c when RECOMP_D3D11=1. */
void backend_d3d11_register(void)
{
    if (gfx_thread_start()) {
        nv2a_backend_register(&s_backend_async);
        nv2a_blit_register(ab_blit);
        fprintf(stderr, "[D3D11] back end registered (graphics thread)\n");
        return;
    }
    nv2a_backend_register(&s_backend);
    nv2a_blit_register(be_blit);
    fprintf(stderr, "[D3D11] back end registered (software rasteriser off)\n");
}
