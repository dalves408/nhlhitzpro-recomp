/* online_menu.c -- the F1 menu's ONLINE tab (see online_menu.h).
 *
 * Rows:   Play as (Host / Join), Your name, Players on this PC (1-3), Host's address (Join only), Port,
 *         Your address (shown), Status (shown)
 * Buttons: Join: SEARCH FOR HOST, JOIN LOBBY, CLOSE MENU; Host: OPEN LOBBY, CLOSE MENU;
 *          LEAVE ONLINE while an online game runs.
 * The lobby page (netplay.c netplay_lobby_*): the game keeps running offline while the players meet and chat:
 * up to 4 players on up to 4 PCs (couch players count). Cards P1..P4, the chat, Message. Buttons: START GAME (host only), LEAVE LOBBY, CLOSE MENU.
 * START GAME restarts both games into the online game; om_poll (called every frame by both backends) does the
 * restart, so the guest goes along even with its menu closed. The lobby has no time limit.
 * The input delay is not a setting: netplay.c picks the least the ping allows.
 *
 * settings.ini [online]: role = 0 host / 1 join, name = text (empty: the PC's name), players = 1..3, address = text,
 * port = 1..65535.
 *
 * The online game itself is a restart with the netplay switches (netplay.c) in this process's environment:
 *   host:  NHL_NETPLAY=host:<port>, NHL_NETPLAY_GUESTS=<slot:ports:ip:port of each guest's lobby> (this PC sends
 *          first, so its firewall or router lets the guests' packets back in);
 *   join:  NHL_NETPLAY=join:<host>:<port>, NHL_NETPLAY_SLOT=<1..3>, NHL_NETPLAY_LOCALPORT=<port> when the lobby had it;
 *   both:  NHL_NETPLAY_PORTS=<this PC's game ports, hex>, NHL_NETPLAY_NAMES=<a|b|c|d, one per port>.
 * SEARCH FOR HOST (netplay_find_start) asks the local networks, VPNs and Tailscale peers on the port, and puts the
 * host it finds in the address row; an open lobby answers it.
 * Leaving clears them, and what main.c / main_linux.c set because of them, and restarts the game offline. */
#include "online_menu.h"
#include "phone_chat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <ctype.h>
#include <math.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

extern int  netplay_on(void);
extern void netplay_status(char *out, size_t n);
extern int  netplay_local_addrs(char *out, size_t n);
extern void netplay_find_start(int port);
extern int  netplay_find_result(char *addr, size_t an, char *msg, size_t mn);
extern int  netplay_lobby_open(int host, const char *addr, int port, const char *name, int players);
extern const char *netplay_lobby_friend(void);
extern void netplay_lobby_close(int tell);
extern int  netplay_lobby_state(void);
extern int  netplay_lobby_host(void);
extern unsigned netplay_lobby_rev(void);
extern int  netplay_lobby_starting(void);
extern void netplay_lobby_status(char *out, size_t n);
extern int  netplay_lobby_line(int back, int *who, char *name, size_t nn, char *text, size_t tn);
extern int  netplay_lobby_say(const char *text);
extern int  netplay_lobby_go(void);
extern void netplay_lobby_plan(char *guests, size_t gn, char *host_ip, size_t hn, int *host_port, unsigned *ports,
                               int *slot, char *names, size_t nn, int *bound_port);
extern int  netplay_lobby_seats(char names[][33], int *players, int *rtt, int *you, int max);
extern int  netplay_chat_on(void);
extern unsigned netplay_chat_heard(char *name, size_t nn, char *text, size_t tn);
enum { LB_OFF, LB_WAITING, LB_TOGETHER, LB_GO, LB_CLOSED };   /* netplay.c NP_LB_* */

enum { R_ROLE, R_NAME, R_PLAYERS, R_ADDR, R_PORT, R_MINE, R_STATUS, R_ROWS };
enum { BK_SEARCH, BK_START, BK_CLOSE };             /* buttons; Host has no SEARCH */
static int s_role;
static int s_players = 1;                           /* players on this PC: 1..3 */
static int nbut(void) { return s_role ? 3 : 2; }
static int bk(int sel) { return sel < R_ROWS ? -1 : sel - R_ROWS + (s_role ? 0 : 1); }
static int bsel(int kind) { return R_ROWS + kind - (s_role ? 0 : 1); }
static int s_searching;
/* the ONLINE tab while online: SEARCH is gone, so the buttons are LEAVE ONLINE, CLOSE MENU */
static int nbut_now(void) { return s_role && !netplay_on() ? 3 : 2; }
/* rows the cursor skips: the shown-only ones, and the address when hosting (the friend comes to us) */
static int skip_row(int r) { return r == R_MINE || r == R_STATUS || (r == R_ADDR && !s_role); }

/* The lobby page: Status, LB_SHOWN chat lines (newest last), Message. */
#define LB_SHOWN 6
#define LB_MSG_MAX 60
enum { L_STATUS, L_CHAT, L_MSG = L_CHAT + LB_SHOWN, L_ROWS };
enum { LK_START, LK_LEAVE, LK_CLOSE };              /* lobby buttons; the guest has no START GAME */
/* the chat page: the lobby, or the online game (its chat rides on the game's connection) */
static int lobby(void) { return netplay_on() ? netplay_chat_on() : netplay_lobby_state() != LB_OFF; }
static int lhost(void) { return netplay_lobby_host(); }
static int lnbut(void) { return lhost() && !netplay_on() ? 3 : 2; }
static int lbk(int sel) { return sel < L_ROWS ? -1 : sel - L_ROWS + (lnbut() == 3 ? 0 : 1); }
static char s_chat[LB_MSG_MAX + 1];
static int s_quick = -1;                             /* pad: which quick message is in the box */
static const char *const QUICK[] = { "Hi!", "Ready when you are", "Start the game!", "One minute", "Good game!", "Rematch?" };
#define NQUICK ((int)(sizeof QUICK / sizeof QUICK[0]))
static unsigned s_lrev = ~0u;
static int s_going;
static char s_lstatus[160], s_lname[LB_SHOWN][34], s_ltext[LB_SHOWN][LB_MSG_MAX + 2], s_v_chat[LB_MSG_MAX + 4];
/* the chat page (nhl_ui.c draws it): the newest LB_FEED lines, oldest first */
#define LB_FEED 16
static NuiChatLine s_feed[LB_FEED];
static char s_feed_text[LB_FEED][LB_MSG_MAX + 2], s_feed_name[LB_FEED][34];
/* the player cards: P1..P4 (a PC with 2 players has 2 cards: "sam", "sam 2") */
static const uint32_t SEAT_COL[4] = { 0x1F5FBF, 0xC8282E, 0x2A9244, 0xD9801A };
static char s_seat_name[4][36], s_seat_sub[4][24], s_pc_name[4][33];
static int s_pc_first[4], s_npc;
/* the phone chat (phone_chat.c): the QR card over the chat, and its code */
static int s_phone_card;
static unsigned char s_qr[41 * 41];
static int s_qr_n;
static char s_qr_for[128], s_phone_note[96];
static unsigned s_phone_sig;
static unsigned s_pad_y_prev;
static NuiChat s_chatv;
/* the pop-up over the game: the friend's newest message for a few seconds */
#define OM_TOAST_MS 5000
static unsigned s_toast_seen;
static uint32_t s_toast_at;
static char s_toast_text[LB_MSG_MAX + 2], s_toast_name[34];
/* typing with the pad: the letter dial (om_pad) */
static int s_dial, s_dial_fresh, s_dial_slice = -1, s_dial_caps, s_dial_lt, s_dial_flick, s_nwords;
static unsigned s_dial_prev;
static uint32_t s_dial_rep;
static const char *s_words[3];
static void dial_open(void);
static void words_find(void);
/* the player's name, what the friend sees ("" = the PC's name) */
#define OM_NAME_MAX 16
static char s_name[OM_NAME_MAX + 1], s_v_name[OM_NAME_MAX + 8];
static const char NAME_CHARSET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_.";

