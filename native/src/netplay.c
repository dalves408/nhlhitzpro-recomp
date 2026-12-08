/* Built-in netplay: delay-based lockstep (native/NETPLAY-DESIGN.md).
 *
 * Both PCs run the whole game. At each frame boundary (the game's pad update,
 * recomp_manual.c nhl_det_34000) a PC samples its own controller, keeps it as
 * its input for frame F + D, sends it, and waits until it has the other PC's
 * input for frame F. The game's XInputGetState (sub_002F7831) then returns the
 * agreed input for frame F, so both games see the same presses on the same
 * frames. The game is deterministic under the lockstep clock (NHL_DET_VTIME),
 * so the two games stay identical; a hash of the game data travels with the
 * inputs to catch it if they don't.
 *
 * Developer switch, prototype only (Windows):
 *   NHL_NETPLAY=host:47610           wait for a guest on UDP 47610 (we are port 1)
 *   NHL_NETPLAY=join:<ip>:47610      connect to a host (we are port 2)
 *   NHL_NETPLAY=record:<file>        no network: local pads 1 and 2, log the inputs
 *   NHL_NETPLAY=replay:<file>        no network, no pads: inputs from a log
 *   NHL_NETPLAY_LOG=<file>           input log for host/join (default: none)
 *   NHL_NETPLAY_SCRIPT=<file>        local input from a frame script, not the pad:
 *                                    lines "<frame>:<button>[+<button>..][:<hold frames>]"
 *   NHL_NETPLAY_DELAY=<frames>       smallest input delay (default: from the ping, 1 at least)
 *   NHL_NETPLAY_HASHLOG=<file>       "<frame> <hash>" per frame, for comparing runs
 *   NHL_NETPLAY_BIND=<ip>            listen on this address only
 *   NHL_NETPLAY_LOCALPORT=<port>     join: use this UDP port (default: any)
 *   NHL_NETPLAY_PEER=<ip>:<port>     host: send to the guest first (no firewall rule needed)
 *   NHL_NETPLAY_FIND_ALSO=<ip>       SEARCH FOR HOST also asks this address (testing)
 */
#include <stdint.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#define NP_SOCKERR() WSAGetLastError()
#else
/* Linux: the toolkit's Win32 layer (threads, events, locks, ticks) plus POSIX sockets. */
#include "win32_compat.h"
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <errno.h>
#include <strings.h>
#include <ifaddrs.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define NP_SOCKERR() errno
#endif
#include <stdarg.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "xinput_xbox.h"

#define NP_MAGIC    0x504E484Eu   /* "NHNP" */
#define NP_VERSION  1
#define NP_RING     1024
#define NP_PORTS    4
#define NP_PAD      18            /* XINPUT_GAMEPAD: buttons, 8 analog, 4 sticks */
#define NP_MAXSEND  32

enum { NP_OFF, NP_HOST, NP_JOIN, NP_RECORD, NP_REPLAY };
enum { T_HELLO = 1, T_HELLO_ACK, T_JOIN, T_WELCOME, T_INPUT, T_BYE, T_SAVE_REQ, T_SAVE_DATA, T_SAVE_DONE, T_CHAT, T_CHAT_ACK, T_FIND = 0x40, T_HERE };
/* the chat during the online game (with the lobby's, at the end of the file) */
static void gc_init(void);
static void gc_tick(void);
static void gc_recv(const uint8_t *b, int n);

int nhl_usb_neutral_pads;        /* overrides/usb_gamepad.c: USB pads report nothing pressed */

static int s_mode = -1;
static int s_D = 1;               /* raised from the ping when the guest joins */
static unsigned s_local_mask, s_remote_mask;   /* game ports, bit n = port n */
static uint32_t s_session, s_seed;
static int s_seed_set;
static volatile LONG s_connected, s_gone, s_desync;
static uint32_t s_frame;          /* frame whose pad update is running */
static uint64_t s_build;

static CRITICAL_SECTION s_lock;
static HANDLE s_wake;
static uint8_t  s_in[NP_RING][NP_PORTS][NP_PAD];
static uint32_t s_tag[NP_RING][NP_PORTS];      /* frame stored there; 0 = none */
static uint32_t s_remote_latest;               /* newest frame the remote sent input for */
static uint32_t s_remote_ack;                  /* newest frame the remote has all of ours for */
static uint32_t s_remote_contig;               /* we have the remote's input up to here */
static uint64_t s_lhash[256], s_rhash[256];
static uint32_t s_lhf[256], s_rhf[256];
static uint32_t s_last_hframe; static uint64_t s_last_hash;
static int s_rtt_ms;

static SOCKET s_sock = INVALID_SOCKET;
static struct sockaddr_in s_peer;
static volatile LONG s_have_peer;
static struct sockaddr_in s_poke; static int s_poke_on;
static FILE *s_log, *s_hashlog;

/* replay / script */
static uint8_t (*s_rep)[NP_PORTS][NP_PAD];
static uint8_t *s_rep_mask;
static uint32_t s_rep_n;
typedef struct { uint32_t at, hold; uint16_t dig; uint8_t ana; uint8_t stick; uint8_t pad; } NpStep;
static NpStep *s_script; static int s_nscript;

static void np_set_hz(unsigned hz);
extern unsigned xbox_get_vblank_hz(void);          /* kernel_bridge.c */
static unsigned s_hz = 60;   /* this online game's frame rate (np_set_hz) */
/* Online games race through the startup screens (the legal text and logos, frames 1 to about 1420 at 60 fps):
 * both PCs run those frames as fast as they can, with no pacing and no wait for each other's input, every pad
 * neutral (the intro movies' skip presses come from recomp_manual.c, the same on both). It ends on both PCs at the
 * same frame, the one after the third intro movie closed (a game event, so the same frame on both), or at a cap. */
static volatile LONG s_ff;          /* 1 while frame s_frame is one of those */
static uint32_t s_ff_end, s_ff_t0;  /* the first frame after them; when they began (ms) */
int netplay_fast(void) { return s_ff; }
/* The connection screen (netplay_conn_screen): this frame has waited since s_wait_t0 (ms, 0 = not waiting) for the
 * other player's input; the player's answers arrive in s_ui_more (keep waiting), s_ui_stop (stop waiting) and
 * s_gone_ack (seen that the friend left: the game goes on, their pads neutral). */
#define NP_GIVEUP_MS 30000u
static volatile LONG s_wait_t0, s_wait_end, s_ui_more, s_ui_stop, s_gone_ack;
static void np_say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[NETPLAY] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    fflush(stderr);
    va_end(ap);
}

/* Milliseconds. Windows: the performance counter, not GetTickCount64, whose ~15.6 ms steps made a few-ms ping
 * read 0 (or 15), so the input delay picked from it could be a frame short (or long). */
static uint32_t np_ms(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint32_t)((uint64_t)c.QuadPart * 1000u / (uint64_t)f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
#endif
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* What both PCs must agree on. Windows and Linux builds of one release run
 * the same recompiled game, so this is the netplay protocol and the game code
 * size, not a hash of the executable (which differs between the two). */
static uint64_t np_build_id(void)
{
    const char *id = "NHL Hitz Pro netplay 1";
    uint64_t h = 0xcbf29ce484222325ull;
    for (; *id; id++) h = (h ^ (uint8_t)*id) * 0x100000001b3ull;
    return h;
}

/* ── frame script ─────────────────────────────────────────────── */
static int np_strnicmp(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[i]);
        if (x != y || !x) return x - y;
    }
    return 0;
}

static int np_button(const char *b, size_t n, NpStep *st)
{
    static const struct { const char *name; uint16_t dig; uint8_t ana, stick; } k[] = {
        {"up", 0x01, 0, 0}, {"down", 0x02, 0, 0}, {"left", 0x04, 0, 0}, {"right", 0x08, 0, 0},
        {"start", 0x10, 0, 0}, {"back", 0x20, 0, 0}, {"lthumb", 0x40, 0, 0}, {"rthumb", 0x80, 0, 0},
        {"a", 0, 0x01, 0}, {"b", 0, 0x02, 0}, {"x", 0, 0x04, 0}, {"y", 0, 0x08, 0},
        {"black", 0, 0x10, 0}, {"white", 0, 0x20, 0}, {"lt", 0, 0x40, 0}, {"rt", 0, 0x80, 0},
        {"lleft", 0, 0, 0x01}, {"lright", 0, 0, 0x02}, {"lup", 0, 0, 0x04}, {"ldown", 0, 0, 0x08},
        {"rleft", 0, 0, 0x10}, {"rright", 0, 0, 0x20}, {"rup", 0, 0, 0x40}, {"rdown", 0, 0, 0x80},
        {"none", 0, 0, 0},
    };
    size_t i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++)
        if (strlen(k[i].name) == n && np_strnicmp(k[i].name, b, n) == 0) {
            st->dig |= k[i].dig; st->ana |= k[i].ana; st->stick |= k[i].stick;
            return 1;
        }
    return 0;
}

static void np_script_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    char line[256];
    int cap = 0;
    if (!f) { np_say("cannot open script %s", path); return; }
    while (fgets(line, sizeof line, f)) {
        NpStep st;
        char *p = line, *e;
        while (*p == ' ' || *p == '\t') p++;
        if (!isdigit((unsigned char)*p)) continue;           /* comments, blank lines */
        memset(&st, 0, sizeof st);
        st.hold = 6;
        st.at = (uint32_t)strtoul(p, &e, 10);
        if (*e != ':') continue;
        p = e + 1;
        if ((p[0] == 'p' || p[0] == 'P') && p[1] >= '1' && p[1] <= '4' && p[2] == '-') {   /* "p2-a": second local pad */
            st.pad = (uint8_t)(p[1] - '1');
            p += 3;
        }
        for (;;) {
            size_t n = strcspn(p, "+:\r\n \t");
            if (!np_button(p, n, &st)) np_say("script: unknown button \"%.*s\"", (int)n, p);
            p += n;
            if (*p != '+') break;
            p++;
        }
        if (*p == ':') st.hold = (uint32_t)strtoul(p + 1, NULL, 10);
        if (s_nscript == cap) {
            cap = cap ? cap * 2 : 64;
            s_script = (NpStep *)realloc(s_script, cap * sizeof *s_script);
        }
        s_script[s_nscript++] = st;
    }
    fclose(f);
    np_say("script %s: %d steps", path, s_nscript);
}

static void np_script_pad(int pad, uint32_t frame, uint8_t *g)
{
    int i;
    uint16_t dig = 0; uint8_t ana = 0, stick = 0;
    for (i = 0; i < s_nscript; i++)
        if (s_script[i].pad == pad && frame >= s_script[i].at && frame < s_script[i].at + s_script[i].hold) {
            dig |= s_script[i].dig; ana |= s_script[i].ana; stick |= s_script[i].stick;
        }
    memset(g, 0, NP_PAD);
    g[0] = (uint8_t)dig; g[1] = (uint8_t)(dig >> 8);
    for (i = 0; i < 8; i++) if (ana & (1u << i)) g[2 + i] = 0xFF;
    {
        int16_t lx = 0, ly = 0, rx = 0, ry = 0;
        if (stick & 0x01) lx = -32768; if (stick & 0x02) lx = 32767;
        if (stick & 0x04) ly = 32767;  if (stick & 0x08) ly = -32768;
        if (stick & 0x10) rx = -32768; if (stick & 0x20) rx = 32767;
        if (stick & 0x40) ry = 32767;  if (stick & 0x80) ry = -32768;
        memcpy(g + 10, &lx, 2); memcpy(g + 12, &ly, 2);
        memcpy(g + 14, &rx, 2); memcpy(g + 16, &ry, 2);
    }
}

extern volatile int nhl_input_block;   /* usb_gamepad.c override: an overlay is open */
/* The local controller(s), sampled once per frame on the game thread. */
static void np_sample(int host_pad, uint32_t frame, uint8_t *g)
{
    XBOX_INPUT_STATE st;
    if (s_nscript || s_script) { np_script_pad(host_pad, frame, g); return; }
    memset(g, 0, NP_PAD);
    if (nhl_input_block) return;      /* the F1 menu or quit prompt is up: this player sends nothing pressed */
    if (xbox_InputGetState((DWORD)host_pad, &st) != 0) return;
    g[0] = (uint8_t)st.Gamepad.wButtons; g[1] = (uint8_t)(st.Gamepad.wButtons >> 8);
    memcpy(g + 2, st.Gamepad.bAnalogButtons, 8);
    memcpy(g + 10, &st.Gamepad.sThumbLX, 2); memcpy(g + 12, &st.Gamepad.sThumbLY, 2);
    memcpy(g + 14, &st.Gamepad.sThumbRX, 2); memcpy(g + 16, &st.Gamepad.sThumbRY, 2);
}

/* ── input log / replay ───────────────────────────────────────── */
static void np_log_frame(uint32_t f)
{
    int p, i;
    unsigned used = s_local_mask | s_remote_mask;
    if (!s_log) return;
    fprintf(s_log, "%u", f);
    for (p = 0; p < NP_PORTS; p++) {
        if (!(used & (1u << p))) { fprintf(s_log, " -"); continue; }
        fputc(' ', s_log);
        for (i = 0; i < NP_PAD; i++) fprintf(s_log, "%02x", s_in[f % NP_RING][p][i]);
    }
    fputc('\n', s_log);
    if (f % 60 == 0) fflush(s_log);
}

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

