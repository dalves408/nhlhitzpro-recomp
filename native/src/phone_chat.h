/* phone_chat.h -- the online chat on a phone (phone_chat.c).
 *
 * F1's PHONE button starts a small web server on this PC (TCP, the online port + 1). The QR code (and the address
 * under it) opens the chat page (ui/phone_chat.html) on a phone on the same network or VPN. The address carries a
 * code made for this PC; the page sends it with every request, so only a phone that saw the code can read or send.
 * The page reads and sends through netplay.c's chat: the lobby's, or the online game's. */
#ifndef PHONE_CHAT_H
#define PHONE_CHAT_H

#include <stddef.h>

/* Start the server on `port` (and the next 9 when it is taken). key: the code ("" or NULL: a new one).
 * wait_ms: keep trying `port` itself this long first (after a restart the old game may still hold it).
 * 1 when it is starting or running. */
int  phone_start(int port, const char *key, int wait_ms);
int  phone_state(void);                 /* 0 off, 1 starting, 2 running, -1 failed (phone_url says why) */
const char *phone_url(void);            /* "http://<this PC>:<port>/#k=<code>", or why it failed */
const char *phone_key(void);
int  phone_port(void);
int  phone_count(void);                 /* phones that asked in the last 5 s */
/* A QR code for text (byte mode, level L, versions 1-6: up to 134 bytes): n*n modules in mods (1 dark), n
 * returned; 0 when it does not fit. */
int  phone_qr(const char *text, unsigned char *mods, int max);

#endif