#define OM_PORT_DEFAULT 47610
#define OM_ADDR_MAX 63
static const char OM_CHARSET[] = "0123456789.abcdefghijklmnopqrstuvwxyz-:";

static int (*s_cfg_path)(char *, size_t);
static void (*s_restart)(void);

static int _stricmp_om(const char *a, const char *b)
{
    for (; *a && tolower((unsigned char)*a) == tolower((unsigned char)*b); a++, b++) {}
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}
static int s_port = OM_PORT_DEFAULT;
static char s_addr[OM_ADDR_MAX + 1];
static int s_sel;
static char s_msg[128], s_mine[160], s_status[160];
static void port_set(int p);
static void addr_changed(void);
static void name_step(int dir);
static char s_v_port[16], s_v_addr[OM_ADDR_MAX + 8], s_v_players[8];

/* ---- settings.ini [online] (text values, so not GetPrivateProfileInt) ----------------------------------- */
static int ini_get(const char *key, char *out, size_t n)
{
    char path[4096], line[512], cur[80] = "";
    FILE *f;
    int found = 0;
    if (!s_cfg_path || !s_cfg_path(path, sizeof path) || !(f = fopen(path, "r"))) return 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line, *eq, *e;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '[') { e = strchr(++s, ']'); if (e) { *e = 0; snprintf(cur, sizeof cur, "%s", s); } continue; }
        if (_stricmp_om(cur, "online") || !(eq = strchr(s, '='))) continue;
        for (e = eq; e > s && (e[-1] == ' ' || e[-1] == '\t'); e--) {}
        if ((size_t)(e - s) != strlen(key) || strncmp(s, key, strlen(key))) continue;
        for (s = eq + 1; *s == ' ' || *s == '\t'; s++) {}
        for (e = s + strlen(s); e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'); e--) {}
        snprintf(out, n, "%.*s", (int)(e - s), s);
        found = 1;
    }
    fclose(f);
    return found;
}

static void ini_put(const char *key, const char *val)
{
    char path[4096], tmp[4200], line[512], cur[80] = "";
    FILE *f, *o;
    int done = 0, in = 0;
    if (!s_cfg_path || !s_cfg_path(path, sizeof path)) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (!(o = fopen(tmp, "w"))) return;
    if ((f = fopen(path, "r"))) {
        while (fgets(line, sizeof line, f)) {
            char *s = line, *eq, *e;
            while (*s == ' ' || *s == '\t') s++;
            if (*s == '[') {
                if (in && !done) { fprintf(o, "%s=%s\n", key, val); done = 1; }
                e = strchr(s + 1, ']');
                snprintf(cur, sizeof cur, "%.*s", e ? (int)(e - s - 1) : 0, s + 1);
                in = !_stricmp_om(cur, "online");
                fputs(line, o);
                continue;
            }
            if (in && !done && (eq = strchr(s, '='))) {
                for (e = eq; e > s && (e[-1] == ' ' || e[-1] == '\t'); e--) {}
                if ((size_t)(e - s) == strlen(key) && !strncmp(s, key, strlen(key))) {
                    fprintf(o, "%s=%s\n", key, val); done = 1; continue;
                }
            }
            fputs(line, o);
        }
        fclose(f);
    }
    if (!done) { if (in) fprintf(o, "%s=%s\n", key, val); else fprintf(o, "\n[online]\n%s=%s\n", key, val); }
    fclose(o);
#ifdef _WIN32
    MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
#else
    rename(tmp, path);
#endif
}

static void put_int(const char *key, int v) { char b[16]; snprintf(b, sizeof b, "%d", v); ini_put(key, b); }

static void load(void)
{
    char b[128];
    if (ini_get("role", b, sizeof b)) s_role = atoi(b) == 1;
    if (ini_get("address", b, sizeof b)) snprintf(s_addr, sizeof s_addr, "%s", b);
    if (ini_get("name", b, sizeof b)) snprintf(s_name, sizeof s_name, "%s", b);
    if (ini_get("players", b, sizeof b) && atoi(b) >= 1 && atoi(b) <= 3) s_players = atoi(b);
    if (ini_get("port", b, sizeof b) && atoi(b) > 0 && atoi(b) < 65536) s_port = atoi(b);
}

/* ---- the environment netplay reads, and the restart ------------------------------------------------------ */
static void env_set(const char *k, const char *v)
{
#ifdef _WIN32
    _putenv_s(k, v ? v : "");        /* "" removes it */
#else
    if (v && *v) setenv(k, v, 1); else unsetenv(k);
#endif
}

static void env_clear(void)
{
    /* not NHL_NETPLAY_BIND: a developer switch (tests on one PC), kept through restarts */
    static const char *const k[] = { "NHL_NETPLAY", "NHL_NETPLAY_PEER", "NHL_NETPLAY_LOCALPORT",
        "NHL_NETPLAY_DELAY", "NHL_NETPLAY_SCRIPT", "NHL_NETPLAY_LOG", "NHL_NETPLAY_HASHLOG",
        "NHL_NETPLAY_NAME", "NHL_NETPLAY_FRIEND", "NHL_NETPLAY_PORTS", "NHL_NETPLAY_GUESTS", "NHL_NETPLAY_SLOT",
        "NHL_NETPLAY_NAMES", "NHL_PHONE",
        /* set by main.c / main_linux.c because netplay was on */
        "NHL_DET_VTIME", "RECOMP_USB_PADS", "RECOMP_USB_HOTPLUG", "RECOMP_FLIP_PACING" };
    size_t i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++) env_set(k[i], NULL);
}