static void np_replay_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    static char line[1024];
    uint32_t cap = 0;
    if (!f) { np_say("cannot open replay %s", path); return; }
    while (fgets(line, sizeof line, f)) {
        char *p = line, *e;
        uint32_t fr;
        int port;
        if (!isdigit((unsigned char)*p)) continue;
        fr = (uint32_t)strtoul(p, &e, 10);
        p = e;
        if (fr >= cap) {
            uint32_t nc = cap ? cap : 4096;
            while (nc <= fr) nc *= 2;
            s_rep = realloc(s_rep, (size_t)nc * sizeof *s_rep);
            s_rep_mask = realloc(s_rep_mask, nc);
            memset(s_rep + cap, 0, (size_t)(nc - cap) * sizeof *s_rep);
            memset(s_rep_mask + cap, 0, nc - cap);
            cap = nc;
        }
        for (port = 0; port < NP_PORTS; port++) {
            int i;
            while (*p == ' ') p++;
            if (*p == '-') { p++; continue; }
            for (i = 0; i < NP_PAD && isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]); i++, p += 2)
                s_rep[fr][port][i] = (uint8_t)(hexv(p[0]) * 16 + hexv(p[1]));
            s_rep_mask[fr] |= (uint8_t)(1u << port);
            s_remote_mask |= 1u << port;
        }
        if (fr + 1 > s_rep_n) s_rep_n = fr + 1;
    }
    fclose(f);
    np_say("replay %s: %u frames, ports mask %x", path, s_rep_n, s_remote_mask);
}

/* ── network ──────────────────────────────────────────────────── */
static void np_send(const uint8_t *b, int n)
{
    if (s_sock == INVALID_SOCKET || !s_have_peer) return;
    sendto(s_sock, (const char *)b, n, 0, (const struct sockaddr *)&s_peer, sizeof s_peer);
}

static void np_hdr(uint8_t *b, int type)
{
    put32(b, NP_MAGIC); b[4] = (uint8_t)type; b[5] = NP_VERSION; b[6] = b[7] = 0;
    put32(b + 8, s_session);
}

/* Our input from the first frame the remote lacks, up to the newest. */
static void np_send_input(void)
{
    uint8_t b[64 + NP_MAXSEND * NP_PORTS * NP_PAD];
    uint32_t latest, first, n, f;
    int len = 38, p;
    np_hdr(b, T_INPUT);
    EnterCriticalSection(&s_lock);
    latest = s_frame + (uint32_t)s_D;
    first = s_remote_ack + 1;
    if (first < 1) first = 1;
    if (latest + 1 > first + NP_MAXSEND) first = latest + 1 - NP_MAXSEND;
    n = latest >= first ? latest - first + 1 : 0;
    put32(b + 12, latest);
    put32(b + 16, s_remote_contig);
    put32(b + 20, s_last_hframe);
    put64(b + 24, s_last_hash);
    put32(b + 32, first);
    b[36] = (uint8_t)n;
    b[37] = (uint8_t)s_local_mask;
    for (f = first; f < first + n; f++)
        for (p = 0; p < NP_PORTS; p++)
            if (s_local_mask & (1u << p)) { memcpy(b + len, s_in[f % NP_RING][p], NP_PAD); len += NP_PAD; }
    LeaveCriticalSection(&s_lock);
    np_send(b, len);
}

/* A mismatch that clears again within half a second is a one-frame blip (a
 * value some host thread writes at a slightly different moment; replays show
 * a few per 5 minutes and the games carry on identical). One that lasts is a
 * real desync. */
static uint32_t s_bad_since, s_blips, s_compared;
static void np_check_hash(uint32_t f)
{
    int i = f & 255;
    if (s_desync || s_lhf[i] != f || s_rhf[i] != f) return;
    s_lhf[i] = 0;   /* compare each frame once */
    s_compared++;
    if (s_lhash[i] == s_rhash[i]) {
        if (s_bad_since) { s_blips++; np_say("hash blip at frame %u, back in step at %u (%u so far)", s_bad_since, f, s_blips); }
        s_bad_since = 0;
        return;
    }
    if (!s_bad_since) s_bad_since = f;
    else if (f - s_bad_since >= 30) {
        InterlockedExchange(&s_desync, 1);
        np_say("OUT OF SYNC since frame %u (still different at %u: local %016llx, remote %016llx)", s_bad_since, f,
               (unsigned long long)s_lhash[i], (unsigned long long)s_rhash[i]);
        if (s_log) fflush(s_log);
    }
}

static void np_got_input(const uint8_t *b, int n)
{
    uint32_t latest = get32(b + 12), ack = get32(b + 16), hf = get32(b + 20);
    uint64_t h = get64(b + 24);
    uint32_t first = get32(b + 32), cnt = b[36], f;
    unsigned mask = b[37] & s_remote_mask;
    int np = 0, p, off = 38;
    for (p = 0; p < NP_PORTS; p++) if (b[37] & (1u << p)) np++;
    if (off + (int)cnt * np * NP_PAD > n) return;
    EnterCriticalSection(&s_lock);
    for (f = first; f < first + cnt; f++)
        for (p = 0; p < NP_PORTS; p++) {
            if (!(b[37] & (1u << p))) continue;
            if ((mask & (1u << p)) && f + NP_RING / 2 > s_frame && s_tag[f % NP_RING][p] != f) {
                memcpy(s_in[f % NP_RING][p], b + off, NP_PAD);
                s_tag[f % NP_RING][p] = f;
            }
            off += NP_PAD;
        }
    for (;;) {   /* contiguous remote input */
        uint32_t nf = s_remote_contig + 1;
        int all = 1;
        for (p = 0; p < NP_PORTS; p++)
            if ((s_remote_mask & (1u << p)) && s_tag[nf % NP_RING][p] != nf) all = 0;
        if (!all) break;
        s_remote_contig = nf;
    }
    if (latest > s_remote_latest) s_remote_latest = latest;
    if (ack > s_remote_ack) s_remote_ack = ack;
    if (hf) { s_rhf[hf & 255] = hf; s_rhash[hf & 255] = h; np_check_hash(hf); }
    LeaveCriticalSection(&s_lock);
    SetEvent(s_wake);
}

static void np_prefill(void)
{
    uint32_t f; int p;
    EnterCriticalSection(&s_lock);
    for (f = 1; f <= (uint32_t)s_D; f++)
        for (p = 0; p < NP_PORTS; p++) { memset(s_in[f][p], 0, NP_PAD); s_tag[f][p] = f; }
    s_remote_contig = (uint32_t)s_D;
    LeaveCriticalSection(&s_lock);
}

/* ── save data ────────────────────────────────────────────────────
 * Both games must read the same saves (rosters, records, options), or they
 * part ways the first time the game loads one. So the guest plays on the
 * host's: at start the host packs its UDATA and TDATA folders, the guest pulls
 * them over the same UDP link into a folder of its own (<SaveData>-Online, made
 * fresh each time; its own saves are never touched), and frame 1 waits until
 * they are in. The game first lists the saves after frame 1. What the guest
 * saves while online goes to that folder; the host keeps its saves as usual.
 *
 * Packed: "NHSV" u32 count, then per entry u8 kind (0 file, 1 folder),
 * u16 path length, path ("UDATA/..." with '/'), u64 creation and u64 write
 * time (FILETIME units), u32 size, data. */
#define NP_SCHUNK 1100
#define NP_SBURST 32
#define NP_SMAX   (16u << 20)

static char s_save_dir[1024];
static uint8_t *s_sv;                    /* host: the packed saves; guest: what has arrived */
static uint32_t s_sv_len, s_sv_cap, s_sv_count;
static uint64_t s_sv_hash;
static uint8_t *s_sv_got;                /* guest: chunk arrived */
static uint32_t s_sv_nchunks, s_sv_have, s_sv_req;
static int s_sv_known;
static volatile LONG s_save_ready;
static uint32_t s_connected_at;

static uint64_t np_fnv(const uint8_t *p, uint32_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    while (n--) h = (h ^ *p++) * 0x100000001b3ull;
    return h;
}

static int sv_grow(uint32_t more)
{
    if (s_sv_len + more > NP_SMAX) return 0;
    if (s_sv_len + more > s_sv_cap) {
        uint32_t c = s_sv_cap ? s_sv_cap : 65536;
        uint8_t *nb;
        while (c < s_sv_len + more) c *= 2;
        nb = (uint8_t *)realloc(s_sv, c);
        if (!nb) return 0;
        s_sv = nb; s_sv_cap = c;
    }
    return 1;
}

static int sv_entry(int kind, const char *rel, uint64_t ct, uint64_t wt, const uint8_t *data, uint32_t size)
{
    size_t pl = strlen(rel);
    if (pl > 1000 || !sv_grow((uint32_t)(1 + 2 + pl + 8 + 8 + 4) + size)) return 0;
    s_sv[s_sv_len] = (uint8_t)kind; s_sv[s_sv_len + 1] = (uint8_t)pl; s_sv[s_sv_len + 2] = (uint8_t)(pl >> 8);
    memcpy(s_sv + s_sv_len + 3, rel, pl); s_sv_len += 3 + (uint32_t)pl;
    put64(s_sv + s_sv_len, ct); put64(s_sv + s_sv_len + 8, wt); put32(s_sv + s_sv_len + 16, size); s_sv_len += 20;
    if (size) memcpy(s_sv + s_sv_len, data, size);
    s_sv_len += size;
    s_sv_count++;
    return 1;
}

static int sv_file(const char *full, const char *rel, uint64_t ct, uint64_t wt)
{
    FILE *f = fopen(full, "rb");
    long n;
    uint8_t *d;
    int ok;
    if (!f) return 1;                                     /* gone or locked: left out */
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    if (n < 0 || (uint32_t)n > NP_SMAX) { fclose(f); return 0; }
    d = (uint8_t *)malloc(n ? (size_t)n : 1);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(d); return 1; }
    fclose(f);
    ok = sv_entry(0, rel, ct, wt, d, (uint32_t)n);
    free(d);
    return ok;
}

#ifdef _WIN32
static uint64_t ft64(FILETIME t) { return ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime; }
static int sv_walk(const char *root, const char *rel, int depth)
{
    char pat[2100];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int ok = 1;
    snprintf(pat, sizeof pat, "%s/%s/*", root, rel);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 1;
    do {
        char r[1100], full[2100];
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        snprintf(r, sizeof r, "%s/%s", rel, fd.cFileName);
        snprintf(full, sizeof full, "%s/%s", root, r);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            ok = sv_entry(1, r, ft64(fd.ftCreationTime), ft64(fd.ftLastWriteTime), NULL, 0);
            if (ok && depth < 16) ok = sv_walk(root, r, depth + 1);
        } else ok = sv_file(full, r, ft64(fd.ftCreationTime), ft64(fd.ftLastWriteTime));
    } while (ok && FindNextFileA(h, &fd));
    FindClose(h);
    return ok;
}
static void sv_rmtree(const char *dir)
{
    char pat[2100];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(pat, sizeof pat, "%s/*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char full[2100];
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            snprintf(full, sizeof full, "%s/%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) sv_rmtree(full);
            else { SetFileAttributesA(full, FILE_ATTRIBUTE_NORMAL); DeleteFileA(full); }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}
static void sv_mkdir(const char *p) { CreateDirectoryA(p, NULL); }
static void sv_settime(const char *p, int dir, uint64_t ct, uint64_t wt)
{
    HANDLE h = CreateFileA(p, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           dir ? FILE_FLAG_BACKUP_SEMANTICS : 0, NULL);
    FILETIME c, w;
    if (h == INVALID_HANDLE_VALUE) return;
    c.dwLowDateTime = (DWORD)ct; c.dwHighDateTime = (DWORD)(ct >> 32);
    w.dwLowDateTime = (DWORD)wt; w.dwHighDateTime = (DWORD)(wt >> 32);
    SetFileTime(h, &c, &w, &w);
    CloseHandle(h);
}
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
static uint64_t unix_ft(time_t t, long ns) { return (uint64_t)t * 10000000ull + (uint64_t)ns / 100u + 116444736000000000ull; }
static int sv_walk(const char *root, const char *rel, int depth)
{
    char d[2100];
    DIR *dh;
    struct dirent *e;
    int ok = 1;
    snprintf(d, sizeof d, "%s/%s", root, rel);
    dh = opendir(d);
    if (!dh) return 1;
    while (ok && (e = readdir(dh))) {
        char r[1100], full[2100];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(r, sizeof r, "%s/%s", rel, e->d_name);
        snprintf(full, sizeof full, "%s/%s", root, r);
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            ok = sv_entry(1, r, unix_ft(st.st_mtim.tv_sec, st.st_mtim.tv_nsec), unix_ft(st.st_mtim.tv_sec, st.st_mtim.tv_nsec), NULL, 0);
            if (ok && depth < 16) ok = sv_walk(root, r, depth + 1);
        } else if (S_ISREG(st.st_mode))
            ok = sv_file(full, r, unix_ft(st.st_mtim.tv_sec, st.st_mtim.tv_nsec), unix_ft(st.st_mtim.tv_sec, st.st_mtim.tv_nsec));
    }
    closedir(dh);
    return ok;
}
static void sv_rmtree(const char *dir)
{
    DIR *dh = opendir(dir);
    struct dirent *e;
    if (dh) {
        while ((e = readdir(dh))) {
            char full[2100];
            struct stat st;
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
            if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode)) sv_rmtree(full);
            else unlink(full);
        }
        closedir(dh);
    }
    rmdir(dir);
}
static void sv_mkdir(const char *p) { mkdir(p, 0755); }
static void sv_settime(const char *p, int dir, uint64_t ct, uint64_t wt)
{
    struct timespec ts[2];
    uint64_t u = wt > 116444736000000000ull ? wt - 116444736000000000ull : 0;
    (void)dir; (void)ct;
    ts[0].tv_sec = ts[1].tv_sec = (time_t)(u / 10000000ull);
    ts[0].tv_nsec = ts[1].tv_nsec = (long)(u % 10000000ull) * 100;
    utimensat(AT_FDCWD, p, ts, 0);
}
#endif

