/* online_menu.c -- the F1 menu's ONLINE tab (see online_menu.h).
 *
 * Rows:   Play as (Host / Join), Friend's address, Port, Your address (shown), Status (shown)
 * Buttons: Join: SEARCH FOR HOST, START ONLINE (LEAVE ONLINE while one runs), CLOSE MENU; Host: the last two.
 * The input delay is not a setting: netplay.c picks the least the ping allows.
 *
 * settings.ini [online]: role = 0 host / 1 join, address = text, port = 1..65535.
 *
 * Starting sets the netplay switches (netplay.c) in this process's environment and restarts the game:
 *   host:  NHL_NETPLAY=host:<port>, and NHL_NETPLAY_PEER=<address>:<port> when an address is given, so this PC
 *          sends first and its firewall or router lets the friend's packets back in;
 *   join:  NHL_NETPLAY=join:<address>:<port>, NHL_NETPLAY_LOCALPORT=<port> (the same port, for the host's packets).
 * SEARCH FOR HOST (netplay_find_start) asks the local networks, VPNs and Tailscale peers on the port, and puts the
 * host it finds in Friend's address.
 * Leaving clears them, and what main.c / main_linux.c set because of them, and restarts the game offline. */
#include "online_menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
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

enum { R_ROLE, R_ADDR, R_PORT, R_MINE, R_STATUS, R_ROWS };
enum { BK_SEARCH, BK_START, BK_CLOSE };             /* buttons; Host has no SEARCH */
static int s_role;
static int nbut(void) { return s_role ? 3 : 2; }
static int bk(int sel) { return sel < R_ROWS ? -1 : sel - R_ROWS + (s_role ? 0 : 1); }
static int bsel(int kind) { return R_ROWS + kind - (s_role ? 0 : 1); }
static int s_searching;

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
static char s_v_port[16], s_v_addr[OM_ADDR_MAX + 8];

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
    static const char *const k[] = { "NHL_NETPLAY", "NHL_NETPLAY_PEER", "NHL_NETPLAY_LOCALPORT", "NHL_NETPLAY_BIND",
        "NHL_NETPLAY_DELAY", "NHL_NETPLAY_SCRIPT", "NHL_NETPLAY_LOG", "NHL_NETPLAY_HASHLOG",
        /* set by main.c / main_linux.c because netplay was on */
        "NHL_DET_VTIME", "RECOMP_USB_PADS", "RECOMP_USB_HOTPLUG", "RECOMP_FLIP_PACING" };
    size_t i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++) env_set(k[i], NULL);
}

#ifdef _WIN32
static void restart_win(void)
{
    wchar_t exe[MAX_PATH];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    wchar_t *cmd = _wcsdup(GetCommandLineW());
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH) || !cmd ||
        !CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        snprintf(s_msg, sizeof s_msg, "The game could not restart itself (error %lu).", GetLastError());
        free(cmd);
        return;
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

static void start(void)
{
    char v[160];
    if (s_port <= 0) port_set(OM_PORT_DEFAULT);
    if (s_role == 1 && !addr_ok(s_addr)) {
        snprintf(s_msg, sizeof s_msg, "Type the host's address, or SEARCH FOR HOST.");
        s_sel = R_ADDR;
        return;
    }
    if (s_role == 0 && s_addr[0] && !addr_ok(s_addr)) {
        snprintf(s_msg, sizeof s_msg, "That address has characters it cannot have.");
        s_sel = R_ADDR;
        return;
    }
    env_clear();
    if (s_role == 0) {
        snprintf(v, sizeof v, "host:%d", s_port); env_set("NHL_NETPLAY", v);
        if (s_addr[0]) { snprintf(v, sizeof v, "%s:%d", s_addr, s_port); env_set("NHL_NETPLAY_PEER", v); }
    } else {
        snprintf(v, sizeof v, "join:%s:%d", s_addr, s_port); env_set("NHL_NETPLAY", v);
        snprintf(v, sizeof v, "%d", s_port); env_set("NHL_NETPLAY_LOCALPORT", v);
    }
    fprintf(stderr, "[ONLINE] restarting as %s (port %d)\n", s_role ? "guest" : "host", s_port);
    fflush(stderr);
    do_restart();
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
}