#ifdef _WIN32
/* The new game's window (backend_d3d11.c's class), once it is on screen. */
struct new_win { DWORD pid; HWND h; };
static BOOL CALLBACK find_new_win(HWND h, LPARAM l)
{
    struct new_win *nw = (struct new_win *)l;
    DWORD pid = 0;
    char cls[32];
    GetWindowThreadProcessId(h, &pid);
    if (pid != nw->pid || !IsWindowVisible(h) || !GetClassNameA(h, cls, sizeof cls) ||
        strcmp(cls, "NhlD3D11Backend") != 0) return TRUE;
    nw->h = h;
    return FALSE;
}

static void restart_win(void)
{
    wchar_t exe[MAX_PATH];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    wchar_t *cmd = _wcsdup(GetCommandLineW());
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH) || !cmd) { free(cmd); return; }
    /* This game lives on until the new window is up: let go of play.log now, so the new game can keep it
     * as play.previous.log and start its own. */
    fflush(stdout); fflush(stderr);
    if (!freopen("NUL", "w", stderr) || !freopen("NUL", "w", stdout)) { /* nothing more to write anyway */ }
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        snprintf(s_msg, sizeof s_msg, "The game could not restart itself (error %lu).", GetLastError());
        free(cmd);
        return;
    }
    /* Windows gives the keyboard only to a window whose process was allowed: this one, in front, allows the
     * new game and stays on screen until its window is up (at most 15 s), then hands it the front. Ending at
     * once left the new window behind the taskbar until it was clicked. */
    AllowSetForegroundWindow(pi.dwProcessId);
    {
        struct new_win nw = { pi.dwProcessId, NULL };
        DWORD t0 = GetTickCount();
        while (GetTickCount() - t0 < 15000 && WaitForSingleObject(pi.hProcess, 50) == WAIT_TIMEOUT) {
            MSG m;
            while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
            EnumWindows(find_new_win, (LPARAM)&nw);
            if (nw.h) { SetForegroundWindow(nw.h); break; }
        }
    }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    TerminateProcess(GetCurrentProcess(), 0);   /* as the quit menu: the guest threads never end by themselves */
}
#endif

static void do_restart(void)
{
    if (s_restart) s_restart();
#ifdef _WIN32
    else restart_win();
#endif
}

static int addr_ok(const char *a)
{
    if (!*a) return 0;
    for (; *a; a++) if (!isalnum((unsigned char)*a) && *a != '.' && *a != '-' && *a != ':') return 0;
    return 1;
}

/* OPEN LOBBY / JOIN LOBBY */
static void start(void)
{
    if (s_port <= 0) port_set(OM_PORT_DEFAULT);
    if (s_role == 1 && !addr_ok(s_addr)) {
        snprintf(s_msg, sizeof s_msg, "Type the host's address, or SEARCH FOR HOST.");
        s_sel = R_ADDR;
        return;
    }
    if (!netplay_lobby_open(s_role == 0, s_addr, s_port, s_name, s_players)) {
        netplay_lobby_status(s_msg, sizeof s_msg);
        return;
    }
    fprintf(stderr, "[ONLINE] lobby: %s (port %d)\n", s_role ? "joining" : "hosting", s_port);
    s_chat[0] = 0; s_quick = -1; s_going = 0; s_lrev = ~0u;
    s_sel = L_MSG;
}

/* The host pressed START GAME and every guest said yes: restart into the online game. */
static void go_online(void)
{
    char v[160], ip[64], guests[300], names[4 * 34];
    int port, bound, slot, host = netplay_lobby_host();
    unsigned ports;
    netplay_lobby_plan(guests, sizeof guests, ip, sizeof ip, &port, &ports, &slot, names, sizeof names, &bound);
    env_clear();
    env_set("NHL_NETPLAY_NAME", s_name);                     /* the chat in the game keeps the lobby's names */
    env_set("NHL_NETPLAY_FRIEND", netplay_lobby_friend());
    env_set("NHL_NETPLAY_NAMES", names);
    if (phone_state() == 2) {                                /* the phone keeps its link through the restart */
        snprintf(v, sizeof v, "%d:%s", phone_port(), phone_key()); env_set("NHL_PHONE", v);
    }
    snprintf(v, sizeof v, "%x", ports ? ports : 1u); env_set("NHL_NETPLAY_PORTS", v);
    if (host) {
        snprintf(v, sizeof v, "host:%d", s_port); env_set("NHL_NETPLAY", v);
        env_set("NHL_NETPLAY_GUESTS", guests);
    } else {
        snprintf(v, sizeof v, "join:%s:%d", ip, port); env_set("NHL_NETPLAY", v);
        snprintf(v, sizeof v, "%d", slot); env_set("NHL_NETPLAY_SLOT", v);
        if (bound) { snprintf(v, sizeof v, "%d", bound); env_set("NHL_NETPLAY_LOCALPORT", v); }
    }
    netplay_lobby_close(0);
    fprintf(stderr, "[ONLINE] lobby: restarting into the online game as %s (ports %x, %s%s%s:%d)\n", host ? "host" : "guest",
            ports, host ? "guests " : "", host ? guests : ip, host ? "" : "", host ? s_port : port);
    fflush(stderr);
    do_restart();
}

void om_poll(void)
{
    if (!s_going && netplay_lobby_state() == LB_GO) { s_going = 1; go_online(); }
}

static void lobby_leave(void)
{
    netplay_lobby_close(1);
    s_sel = bsel(BK_START);
    snprintf(s_msg, sizeof s_msg, "You left the lobby.");
}

static void lobby_send(void)
{
    if (!s_chat[0]) return;
    if (netplay_lobby_say(s_chat)) { s_chat[0] = 0; s_quick = -1; }
    else if (netplay_on()) snprintf(s_msg, sizeof s_msg, "Not sent: the others are not connected right now.");
    else if (netplay_lobby_state() != LB_TOGETHER) snprintf(s_msg, sizeof s_msg, "Nobody to send it to yet.");
    else snprintf(s_msg, sizeof s_msg, "Wait a moment: messages are still on their way.");
}

static void leave(void)
{
    env_clear();
    fprintf(stderr, "[ONLINE] leaving: restarting offline\n");
    fflush(stderr);
    do_restart();
}

/* ---- the page -------------------------------------------------------------------------------------------- */
void om_init(int (*cfg_path)(char *, size_t), void (*restart)(void))
{
    s_cfg_path = cfg_path;
    s_restart = restart;
    load();
    {   /* NHL_PHONE=<port>:<code>: the lobby had the phone chat on; the online game takes it over (same link) */
        const char *v = getenv("NHL_PHONE");
        int port = v ? atoi(v) : 0;
        const char *k = v ? strchr(v, ':') : NULL;
        if (port > 0 && k) phone_start(port, k + 1, 10000);
    }
}

/* PHONE (the chip, or the pad's Y): show or hide the QR card; the first time, start the phone chat */
static void phone_toggle(void)
{
    s_phone_card ^= 1;
    if (s_phone_card && phone_state() <= 0) {
        phone_start((s_port > 0 ? s_port : OM_PORT_DEFAULT) + 1, NULL, 0);
        fprintf(stderr, "[ONLINE] phone chat: starting on TCP %d\n", (s_port > 0 ? s_port : OM_PORT_DEFAULT) + 1);
    }
    s_phone_sig = ~0u;
}

