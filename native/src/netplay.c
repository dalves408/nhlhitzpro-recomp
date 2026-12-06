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
enum { T_HELLO = 1, T_HELLO_ACK, T_JOIN, T_WELCOME, T_INPUT, T_BYE, T_SAVE_REQ, T_SAVE_DATA, T_SAVE_DONE, T_FIND = 0x40, T_HERE };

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
                    np_say("guest %s joined: round trip %d ms, input delay %d frames, session %08x",
                           inet_ntoa(from.sin_addr), s_rtt_ms, s_D, s_session);
                    s_connected_at = np_ms();
                    InterlockedExchange(&s_connected, 1);
                    SetEvent(s_wake);
                }
                { uint8_t h[24]; np_hdr(h, T_WELCOME); put32(h + 12, s_seed); h[16] = (uint8_t)s_D; h[17] = (uint8_t)s_remote_mask; np_send(h, 18); }
                break;
            case T_WELCOME:
                if (s_mode != NP_JOIN || n < 18 || s_connected) break;
                s_session = get32(b + 8);
                s_seed = get32(b + 12); s_seed_set = 1;
                s_D = b[16];
                s_local_mask = b[17]; s_remote_mask = 1u;     /* host owns port 1 */
                np_prefill();
                np_say("joined: round trip %d ms, input delay %d frames, session %08x", s_rtt_ms, s_D, s_session);
                s_connected_at = np_ms();
                InterlockedExchange(&s_connected, 1);
                sv_request();
                SetEvent(s_wake);
                break;
            case T_INPUT:
                if (!s_connected || get32(b + 8) != s_session) break;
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
            case T_BYE:
                if (s_connected && get32(b + 8) == s_session) {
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

    np_send_input();
    t0 = last_send = np_ms();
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
        if (np_ms() - t0 > 10000) {
            np_say("no input from the other player for 10 s: session over");
            InterlockedExchange(&s_gone, 1);
        }
    }
    if (said) np_say("going again at frame %u after %u ms", f, np_ms() - t0);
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
int netplay_pad(unsigned port, uint8_t *g, uint32_t *packet)
{
    if (!netplay_on() || port >= NP_PORTS) return 0;
    if (!((s_local_mask | s_remote_mask) & (1u << port))) { memset(g, 0, NP_PAD); *packet = s_frame; return 1; }
    EnterCriticalSection(&s_lock);
    if (s_tag[s_frame % NP_RING][port] == s_frame) memcpy(g, s_in[s_frame % NP_RING][port], NP_PAD);
    else memset(g, 0, NP_PAD);
    LeaveCriticalSection(&s_lock);
    *packet = s_frame;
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
 * ZeroTier or Hamachi often drop broadcasts); and every Tailscale peer
 * ("tailscale status", when Tailscale is installed). A hosting game answers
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
static void np_ft_add(uint32_t ip) { if (s_nft < NP_FIND_TARGETS) s_ft[s_nft++] = ip; }

