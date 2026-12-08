/* phone_chat.c -- the online chat on a phone (see phone_chat.h).
 *
 * A small HTTP/1.1 server, one request per connection (Connection: close), one thread:
 *   GET  /                               the page (src/phone_page.h, made from ui/phone_chat.html)
 *   GET  /api/state?k=<code>&since=<n>   JSON: who is in, the status line, the chat lines from n on
 *   POST /api/say?k=<code>               body: a message (60 characters at most), sent as this PC's player
 * Anything else: 404. A wrong code: 403. */
#ifdef _WIN32
#define _CRT_RAND_S
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef int socklen_t;
#define PC_CLOSE closesocket
#define PC_SEND_FLAGS 0
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define PC_CLOSE close
#define PC_SEND_FLAGS MSG_NOSIGNAL
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "phone_chat.h"
#include "phone_page.h"

extern int  netplay_lobby_seats(char names[][33], int *players, int *rtt, int *you, int max);
extern void netplay_lobby_status(char *out, size_t n);
extern int  netplay_lobby_say(const char *text);
extern unsigned netplay_chat_total(void);
extern int  netplay_chat_line_at(unsigned i, int *who, char *name, size_t nn, char *text, size_t tn);
extern int  netplay_local_addrs(char *out, size_t n);
extern int  netplay_on(void);

static volatile int s_state;              /* phone_state() */
static int s_port_want, s_port, s_wait_ms;
static char s_key[16], s_url[128];
static struct { uint32_t ip, seen; } s_cl[8];

static uint32_t pc_ms(void)
{
#ifdef _WIN32
    return (uint32_t)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000u + t.tv_nsec / 1000000);