/* the card's code, address and note from phone_chat.c; returns a number that changes when they do */
static unsigned phone_fill(NuiChat *ch)
{
    int st = phone_state(), n = phone_count();
    ch->phone = s_phone_card ? 2 : 1;
    ch->qr = NULL; ch->qr_n = 0; ch->phone_url = NULL; ch->phone_ok = 0;
    if (st == 2) {
        const char *u = phone_url();
        if (strcmp(u, s_qr_for)) { snprintf(s_qr_for, sizeof s_qr_for, "%s", u); s_qr_n = phone_qr(u, s_qr, (int)sizeof s_qr); }
        ch->qr = s_qr; ch->qr_n = s_qr_n; ch->phone_url = s_qr_for;
        if (n) { snprintf(s_phone_note, sizeof s_phone_note, "%d phone%s connected", n, n > 1 ? "s" : ""); ch->phone_ok = 1; }
        else snprintf(s_phone_note, sizeof s_phone_note, "No phone yet");
    } else if (st == 1) snprintf(s_phone_note, sizeof s_phone_note, "Starting ...");
    else snprintf(s_phone_note, sizeof s_phone_note, "%s", phone_url());
    ch->phone_note = s_phone_note;
    return (unsigned)st * 16u + (unsigned)n + (unsigned)s_phone_card * 256u;
}

void om_open(void)
{
    s_sel = lobby() ? L_MSG : R_ROLE;
    s_msg[0] = 0;
    s_dial = 0;
    s_lrev = ~0u;
    if (!netplay_local_addrs(s_mine, sizeof s_mine)) snprintf(s_mine, sizeof s_mine, "None found");
    netplay_status(s_status, sizeof s_status);
}

static void search(void)
{
    if (s_port <= 0) port_set(OM_PORT_DEFAULT);
    netplay_find_start(s_port);
    s_searching = 1;
    s_msg[0] = 0;
}

/* the lobby's rows from netplay.c; 1 when something changed */
static int lobby_refresh(void)
{
    char st[sizeof s_lstatus];
    int changed = 0, i;
    unsigned rev = netplay_lobby_rev();
    netplay_lobby_status(st, sizeof st);
    if (strcmp(st, s_lstatus)) { memcpy(s_lstatus, st, sizeof st); changed = 1; }
    if (rev != s_lrev) {
        s_lrev = rev;
        for (i = 0; i < LB_SHOWN; i++) {
            int who, row = LB_SHOWN - 1 - i;                       /* newest at the bottom */
            if (!netplay_lobby_line(i, &who, s_lname[row], sizeof s_lname[row], s_ltext[row], sizeof s_ltext[row]))
                s_lname[row][0] = s_ltext[row][0] = 0;
        }
        changed = 1;
    }
    return changed;
}

int om_tick(void)
{
    char now[sizeof s_status];
    om_poll();
    if (lobby()) {
        int was = s_sel;
        NuiChat tmp;
        if (s_sel >= L_ROWS + lnbut()) s_sel = L_ROWS + lnbut() - 1;   /* the host's START GAME went */
        memset(&tmp, 0, sizeof tmp);
        return lobby_refresh() || was != s_sel || phone_fill(&tmp) != s_phone_sig;
    }
    if (s_searching) {
        char a[OM_ADDR_MAX + 1];
        if (netplay_find_result(a, sizeof a, s_msg, sizeof s_msg) != 1) {
            s_searching = 0;
            if (a[0]) { snprintf(s_addr, sizeof s_addr, "%s", a); addr_changed(); s_sel = bsel(BK_START); }
            fprintf(stderr, "[ONLINE] search: %s\n", s_msg);
            return 1;
        }
    }
    netplay_status(now, sizeof now);
    if (!strcmp(now, s_status)) return 0;
    memcpy(s_status, now, sizeof now);
    return 1;
}

int om_editing(void) { return lobby() ? s_sel == L_MSG : s_sel == R_NAME || s_sel == R_ADDR || s_sel == R_PORT; }
int om_typing(void) { return lobby() ? s_sel == L_MSG : s_sel == R_NAME; }

static const char *help(void)
{
    if (s_searching) return "Searching your networks for a host ...";
    if (s_msg[0]) return s_msg;
    if (lobby()) {
        int st = netplay_lobby_state();
        if (s_dial) return "Point the left stick at a slice, then press the button on the letter";
        if (s_phone_card) return "The code is just for this PC.  Y or PHONE again hides it";
        if (s_sel == L_MSG) return "Type, Enter sends.  Pad: A types, Left/Right picks a ready message";
        switch (lbk(s_sel)) {
        case LK_START: return st == LB_TOGETHER ? "Every game restarts into the online game" : "Wait for your friends to join";
        case LK_LEAVE: return netplay_on() ? "Restarts the game offline" : "Back to the ONLINE settings";
        }
        if (st == LB_WAITING && lhost()) return "Your friends pick Join, then JOIN LOBBY. Up to 4 players";
        if (st == LB_TOGETHER && !lhost()) return "The host starts the game";
        return netplay_on() ? "F1 or Esc closes  -  the game goes on" : "F1 or Esc closes - the lobby stays open";
    }
    switch (s_sel) {
    case R_ROLE:  return "Host opens a lobby. Join plays on the host's saves.";
    case R_PLAYERS: return "How many play on this PC (more pads). Up to 4 players in all";
    case R_NAME:  return "What the others see. Empty: this PC's name. Pad: Left/Right, A, X";
    case R_ADDR:  return "Type or Ctrl+V, or SEARCH FOR HOST. Pad: Left/Right, A, X";
    case R_PORT:  return "Every player uses the same UDP port (default 47610)";
    }
    switch (bk(s_sel)) {
    case BK_SEARCH: return "Looks on your home network, VPNs, Tailscale and NetBird";
    case BK_START:  return netplay_on() ? "Restarts the game offline" : s_role ? "Meet the host and chat; the host starts the game" : "Wait for your friends and chat; you start the game";
    }
    return "F1 or Esc closes  -  saved at once";
}