/* A path from the other PC: only under UDATA/ or TDATA/, no "..", no drive or root. */
static int sv_path_ok(const char *p)
{
    const char *c;
    if (strncmp(p, "UDATA/", 6) && strncmp(p, "TDATA/", 6)) return 0;
    if (strchr(p, '\\') || strchr(p, ':')) return 0;
    for (c = p; *c; c++)
        if ((c == p || c[-1] == '/') && c[0] == '.' && c[1] == '.' && (c[2] == '/' || !c[2])) return 0;
    return 1;
}

/* Guest: write the host's saves into the online folder. 0 if they are not well formed. */
static int sv_unpack(void)
{
    uint32_t off = 8, i, count;
    if (s_sv_len < 8 || memcmp(s_sv, "NHSV", 4)) return 0;
    count = get32(s_sv + 4);
    for (i = 0; i < count; i++) {
        char rel[1100], full[2200];
        uint32_t pl, size;
        uint64_t ct, wt;
        int kind;
        if (off + 3 > s_sv_len) return 0;
        kind = s_sv[off]; pl = s_sv[off + 1] | ((uint32_t)s_sv[off + 2] << 8); off += 3;
        if (pl >= sizeof rel || off + pl + 20 > s_sv_len) return 0;
        memcpy(rel, s_sv + off, pl); rel[pl] = 0; off += pl;
        ct = get64(s_sv + off); wt = get64(s_sv + off + 8); size = get32(s_sv + off + 16); off += 20;
        if (size > s_sv_len - off) return 0;
        if (sv_path_ok(rel)) {
            snprintf(full, sizeof full, "%s/%s", s_save_dir, rel);
            if (kind == 1) sv_mkdir(full);
            else {
                FILE *f = fopen(full, "wb");
                if (f) { if (size) fwrite(s_sv + off, 1, size, f); fclose(f); sv_settime(full, 0, ct, wt); }
            }
        }
        off += size;
    }
    /* folder times last: writing the files into them moved them */
    for (off = 8, i = 0; i < count; i++) {
        char rel[1100], full[2200];
        uint32_t pl = s_sv[off + 1] | ((uint32_t)s_sv[off + 2] << 8), size;
        int kind = s_sv[off];
        memcpy(rel, s_sv + off + 3, pl); rel[pl] = 0; off += 3 + pl;
        size = get32(s_sv + off + 16);
        if (kind == 1 && sv_path_ok(rel)) { snprintf(full, sizeof full, "%s/%s", s_save_dir, rel); sv_settime(full, 1, get64(s_sv + off), get64(s_sv + off + 8)); }
        off += 20 + size;
    }
    return 1;
}

/* The save folder this game uses (main.c / main_linux.c, before the game starts). Host: its saves are
 * packed for the guest. Guest: `dir` becomes <dir>-Online, emptied for the host's saves. */
void netplay_save_dir(char *dir, size_t n)
{
    if (s_mode != NP_HOST && s_mode != NP_JOIN) return;
    if (s_mode == NP_JOIN) {
        char sub[1200];
        size_t l = strlen(dir);
        while (l && (dir[l - 1] == '/' || dir[l - 1] == '\\')) dir[--l] = 0;
        if (l + 8 < n) memcpy(dir + l, "-Online", 8);
        snprintf(s_save_dir, sizeof s_save_dir, "%s", dir);
        sv_mkdir(s_save_dir);
        snprintf(sub, sizeof sub, "%s/UDATA", s_save_dir); sv_rmtree(sub);
        snprintf(sub, sizeof sub, "%s/TDATA", s_save_dir); sv_rmtree(sub);
        np_say("saves while online: %s (your friend's, sent when you connect)", s_save_dir);
        return;
    }
    snprintf(s_save_dir, sizeof s_save_dir, "%s", dir);
    s_sv_len = s_sv_count = 0;
    if (!sv_grow(8)) return;
    s_sv_len = 8;
    if (!sv_walk(s_save_dir, "UDATA", 0) || !sv_walk(s_save_dir, "TDATA", 0)) {
        np_say("saves are over %u MB: the guest plays without them", NP_SMAX >> 20);
        s_sv_len = 8; s_sv_count = 0;
    }
    memcpy(s_sv, "NHSV", 4); put32(s_sv + 4, s_sv_count);
    s_sv_hash = np_fnv(s_sv, s_sv_len);
    np_say("saves for the guest: %u files and folders, %u bytes", s_sv_count, s_sv_len);
}

/* Host: chunks [first, first + NP_SBURST). */
static void sv_send_burst(uint32_t first)
{
    uint8_t b[32 + NP_SCHUNK];
    uint32_t nch = (s_sv_len + NP_SCHUNK - 1) / NP_SCHUNK, i;
    if (!s_sv) { s_sv_len = 0; nch = 0; }
    for (i = first; i < first + NP_SBURST && i < nch; i++) {
        uint32_t off = i * NP_SCHUNK, len = s_sv_len - off < NP_SCHUNK ? s_sv_len - off : NP_SCHUNK;
        np_hdr(b, T_SAVE_DATA);
        put32(b + 12, s_sv_len); put64(b + 16, s_sv_hash); put32(b + 24, i);
        memcpy(b + 28, s_sv + off, len);
        np_send(b, 28 + (int)len);
    }
}

/* Guest: ask for the first chunk still missing. */
static void sv_request(void)
{
    uint8_t h[16];
    uint32_t i = 0;
    if (s_sv_known) while (i < s_sv_nchunks && s_sv_got[i]) i++;
    s_sv_req = i;
    np_hdr(h, T_SAVE_REQ); put32(h + 12, i); np_send(h, 16);
}

static void sv_got_chunk(const uint8_t *b, int n)
{
    uint32_t total = get32(b + 12), idx = get32(b + 24), off, len;
    uint64_t hash = get64(b + 16);
    if (n < 28 || s_save_ready) return;
    if (!s_sv_known) {
        if (total < 8 || total > NP_SMAX) return;
        s_sv = (uint8_t *)malloc(total); s_sv_nchunks = (total + NP_SCHUNK - 1) / NP_SCHUNK;
        s_sv_got = (uint8_t *)calloc(s_sv_nchunks, 1);
        if (!s_sv || !s_sv_got) return;
        s_sv_len = total; s_sv_hash = hash; s_sv_known = 1;
    }
    if (total != s_sv_len || hash != s_sv_hash || idx >= s_sv_nchunks || s_sv_got[idx]) return;
    off = idx * NP_SCHUNK; len = s_sv_len - off < NP_SCHUNK ? s_sv_len - off : NP_SCHUNK;
    if ((uint32_t)n - 28 != len) return;
    memcpy(s_sv + off, b + 28, len);
    s_sv_got[idx] = 1; s_sv_have++;
    if (s_sv_have == s_sv_nchunks) {
        int i;
        uint8_t h[12];
        if (np_fnv(s_sv, s_sv_len) != s_sv_hash || !sv_unpack()) np_say("your friend's saves arrived damaged: playing without them");
        else np_say("your friend's saves are in: %u files and folders, %u bytes", get32(s_sv + 4), s_sv_len);
        InterlockedExchange(&s_save_ready, 1);
        SetEvent(s_wake);
        np_hdr(h, T_SAVE_DONE);
        for (i = 0; i < 3; i++) np_send(h, 12);
    } else if (idx == s_sv_req + NP_SBURST - 1) sv_request();   /* the burst is in: the next one */
}

static DWORD WINAPI np_thread(LPVOID arg)
{
    uint8_t b[2048];
    uint32_t rtts[8]; int nrtt = 0;
    uint32_t last_hello = 0, last_sreq = 0;
    (void)arg;
    for (;;) {
        fd_set rd;
        struct timeval tv = {0, 20000};
        FD_ZERO(&rd); FD_SET(s_sock, &rd);
        if (s_mode == NP_HOST && s_poke_on && !s_connected && np_ms() - last_hello >= 100) {
            uint8_t h[12];
            last_hello = np_ms();
            np_hdr(h, 0);   /* type 0: ignored by the guest */
            sendto(s_sock, (const char *)h, 12, 0, (const struct sockaddr *)&s_poke, sizeof s_poke);
        }
        if (s_mode == NP_JOIN && !s_connected && np_ms() - last_hello >= 50) {
            uint8_t h[32];
            last_hello = np_ms();
            if (nrtt < 8) { np_hdr(h, T_HELLO); put64(h + 12, s_build); put32(h + 20, last_hello); np_send(h, 24); }
            else {
                int i, j; uint32_t t, med;
                for (i = 0; i < 8; i++) for (j = i + 1; j < 8; j++) if (rtts[j] < rtts[i]) { t = rtts[i]; rtts[i] = rtts[j]; rtts[j] = t; }
                med = rtts[4];
                s_rtt_ms = (int)med;
                np_hdr(h, T_JOIN); put32(h + 12, med); np_send(h, 16);
            }
        }
        if (s_mode == NP_JOIN && s_connected && !s_save_ready && np_ms() - last_sreq >= 40) { last_sreq = np_ms(); sv_request(); }
        gc_tick();
        if (select((int)s_sock + 1, &rd, NULL, NULL, &tv) <= 0) continue;
        for (;;) {
            struct sockaddr_in from;
            int fl = sizeof from, n;
#ifdef _WIN32
            u_long avail = 0;
            int fl2;
#else
            int avail = 0;
            socklen_t fl2;
#endif
            fl2 = (int)fl;
            n = recvfrom(s_sock, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &fl2);
            if (n < 12 || get32(b) != NP_MAGIC || b[5] != NP_VERSION) break;
            switch (b[4]) {
            case T_HELLO:
                if (s_mode != NP_HOST || n < 24) break;
                if (!s_connected) { s_peer = from; InterlockedExchange(&s_have_peer, 1); }
                if (get64(b + 12) != s_build) {
                    static int said; if (!said++) np_say("guest runs a different game build: refused");
                    break;
                }
                { uint8_t h[24]; np_hdr(h, T_HELLO_ACK); put64(h + 12, s_build); put32(h + 20, get32(b + 20)); np_send(h, 24); }
                break;
            case T_HELLO_ACK:
                if (s_mode != NP_JOIN || n < 24 || s_connected) break;
                if (get64(b + 12) != s_build) { static int said; if (!said++) np_say("host runs a different game build"); break; }
                if (nrtt < 8) rtts[nrtt++] = np_ms() - get32(b + 20);
                break;
            case T_JOIN:
                if (s_mode != NP_HOST || n < 16) break;
                if (!s_connected) {
                    int need;
                    s_peer = from; InterlockedExchange(&s_have_peer, 1);
                    s_rtt_ms = (int)get32(b + 12);
                    need = (s_rtt_ms / 2 + 16) / 17 + 1;
                    if (need > s_D) s_D = need;
                    if (s_D > 30) s_D = 30;
                    s_session = (uint32_t)GetTickCount64() * 2654435761u | 1u;
                    if (!s_seed_set) { s_seed = (uint32_t)(GetTickCount64() * 40503u) ^ 0x9E3779B9u; s_seed_set = 1; }
                    np_prefill();
                    np_set_hz(xbox_get_vblank_hz() <= 30 ? 30 : 60);
                    np_say("guest %s joined: round trip %d ms, input delay %d frames, session %08x",
                           inet_ntoa(from.sin_addr), s_rtt_ms, s_D, s_session);
                    s_connected_at = np_ms();
                    InterlockedExchange(&s_connected, 1);
                    SetEvent(s_wake);
                }
                { uint8_t h[24]; np_hdr(h, T_WELCOME); put32(h + 12, s_seed); h[16] = (uint8_t)s_D; h[17] = (uint8_t)s_remote_mask; h[18] = (uint8_t)s_hz; np_send(h, 19); }
                break;
            case T_WELCOME:
                if (s_mode != NP_JOIN || n < 18 || s_connected) break;
                s_session = get32(b + 8);
                s_seed = get32(b + 12); s_seed_set = 1;
                s_D = b[16];
                s_local_mask = b[17]; s_remote_mask = 1u;     /* host owns port 1 */
                np_prefill();
                np_set_hz(n >= 19 ? b[18] : 60);
                np_say("joined: round trip %d ms, input delay %d frames, session %08x", s_rtt_ms, s_D, s_session);
                s_connected_at = np_ms();
                InterlockedExchange(&s_connected, 1);
                sv_request();
                SetEvent(s_wake);
                break;
            case T_INPUT:
                if (!s_connected || get32(b + 8) != s_session) break;
                if (from.sin_addr.s_addr != s_peer.sin_addr.s_addr || from.sin_port != s_peer.sin_port) {
                    /* back from a new address (Wi-Fi came back, the router gave a new port): answer there now */
                    char was[64], now[64];
                    inet_ntop(AF_INET, &s_peer.sin_addr, was, sizeof was); inet_ntop(AF_INET, &from.sin_addr, now, sizeof now);
                    np_say("the other player is back from %s:%u (was %s:%u)", now, ntohs(from.sin_port), was, ntohs(s_peer.sin_port));
                    s_peer = from;
                }
                if (s_mode == NP_HOST && !s_save_ready) { InterlockedExchange(&s_save_ready, 1); SetEvent(s_wake); }   /* it plays: it has them */
                np_got_input(b, n);
                break;
            case T_FIND:                                  /* SEARCH FOR HOST on a friend's PC */
                if (s_mode != NP_HOST || n < 20) break;
                {
                    uint8_t h[53];
                    memset(h, 0, sizeof h);
                    put32(h, NP_MAGIC); h[4] = T_HERE; h[5] = NP_VERSION;
                    put64(h + 12, s_build); h[20] = s_connected ? 1 : 0;
                    gethostname((char *)h + 21, 32); h[52] = 0;
                    sendto(s_sock, (const char *)h, sizeof h, 0, (const struct sockaddr *)&from, sizeof from);
                }
                break;
            case T_SAVE_REQ:
                if (s_mode != NP_HOST || !s_connected || n < 16 || get32(b + 8) != s_session) break;
                sv_send_burst(get32(b + 12));
                break;
            case T_SAVE_DATA:
                if (s_mode != NP_JOIN || !s_connected || get32(b + 8) != s_session) break;
                sv_got_chunk(b, n);
                break;
            case T_SAVE_DONE:
                if (s_mode != NP_HOST || !s_connected || get32(b + 8) != s_session || s_save_ready) break;
                np_say("the guest has your saves");
                InterlockedExchange(&s_save_ready, 1);
                SetEvent(s_wake);
                break;
            case T_CHAT: case T_CHAT_ACK:
                gc_recv(b, n);
                break;
            case T_BYE:
                if (s_connected && get32(b + 8) == s_session && !s_gone) {
                    np_say("the other player left");
                    InterlockedExchange(&s_gone, 1);
                    SetEvent(s_wake);
                }
                break;
            }
            #ifdef _WIN32
            if (ioctlsocket(s_sock, FIONREAD, &avail) != 0 || !avail) break;
#else
            if (ioctl(s_sock, FIONREAD, &avail) != 0 || !avail) break;
#endif
        }
    }
    return 0;
}