#endif
}
static void pc_sleep(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

/* ---- the QR code: byte mode, error correction level L, versions 1-6, mask 0 ----------------------------- */
static const unsigned char QR_EC[7] = { 0, 7, 10, 15, 20, 26, 18 };          /* ec codewords per block */
static const unsigned char QR_BLOCKS[7] = { 0, 1, 1, 1, 1, 1, 2 };
static const unsigned char QR_DATA[7] = { 0, 19, 34, 55, 80, 108, 68 };      /* data codewords per block */
static const unsigned char QR_ALIGN[7] = { 0, 0, 18, 22, 26, 30, 34 };      /* the second alignment position */

static unsigned qr_mul(unsigned x, unsigned y)
{
    unsigned z = 0;
    int i;
    for (i = 7; i >= 0; i--) { z = (z << 1) ^ ((z >> 7) * 0x11D); z ^= ((y >> i) & 1) * x; }
    return z & 0xFF;
}

int phone_qr(const char *text, unsigned char *mods, int max)
{
    unsigned char cw[160], fin[200], div[32], ecc[2][32], fn[41 * 41];
    size_t len = strlen(text);
    int ver, cap = 0, n, nb, ec, nd, i, j, k, bits = 0, x, y, right, total;
    for (ver = 1; ver <= 6; ver++) {
        cap = QR_BLOCKS[ver] * QR_DATA[ver];
        if (4 + 8 + 8 * (int)len <= cap * 8) break;
    }
    if (ver > 6) return 0;
    n = ver * 4 + 17;
    if (n * n > max) return 0;
    ec = QR_EC[ver]; nb = QR_BLOCKS[ver]; nd = QR_DATA[ver];
    /* the data: mode 0100, the length, the bytes, a terminator, then pad bytes */
    memset(cw, 0, sizeof cw);
#define PUT(v, nbits) do { int b_; for (b_ = (nbits) - 1; b_ >= 0; b_--) { if (((v) >> b_) & 1) cw[bits >> 3] |= (unsigned char)(0x80 >> (bits & 7)); bits++; } } while (0)
    PUT(4u, 4);
    PUT((unsigned)len, 8);
    for (i = 0; i < (int)len; i++) PUT((unsigned char)text[i], 8);
#undef PUT
    bits += cap * 8 - bits < 4 ? cap * 8 - bits : 4;
    bits = (bits + 7) / 8;
    for (i = bits, k = 0; i < cap; i++, k++) cw[i] = k & 1 ? 0x11 : 0xEC;
    /* Reed-Solomon: the divisor, then each block's remainder */
    memset(div, 0, sizeof div);
    div[ec - 1] = 1;
    {
        unsigned root = 1;
        for (i = 0; i < ec; i++) {
            for (j = 0; j < ec; j++) { div[j] = (unsigned char)qr_mul(div[j], root); if (j + 1 < ec) div[j] ^= div[j + 1]; }
            root = qr_mul(root, 2);
        }
    }
    for (k = 0; k < nb; k++) {
        unsigned char *r = ecc[k];
        memset(r, 0, 32);
        for (i = 0; i < nd; i++) {
            unsigned f = cw[k * nd + i] ^ r[0];
            memmove(r, r + 1, (size_t)ec - 1); r[ec - 1] = 0;
            for (j = 0; j < ec; j++) r[j] ^= (unsigned char)qr_mul(div[j], f);
        }
    }
    for (i = 0, k = 0; i < nd; i++) for (j = 0; j < nb; j++) fin[k++] = cw[j * nd + i];
    for (i = 0; i < ec; i++) for (j = 0; j < nb; j++) fin[k++] = ecc[j][i];
    total = k;
    /* the fixed patterns */
    memset(mods, 0, (size_t)n * n); memset(fn, 0, sizeof fn);
#define SETF(X, Y, V) do { mods[(Y) * n + (X)] = (unsigned char)((V) ? 1 : 0); fn[(Y) * n + (X)] = 1; } while (0)
    for (i = 0; i < n; i++) { SETF(6, i, i % 2 == 0); SETF(i, 6, i % 2 == 0); }
    {
        const int cx[3] = { 3, n - 4, 3 }, cy[3] = { 3, 3, n - 4 };
        for (k = 0; k < 3; k++)
            for (j = -4; j <= 4; j++)
                for (i = -4; i <= 4; i++) {
                    int xx = cx[k] + i, yy = cy[k] + j, d = abs(i) > abs(j) ? abs(i) : abs(j);
                    if (xx >= 0 && xx < n && yy >= 0 && yy < n) SETF(xx, yy, d != 2 && d != 4);
                }
    }
    if (ver >= 2) {                                   /* versions 2-6: one alignment pattern */
        int a = QR_ALIGN[ver];
        for (j = -2; j <= 2; j++)
            for (i = -2; i <= 2; i++) SETF(a + i, a + j, (abs(i) > abs(j) ? abs(i) : abs(j)) != 1);
    }
    {   /* the format bits: level L (01), mask 0 */
        unsigned dat = 1u << 3, rem = dat, fb;
        for (i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        fb = ((dat << 10) | rem) ^ 0x5412;
#define FB(I) ((fb >> (I)) & 1)
        for (i = 0; i < 6; i++) SETF(8, i, FB(i));
        SETF(8, 7, FB(6)); SETF(8, 8, FB(7)); SETF(7, 8, FB(8));
        for (i = 9; i < 15; i++) SETF(14 - i, 8, FB(i));
        for (i = 0; i < 8; i++) SETF(n - 1 - i, 8, FB(i));
        for (i = 8; i < 15; i++) SETF(8, n - 15 + i, FB(i));
        SETF(8, n - 8, 1);
#undef FB
    }
#undef SETF
    /* the codewords, zigzag from the bottom right, then mask 0 */
    i = 0;
    for (right = n - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (y = 0; y < n; y++)
            for (j = 0; j < 2; j++) {
                int up = ((right + 1) & 2) == 0, yy = up ? n - 1 - y : y;
                x = right - j;
                if (!fn[yy * n + x] && i < total * 8) { mods[yy * n + x] = (unsigned char)((fin[i >> 3] >> (7 - (i & 7))) & 1); i++; }
            }
    }
    for (y = 0; y < n; y++) for (x = 0; x < n; x++) if (!fn[y * n + x] && (x + y) % 2 == 0) mods[y * n + x] ^= 1;
    return n;
}

/* ---- the server ------------------------------------------------------------------------------------- */
static void send_all(SOCKET c, const char *b, size_t n)
{
    while (n) {
        int w = send(c, b, (int)(n > 65536 ? 65536 : n), PC_SEND_FLAGS);
        if (w <= 0) return;
        b += w; n -= (size_t)w;
    }
}
static void reply(SOCKET c, int code, const char *type, const void *body, size_t n)
{
    char h[256];
    int hn = snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-store\r\n"
                      "Connection: close\r\n\r\n", code, code == 200 ? "OK" : code == 403 ? "Forbidden" : code == 409 ? "Conflict" : "Not Found",
                      type, (unsigned)n);
    send_all(c, h, (size_t)hn);
    if (n) send_all(c, (const char *)body, n);
}

/* `key`=value from a query string, into out (letters and digits only, the rest stops it) */
static void qget(const char *q, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key), i = 0;
    out[0] = 0;
    while (q && *q) {
        if (!strncmp(q, key, kl) && q[kl] == '=') {
            q += kl + 1;
            while (*q && *q != '&' && i + 1 < n) out[i++] = *q++;
            out[i] = 0;
            return;
        }
        q = strchr(q, '&');
        if (q) q++;
    }
}