static void lobby_fill(NuiSettings *u)
{
    NuiRow *r = u->rows;
    int i;
    lobby_refresh();
    memset(r, 0, sizeof(NuiRow) * L_ROWS);
    r[L_STATUS].label = "Lobby";
    r[L_STATUS].note = s_lstatus;
    r[L_STATUS].disabled = 1;
    for (i = 0; i < LB_SHOWN; i++) {
        r[L_CHAT + i].label = s_lname[i][0] ? s_lname[i] : "";
        r[L_CHAT + i].note = s_ltext[i][0] ? s_ltext[i] : (i == LB_SHOWN - 1 && !s_lname[i][0] ? "No messages yet" : NULL);
        r[L_CHAT + i].disabled = 1;
    }
    r[L_MSG].label = "Message";
    snprintf(s_v_chat, sizeof s_v_chat, "%s%s", s_chat, s_sel == L_MSG ? "_" : "");
    r[L_MSG].value = s_v_chat[0] ? s_v_chat : "-";
    u->nrows = L_ROWS;
    if (s_sel >= L_ROWS + lnbut()) s_sel = L_ROWS + lnbut() - 1;
    {   /* the bubbles */
        int n = 0, back, who;
        char nm[34];
        const char *f = netplay_lobby_friend();
        int pl[4], rtt[4], you[4], k, j, seat = 0, others = 0;
        s_npc = netplay_lobby_seats(s_pc_name, pl, rtt, you, 4);
        for (k = 0; k < s_npc; k++) {
            s_pc_first[k] = seat;
            if (!you[k]) others++;
            for (j = 0; j < pl[k] && seat < 4; j++, seat++) {
                NuiSeat *t = &s_chatv.seats[seat];
                if (j) snprintf(s_seat_name[seat], sizeof s_seat_name[seat], "%.28s %d", s_pc_name[k], j + 1);
                else snprintf(s_seat_name[seat], sizeof s_seat_name[seat], "%s", s_pc_name[k]);
                if (netplay_on())          /* the online game: one entry per game port */
                    snprintf(s_seat_sub[seat], sizeof s_seat_sub[seat], "%s", you[k] ? "This PC" : k == 0 ? "Host" : "Online");
                else if (you[k]) snprintf(s_seat_sub[seat], sizeof s_seat_sub[seat], k == 0 ? "Host - you" : "You");
                else if (k == 0) snprintf(s_seat_sub[seat], sizeof s_seat_sub[seat], "Host - ping %d ms", rtt[k]);
                else snprintf(s_seat_sub[seat], sizeof s_seat_sub[seat], "ping %d ms", rtt[k]);
                t->name = s_seat_name[seat]; t->sub = s_seat_sub[seat]; t->color = SEAT_COL[seat]; t->you = you[k];
            }
        }
        for (; seat < 4; seat++) memset(&s_chatv.seats[seat], 0, sizeof s_chatv.seats[seat]);
        s_chatv.nseats = s_npc ? 4 : 0;
        s_chatv.no_open = netplay_on();
        if (netplay_on()) {        /* the online game: one card per game port, no open places */
            for (seat = 0; seat < 4 && seat < s_npc; seat++) s_chatv.seats[seat].color = SEAT_COL[seat];
            s_chatv.nseats = s_npc;
        }
        for (back = LB_FEED - 1; back >= 0; back--)
            if (netplay_lobby_line(back, &who, s_feed_name[n], sizeof s_feed_name[n], s_feed_text[n], sizeof s_feed_text[n])) {
                s_feed[n].who = who; s_feed[n].text = s_feed_text[n];
                s_feed[n].name = NULL; s_feed[n].color = 0;
                if (who == 0 && others > 1) {        /* more than one other player: whose it is, in their card's colour */
                    s_feed[n].name = s_feed_name[n];
                    for (k = 0; k < s_npc; k++)
                        if (!strcmp(s_pc_name[k], s_feed_name[n])) { s_feed[n].color = SEAT_COL[s_pc_first[k] & 3]; break; }
                }
                n++;
            }
        (void)nm;
        s_chatv.title = f[0] ? f : lhost() ? "Your lobby" : "Lobby";
        s_chatv.status = s_lstatus;
        s_chatv.lines = s_feed;
        s_chatv.nlines = n;
        snprintf(s_v_chat, sizeof s_v_chat, "%s%s", s_chat, s_sel == L_MSG ? "_" : "");
        s_chatv.input = s_v_chat;
        s_chatv.input_sel = s_sel == L_MSG;
        {   /* NHL_DIAL_TEST=<slice>: the dial is up from the start, pointing there (screenshots, tests) */
            static int once;
            const char *e = getenv("NHL_DIAL_TEST");
            if (!once && e && *e) { once = 1; s_dial = 1; s_dial_fresh = 0; s_dial_slice = atoi(e); }
        }
        s_chatv.dial = s_dial;
        s_chatv.dial_slice = s_dial_slice;
        s_chatv.dial_caps = s_dial_caps;
        words_find();
        s_chatv.nwords = s_dial ? s_nwords : 0;
        memcpy(s_chatv.words, s_words, sizeof s_words);
        s_phone_sig = phone_fill(&s_chatv);
        u->chat = &s_chatv;
    }
    {   /* the player sees the messages here: no pop-up for them */
        char t[LB_MSG_MAX + 2], w[34];
        s_toast_seen = netplay_chat_heard(w, sizeof w, t, sizeof t);
        s_toast_at = 0;
    }
    i = 0;
    if (lnbut() == 3) u->buttons[i++] = netplay_lobby_starting() ? "STARTING ..." : "START GAME";
    u->buttons[i++] = netplay_on() ? "LEAVE ONLINE" : "LEAVE LOBBY";
    u->buttons[i++] = "CLOSE MENU";
    u->nbuttons = i;
    u->sel = u->sel < 0 ? -1 : s_sel;
    u->help = help();
}

void om_fill(NuiSettings *u)
{
    NuiRow *r = u->rows;
    if (lobby()) { lobby_fill(u); return; }
    memset(r, 0, sizeof(NuiRow) * R_ROWS);
    r[R_ROLE].label = "Play as";
    r[R_ROLE].value = s_role ? "Join" : "Host (P1)";
    r[R_NAME].label = "Your name";
    snprintf(s_v_name, sizeof s_v_name, "%s%s", s_name, s_sel == R_NAME ? "_" : "");
    r[R_NAME].value = s_v_name[0] ? s_v_name : "PC name";
    r[R_PLAYERS].label = "Players on this PC";
    snprintf(s_v_players, sizeof s_v_players, "%d", s_players);
    r[R_PLAYERS].value = s_v_players;
    r[R_ADDR].label = "Host's address";
    if (s_role) {
        snprintf(s_v_addr, sizeof s_v_addr, "%s%s", s_addr, s_sel == R_ADDR ? "_" : "");
        r[R_ADDR].value = s_v_addr[0] ? s_v_addr : "-";
    } else {
        r[R_ADDR].label = "Friend's address";
        r[R_ADDR].note = "Not needed: your friends join your lobby";
        r[R_ADDR].disabled = 1;
    }
    r[R_PORT].label = "Port";
    snprintf(s_v_port, sizeof s_v_port, "%d%s", s_port, s_sel == R_PORT ? "_" : "");
    r[R_PORT].value = s_v_port;
    r[R_MINE].label = "Your address";
    r[R_MINE].note = s_mine;
    r[R_MINE].disabled = 1;
    r[R_STATUS].label = "Status";
    r[R_STATUS].note = s_status;
    r[R_STATUS].disabled = 1;
    u->nrows = R_ROWS;
    if (s_sel >= R_ROWS + nbut_now()) s_sel = R_ROWS + nbut_now() - 1;
    if (s_sel >= 0 && s_sel < R_ROWS && skip_row(s_sel)) s_sel = R_ROLE;
    {
        int i = 0;
        if (s_role && !netplay_on()) u->buttons[i++] = s_searching ? "SEARCHING ..." : "SEARCH FOR HOST";
        u->buttons[i++] = netplay_on() ? "LEAVE ONLINE" : s_role ? "JOIN LOBBY" : "OPEN LOBBY";
        u->buttons[i++] = "CLOSE MENU";
        u->nbuttons = i;
    }
    u->sel = u->sel < 0 ? -1 : s_sel;
    u->help = help();
}