/* ── public ───────────────────────────────────────────────────── */
int netplay_mode(void) { return s_mode < 0 ? NP_OFF : s_mode; }
int netplay_on(void) { return s_mode > NP_OFF; }

static int s_port;
static char s_join_name[256];

/* One line for the F1 menu's ONLINE tab (online_menu.c). */
void netplay_status(char *out, size_t n)
{
    char ip[64] = "";
    if (s_have_peer) inet_ntop(AF_INET, &s_peer.sin_addr, ip, sizeof ip);
    if (s_mode <= NP_OFF) snprintf(out, n, "Not online");
    else if (s_mode == NP_RECORD || s_mode == NP_REPLAY) snprintf(out, n, "Test mode (no network)");
    else if (s_desync) snprintf(out, n, "OUT OF SYNC - leave and start again");
    else if (s_gone) snprintf(out, n, "Your friend left the game");
    else if (s_connected && !s_save_ready && s_mode == NP_JOIN)
        snprintf(out, n, "Getting your friend's saves ... %u%%", s_sv_nchunks ? s_sv_have * 100u / s_sv_nchunks : 0u);
    else if (s_connected && !s_save_ready) snprintf(out, n, "Sending your saves to %s ...", ip);
    else if (s_connected) snprintf(out, n, "Playing with %s  (ping %d ms, delay %d)", ip, s_rtt_ms, s_D);
    else if (s_mode == NP_HOST) snprintf(out, n, "Hosting on port %d - waiting for your friend", s_port);
    else snprintf(out, n, "Connecting to %s ...", s_join_name[0] ? s_join_name : ip);
}

/* Which of this PC's addresses a friend can most likely reach: Tailscale (100.64/10) first, then a home
 * network (192.168/16, 10/8), then the rest; 172.16/12 last (WSL, Hyper-V and Docker use it). */
static int np_addr_rank(uint32_t a)
{
    if ((a >> 22) == (100u << 2 | 1u)) return 0;          /* 100.64.0.0/10 */
    if ((a >> 16) == (192u << 8 | 168u)) return 1;
    if ((a >> 24) == 10u) return 2;
    if ((a >> 20) == (172u << 4 | 1u)) return 4;           /* 172.16.0.0/12 */
    return 3;
}

/* This PC's IPv4 addresses for the ONLINE tab: the two a friend most likely needs, ", " between them.
 * Returns how many were found. */
int netplay_local_addrs(char *out, size_t n)
{
    uint32_t a[16];
    int count = 0, i, j;
    out[0] = 0;
#ifdef _WIN32
    {
        static int wsa;
        char name[256];
        struct addrinfo hints, *res = NULL, *r;
        if (!wsa) { WSADATA wd; WSAStartup(MAKEWORD(2, 2), &wd); wsa = 1; }
        if (gethostname(name, sizeof name) != 0) return 0;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(name, NULL, &hints, &res) != 0) return 0;
        for (r = res; r && count < 16; r = r->ai_next)
            a[count++] = ntohl(((const struct sockaddr_in *)r->ai_addr)->sin_addr.s_addr);
        freeaddrinfo(res);
    }
#else
    {
        struct ifaddrs *ifs = NULL, *f;
        if (getifaddrs(&ifs) != 0) return 0;
        for (f = ifs; f && count < 16; f = f->ifa_next)
            if (f->ifa_addr && f->ifa_addr->sa_family == AF_INET)
                a[count++] = ntohl(((const struct sockaddr_in *)f->ifa_addr)->sin_addr.s_addr);
        freeifaddrs(ifs);
    }
#endif
    for (i = j = 0; i < count; i++) {                      /* drop loopback, link-local and repeats */
        int k, dup = 0;
        if ((a[i] >> 24) == 127u || (a[i] >> 16) == (169u << 8 | 254u)) continue;
        for (k = 0; k < j; k++) if (a[k] == a[i]) dup = 1;
        if (!dup) a[j++] = a[i];
    }
    count = j;
    for (i = 1; i < count; i++)                            /* stable: best first */
        for (j = i; j > 0 && np_addr_rank(a[j]) < np_addr_rank(a[j - 1]); j--) { uint32_t t = a[j]; a[j] = a[j - 1]; a[j - 1] = t; }
    for (i = 0; i < count && i < 2; i++) {
        size_t used = strlen(out);
        snprintf(out + used, used < n ? n - used : 0, "%s%u.%u.%u.%u", i ? ",  " : "",
                 a[i] >> 24, (a[i] >> 16) & 255u, (a[i] >> 8) & 255u, a[i] & 255u);
    }
    return count;
}

/* main.c, before the game starts. */
void netplay_init(void)
{
    const char *e = getenv("NHL_NETPLAY"), *v;
    char host[256];
    int port = 47610;
    s_mode = NP_OFF;
    if (!e || !*e) return;
    InitializeCriticalSection(&s_lock);
    s_wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    v = getenv("NHL_NETPLAY_DELAY");
    if (v && atoi(v) >= 1) s_D = atoi(v);
    v = getenv("NHL_DET_SEED");
    if (v && *v) { s_seed = (uint32_t)strtoul(v, NULL, 16); s_seed_set = 1; }
    v = getenv("NHL_NETPLAY_SCRIPT");
    if (v && *v) np_script_load(v);
    v = getenv("NHL_NETPLAY_HASHLOG");
    if (v && *v) s_hashlog = fopen(v, "w");
    nhl_usb_neutral_pads = 1;

    if (!strncmp(e, "record:", 7)) {
        s_mode = NP_RECORD; s_D = 0;
        s_local_mask = 3u;
        s_log = fopen(e + 7, "w");
        InterlockedExchange(&s_connected, 1);
        np_say("record to %s", e + 7);
        return;
    }
    if (!strncmp(e, "replay:", 7)) {
        s_mode = NP_REPLAY; s_D = 0;
        np_replay_load(e + 7);
        InterlockedExchange(&s_connected, 1);
        return;
    }
    if (!strncmp(e, "host:", 5)) {
        s_mode = NP_HOST; port = atoi(e + 5);
        s_local_mask = 1u; s_remote_mask = 2u;
    } else if (!strncmp(e, "join:", 5)) {
        const char *c = strrchr(e + 5, ':');
        size_t n = c ? (size_t)(c - (e + 5)) : strlen(e + 5);
        if (n >= sizeof host) n = sizeof host - 1;
        memcpy(host, e + 5, n); host[n] = 0;
        snprintf(s_join_name, sizeof s_join_name, "%s", host);
        if (c) port = atoi(c + 1);
        s_mode = NP_JOIN;
        s_local_mask = 2u; s_remote_mask = 1u;
    } else {
        np_say("NHL_NETPLAY=%s not understood (host:<port>, join:<ip>:<port>, record:<file>, replay:<file>)", e);
        s_mode = NP_OFF; nhl_usb_neutral_pads = 0;
        return;
    }
    if (port <= 0) port = 47610;
    s_port = port;
    v = getenv("NHL_NETPLAY_LOG");
    if (v && *v) s_log = fopen(v, "w");
    s_build = np_build_id();
    {
        struct sockaddr_in a;
#ifdef _WIN32
        WSADATA wd;
        WSAStartup(MAKEWORD(2, 2), &wd);
#endif
        s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        if (s_mode == NP_HOST) {
            a.sin_port = htons((unsigned short)port);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            v = getenv("NHL_NETPLAY_BIND");   /* e.g. 127.0.0.1 for a test on one PC */
            if (v && *v) inet_pton(AF_INET, v, &a.sin_addr);
            if (bind(s_sock, (struct sockaddr *)&a, sizeof a) != 0)
                np_say("cannot listen on UDP %d (error %d)", port, NP_SOCKERR());
            else
                np_say("hosting on UDP %d, build %016llx", port, (unsigned long long)s_build);
            v = getenv("NHL_NETPLAY_PEER");   /* ip:port of the guest: we send first, so our firewall lets its packets in */
            if (v && *v) {
                char ip[64]; const char *c = strrchr(v, ':');
                size_t n = c ? (size_t)(c - v) : strlen(v);
                if (n >= sizeof ip) n = sizeof ip - 1;
                memcpy(ip, v, n); ip[n] = 0;
                memset(&s_poke, 0, sizeof s_poke);
                s_poke.sin_family = AF_INET;
                s_poke.sin_port = htons((unsigned short)(c ? atoi(c + 1) : 47611));
                if (inet_pton(AF_INET, ip, &s_poke.sin_addr) == 1) { s_poke_on = 1; np_say("sending to %s first", v); }
            }
        } else {
            struct addrinfo hints, *res = NULL;
            char ps[16];
            memset(&hints, 0, sizeof hints);
            hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
            snprintf(ps, sizeof ps, "%d", port);
            if (getaddrinfo(host, ps, &hints, &res) == 0 && res) {
                memcpy(&s_peer, res->ai_addr, sizeof s_peer);
                freeaddrinfo(res);
                InterlockedExchange(&s_have_peer, 1);
                a.sin_port = 0; a.sin_addr.s_addr = htonl(INADDR_ANY);
                v = getenv("NHL_NETPLAY_LOCALPORT");   /* a fixed port, for the host's NHL_NETPLAY_PEER */
                if (v && atoi(v) > 0) a.sin_port = htons((unsigned short)atoi(v));
                v = getenv("NHL_NETPLAY_BIND");
                if (v && *v) inet_pton(AF_INET, v, &a.sin_addr);
                bind(s_sock, (struct sockaddr *)&a, sizeof a);
                np_say("joining %s:%d, build %016llx", host, port, (unsigned long long)s_build);
            } else {
                np_say("cannot resolve %s", host);
            }
        }
        { int big = 1 << 20; setsockopt(s_sock, SOL_SOCKET, SO_RCVBUF, (const char *)&big, sizeof big); }
        gc_init();
        CreateThread(NULL, 0, np_thread, NULL, 0, NULL);
    }
}

/* The game's RNG seed for frame 1, agreed by both PCs. */
int netplay_seed(uint32_t *seed)
{
    if (!netplay_on() || !s_seed_set) return 0;
    *seed = s_seed;
    return 1;
}

extern void nhl_ls_pace_delay_ns(uint64_t ns);   /* overrides/kernel_hal.c */

/* Called on the game thread just before the pad update of frame `f` (1, 2, ...).
 * Returns once every port's input for frame f is known. */