/* JSON text: quotes and backslashes escaped (the chat's text is already plain ASCII) */
static size_t jstr(char *o, size_t room, const char *s)
{
    size_t u = 0;
    if (room < 3) return 0;
    o[u++] = '"';
    for (; *s && u + 3 < room; s++) {
        if (*s == '"' || *s == '\\') o[u++] = '\\';
        if ((unsigned char)*s >= 32) o[u++] = *s;
    }
    o[u++] = '"';
    o[u] = 0;
    return u;
}

static void state_json(char *o, size_t room, unsigned since)
{
    char names[4][33], seat[4][40], st[160], nm[40], tx[80], me[40] = "";
    int pl[4], rtt[4], you[4], npc, k, j, ns = 0, who, first = 1;
    unsigned total = netplay_chat_total(), i, from;
    int sy[4];
    size_t u = 0;
#define ADD(...) do { if (u < room) u += (size_t)snprintf(o + u, room - u, __VA_ARGS__); } while (0)
#define ADDS(S) do { if (u < room) u += jstr(o + u, room - u, (S)); } while (0)
    npc = netplay_lobby_seats(names, pl, rtt, you, 4);
    for (k = 0; k < npc; k++)
        for (j = 0; j < pl[k] && ns < 4; j++, ns++) {
            if (j) snprintf(seat[ns], sizeof seat[ns], "%.28s %d", names[k], j + 1);
            else snprintf(seat[ns], sizeof seat[ns], "%.32s", names[k]);
            sy[ns] = you[k];
            if (you[k] && !me[0]) snprintf(me, sizeof me, "%.32s", names[k]);
        }
    netplay_lobby_status(st, sizeof st);
    ADD("{\"me\":"); ADDS(me);
    ADD(",\"seats\":[");
    for (k = 0; k < ns; k++) { ADD("%s{\"name\":", k ? "," : ""); ADDS(seat[k]); ADD(",\"you\":%s}", sy[k] ? "true" : "false"); }
    ADD("],\"status\":"); ADDS(st);
    from = since > total ? 0 : since;
    if (total - from > 32) from = total - 32;
    ADD(",\"n\":%u,\"reset\":%s,\"open\":%s,\"lines\":[", total, since > total ? "true" : "false", netplay_on() ? "false" : "true");
    for (i = from; i < total; i++) {
        if (!netplay_chat_line_at(i, &who, nm, sizeof nm, tx, sizeof tx)) continue;
        ADD("%s{\"who\":%d,\"name\":", first ? "" : ",", who); ADDS(nm);
        ADD(",\"text\":"); ADDS(tx); ADD("}");
        first = 0;
    }
    ADD("]}");
#undef ADD
#undef ADDS
}

static void seen(uint32_t ip)
{
    uint32_t now = pc_ms();
    int k, old = 0;
    for (k = 0; k < 8; k++) if (s_cl[k].ip == ip) { s_cl[k].seen = now ? now : 1; return; }
    for (k = 0; k < 8; k++) {                       /* an empty slot, else the one heard from longest ago */
        if (!s_cl[k].seen) { old = k; break; }
        if (now - s_cl[k].seen > now - s_cl[old].seen) old = k;
    }
    s_cl[old].ip = ip; s_cl[old].seen = now ? now : 1;
}