static void addr_changed(void) { ini_put("address", s_addr); }

static void port_set(int p)
{
    if (p < 1) p = 65535; else if (p > 65535) p = 1;
    s_port = p; put_int("port", p);
}

/* Pad editing: the last character steps through OM_CHARSET. */
static void addr_step(int dir)
{
    size_t n = strlen(s_addr);
    const char *c;
    int i;
    if (!n) { s_addr[0] = dir > 0 ? '0' : '9'; s_addr[1] = 0; addr_changed(); return; }
    c = strchr(OM_CHARSET, tolower((unsigned char)s_addr[n - 1]));
    i = c ? (int)(c - OM_CHARSET) : 0;
    i = (i + dir + (int)sizeof OM_CHARSET - 1) % ((int)sizeof OM_CHARSET - 1);
    s_addr[n - 1] = OM_CHARSET[i];
    addr_changed();
}

/* Pad editing of the name: the last character steps through NAME_CHARSET. */
static void name_step(int dir)
{
    size_t n = strlen(s_name);
    const char *c;
    int i, k = (int)sizeof NAME_CHARSET - 1;
    if (!n) { s_name[0] = dir > 0 ? 'A' : '.'; s_name[1] = 0; ini_put("name", s_name); return; }
    c = strchr(NAME_CHARSET, s_name[n - 1]);
    i = c ? (int)(c - NAME_CHARSET) : 0;
    s_name[n - 1] = NAME_CHARSET[(i + dir + k) % k];
    ini_put("name", s_name);
}

int om_start(void)
{
    if (netplay_on()) leave();
    else if (lobby()) { if (lhost() && !netplay_lobby_go()) snprintf(s_msg, sizeof s_msg, "Nobody is in the lobby yet."); }
    else start();
    return OM_STAY;
}

static int bk_now(int sel)
{
    if (sel < R_ROWS) return -1;
    return sel - R_ROWS + (nbut_now() == 3 ? 0 : 1);
}

static int lobby_action(int a)
{
    switch (a) {
    case OM_UP:
        if (s_sel >= L_ROWS) s_sel = L_MSG; else s_sel = -1;
        return OM_STAY;
    case OM_DOWN:
        if (s_sel < L_ROWS) s_sel = L_ROWS;
        return OM_STAY;
    case OM_LEFT: case OM_RIGHT: {
        int d = a == OM_RIGHT ? 1 : -1;
        if (s_sel >= L_ROWS) {
            s_sel += d;
            if (s_sel < L_ROWS) s_sel = L_ROWS;
            if (s_sel >= L_ROWS + lnbut()) s_sel = L_ROWS + lnbut() - 1;
        } else if (s_sel == L_MSG && (!s_chat[0] || s_quick >= 0)) {     /* pad: the quick messages */
            s_quick = s_quick < 0 ? (d > 0 ? 0 : NQUICK - 1) : (s_quick + d + NQUICK) % NQUICK;
            snprintf(s_chat, sizeof s_chat, "%s", QUICK[s_quick]);
        }
        return OM_STAY;
    }
    case OM_ENTER: case OM_PAD_A:
        switch (lbk(s_sel)) {
        case LK_START: return om_start();
        case LK_LEAVE: if (netplay_on()) leave(); else lobby_leave(); return OM_STAY;
        case LK_CLOSE: return OM_CLOSE;
        }
        if (s_sel == L_MSG) { if (a == OM_PAD_A) dial_open(); else lobby_send(); }
        return OM_STAY;
    case OM_BACKSPACE:
        if (s_sel == L_MSG) { size_t n = strlen(s_chat); if (n) s_chat[n - 1] = 0; s_quick = -1; }
        return OM_STAY;
    case OM_CLEAR:
        if (s_sel == L_MSG) { s_chat[0] = 0; s_quick = -1; }
        return OM_STAY;
    }
    return OM_STAY;
}

int om_action(int a)
{
    s_msg[0] = 0;
    if (lobby()) return lobby_action(a);
    switch (a) {
    case OM_UP:
        if (s_sel >= R_ROWS) s_sel = R_ROWS;              /* from the buttons: the last row, then up */
        do s_sel--; while (s_sel >= 0 && skip_row(s_sel));
        if (s_sel < -1) s_sel = -1;
        return OM_STAY;
    case OM_DOWN:
        if (s_sel < R_ROWS) { do s_sel++; while (s_sel < R_ROWS && skip_row(s_sel)); }
        return OM_STAY;
    case OM_LEFT: case OM_RIGHT: {
        int d = a == OM_RIGHT ? 1 : -1;
        if (s_sel >= R_ROWS) {
            s_sel += d;
            if (s_sel < R_ROWS) s_sel = R_ROWS;
            if (s_sel >= R_ROWS + nbut_now()) s_sel = R_ROWS + nbut_now() - 1;
            return OM_STAY;
        }
        if (s_sel == R_ROLE) { s_role ^= 1; put_int("role", s_role); }
        else if (s_sel == R_NAME) name_step(d);
        else if (s_sel == R_PLAYERS) { s_players = (s_players + d + 2) % 3 + 1; put_int("players", s_players); }
        else if (s_sel == R_ADDR) addr_step(d);
        else if (s_sel == R_PORT) port_set(s_port + d);
        return OM_STAY;
    }
    case OM_ENTER: case OM_PAD_A: {
        int k = netplay_on() ? bk_now(s_sel) : bk(s_sel);
        if (k == BK_CLOSE) return OM_CLOSE;
        if (k == BK_START) return om_start();
        if (k == BK_SEARCH) { search(); return OM_STAY; }
        if (s_sel == R_NAME && a == OM_PAD_A) {          /* pad: the next letter */
            size_t n = strlen(s_name);
            if (n < OM_NAME_MAX) { s_name[n] = 'A'; s_name[n + 1] = 0; ini_put("name", s_name); }
            return OM_STAY;
        }
        if (s_sel == R_ADDR && a == OM_PAD_A) {          /* pad: the next character */
            size_t n = strlen(s_addr);
            if (n < OM_ADDR_MAX) { s_addr[n] = '0'; s_addr[n + 1] = 0; addr_changed(); }
            return OM_STAY;
        }
        if (s_sel == R_ROLE) { s_role ^= 1; put_int("role", s_role); return OM_STAY; }
        if (s_sel == R_PLAYERS) { s_players = s_players % 3 + 1; put_int("players", s_players); return OM_STAY; }
        if (s_sel == R_NAME || s_sel == R_ADDR || s_sel == R_PORT) return om_action(OM_DOWN);   /* keyboard: Enter goes on */
        return OM_STAY;
    }
    case OM_BACKSPACE:
        if (s_sel == R_NAME) { size_t n = strlen(s_name); if (n) { s_name[n - 1] = 0; ini_put("name", s_name); } }
        else if (s_sel == R_ADDR) { size_t n = strlen(s_addr); if (n) { s_addr[n - 1] = 0; addr_changed(); } }
        else if (s_sel == R_PORT) { s_port /= 10; if (s_port) put_int("port", s_port); }   /* 0: typing a new one */
        return OM_STAY;
    case OM_CLEAR:
        if (s_sel == R_NAME) { s_name[0] = 0; ini_put("name", s_name); }
        else if (s_sel == R_ADDR) { s_addr[0] = 0; addr_changed(); }
        else if (s_sel == R_PORT) port_set(OM_PORT_DEFAULT);
        return OM_STAY;
    }
    return OM_STAY;
}