/* A local network: its broadcast address, and every address in it when it is small. */
static void np_ft_net(uint32_t addr, uint32_t mask)
{
    uint32_t net = addr & mask, bc = net | ~mask, h;
    if ((addr >> 24) == 127u || (addr >> 16) == (169u << 8 | 254u) || !addr) return;
    if (mask == 0xFFFFFFFFu) return;
    np_ft_add(bc);
    if (~mask < 1024u)
        for (h = net + 1; h < bc; h++) if (h != addr) np_ft_add(h);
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

static void np_ft_tailscale(void)
{
    char buf[32768];
    size_t len = 0;
    char *l, *nl;
#ifdef _WIN32
    static const char *const cmds[] = { "tailscale.exe status", NULL };
    char alt[MAX_PATH + 40];
    const char *pf = getenv("ProgramFiles");
    int k;
    snprintf(alt, sizeof alt, "\"%s\\Tailscale\\tailscale.exe\" status", pf ? pf : "C:\\Program Files");
    for (k = 0; k < 2 && !len; k++) {
        SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
        HANDLE rd, wr;
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        char cmd[MAX_PATH + 60];
        DWORD t0 = GetTickCount();
        snprintf(cmd, sizeof cmd, "%s", k == 0 ? cmds[0] : alt);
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
    FILE *p = popen("timeout 3 tailscale status 2>/dev/null", "r");
    if (!p) return;
    len = fread(buf, 1, sizeof buf - 1, p);
    pclose(p);
#endif
    buf[len] = 0;
    for (l = buf; l && *l; l = nl) {
        nl = strchr(l, '\n');
        if (nl) *nl++ = 0;
        np_ft_tailscale_line(l);
    }
}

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
            if (np_is_tailscale(s_found[i].ip) && !np_is_tailscale(ip)) s_found[i].ip = ip;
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

static DWORD WINAPI np_find_thread(LPVOID arg)
{
    SOCKET s;
    struct sockaddr_in a;
    uint8_t pk[20], b[256];
    int on = 1, round, i;
    (void)arg;
    s_nfound = 0; s_nft = 0;
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { InterlockedExchange(&s_find_state, 2); return 0; }
    memset(&a, 0, sizeof a); a.sin_family = AF_INET;
    bind(s, (struct sockaddr *)&a, sizeof a);
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on);
    if (!s_ft) s_ft = (uint32_t *)malloc(NP_FIND_TARGETS * sizeof *s_ft);
    if (s_ft) {
        np_ft_add(0xFFFFFFFFu);
        np_ft_local(s);
        np_ft_tailscale();
        {   /* developer switch: one more address to ask (a host bound to 127.0.0.1 on this PC) */
            const char *x = getenv("NHL_NETPLAY_FIND_ALSO");
            struct in_addr ia;
            if (x && inet_pton(AF_INET, x, &ia) == 1) np_ft_add(ntohl(ia.s_addr));
        }
    }
    put32(pk, NP_MAGIC); pk[4] = T_FIND; pk[5] = NP_VERSION; pk[6] = pk[7] = 0; put32(pk + 8, 0); put64(pk + 12, np_build_id());
    for (round = 0; round < 3; round++) {
        uint32_t t0 = np_ms();
        for (i = 0; i < s_nft; i++) {
            struct sockaddr_in to;
            memset(&to, 0, sizeof to);
            to.sin_family = AF_INET; to.sin_port = htons((unsigned short)s_find_port); to.sin_addr.s_addr = htonl(s_ft[i]);
            sendto(s, (const char *)pk, 20, 0, (struct sockaddr *)&to, sizeof to);
        }
        while (np_ms() - t0 < 650) {
            fd_set rd;
            struct timeval tv = {0, 50000};
            FD_ZERO(&rd); FD_SET(s, &rd);
            if (select((int)s + 1, &rd, NULL, NULL, &tv) <= 0) continue;
            {
                struct sockaddr_in from;
#ifdef _WIN32
                int fl = sizeof from;
#else
                socklen_t fl = sizeof from;
#endif
                int n = recvfrom(s, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &fl);
                if (n >= 12 && get32(b) == NP_MAGIC && b[5] == NP_VERSION) np_found(ntohl(from.sin_addr.s_addr), b, n);
            }
        }
    }
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
    np_say("search: asked %d addresses, %d host(s) answered", s_nft, s_nfound);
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
        else snprintf(msg, mn, "Found %s - press START ONLINE", s_found[pick].name[0] ? s_found[pick].name : addr);
    } else if (s_nfound && s_found[0].other_build)
        snprintf(msg, mn, "Found %s, but it runs another version of the game", s_found[0].name[0] ? s_found[0].name : "a host");
    else if (s_nfound)
        snprintf(msg, mn, "Found %s, but it already has a guest", s_found[0].name[0] ? s_found[0].name : "a host");
    else
        snprintf(msg, mn, "No host found. Is your friend hosting? You can type the address");
    return 2;
}