static void serve(SOCKET c, uint32_t ip)
{
    char b[4096], *path, *q, *body, *e, k[24], sv[16];
    int n = 0, need = -1;
    for (;;) {                                         /* the head, then the body its Content-Length gives */
        int r = recv(c, b + n, (int)sizeof b - 1 - n, 0);
        if (r <= 0) break;
        n += r; b[n] = 0;
        if (need < 0 && (e = strstr(b, "\r\n\r\n"))) {
            const char *cl = strstr(b, "Content-Length:");
            if (!cl) cl = strstr(b, "content-length:");
            need = (int)(e + 4 - b) + (cl && cl < e ? atoi(cl + 15) : 0);
        }
        if ((need >= 0 && n >= need) || n >= (int)sizeof b - 1) break;
    }
    if (need < 0) return;
    e = strstr(b, "\r\n\r\n");
    body = e + 4;
    if (n > need) b[need] = 0;
    path = strchr(b, ' ');
    if (!path) return;
    *path++ = 0;
    q = strchr(path, ' '); if (q) *q = 0;
    q = strchr(path, '?'); if (q) *q++ = 0;
    if (!strcmp(path, "/") || !strcmp(path, "/index.html")) { reply(c, 200, "text/html; charset=utf-8", PHONE_PAGE, PHONE_PAGE_LEN); return; }
    if (strncmp(path, "/api/", 5)) { reply(c, 404, "text/plain", "not here", 8); return; }
    qget(q, "k", k, sizeof k);
    if (!s_key[0] || strcmp(k, s_key)) { reply(c, 403, "text/plain", "old code", 8); return; }
    seen(ip);
    if (!strcmp(path, "/api/state") && !strcmp(b, "GET")) {
        static char j[12000];
        qget(q, "since", sv, sizeof sv);
        state_json(j, sizeof j, (unsigned)strtoul(sv, NULL, 10));
        reply(c, 200, "application/json", j, strlen(j));
    } else if (!strcmp(path, "/api/say") && !strcmp(b, "POST")) {
        char t[61];
        size_t i, m = 0;
        for (i = 0; body[i] && body[i] != '\r' && body[i] != '\n' && m < 60; i++)
            if ((unsigned char)body[i] >= 32) t[m++] = body[i];
        t[m] = 0;
        if (m && netplay_lobby_say(t)) reply(c, 200, "text/plain", "ok", 2);
        else reply(c, 409, "text/plain", "not sent", 8);
    } else reply(c, 404, "text/plain", "not here", 8);
}

/* the address for the link: the NHL_NETPLAY_BIND test address, else this PC's home network one (192.168.x,
 * 10.x, 172.16-31.x) before a VPN's */
static void pick_addr(char *out, size_t n)
{
    char all[256], *p, *best = NULL;
    const char *v = getenv("NHL_NETPLAY_BIND");
    if (v && *v) { snprintf(out, n, "%s", v); return; }
    out[0] = 0;
    if (!netplay_local_addrs(all, sizeof all)) { snprintf(out, n, "127.0.0.1"); return; }
    for (p = strtok(all, ", "); p; p = strtok(NULL, ", ")) {
        int a = 0, b = 0;
        sscanf(p, "%d.%d", &a, &b);
        if (!best) best = p;
        if (a == 192 && b == 168) { best = p; break; }
        if (a == 10 || (a == 172 && b >= 16 && b <= 31)) best = p;
    }
    snprintf(out, n, "%s", best ? best : "127.0.0.1");
}