void netplay_before_frame(uint32_t f)
{
    uint32_t t0, last_send;
    int p, said = 0;
    if (!netplay_on()) return;
    if (f == 1 && (s_mode == NP_HOST || s_mode == NP_JOIN)) {
        uint32_t w0 = np_ms();
        np_say("frame 1: waiting for the other player");
        while (!s_connected || !s_save_ready) {
            extern void nhl_pre_hold_fallback(void);   /* kernel_bridge.c */
            nhl_pre_hold_fallback();
            WaitForSingleObject(s_wake, 500);
            if (!s_connected && np_ms() - w0 > 120000) {
                np_say("nobody connected in 2 minutes: playing alone");
                s_mode = NP_RECORD; s_D = 0; s_remote_mask = 0;
                InterlockedExchange(&s_connected, 1);
                InterlockedExchange(&s_save_ready, 1);
            }
            if (s_connected && !s_save_ready && np_ms() - s_connected_at > 60000) {
                np_say("the saves did not get across in a minute: going on without them (the games may part ways)");
                InterlockedExchange(&s_save_ready, 1);
            }
        }
    }
    if (s_mode == NP_HOST || s_mode == NP_JOIN) {
        extern volatile LONG nhl_intros_closed;   /* nhl_skip_intros.h */
        int ff = !s_ff_end && nhl_intros_closed < 3 && f < (s_hz == 30 ? 1500u : 3000u);
        if (ff && f == 1) { s_ff_t0 = np_ms(); np_say("racing through the startup screens"); }
        if (!ff && !s_ff_end) { s_ff_end = f; np_say("startup screens done at frame %u in %u ms", f, np_ms() - s_ff_t0); }
        InterlockedExchange(&s_ff, ff);
    }
    EnterCriticalSection(&s_lock);
    s_frame = f;
    if (s_mode == NP_REPLAY) {
        for (p = 0; p < NP_PORTS; p++) {
            if (f < s_rep_n && (s_rep_mask[f] & (1u << p))) memcpy(s_in[f % NP_RING][p], s_rep[f][p], NP_PAD);
            else memset(s_in[f % NP_RING][p], 0, NP_PAD);
            s_tag[f % NP_RING][p] = f;
        }
        LeaveCriticalSection(&s_lock);
        if (f == s_rep_n) np_say("replay ends at frame %u", f);
        return;
    }
    {   /* local input for frame f + D */
        uint32_t t = f + (uint32_t)s_D;
        int hp = 0;
        for (p = 0; p < NP_PORTS; p++)
            if (s_local_mask & (1u << p)) {
                np_sample(hp++, t, s_in[t % NP_RING][p]);
                s_tag[t % NP_RING][p] = t;
            }
    }
    LeaveCriticalSection(&s_lock);
    if (s_mode == NP_RECORD) { np_log_frame(f); return; }
    if (s_ff) {   /* startup screens: every pad neutral, so no need to wait for the other PC's input */
        static uint32_t last_ff_send;
        EnterCriticalSection(&s_lock);
        for (p = 0; p < NP_PORTS; p++)
            if ((s_remote_mask & (1u << p)) && s_tag[f % NP_RING][p] != f) { memset(s_in[f % NP_RING][p], 0, NP_PAD); s_tag[f % NP_RING][p] = f; }
        LeaveCriticalSection(&s_lock);
        if (np_ms() - last_ff_send >= 8) { np_send_input(); last_ff_send = np_ms(); }
        np_log_frame(f);
        return;
    }

    np_send_input();
    t0 = last_send = np_ms();
    {   /* gives up after NP_GIVEUP_MS without input (a minute more just after the startup race: the other PC may
         * still be in it); "keep waiting" on the connection screen starts the count again */
        uint32_t limit = f < s_ff_end + 600u ? NP_GIVEUP_MS + 60000u : NP_GIVEUP_MS;
        InterlockedExchange(&s_wait_end, (LONG)(t0 + limit));
    }
    InterlockedExchange(&s_ui_more, 0); InterlockedExchange(&s_ui_stop, 0);
    for (;;) {
        int all = 1;
        EnterCriticalSection(&s_lock);
        for (p = 0; p < NP_PORTS; p++)
            if ((s_remote_mask & (1u << p)) && s_tag[f % NP_RING][p] != f) all = 0;
        if (!all && s_gone) {   /* the other player left: neutral input from now on */
            for (p = 0; p < NP_PORTS; p++)
                if (s_remote_mask & (1u << p)) { memset(s_in[f % NP_RING][p], 0, NP_PAD); s_tag[f % NP_RING][p] = f; }
            all = 1;
        }
        LeaveCriticalSection(&s_lock);
        if (all) break;
        WaitForSingleObject(s_wake, 4);
        if (np_ms() - last_send >= 16) { np_send_input(); last_send = np_ms(); }
        if (!said && np_ms() - t0 > 500) { said = 1; np_say("waiting for the other player at frame %u", f); }
        if (!s_wait_t0 && np_ms() - t0 > 3000) InterlockedExchange(&s_wait_t0, (LONG)(t0 | 1u));   /* the screen comes up */
        if (InterlockedExchange(&s_ui_more, 0)) {
            InterlockedExchange(&s_wait_end, (LONG)(np_ms() + NP_GIVEUP_MS));
            np_say("keep waiting: %u s more", NP_GIVEUP_MS / 1000);
        }
        if (InterlockedExchange(&s_ui_stop, 0) && !s_gone) {
            uint8_t h[12]; int i;
            np_say("stopped waiting after %u s: session over", (np_ms() - t0) / 1000);
            np_hdr(h, T_BYE);
            for (i = 0; i < 3; i++) np_send(h, 12);
            InterlockedExchange(&s_gone, 1);
        } else if (!s_gone && (int32_t)(np_ms() - (uint32_t)s_wait_end) > 0) {
            np_say("no input from the other player for %u s: session over", (np_ms() - t0) / 1000);
            InterlockedExchange(&s_gone, 1);
        }
    }
    InterlockedExchange(&s_wait_t0, 0);
    if (said) np_say("going again at frame %u after %u ms", f, np_ms() - t0);
    /* The friend left: the game holds here, under the screen that says so, until the player has seen it. */
    if (s_gone && !s_gone_ack) {
        np_say("the friend left: holding at frame %u for the player", f);
        while (!s_gone_ack) WaitForSingleObject(s_wake, 50);
        np_say("playing on alone from frame %u", f);
    }
    if (f % 3600 == 0)
        np_say("frame %u: %u hashes compared, %u blips, %s", f, s_compared, s_blips, s_desync ? "OUT OF SYNC" : "in sync");
    np_log_frame(f);
    /* Drift: the remote's current frame is its newest input frame minus D. If we
     * are further ahead than the one-way delay explains, give it a millisecond. */
    if (!s_gone) {
        int32_t ahead = (int32_t)(f - (s_remote_latest - (uint32_t)s_D));
        int32_t lag = (s_rtt_ms / 2 + 16) / 17;
        if (ahead > lag + 1) nhl_ls_pace_delay_ns(1000000ull);
    }
}

/* After frame f's pad update: the game data hash for the desync check. */
void netplay_after_frame(uint32_t f, uint64_t hash)
{
    int i = f & 255;
    if (!netplay_on()) return;
    if (s_hashlog) { fprintf(s_hashlog, "%u %016llx %u\n", f, (unsigned long long)hash, np_ms()); if (f % 60 == 0) fflush(s_hashlog); }
    if (s_mode != NP_HOST && s_mode != NP_JOIN) return;
    EnterCriticalSection(&s_lock);
    s_lhf[i] = f; s_lhash[i] = hash;
    s_last_hframe = f; s_last_hash = hash;
    np_check_hash(f);
    LeaveCriticalSection(&s_lock);
}

/* XInputGetState for game port `port` during frame s_frame: 1 and the 18
 * gamepad bytes when netplay decides this port's input. */
/* The game ports in use (a bit each), 0 when not online. */
unsigned netplay_ports(void) { return netplay_on() ? (s_local_mask | s_remote_mask) : 0; }

/* The game's frame rate in this online game: the host's, 30 when it plays at 30 fps, else 60. Both PCs run the
 * lockstep clock, the display rate the game sees and the renderer's frame cap at it (the guest's own setting is
 * set aside until it leaves). Without this a 30 fps host ran the game at half speed. */
extern void nhl_ls_set_frame_hz(unsigned hz);      /* kernel_hal.c */
extern void xbox_lock_vblank_hz(unsigned hz);
void (*netplay_hz_hook)(unsigned hz);              /* backend_gl.c: its own frame cap */
static void np_set_hz(unsigned hz)
{
    s_hz = hz == 30 ? 30 : 60;
    nhl_ls_set_frame_hz(s_hz);
    xbox_lock_vblank_hz(s_hz);
    if (netplay_hz_hook) netplay_hz_hook(s_hz);
    np_say("playing at %u fps (the host's setting)", s_hz);
}

int netplay_pad(unsigned port, uint8_t *g, uint32_t *packet)
{
    /* XInput's packet number moves only when the pad's state changes, and the game reads a new number as new
     * input: a number that moved every frame made a held button act like the same button pressed again and
     * again. Both PCs see the same inputs in the same order, so the counters stay the same on both. */
    static uint8_t last[NP_PORTS][NP_PAD];
    static uint32_t pkt[NP_PORTS];
    if (!netplay_on() || port >= NP_PORTS) return 0;
    if (!((s_local_mask | s_remote_mask) & (1u << port))) { memset(g, 0, NP_PAD); *packet = 0; return 1; }
    EnterCriticalSection(&s_lock);
    if (s_ff) memset(g, 0, NP_PAD);
    else if (s_tag[s_frame % NP_RING][port] == s_frame) memcpy(g, s_in[s_frame % NP_RING][port], NP_PAD);
    else memset(g, 0, NP_PAD);
    LeaveCriticalSection(&s_lock);
    if (memcmp(g, last[port], NP_PAD)) { memcpy(last[port], g, NP_PAD); pkt[port]++; }
    *packet = pkt[port];
    return 1;
}

void netplay_shutdown(void)
{
    if (s_mode == NP_HOST || s_mode == NP_JOIN) {
        uint8_t h[12];
        int i;
        np_hdr(h, T_BYE);
        for (i = 0; i < 3; i++) np_send(h, 12);
    }
    if (s_log) fflush(s_log);
    if (s_hashlog) fflush(s_hashlog);
}

/* ── finding a host (F1 ONLINE tab, Join: SEARCH FOR HOST) ────────
 * Runs in a game that is not online yet. A FIND packet goes to the online
 * port of: every local network's broadcast address and 255.255.255.255;
 * every address of a small network (up to 1024 addresses: VPNs such as
 * ZeroTier often drop broadcasts); on big networks (Radmin VPN, Hamachi)
 * every address already in this PC's ARP table; and every Tailscale and
 * NetBird peer ("tailscale status", "netbird status --detail", when
 * installed). A hosting game answers
 * HERE with its build, whether it already has a guest, and its PC's name.
 * Three rounds, about two seconds in all. */
#define NP_FIND_MAX 8
#define NP_FIND_TARGETS 4096
typedef struct { uint32_t ip; char name[33]; int other_build, busy; } NpFound;
static NpFound s_found[NP_FIND_MAX];
static int s_nfound, s_find_port;
static volatile LONG s_find_state;                 /* 0 idle, 1 searching, 2 done */
static uint32_t *s_ft; static int s_nft;

static int np_is_tailscale(uint32_t a) { return (a >> 22) == (100u << 2 | 1u); }
/* A home-network address (192.168/16, 172.16/12, 10/8): for the same PC it beats a VPN one (Tailscale 100.64/10,
 * Radmin 26/8, Hamachi 25/8). */
static int np_is_home(uint32_t a)
{
    return (a >> 16) == (192u << 8 | 168u) || (a >> 20) == (172u << 4 | 1u) || (a >> 24) == 10u;
}
static void np_ft_add(uint32_t ip) { if (s_nft < NP_FIND_TARGETS) s_ft[s_nft++] = ip; }

/* This PC's local networks: np_ft_net sends to each one's broadcast address and notes the network;
 * np_ft_neighbours then asks the PCs already met on them, and np_ft_sweep, last, every address of a small one. */
#define NP_NETS 16
static uint32_t s_lnet[NP_NETS], s_lmask[NP_NETS], s_lself[NP_NETS];
static int s_nlnet;

static void np_ft_net(uint32_t addr, uint32_t mask)
{
    uint32_t net = addr & mask, bc = net | ~mask;
    if ((addr >> 24) == 127u || (addr >> 16) == (169u << 8 | 254u) || !addr) return;
    if (mask == 0xFFFFFFFFu) return;
    np_ft_add(bc);
    if (s_nlnet < NP_NETS) { s_lnet[s_nlnet] = net; s_lmask[s_nlnet] = mask; s_lself[s_nlnet] = addr; s_nlnet++; }
}

/* Every address of each small network (up to 1024): VPNs such as ZeroTier may drop broadcasts. Sent last: on Linux
 * a packet to an address with no PC behind it waits for its ARP answer, so this part is slow. */
static void np_ft_sweep(void)
{
    int i;
    uint32_t h;
    for (i = 0; i < s_nlnet; i++)
        if (~s_lmask[i] < 1024u)
            for (h = s_lnet[i] + 1; h < (s_lnet[i] | ~s_lmask[i]); h++) if (h != s_lself[i]) np_ft_add(h);
}

static void np_ft_neighbour(uint32_t ip)
{
    int i;
    if ((ip & 0xFFu) == 0xFFu || (ip >> 28) == 0xEu) return;     /* broadcast / multicast entries */
    for (i = 0; i < s_nlnet; i++)
        if ((ip & s_lmask[i]) == s_lnet[i] && ip != s_lself[i] && ip != (s_lnet[i] | ~s_lmask[i])) {
            np_ft_add(ip);
            return;
        }
}

/* Every PC this one has already met on its local networks (its ARP table), asked first. On big virtual networks
 * (Radmin VPN 26.x.x.x/8, Hamachi 25.x.x.x/8: virtual network cards, so friends' PCs show up there) it is the
 * backup in case the broadcast is dropped; neither program has a command that lists peers. Only complete entries:
 * a sweep leaves hundreds of failed ones behind. */
static void np_ft_neighbours(void)
{
    if (!s_nlnet) return;
#ifdef _WIN32
    {
        typedef DWORD (WINAPI *GetIpNetTableFn)(void *, ULONG *, BOOL);
        typedef struct { DWORD idx, physlen; BYTE phys[8]; DWORD addr, type; } NpArpRow;   /* MIB_IPNETROW */
        HMODULE m = LoadLibraryA("iphlpapi.dll");
        GetIpNetTableFn get = m ? (GetIpNetTableFn)(void *)GetProcAddress(m, "GetIpNetTable") : NULL;
        ULONG size = 0;
        uint8_t *t = NULL;
        if (get && get(NULL, &size, FALSE) == ERROR_INSUFFICIENT_BUFFER && size && (t = (uint8_t *)malloc(size + 1024))) {
            size += 1024;
            if (get(t, &size, FALSE) == NO_ERROR) {
                DWORD n = *(DWORD *)t, i;
                const NpArpRow *r = (const NpArpRow *)(t + sizeof(DWORD));
                for (i = 0; i < n; i++) {                   /* 3 dynamic, 4 static, with a hardware address */
                    int mac = 0; DWORD k;
                    for (k = 0; k < r[i].physlen && k < 8; k++) mac |= r[i].phys[k];
                    if ((r[i].type == 3 || r[i].type == 4) && mac) np_ft_neighbour(ntohl(r[i].addr));
                }
            }
            free(t);
        }
        if (m) FreeLibrary(m);
    }
#else
    {
        FILE *f = fopen("/proc/net/arp", "r");
        char l[256];
        unsigned a, b, c, d, hw, flags;
        if (!f) return;
        while (fgets(l, sizeof l, f))                     /* "IP  HW-type  Flags ...": flag 0x2 = complete */
            if (sscanf(l, "%u.%u.%u.%u %x %x", &a, &b, &c, &d, &hw, &flags) == 6 && a < 256 && b < 256 && c < 256 &&
                d < 256 && (flags & 0x2))
                np_ft_neighbour(a << 24 | b << 16 | c << 8 | d);
        fclose(f);
    }
#endif
}