void om_char(int ch)
{
    s_msg[0] = 0;
    if (lobby()) {
        size_t n = strlen(s_chat);
        if (s_sel == L_MSG && ch >= 32 && ch < 127 && n < LB_MSG_MAX) { s_chat[n] = (char)ch; s_chat[n + 1] = 0; s_quick = -1; }
        return;
    }
    if (s_sel == R_NAME) {
        size_t n = strlen(s_name);
        if (n < OM_NAME_MAX && ch >= 32 && ch < 127 && (n || ch != ' ')) { s_name[n] = (char)ch; s_name[n + 1] = 0; ini_put("name", s_name); }
        return;
    }
    if (s_sel == R_ADDR) {
        size_t n = strlen(s_addr);
        if (n < OM_ADDR_MAX && (isalnum(ch) || ch == '.' || ch == '-' || ch == ':')) {
            s_addr[n] = (char)tolower(ch); s_addr[n + 1] = 0; addr_changed();
        }
    } else if (s_sel == R_PORT && ch >= '0' && ch <= '9') {
        long p = (long)s_port * 10 + (ch - '0');
        if (p > 65535) p = ch - '0';
        s_port = (int)p;
        if (s_port > 0) put_int("port", s_port);
    }
}

void om_paste(const char *s)
{
    if (lobby()) {
        if (s_sel != L_MSG) return;
        for (; s && *s; s++) if (*s != '\r' && *s != '\n') om_char((unsigned char)*s);
        return;
    }
    if (s_sel == R_NAME) {
        s_name[0] = 0;
        for (; s && *s; s++) if (*s != '\r' && *s != '\n' && *s != '\t') om_char((unsigned char)*s);
        return;
    }
    if (s_sel != R_ADDR && s_sel != R_PORT) return;
    if (s_sel == R_ADDR) { s_addr[0] = 0; }
    else s_port = 0;
    for (; s && *s; s++) {
        if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') continue;
        om_char((unsigned char)*s);
    }
    if (s_sel == R_PORT && !s_port) port_set(OM_PORT_DEFAULT);
}

int om_sel(void) { return s_sel; }
int om_chat(void) { return lobby(); }
int om_dial(void) { return s_dial && lobby(); }
void om_set_sel(int sel)
{
    if (lobby()) {
        int last = L_ROWS + lnbut() - 1;
        s_sel = sel < 0 ? -1 : sel > last ? last : sel;
        if (s_sel >= 0 && s_sel < L_ROWS) s_sel = L_MSG;     /* the only row that takes anything */
        return;
    }
    {
        int last = R_ROWS + (netplay_on() ? nbut_now() : nbut()) - 1;
        s_sel = sel < 0 ? -1 : sel > last ? last : sel;
        if (s_sel >= 0 && s_sel < R_ROWS && skip_row(s_sel)) s_sel = s_role ? R_ADDR : R_ROLE;
    }
}

int om_click(int kind, int id, int right)
{
    s_msg[0] = 0;
    switch (kind) {
    case NUI_HIT_ROW:
        if (lobby() && id == NUI_CHAT_SEND) { s_sel = L_MSG; lobby_send(); return OM_STAY; }
        if (lobby() && id == NUI_CHAT_PHONE) { phone_toggle(); return OM_STAY; }
        om_set_sel(id);
        return OM_STAY;
    case NUI_HIT_PREV: case NUI_HIT_NEXT:
        om_set_sel(id);
        return om_action(kind == NUI_HIT_PREV || right ? OM_LEFT : OM_RIGHT);
    case NUI_HIT_BUTTON:
        if (right) return OM_STAY;
        om_set_sel((lobby() ? L_ROWS : R_ROWS) + id);
        return om_action(OM_ENTER);
    }
    return OM_STAY;
}

/* ---- the chat pop-up --------------------------------------------------------------------------------- */
static uint32_t om_ms(void)
{
#ifdef _WIN32
    return (uint32_t)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000u + t.tv_nsec / 1000000);
#endif
}

int om_toast(char *name, size_t nn, char *text, size_t tn)
{
    char t[LB_MSG_MAX + 2], w[34];
    unsigned n = netplay_chat_heard(w, sizeof w, t, sizeof t);
    uint32_t now = om_ms();
    if (n != s_toast_seen) {
        s_toast_seen = n;
        s_toast_at = now ? now : 1;
        memcpy(s_toast_text, t, sizeof t);
        memcpy(s_toast_name, w, sizeof w);
    }
    if (!s_toast_at) return 0;
    if (now - s_toast_at > OM_TOAST_MS) { s_toast_at = 0; return 0; }
    snprintf(name, nn, "%s", s_toast_name[0] ? s_toast_name : "Your friend");
    snprintf(text, tn, "%s", s_toast_text);
    return (int)(s_toast_seen & 0x7FFFFFFF);             /* >= 1: a new message, a new number */
}

/* ---- typing with the pad: the letter dial ----------------------------------------------------------------
 * The left stick (or the d-pad) points at one of 8 slices of 4 letters (NUI_DIAL); the face buttons type the
 * letter drawn where they sit. LB deletes (held: again and again), RB adds a space, LT switches capitals,
 * Start sends, Back puts the dial away. Above the message box are up to 3 words that start with what is being
 * typed; a flick of the right stick left, up or right takes one. */