#ifdef _WIN32
static DWORD WINAPI phone_thread(LPVOID arg)
#else
static void *phone_thread(void *arg)
#endif
{
    SOCKET ls = INVALID_SOCKET;
    struct sockaddr_in a;
    uint32_t t0 = pc_ms();
    const char *v = getenv("NHL_NETPLAY_BIND");
    char ip[64];
    int p = 0, on = 1;
    (void)arg;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (v && *v) inet_pton(AF_INET, v, &a.sin_addr);
    for (;;) {                                          /* the port asked for (waiting for it a while), then the next ones */
        int port = s_port_want + p;
        ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (ls == INVALID_SOCKET) break;
#ifndef _WIN32
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);   /* past TIME_WAIT after a restart */
        fcntl(ls, F_SETFD, FD_CLOEXEC);
#else
        (void)on;
#endif
        a.sin_port = htons((unsigned short)port);
        if (bind(ls, (struct sockaddr *)&a, sizeof a) == 0 && listen(ls, 8) == 0) { s_port = port; break; }
        PC_CLOSE(ls); ls = INVALID_SOCKET;
        if (p == 0 && (int)(pc_ms() - t0) < s_wait_ms) { pc_sleep(250); continue; }
        if (++p >= 10) break;
    }
    if (ls == INVALID_SOCKET) {
        snprintf(s_url, sizeof s_url, "Cannot use TCP ports %d-%d on this PC", s_port_want, s_port_want + 9);
        fprintf(stderr, "[PHONE] %s\n", s_url);
        s_state = -1;
        return 0;
    }
    pick_addr(ip, sizeof ip);
    snprintf(s_url, sizeof s_url, "http://%s:%d/#k=%s", ip, s_port, s_key);
    fprintf(stderr, "[PHONE] chat page on TCP %d\n", s_port);
    fflush(stderr);
    s_state = 2;
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        SOCKET c = accept(ls, (struct sockaddr *)&from, &fl);
        if (c == INVALID_SOCKET) { pc_sleep(50); continue; }
        {
#ifdef _WIN32
            DWORD to = 2000;
#else
            struct timeval to = { 2, 0 };
#endif
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
            setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, (const char *)&to, sizeof to);
        }
        serve(c, from.sin_addr.s_addr);
#ifdef _WIN32
        shutdown(c, SD_SEND);
#else
        shutdown(c, SHUT_WR);
#endif
        PC_CLOSE(c);
    }
}

static void new_key(char *k, int n)
{
    static const char A[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    int i;
#ifdef _WIN32
    for (i = 0; i < n; i++) { unsigned r = 0; rand_s(&r); k[i] = A[r % (sizeof A - 1)]; }
#else
    unsigned char r[32];
    FILE *f = fopen("/dev/urandom", "rb");
    size_t got = f ? fread(r, 1, (size_t)n, f) : 0;
    if (f) fclose(f);
    for (i = 0; i < n; i++) k[i] = A[(i < (int)got ? r[i] : (unsigned)rand() ^ pc_ms() >> i) % (sizeof A - 1)];
#endif
    k[n] = 0;
}

int phone_start(int port, const char *key, int wait_ms)
{
    if (s_state > 0) return 1;
#ifdef _WIN32
    {
        static int wsa;
        if (!wsa) { WSADATA wd; WSAStartup(MAKEWORD(2, 2), &wd); wsa = 1; }
    }
#endif
    if (key && *key) snprintf(s_key, sizeof s_key, "%.10s", key);
    else if (!s_key[0]) new_key(s_key, 10);
    s_port_want = port; s_wait_ms = wait_ms;
    s_url[0] = 0;
    s_state = 1;
#ifdef _WIN32
    {
        HANDLE h = CreateThread(NULL, 0, phone_thread, NULL, 0, NULL);
        if (!h) { s_state = -1; snprintf(s_url, sizeof s_url, "Cannot start the phone chat"); return 0; }
        CloseHandle(h);
    }
#else
    {
        pthread_t t;
        if (pthread_create(&t, NULL, phone_thread, NULL) != 0) { s_state = -1; snprintf(s_url, sizeof s_url, "Cannot start the phone chat"); return 0; }
        pthread_detach(t);
    }
#endif
    return 1;
}

int phone_state(void) { return s_state; }
const char *phone_url(void) { return s_url; }
const char *phone_key(void) { return s_key; }
int phone_port(void) { return s_port; }
int phone_count(void)
{
    uint32_t now = pc_ms();
    int k, n = 0;
    for (k = 0; k < 8; k++) if (s_cl[k].seen && now - s_cl[k].seen < 5000) n++;
    return n;
}