void om_open(void)
{
    s_sel = R_ROLE;
    s_msg[0] = 0;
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

int om_tick(void)
{
    char now[sizeof s_status];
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

int om_editing(void) { return s_sel == R_ADDR || s_sel == R_PORT; }

static const char *help(void)
{
    if (s_searching) return "Searching your networks for a host ...";
    if (s_msg[0]) return s_msg;
    switch (s_sel) {
    case R_ROLE:  return "Host waits for a friend. Join plays on the host's saves.";
    case R_ADDR:  return s_role ? "Type or Ctrl+V, or SEARCH FOR HOST. Pad: Left/Right, A, X" : "Type or Ctrl+V. Pad: Left/Right letter, A next, X delete";
    case R_PORT:  return "Both players use the same UDP port (default 47610)";
    }
    switch (bk(s_sel)) {
    case BK_SEARCH: return "Looks on your home network, VPN and Tailscale";
    case BK_START:  return netplay_on() ? "Restarts the game offline" : "Both games restart and meet at the first frame";
    }
    return "F1 or Esc closes  -  saved at once";
}

void om_fill(NuiSettings *u)
{
    NuiRow *r = u->rows;
    memset(r, 0, sizeof(NuiRow) * R_ROWS);
    r[R_ROLE].label = "Play as";
    r[R_ROLE].value = s_role ? "Join (player 2)" : "Host (player 1)";
    r[R_ADDR].label = s_role ? "Host's address" : "Friend's address";
    r[R_ADDR].note = s_role ? NULL : "optional";
    snprintf(s_v_addr, sizeof s_v_addr, "%s%s", s_addr, s_sel == R_ADDR ? "_" : "");
    r[R_ADDR].value = s_v_addr[0] ? s_v_addr : "-";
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
    if (s_sel >= R_ROWS + nbut()) s_sel = R_ROWS + nbut() - 1;
    {
        int i = 0;
        if (s_role) u->buttons[i++] = s_searching ? "SEARCHING ..." : "SEARCH FOR HOST";
        u->buttons[i++] = netplay_on() ? "LEAVE ONLINE" : "START ONLINE";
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

int om_start(void)
{
    if (netplay_on()) leave(); else start();
    return OM_STAY;
}

int om_action(int a)
{
    s_msg[0] = 0;
    switch (a) {
    case OM_UP:
        do s_sel--; while (s_sel == R_MINE || s_sel == R_STATUS);
        if (s_sel < -1) s_sel = -1;
        return OM_STAY;
    case OM_DOWN:
        if (s_sel < R_ROWS) { do s_sel++; while (s_sel == R_MINE || s_sel == R_STATUS); }
        return OM_STAY;
    case OM_LEFT: case OM_RIGHT: {
        int d = a == OM_RIGHT ? 1 : -1;
        if (s_sel >= R_ROWS) {
            s_sel += d;
            if (s_sel < R_ROWS) s_sel = R_ROWS;
            if (s_sel >= R_ROWS + nbut()) s_sel = R_ROWS + nbut() - 1;
            return OM_STAY;
        }
        if (s_sel == R_ROLE) { s_role ^= 1; put_int("role", s_role); }
        else if (s_sel == R_ADDR) addr_step(d);
        else if (s_sel == R_PORT) port_set(s_port + d);
        return OM_STAY;
    }
    case OM_ENTER: case OM_PAD_A:
        if (bk(s_sel) == BK_CLOSE) return OM_CLOSE;
        if (bk(s_sel) == BK_START) return om_start();
        if (bk(s_sel) == BK_SEARCH) { search(); return OM_STAY; }
        if (s_sel == R_ADDR && a == OM_PAD_A) {          /* pad: the next character */
            size_t n = strlen(s_addr);
            if (n < OM_ADDR_MAX) { s_addr[n] = '0'; s_addr[n + 1] = 0; addr_changed(); }
            return OM_STAY;
        }
        if (s_sel == R_ROLE) { s_role ^= 1; put_int("role", s_role); return OM_STAY; }
        if (s_sel == R_ADDR || s_sel == R_PORT) return om_action(OM_DOWN);   /* keyboard: Enter goes on to the next one */
        return OM_STAY;
    case OM_BACKSPACE:
        if (s_sel == R_ADDR) { size_t n = strlen(s_addr); if (n) { s_addr[n - 1] = 0; addr_changed(); } }
        else if (s_sel == R_PORT) { s_port /= 10; if (s_port) put_int("port", s_port); }   /* 0: typing a new one */
        return OM_STAY;
    case OM_CLEAR:
        if (s_sel == R_ADDR) { s_addr[0] = 0; addr_changed(); }
        else if (s_sel == R_PORT) port_set(OM_PORT_DEFAULT);
        return OM_STAY;
    }
    return OM_STAY;
}

void om_char(int ch)
{
    s_msg[0] = 0;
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
void om_set_sel(int sel)
{
    int last = R_ROWS + nbut() - 1;
    s_sel = sel < 0 ? -1 : sel > last ? last : sel;
    if (s_sel == R_MINE || s_sel == R_STATUS) s_sel = R_PORT;
}

int om_click(int kind, int id, int right)
{
    s_msg[0] = 0;
    switch (kind) {
    case NUI_HIT_ROW: om_set_sel(id); return OM_STAY;
    case NUI_HIT_PREV: case NUI_HIT_NEXT:
        om_set_sel(id);
        return om_action(kind == NUI_HIT_PREV || right ? OM_LEFT : OM_RIGHT);
    case NUI_HIT_BUTTON:
        if (right) return OM_STAY;
        om_set_sel(R_ROWS + id);
        return om_action(OM_ENTER);
    }
    return OM_STAY;
}