static const char *const WORDS[] = {   /* the more common first */
    "the", "you", "good", "game", "nice", "ready", "rematch", "one", "more", "again", "thanks", "sorry", "wait",
    "what", "that", "this", "with", "was", "are", "have", "how", "here", "hey", "hello", "haha", "lol", "yes",
    "yeah", "no", "not", "now", "next", "going", "gonna", "goal", "goalie", "great", "shot", "save", "score",
    "period", "overtime", "team", "teams", "pick", "play", "playing", "player", "players", "lag", "laggy",
    "start", "starting", "second", "minute", "close", "almost", "again", "back", "brb", "bye", "later", "luck",
    "lucky", "well", "win", "won", "lost", "lose", "beat", "best", "fast", "check", "hit", "fight", "fun",
    "funny", "really", "rink", "puck", "pass", "power", "turbo", "fire", "on", "off", "okay", "ok", "let's",
    "let", "time", "today", "tonight", "tomorrow", "friend", "everyone", "anyone", "after", "before", "just",
    "want", "will", "would", "could", "should", "think", "know", "need", "can", "can't", "don't", "didn't",
    "it's", "i'm", "that's", "your", "you're", "we", "our", "my", "me", "and", "but", "for", "from", "of",
    "to", "in", "is", "it", "be", "so", "too", "very", "why", "when", "where", "who", "all", "any", "some",
    "sure", "cool", "awesome", "amazing", "close one", "good game", "gg",
};
#define NWORDS ((int)(sizeof WORDS / sizeof WORDS[0]))

static void dial_open(void) { s_dial = 1; s_dial_fresh = 1; s_dial_slice = -1; s_sel = L_MSG; s_quick = -1; }

static void chat_put(int c)
{
    size_t n = strlen(s_chat);
    if (n < LB_MSG_MAX) { s_chat[n] = (char)c; s_chat[n + 1] = 0; }
    s_quick = -1;
}

/* the word being typed: what follows the last space */
static char *cur_word(void) { char *w = strrchr(s_chat, ' '); return w ? w + 1 : s_chat; }

static void words_find(void)
{
    static const char *const FIRST[] = { "hi", "gg", "ready" }, *const NEXT[] = { "you", "the", "game" };
    const char *w = cur_word();
    size_t n = strlen(w);
    int i;
    s_nwords = 0;
    if (!n) {
        for (i = 0; i < 3; i++) s_words[i] = s_chat[0] ? NEXT[i] : FIRST[i];
        s_nwords = 3;
        return;
    }
    for (i = 0; i < NWORDS && s_nwords < 3; i++) {
        size_t k;
        int dup = 0, j;
        if (strlen(WORDS[i]) <= n) continue;
        for (k = 0; k < n && tolower((unsigned char)w[k]) == WORDS[i][k]; k++) {}
        if (k < n) continue;
        for (j = 0; j < s_nwords; j++) if (!strcmp(s_words[j], WORDS[i])) dup = 1;
        if (!dup) s_words[s_nwords++] = WORDS[i];
    }
}

/* the word being typed becomes suggestion i, then a space */
static void word_take(int i)
{
    char *w = cur_word(), t[LB_MSG_MAX + 1];
    int cap = (w[0] >= 'A' && w[0] <= 'Z') || (!w[0] && s_dial_caps);
    size_t n;
    words_find();
    if (i < 0 || i >= s_nwords) return;
    snprintf(t, sizeof t, "%s", s_words[i]);
    if (cap && t[0] >= 'a' && t[0] <= 'z') t[0] = (char)(t[0] - 32);
    *w = 0;
    n = strlen(s_chat);
    snprintf(s_chat + n, sizeof s_chat - n, "%s ", t);
    s_quick = -1;
}

int om_pad(unsigned b, int lx, int ly, int rx, int ry, int lt, int rt)
{
    unsigned press;
    int slice = -1, r = OM_PAD_USED;
    uint32_t now = om_ms();
    double rm;
    (void)rt;
    if (!s_dial || !lobby()) {
        int y = (b & 0x8000) && !(s_pad_y_prev & 0x8000);    /* Y: PHONE */
        s_pad_y_prev = b;
        s_dial = 0;
        if (y && lobby()) { phone_toggle(); return OM_PAD_REDRAW; }
        return 0;
    }
    s_pad_y_prev = b;
    if (s_dial_fresh) {                    /* what is held as it opens (the A that opened it) is not a press */
        s_dial_fresh = 0; s_dial_prev = b; s_dial_lt = lt > 60; s_dial_flick = 1;
        return OM_PAD_USED | OM_PAD_REDRAW;
    }
    press = b & ~s_dial_prev;
    s_dial_prev = b;
    if ((double)lx * lx + (double)ly * ly > 18000.0 * 18000.0) {
        double a = atan2((double)lx, (double)ly) * 57.29577951308232;   /* clockwise from the top */
        if (a < 0) a += 360;
        slice = (int)((a + 22.5) / 45) % 8;
    } else if (b & 0x000F) {
        int u = b & 1, d = b & 2, l = b & 4, ri = b & 8;
        slice = u ? (ri ? 1 : l ? 7 : 0) : d ? (ri ? 3 : l ? 5 : 4) : ri ? 2 : 6;
    }
    if (slice != s_dial_slice) { s_dial_slice = slice; r |= OM_PAD_REDRAW; }
    if ((press & 0xF000) && slice >= 0) {
        int k = press & 0x1000 ? 0 : press & 0x2000 ? 1 : press & 0x4000 ? 2 : 3, c = NUI_DIAL[slice][k];
        if (s_dial_caps && c >= 'a' && c <= 'z') c -= 32;
        chat_put(c);
        r |= OM_PAD_REDRAW;
    }
    if (press & 0x0100) { size_t n = strlen(s_chat); if (n) s_chat[n - 1] = 0; s_dial_rep = now + 400; r |= OM_PAD_REDRAW; }
    else if ((b & 0x0100) && (int32_t)(now - s_dial_rep) >= 0) {
        size_t n = strlen(s_chat); if (n) s_chat[n - 1] = 0; s_dial_rep = now + 70; r |= OM_PAD_REDRAW;
    }
    if (press & 0x0200) { chat_put(' '); r |= OM_PAD_REDRAW; }
    if (!s_dial_lt && lt > 160) { s_dial_lt = 1; s_dial_caps ^= 1; r |= OM_PAD_REDRAW; }
    else if (s_dial_lt && lt < 60) s_dial_lt = 0;
    rm = sqrt((double)rx * rx + (double)ry * ry);
    if (!s_dial_flick && rm > 24000) {
        s_dial_flick = 1;
        if (ry > (rx < 0 ? -rx : rx)) word_take(1);
        else if (rx < -16000 && ry > -(rx < 0 ? -rx : rx)) word_take(0);
        else if (rx > 16000 && ry > -rx) word_take(2);
        r |= OM_PAD_REDRAW;
    } else if (s_dial_flick && rm < 9000) s_dial_flick = 0;
    if (press & 0x0010) { s_msg[0] = 0; lobby_send(); r |= OM_PAD_REDRAW; }
    if (press & 0x0020) { s_dial = 0; r |= OM_PAD_REDRAW; }
    return r;
}