static void np_ft_tailscale_line(const char *l)
{
    unsigned a, b, c, d;
    if (sscanf(l, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255) return;
    if (strstr(l, "offline")) return;
    {
        uint32_t ip = a << 24 | b << 16 | c << 8 | d;
        if (np_is_tailscale(ip)) np_ft_add(ip);
    }
}

/* NetBird (`netbird status --detail`): every peer's "NetBird IP: a.b.c.d" line, and this PC's own
 * ("NetBird IP: a.b.c.d/16", harmless: the search ignores no answer). Its network is too big to ask address by
 * address and carries no broadcasts, so, as with Tailscale, the peers come from the program itself. */
static void np_ft_netbird_line(const char *l)
{
    unsigned a, b, c, d;
    const char *k = strstr(l, "NetBird IP:");
    if (!k || sscanf(k + 11, " %u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255) return;
    if (a == 127 || a == 0) return;
    np_ft_add(a << 24 | b << 16 | c << 8 | d);
}

/* Run a VPN's own program (hidden, at most 3 s) and hand each line of what it prints to `line`. exe: its name
 * (found on PATH); dir: its folder under Program Files on Windows, tried next. */
static void np_ft_ask(const char *exe, const char *dir, const char *args, void (*line)(const char *))
{
    char buf[32768];
    size_t len = 0;
    char *l, *nl;
#ifdef _WIN32
    char cmd[MAX_PATH + 80];
    const char *pf = getenv("ProgramFiles");
    int k;
    for (k = 0; k < 2 && !len; k++) {
        SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
        HANDLE rd, wr;
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        DWORD t0 = GetTickCount();
        if (k == 0) snprintf(cmd, sizeof cmd, "%s.exe %s", exe, args);
        else snprintf(cmd, sizeof cmd, "\"%s\\%s\\%s.exe\" %s", pf ? pf : "C:\\Program Files", dir, exe, args);
        if (!CreatePipe(&rd, &wr, &sa, 0)) return;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
        memset(&si, 0, sizeof si); si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = NULL;
        if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            CloseHandle(rd); CloseHandle(wr); continue;
        }
        CloseHandle(wr);
        for (;;) {                                  /* at most 3 s: never stuck on it */
            DWORD avail = 0, got = 0;
            if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) break;      /* it ended and the pipe is empty */
            if (avail && len + 1 < sizeof buf) {
                DWORD want = (DWORD)(sizeof buf - 1 - len);
                if (want > avail) want = avail;
                if (!ReadFile(rd, buf + len, want, &got, NULL)) break;
                len += got;
                continue;
            }
            if (GetTickCount() - t0 > 3000) { TerminateProcess(pi.hProcess, 1); break; }
            Sleep(10);
        }
        CloseHandle(rd); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
#else
    char cmd[256];
    FILE *p;
    (void)dir;
    snprintf(cmd, sizeof cmd, "timeout 3 %s %s 2>/dev/null", exe, args);
    p = popen(cmd, "r");
    if (!p) return;
    len = fread(buf, 1, sizeof buf - 1, p);
    pclose(p);
#endif
    buf[len] = 0;
    for (l = buf; l && *l; l = nl) {
        nl = strchr(l, '\n');
        if (nl) *nl++ = 0;
        line(l);
    }
}

static void np_ft_tailscale(void) { np_ft_ask("tailscale", "Tailscale", "status", np_ft_tailscale_line); }
static void np_ft_netbird(void) { np_ft_ask("netbird", "Netbird", "status --detail", np_ft_netbird_line); }

static void np_ft_local(SOCKET s)
{
#ifdef _WIN32
    INTERFACE_INFO ii[32];
    DWORD bytes = 0;
    int i;
    if (WSAIoctl(s, SIO_GET_INTERFACE_LIST, NULL, 0, ii, sizeof ii, &bytes, NULL, NULL) != 0) return;
    for (i = 0; i < (int)(bytes / sizeof ii[0]); i++) {
        if (!(ii[i].iiFlags & IFF_UP) || (ii[i].iiFlags & IFF_LOOPBACK)) continue;
        np_ft_net(ntohl(ii[i].iiAddress.AddressIn.sin_addr.s_addr), ntohl(ii[i].iiNetmask.AddressIn.sin_addr.s_addr));
    }
#else
    struct ifaddrs *ifs = NULL, *f;
    (void)s;
    if (getifaddrs(&ifs) != 0) return;
    for (f = ifs; f; f = f->ifa_next)
        if (f->ifa_addr && f->ifa_netmask && f->ifa_addr->sa_family == AF_INET)
            np_ft_net(ntohl(((const struct sockaddr_in *)f->ifa_addr)->sin_addr.s_addr),
                      ntohl(((const struct sockaddr_in *)f->ifa_netmask)->sin_addr.s_addr));
    freeifaddrs(ifs);
#endif
}

static void np_found(uint32_t ip, const uint8_t *b, int n)
{
    char name[33];
    int i;
    if (n < 53 || b[4] != T_HERE) return;
    memcpy(name, b + 21, 32); name[32] = 0;
    for (i = 0; i < s_nfound; i++) {
        if (s_found[i].ip == ip) return;
        if (name[0] && !strcmp(s_found[i].name, name)) {         /* the same PC on two networks: the LAN one is quicker */
            if (!np_is_home(s_found[i].ip) && np_is_home(ip)) s_found[i].ip = ip;
            return;
        }
    }
    if (s_nfound >= NP_FIND_MAX) return;
    s_found[s_nfound].ip = ip;
    snprintf(s_found[s_nfound].name, sizeof s_found[s_nfound].name, "%s", name);
    s_found[s_nfound].other_build = get64(b + 12) != np_build_id();
    s_found[s_nfound].busy = b[20] != 0;
    s_nfound++;
}

/* Read every answer waiting on the (non-blocking) search socket. */
static void np_find_drain(SOCKET s)
{
    uint8_t b[256];
    for (;;) {
        struct sockaddr_in from;
#ifdef _WIN32
        int fl = sizeof from;
#else
        socklen_t fl = sizeof from;
#endif
        int n = recvfrom(s, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        if (n < 0) {
#ifdef _WIN32
            if (WSAGetLastError() == WSAECONNRESET) continue;     /* an earlier packet's "port unreachable" */
#endif
            return;
        }
        if (n >= 12 && get32(b) == NP_MAGIC && b[5] == NP_VERSION) np_found(ntohl(from.sin_addr.s_addr), b, n);
    }
}

/* Wait up to `ms` for the socket to become readable (`rd`) or writable; answers are read as they come. */
static void np_find_wait(SOCKET s, int ms, int want_write)
{
    fd_set rd, wr;
    struct timeval tv;
    tv.tv_sec = 0; tv.tv_usec = ms * 1000;
    FD_ZERO(&rd); FD_SET(s, &rd);
    FD_ZERO(&wr); if (want_write) FD_SET(s, &wr);
    if (select((int)s + 1, &rd, want_write ? &wr : NULL, NULL, &tv) > 0 && FD_ISSET(s, &rd)) np_find_drain(s);
}

static DWORD WINAPI np_find_thread(LPVOID arg)
{
    SOCKET s;
    struct sockaddr_in a;
    uint8_t pk[20];
    int on = 1, round, i, sent = 0;
#ifdef _WIN32
    u_long nb = 1;
#else
    int nb = 1;
#endif
    (void)arg;
    s_nfound = 0; s_nft = 0; s_nlnet = 0;
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { InterlockedExchange(&s_find_state, 2); return 0; }
    memset(&a, 0, sizeof a); a.sin_family = AF_INET;
    bind(s, (struct sockaddr *)&a, sizeof a);
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on);
    /* Never wait on a send: on Linux a packet to an address with no PC behind it is held until its ARP request
     * fails, and a sweep of a home network fills the socket's buffer with them (sends then blocked for seconds and
     * the answers went unread). */
#ifdef _WIN32
    ioctlsocket(s, FIONBIO, &nb);
#else
    ioctl(s, FIONBIO, &nb);
#endif
    if (!s_ft) s_ft = (uint32_t *)malloc(NP_FIND_TARGETS * sizeof *s_ft);
    if (s_ft) {                                    /* the likely places first, the address-by-address sweep last */
        np_ft_add(0xFFFFFFFFu);
        np_ft_local(s);
        np_ft_neighbours();
        np_ft_tailscale();
        np_ft_netbird();
        {   /* developer switch: one more address to ask (a host bound to 127.0.0.1 on this PC) */
            const char *x = getenv("NHL_NETPLAY_FIND_ALSO");
            struct in_addr ia;
            if (x && inet_pton(AF_INET, x, &ia) == 1) np_ft_add(ntohl(ia.s_addr));
        }
        np_ft_sweep();
    }
    put32(pk, NP_MAGIC); pk[4] = T_FIND; pk[5] = NP_VERSION; pk[6] = pk[7] = 0; put32(pk + 8, 0); put64(pk + 12, np_build_id());
    for (round = 0; round < 3; round++) {
        uint32_t t0 = np_ms();
        for (i = 0; i < s_nft; i++) {
            struct sockaddr_in to;
            int r;
            memset(&to, 0, sizeof to);
            to.sin_family = AF_INET; to.sin_port = htons((unsigned short)s_find_port); to.sin_addr.s_addr = htonl(s_ft[i]);
            r = sendto(s, (const char *)pk, 20, 0, (struct sockaddr *)&to, sizeof to);
            if (r < 0) {                           /* buffer full: wait a little for room, then once more */
                if (np_ms() - t0 > 1500) break;    /* this round's sending time is up: skip the rest of the sweep */
                np_find_wait(s, 20, 1);
                r = sendto(s, (const char *)pk, 20, 0, (struct sockaddr *)&to, sizeof to);
            }
            if (r >= 0 && round == 0) sent++;
            if ((i & 63) == 63) np_find_drain(s);
        }
        t0 = np_ms();                              /* answers get their full time after the last send */
        while (np_ms() - t0 < 650) np_find_wait(s, 50, 0);
    }
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
    np_say("search: asked %d addresses (%d sent), %d host(s) answered", s_nft, sent, s_nfound);
    InterlockedExchange(&s_find_state, 2);
    return 0;
}

/* Start looking for hosts on `port` (nothing happens while a search runs). */
void netplay_find_start(int port)
{
#ifdef _WIN32
    static int wsa;
    if (!wsa) { WSADATA wd; WSAStartup(MAKEWORD(2, 2), &wd); wsa = 1; }
#endif
    if (s_find_state == 1) return;
    s_find_port = port;
    InterlockedExchange(&s_find_state, 1);
    if (!CreateThread(NULL, 0, np_find_thread, NULL, 0, NULL)) InterlockedExchange(&s_find_state, 0);
}

/* 1 while searching. 2 once, when it has ended: `addr` the host to join ("" when none can be), `msg` a line
 * for the player. 0 otherwise. */
int netplay_find_result(char *addr, size_t an, char *msg, size_t mn)
{
    int i, pick = -1, usable = 0;
    if (s_find_state != 2) return s_find_state == 1;
    InterlockedExchange(&s_find_state, 0);
    addr[0] = 0;
    for (i = 0; i < s_nfound; i++)
        if (!s_found[i].other_build && !s_found[i].busy) { usable++; if (pick < 0) pick = i; }
    if (pick >= 0) {
        uint32_t ip = s_found[pick].ip;
        snprintf(addr, an, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u);
        if (usable > 1) snprintf(msg, mn, "Found %d hosts - picked %s. Search again or type another", usable, s_found[pick].name[0] ? s_found[pick].name : addr);
        else snprintf(msg, mn, "Found %s - press JOIN LOBBY", s_found[pick].name[0] ? s_found[pick].name : addr);
    } else if (s_nfound && s_found[0].other_build)
        snprintf(msg, mn, "Found %s, but it runs another version of the game", s_found[0].name[0] ? s_found[0].name : "a host");
    else if (s_nfound)
        snprintf(msg, mn, "Found %s, but it already has a guest", s_found[0].name[0] ? s_found[0].name : "a host");
    else
        snprintf(msg, mn, "No host found. Is your friend hosting? You can type the address");
    return 2;
}

/* ── the lobby (F1 ONLINE tab: OPEN LOBBY / JOIN LOBBY) ───────────
 * Before an online game both games keep running offline while the players
 * meet here. The host's lobby listens on the online port (and answers SEARCH
 * FOR HOST); the guest knocks until the host lets it in; then both can chat.
 * No time limit: the lobby stays open until a player leaves it.
 * START GAME (host only) sends GO; the guest answers GOACK and restarts as
 * join, the host restarts as host when the answer arrives, and both meet at
 * frame 1 as before. Chat lines go one at a time, resent until acknowledged,
 * so none is lost or doubled. Either side gone for 6 s: the other is told. */
enum { T_LB_KNOCK = 0x50, T_LB_WELCOME, T_LB_NO, T_LB_PING, T_LB_CHAT, T_LB_ACK, T_LB_GO, T_LB_GOACK, T_LB_BYE };
enum { NP_LB_OFF, NP_LB_WAITING, NP_LB_TOGETHER, NP_LB_GO, NP_LB_CLOSED };
#define LB_CHAT_MAX 60
#define LB_LINES    32
#define LB_OUTQ     16
typedef struct { int who; char text[LB_CHAT_MAX + 1]; } LbLine;   /* who: 0 friend, 1 me, 2 the lobby */
static SOCKET s_lb_sock = INVALID_SOCKET;
static CRITICAL_SECTION s_lb_lock;
static int s_lb_lock_ready;
static volatile LONG s_lb_state, s_lb_stop, s_lb_done, s_lb_rev;
static int s_lb_host, s_lb_port, s_lb_bound;
static struct sockaddr_in s_lb_peer;
static int s_lb_have_peer;
static char s_lb_me[33], s_lb_peer_name[33], s_lb_target[64];
static uint32_t s_lb_id, s_lb_heard, s_lb_since, s_lb_rtt, s_lb_go_at;
static int s_lb_going;
static LbLine s_lb_lines[LB_LINES];
static unsigned s_lb_nlines;                       /* lines ever added; the newest LB_LINES are kept */
static char s_lb_out[LB_OUTQ][LB_CHAT_MAX + 1];
static unsigned s_lb_out_head, s_lb_out_n;
static uint32_t s_lb_out_seq, s_lb_in_seq;         /* seq of s_lb_out[head]; last one taken from the friend */
static char s_lb_note[96];
static unsigned s_lb_heard_n;                      /* the friend's messages ever taken (the pop-up) */
static char s_lb_heard_text[LB_CHAT_MAX + 1];
static int s_gc_on;                                /* the online game: chat on the game's socket */
static uint32_t s_gc_last;

static void lb_close_sock(SOCKET s)
{
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

/* under s_lb_lock */
static void lb_line(int who, const char *fmt, ...)
{
    LbLine *l = &s_lb_lines[s_lb_nlines % LB_LINES];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(l->text, sizeof l->text, fmt, ap);
    va_end(ap);
    l->who = who;
    if (who == 0) { memcpy(s_lb_heard_text, l->text, sizeof s_lb_heard_text); s_lb_heard_n++; }
    s_lb_nlines++;
    InterlockedIncrement(&s_lb_rev);
}

static void lb_send(int type, const uint8_t *body, int n)
{
    uint8_t b[128];
    if (!s_lb_have_peer || n > (int)sizeof b - 12) return;
    memset(b, 0, 12);
    put32(b, NP_MAGIC); b[4] = (uint8_t)type; b[5] = NP_VERSION; put32(b + 8, s_lb_id);
    if (n) memcpy(b + 12, body, (size_t)n);
    sendto(s_lb_sock, (const char *)b, 12 + n, 0, (const struct sockaddr *)&s_lb_peer, sizeof s_lb_peer);
}

static int lb_from_peer(const struct sockaddr_in *f)
{
    return s_lb_have_peer && f->sin_addr.s_addr == s_lb_peer.sin_addr.s_addr && f->sin_port == s_lb_peer.sin_port;
}

/* under s_lb_lock: a new friend (host) or the host let us in (guest) */
static void lb_together(const struct sockaddr_in *from, const char *name, uint32_t id)
{
    s_lb_peer = *from; s_lb_have_peer = 1;
    snprintf(s_lb_peer_name, sizeof s_lb_peer_name, "%s", name[0] ? name : "Your friend");
    {   char *q; for (q = s_lb_peer_name; *q; q++) if ((unsigned char)*q < 32 || (unsigned char)*q > 126) *q = '?'; }
    s_lb_id = id;
    s_lb_out_head = s_lb_out_n = 0; s_lb_out_seq = 1; s_lb_in_seq = 0;
    s_lb_heard = np_ms(); s_lb_note[0] = 0; s_lb_going = 0;
    InterlockedExchange(&s_lb_state, NP_LB_TOGETHER);
    lb_line(2, s_lb_host ? "%s joined the lobby" : "You are in %s's lobby", s_lb_peer_name);
    np_say("lobby: with %s (%s:%d)", s_lb_peer_name, inet_ntoa(from->sin_addr), ntohs(from->sin_port));
}

/* under s_lb_lock: the friend left or went quiet */
static void lb_lost(const char *why)
{
    if (s_lb_state != NP_LB_TOGETHER) return;
    lb_line(2, "%s %s", s_lb_peer_name, why);
    np_say("lobby: %s %s", s_lb_peer_name, why);
    s_lb_going = 0;
    if (s_lb_host) { s_lb_have_peer = 0; InterlockedExchange(&s_lb_state, NP_LB_WAITING); }
    else { snprintf(s_lb_note, sizeof s_lb_note, "%s %s", s_lb_peer_name, why); InterlockedExchange(&s_lb_state, NP_LB_CLOSED); }
}

static DWORD WINAPI np_lobby_thread(LPVOID arg)
{
    uint8_t b[256];
    uint32_t last_knock = 0, last_ping = 0, last_chat = 0, last_go = 0;
    (void)arg;
    while (!s_lb_stop) {
        uint32_t now = np_ms();
        fd_set rd;
        struct timeval tv = {0, 30000};
        EnterCriticalSection(&s_lb_lock);
        if (!s_lb_host && s_lb_state == NP_LB_WAITING && now - last_knock >= 300) {
            uint8_t k[40];
            memset(k, 0, sizeof k);
            put64(k, np_build_id()); memcpy(k + 8, s_lb_me, 32);
            lb_send(T_LB_KNOCK, k, 40);
            last_knock = now;
        }
        if (s_lb_state == NP_LB_TOGETHER) {
            if (now - last_ping >= 500) { uint8_t p[5]; put32(p, now); p[4] = 0; lb_send(T_LB_PING, p, 5); last_ping = now; }
            if (s_lb_out_n && now - last_chat >= 250) {
                const char *t = s_lb_out[s_lb_out_head];
                uint8_t c[4 + 1 + LB_CHAT_MAX];
                size_t len = strlen(t);
                put32(c, s_lb_out_seq); c[4] = (uint8_t)len; memcpy(c + 5, t, len);
                lb_send(T_LB_CHAT, c, 5 + (int)len);
                last_chat = now;
            }
            if (s_lb_host && s_lb_going && now - last_go >= 100) {
                lb_send(T_LB_GO, NULL, 0); last_go = now;
                if (now - s_lb_go_at > 3000) {
                    s_lb_going = 0;
                    lb_line(2, "%s did not answer: try START GAME again", s_lb_peer_name);
                }
            }
            if (now - s_lb_heard > 6000) lb_lost("went quiet (left, or the network dropped)");
        }
        LeaveCriticalSection(&s_lb_lock);
        FD_ZERO(&rd); FD_SET(s_lb_sock, &rd);
        if (select((int)s_lb_sock + 1, &rd, NULL, NULL, &tv) <= 0) continue;
        for (;;) {
            struct sockaddr_in from;
#ifdef _WIN32
            int fl = sizeof from;
            u_long avail = 0;
#else
            socklen_t fl = sizeof from;
            int avail = 0;
#endif
            int n = recvfrom(s_lb_sock, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &fl);
            if (n < 12) break;
            now = np_ms();
            if (get32(b) == NP_MAGIC && b[5] == NP_VERSION) {
                EnterCriticalSection(&s_lb_lock);
                if (lb_from_peer(&from) && get32(b + 8) == s_lb_id) s_lb_heard = now;
                switch (b[4]) {
                case T_FIND:                                    /* SEARCH FOR HOST: a lobby is a host */
                    if (s_lb_host && n >= 20) {
                        uint8_t h[53];
                        memset(h, 0, sizeof h);
                        put32(h, NP_MAGIC); h[4] = T_HERE; h[5] = NP_VERSION;
                        put64(h + 12, np_build_id()); h[20] = s_lb_have_peer ? 1 : 0;
                        memcpy(h + 21, s_lb_me, 32);
                        sendto(s_lb_sock, (const char *)h, sizeof h, 0, (const struct sockaddr *)&from, sizeof from);
                    }
                    break;
                case T_LB_KNOCK:
                    if (!s_lb_host || n < 52) break;
                    {
                        char name[33];
                        uint8_t r[33];
                        memcpy(name, b + 20, 32); name[32] = 0;
                        if (get64(b + 12) != np_build_id() || (s_lb_have_peer && !lb_from_peer(&from))) {
                            struct sockaddr_in keep = s_lb_peer; int had = s_lb_have_peer;
                            uint8_t no[1];
                            no[0] = get64(b + 12) != np_build_id() ? 1 : 2;
                            s_lb_peer = from; s_lb_have_peer = 1;
                            lb_send(T_LB_NO, no, 1);
                            s_lb_peer = keep; s_lb_have_peer = had;
                            break;
                        }
                        if (!s_lb_have_peer) lb_together(&from, name, (uint32_t)(GetTickCount64() * 2654435761u) | 1u);
                        memset(r, 0, sizeof r); memcpy(r, s_lb_me, 32);
                        lb_send(T_LB_WELCOME, r, 33);
                    }
                    break;
                case T_LB_WELCOME:
                    if (s_lb_host || n < 44 || s_lb_state != NP_LB_WAITING) break;
                    if (from.sin_addr.s_addr != s_lb_peer.sin_addr.s_addr) break;
                    { char name[33]; memcpy(name, b + 12, 32); name[32] = 0; lb_together(&from, name, get32(b + 8)); }
                    break;
                case T_LB_NO:
                    if (s_lb_host || n < 13 || s_lb_state != NP_LB_WAITING) break;
                    snprintf(s_lb_note, sizeof s_lb_note, b[12] == 1 ? "The host runs another version of the game"
                                                                     : "The host already has a friend in the lobby");
                    np_say("lobby: refused (%s)", s_lb_note);
                    InterlockedExchange(&s_lb_state, NP_LB_CLOSED);
                    InterlockedIncrement(&s_lb_rev);
                    break;
                case T_LB_PING:
                    if (!lb_from_peer(&from) || get32(b + 8) != s_lb_id || n < 17) break;
                    if (b[16] == 0) { uint8_t p[5]; memcpy(p, b + 12, 4); p[4] = 1; lb_send(T_LB_PING, p, 5); }
                    else { uint32_t r = now - get32(b + 12); if (r != s_lb_rtt) { s_lb_rtt = r; InterlockedIncrement(&s_lb_rev); } }
                    break;
                case T_LB_CHAT:
                    if (!lb_from_peer(&from) || get32(b + 8) != s_lb_id || n < 17 || s_lb_state != NP_LB_TOGETHER) break;
                    {
                        uint32_t seq = get32(b + 12);
                        int len = b[16];
                        uint8_t a[4];
                        if (len > LB_CHAT_MAX || 17 + len > n) break;
                        if (seq == s_lb_in_seq + 1) {
                            char t[LB_CHAT_MAX + 1];
                            int i;
                            memcpy(t, b + 17, (size_t)len); t[len] = 0;
                            for (i = 0; i < len; i++) if ((unsigned char)t[i] < 32 || (unsigned char)t[i] > 126) t[i] = '?';
                            lb_line(0, "%s", t);
                            s_lb_in_seq = seq;
                        }
                        if (seq <= s_lb_in_seq) { put32(a, seq); lb_send(T_LB_ACK, a, 4); }
                    }
                    break;
                case T_LB_ACK:
                    if (!lb_from_peer(&from) || get32(b + 8) != s_lb_id || n < 16) break;
                    if (s_lb_out_n && get32(b + 12) == s_lb_out_seq) {
                        s_lb_out_head = (s_lb_out_head + 1) % LB_OUTQ; s_lb_out_n--; s_lb_out_seq++;
                        last_chat = 0;
                    }
                    break;
                case T_LB_GO:
                    if (s_lb_host || !lb_from_peer(&from) || get32(b + 8) != s_lb_id) break;
                    { int i; for (i = 0; i < 3; i++) lb_send(T_LB_GOACK, NULL, 0); }
                    if (s_lb_state != NP_LB_GO) {
                        np_say("lobby: the host started the game");
                        InterlockedExchange(&s_lb_state, NP_LB_GO);
                        InterlockedIncrement(&s_lb_rev);
                    }
                    break;
                case T_LB_GOACK:
                    if (!s_lb_host || !s_lb_going || !lb_from_peer(&from) || get32(b + 8) != s_lb_id) break;
                    s_lb_going = 0;
                    np_say("lobby: %s is starting too", s_lb_peer_name);
                    InterlockedExchange(&s_lb_state, NP_LB_GO);
                    InterlockedIncrement(&s_lb_rev);
                    break;
                case T_LB_BYE:
                    if (!lb_from_peer(&from) || get32(b + 8) != s_lb_id) break;
                    lb_lost(s_lb_host ? "left the lobby" : "closed the lobby");
                    break;
                }
                LeaveCriticalSection(&s_lb_lock);
            }
#ifdef _WIN32
            if (ioctlsocket(s_lb_sock, FIONREAD, &avail) != 0 || !avail) break;
#else
            if (ioctl(s_lb_sock, FIONREAD, &avail) != 0 || !avail) break;
#endif
        }
    }
    InterlockedExchange(&s_lb_done, 1);
    return 0;
}

/* Open the lobby: host on `port`, or knock on `addr`:`port`. `name`: the player's name ("" = this PC's name).
 * 0 when it cannot (why: netplay_lobby_status). */
int netplay_lobby_open(int host, const char *addr, int port, const char *name)
{
    struct sockaddr_in a;
    const char *v;
#ifdef _WIN32
    static int wsa;
    if (!wsa) { WSADATA wd; WSAStartup(MAKEWORD(2, 2), &wd); wsa = 1; }
#endif
    if (!s_lb_lock_ready) { InitializeCriticalSection(&s_lb_lock); s_lb_lock_ready = 1; }
    if (s_lb_state != NP_LB_OFF) return 1;
    s_lb_note[0] = 0;
    s_lb_host = host; s_lb_port = port; s_lb_have_peer = 0; s_lb_id = 0; s_lb_rtt = 0;
    s_lb_nlines = 0; s_lb_out_head = s_lb_out_n = 0; s_lb_going = 0;
    memset(s_lb_me, 0, sizeof s_lb_me);
    if (name && *name) snprintf(s_lb_me, sizeof s_lb_me, "%s", name);
    else if (gethostname(s_lb_me, 32) != 0) snprintf(s_lb_me, sizeof s_lb_me, "Player");
    s_lb_me[32] = 0;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    if (!host) {
        struct addrinfo hints, *res = NULL;
        char ps[16];
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
        snprintf(ps, sizeof ps, "%d", port);
        if (getaddrinfo(addr, ps, &hints, &res) != 0 || !res) {
            snprintf(s_lb_note, sizeof s_lb_note, "Cannot find the address %s", addr);
            InterlockedIncrement(&s_lb_rev);
            return 0;
        }
        memcpy(&s_lb_peer, res->ai_addr, sizeof s_lb_peer);
        freeaddrinfo(res);
        s_lb_have_peer = 1;
        snprintf(s_lb_target, sizeof s_lb_target, "%s", addr);
    }
    s_lb_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_lb_sock == INVALID_SOCKET) { snprintf(s_lb_note, sizeof s_lb_note, "No network (error %d)", NP_SOCKERR()); return 0; }
#ifndef _WIN32
    fcntl(s_lb_sock, F_SETFD, FD_CLOEXEC);
#endif
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    v = getenv("NHL_NETPLAY_BIND");                    /* developer switch: e.g. 127.0.0.1 for a test on one PC */
    if (v && *v) inet_pton(AF_INET, v, &a.sin_addr);
    a.sin_port = htons((unsigned short)port);          /* the guest too, when it can: the online game uses it next */
    s_lb_bound = port;
    if (bind(s_lb_sock, (struct sockaddr *)&a, sizeof a) != 0) {
        if (host) {
            snprintf(s_lb_note, sizeof s_lb_note, "Port %d is in use on this PC: pick another (both players)", port);
            lb_close_sock(s_lb_sock); s_lb_sock = INVALID_SOCKET;
            InterlockedIncrement(&s_lb_rev);
            return 0;
        }
        a.sin_port = 0; s_lb_bound = 0;
        bind(s_lb_sock, (struct sockaddr *)&a, sizeof a);
    }
    s_lb_since = np_ms();
    s_lb_stop = 0; s_lb_done = 0;
    InterlockedExchange(&s_lb_state, NP_LB_WAITING);
    InterlockedIncrement(&s_lb_rev);
    if (!CreateThread(NULL, 0, np_lobby_thread, NULL, 0, NULL)) {
        lb_close_sock(s_lb_sock); s_lb_sock = INVALID_SOCKET;
        InterlockedExchange(&s_lb_state, NP_LB_OFF);
        return 0;
    }
    if (host) np_say("lobby: open on UDP %d", port); else np_say("lobby: knocking on %s:%d", addr, port);
    return 1;
}

/* Leave the lobby; tell = say goodbye to the friend first. */
void netplay_lobby_close(int tell)
{
    int i;
    if (s_lb_state == NP_LB_OFF) return;
    if (tell) { EnterCriticalSection(&s_lb_lock); for (i = 0; i < 3; i++) lb_send(T_LB_BYE, NULL, 0); LeaveCriticalSection(&s_lb_lock); }
    InterlockedExchange(&s_lb_stop, 1);
    for (i = 0; i < 100 && !s_lb_done; i++) Sleep(5);
    lb_close_sock(s_lb_sock); s_lb_sock = INVALID_SOCKET;
    s_lb_have_peer = 0;
    InterlockedExchange(&s_lb_state, NP_LB_OFF);
    InterlockedIncrement(&s_lb_rev);
    np_say("lobby: closed");
}

int netplay_lobby_state(void) { return (int)s_lb_state; }
/* the friend's name once in the lobby together, else "" */
const char *netplay_lobby_friend(void) { return s_gc_on || s_lb_state == NP_LB_TOGETHER || s_lb_state == NP_LB_GO ? s_lb_peer_name : ""; }
int netplay_lobby_host(void) { return s_gc_on ? s_mode == NP_HOST : s_lb_host; }
/* 1: the online game has a chat (the ONLINE tab shows it) */
int netplay_chat_on(void) { return s_gc_on; }
/* The friend's messages so far (count) and the newest; for the pop-up over the game. */
unsigned netplay_chat_heard(char *text, size_t tn)
{
    unsigned n;
    if (!s_lb_lock_ready) { if (tn) text[0] = 0; return 0; }
    EnterCriticalSection(&s_lb_lock);
    n = s_lb_heard_n;
    snprintf(text, tn, "%s", s_lb_heard_text);
    LeaveCriticalSection(&s_lb_lock);
    return n;
}
unsigned netplay_lobby_rev(void) { return (unsigned)s_lb_rev; }
int netplay_lobby_starting(void) { return s_lb_going; }

void netplay_lobby_status(char *out, size_t n)
{
    if (!s_lb_lock_ready) { snprintf(out, n, "%s", s_lb_note); return; }
    if (s_gc_on) {
        if (s_gone) snprintf(out, n, "%s left the game", s_lb_peer_name);
        else if (!s_connected) snprintf(out, n, "Waiting for %s ...", s_lb_peer_name);
        else snprintf(out, n, "Online game  -  ping %d ms", s_rtt_ms);
        return;
    }
    EnterCriticalSection(&s_lb_lock);
    switch (s_lb_state) {
    case NP_LB_WAITING:
        if (s_lb_host) snprintf(out, n, "Lobby open on port %d - waiting for your friend", s_lb_port);
        else if (np_ms() - s_lb_since < 5000) snprintf(out, n, "Knocking on %s ...", s_lb_target);
        else snprintf(out, n, "No answer from %s yet - has your friend opened the lobby?", s_lb_target);
        break;
    case NP_LB_TOGETHER:
        if (s_lb_going) snprintf(out, n, "Starting the game ...");
        else snprintf(out, n, "%s  -  ping %u ms", s_lb_host ? "In your lobby" : "Your host", (unsigned)s_lb_rtt);
        break;
    case NP_LB_GO: snprintf(out, n, "Starting the game ..."); break;
    default: snprintf(out, n, "%s", s_lb_note[0] ? s_lb_note : "Not in a lobby"); break;
    }
    LeaveCriticalSection(&s_lb_lock);
}

/* Chat line `back` places from the newest (0 = newest). who: 0 friend, 1 me, 2 the lobby. 0 when none. */
int netplay_lobby_line(int back, int *who, char *name, size_t nn, char *text, size_t tn)
{
    int ok = 0;
    if (!s_lb_lock_ready) return 0;
    EnterCriticalSection(&s_lb_lock);
    if (back >= 0 && (unsigned)back < s_lb_nlines && back < LB_LINES) {
        const LbLine *l = &s_lb_lines[(s_lb_nlines - 1 - (unsigned)back) % LB_LINES];
        *who = l->who;
        snprintf(name, nn, "%s", l->who == 1 ? "You" : l->who == 0 ? s_lb_peer_name : "Lobby");
        snprintf(text, tn, "%s", l->text);
        ok = 1;
    }
    LeaveCriticalSection(&s_lb_lock);
    return ok;
}

/* Send a chat line. 0: nobody to send it to, or too many waiting. */
int netplay_lobby_say(const char *text)
{
    char t[LB_CHAT_MAX + 1];
    int i, ok = 0;
    snprintf(t, sizeof t, "%s", text);
    for (i = 0; t[i]; i++) if ((unsigned char)t[i] < 32 || (unsigned char)t[i] > 126) t[i] = '?';
    if (!t[0] || !s_lb_lock_ready) return 0;
    EnterCriticalSection(&s_lb_lock);
    if ((s_lb_state == NP_LB_TOGETHER || (s_gc_on && s_connected && !s_gone)) && s_lb_out_n < LB_OUTQ) {
        memcpy(s_lb_out[(s_lb_out_head + s_lb_out_n) % LB_OUTQ], t, sizeof t);
        s_lb_out_n++;
        lb_line(1, "%s", t);
        ok = 1;
    }
    LeaveCriticalSection(&s_lb_lock);
    return ok;
}

/* Host: START GAME. 0 when there is no friend in the lobby. */
int netplay_lobby_go(void)
{
    int ok = 0;
    if (!s_lb_lock_ready) return 0;
    EnterCriticalSection(&s_lb_lock);
    if (s_lb_host && s_lb_state == NP_LB_TOGETHER && !s_lb_going) {
        s_lb_going = 1; s_lb_go_at = np_ms();
        np_say("lobby: starting the game with %s", s_lb_peer_name);
        InterlockedIncrement(&s_lb_rev);
        ok = 1;
    }
    LeaveCriticalSection(&s_lb_lock);
    return ok;
}

/* After GO: the friend's address as the lobby saw it, and whether this PC's lobby had the online port itself. */
void netplay_lobby_peer(char *ip, size_t n, int *port, int *bound_port)
{
    inet_ntop(AF_INET, &s_lb_peer.sin_addr, ip, n);
    *port = ntohs(s_lb_peer.sin_port);
    *bound_port = s_lb_bound;
}

/* ── chat during the online game ───────────────────────────────────
 * The lobby's lines, queue and names, sent on the game's socket with the session in the header: T_CHAT
 * (seq, length, text) is resent every 250 ms until T_CHAT_ACK, one at a time, as in the lobby. The game's
 * lockstep never sees it. NHL_NETPLAY_NAME / NHL_NETPLAY_FRIEND: the names from the lobby. */
static void gc_init(void)
{
    const char *v;
    char *q;
    if (s_mode != NP_HOST && s_mode != NP_JOIN) return;
    if (!s_lb_lock_ready) { InitializeCriticalSection(&s_lb_lock); s_lb_lock_ready = 1; }
    memset(s_lb_me, 0, sizeof s_lb_me);
    v = getenv("NHL_NETPLAY_NAME");
    if (v && *v) snprintf(s_lb_me, sizeof s_lb_me, "%s", v);
    else if (gethostname(s_lb_me, 32) != 0) snprintf(s_lb_me, sizeof s_lb_me, "Player");
    s_lb_me[32] = 0;
    v = getenv("NHL_NETPLAY_FRIEND");
    snprintf(s_lb_peer_name, sizeof s_lb_peer_name, "%s", v && *v ? v : "Your friend");
    for (q = s_lb_peer_name; *q; q++) if ((unsigned char)*q < 32 || (unsigned char)*q > 126) *q = '?';
    s_lb_nlines = 0; s_lb_out_head = s_lb_out_n = 0; s_lb_out_seq = 1; s_lb_in_seq = 0;
    EnterCriticalSection(&s_lb_lock);
    lb_line(2, "Online game with %s", s_lb_peer_name);
    LeaveCriticalSection(&s_lb_lock);
    s_gc_on = 1;
}

static void gc_tick(void)
{
    uint32_t now;
    if (!s_gc_on || !s_connected || s_gone) return;
    now = np_ms();
    EnterCriticalSection(&s_lb_lock);
    if (s_lb_out_n && now - s_gc_last >= 250) {
        const char *t = s_lb_out[s_lb_out_head];
        uint8_t c[17 + LB_CHAT_MAX];
        size_t len = strlen(t);
        np_hdr(c, T_CHAT); put32(c + 12, s_lb_out_seq); c[16] = (uint8_t)len; memcpy(c + 17, t, len);
        np_send(c, 17 + (int)len);
        s_gc_last = now;
    }
    LeaveCriticalSection(&s_lb_lock);
}

static void gc_recv(const uint8_t *b, int n)
{
    if (!s_gc_on || !s_connected || n < 16 || get32(b + 8) != s_session) return;
    EnterCriticalSection(&s_lb_lock);
    if (b[4] == T_CHAT && n >= 17) {
        uint32_t seq = get32(b + 12);
        int len = b[16];
        if (len <= LB_CHAT_MAX && 17 + len <= n) {
            uint8_t a[16];
            if (seq == s_lb_in_seq + 1) {
                char t[LB_CHAT_MAX + 1];
                int i;
                memcpy(t, b + 17, (size_t)len); t[len] = 0;
                for (i = 0; i < len; i++) if ((unsigned char)t[i] < 32 || (unsigned char)t[i] > 126) t[i] = '?';
                lb_line(0, "%s", t);
                s_lb_in_seq = seq;
            }
            if (seq <= s_lb_in_seq) { np_hdr(a, T_CHAT_ACK); put32(a + 12, seq); np_send(a, 16); }
        }
    } else if (b[4] == T_CHAT_ACK) {
        if (s_lb_out_n && get32(b + 12) == s_lb_out_seq) {
            s_lb_out_head = (s_lb_out_head + 1) % LB_OUTQ; s_lb_out_n--; s_lb_out_seq++;
            s_gc_last = 0;
        }
    }
    LeaveCriticalSection(&s_lb_lock);
}

/* The connection screen (the renderers draw it, ui/nhl_ui.c nui_netlost): 0 nothing to show; 1 the game waits for the
 * other player (waited / left: seconds waited, seconds before it gives up); 2 the other player left (or never came
 * back) and the player has not answered yet. name: the friend's name. */
int netplay_conn_screen(char *name, size_t n, int *waited, int *left)
{
    uint32_t now = np_ms(), t0 = (uint32_t)s_wait_t0;
    if (s_mode != NP_HOST && s_mode != NP_JOIN) return 0;
    if (name && n) snprintf(name, n, "%s", strcmp(s_lb_peer_name, "Your friend") ? s_lb_peer_name : "");   /* "": the screen says "your friend" */
    if (s_gone) return s_gone_ack ? 0 : 2;
    if (!t0) return 0;
    if (waited) *waited = (int)((now - t0) / 1000u);
    if (left) { int32_t l = (int32_t)((uint32_t)s_wait_end - now); *left = l > 0 ? (l + 999) / 1000 : 0; }
    return 1;
}
/* The player's answer. Waiting: 1 keep waiting, 2 stop waiting. Left: 1 play on alone (the friend's pads neutral). */
void netplay_conn_choice(int c)
{
    if (s_gone) { if (c == 1) { InterlockedExchange(&s_gone_ack, 1); SetEvent(s_wake); } return; }
    if (c == 1) InterlockedExchange(&s_ui_more, 1);
    else if (c == 2) InterlockedExchange(&s_ui_stop, 1);
    SetEvent(s_wake);
}
