/* nhl_update.h -- the game's once-a-day update check, shown in the game's own menu look (no windows).
 *
 * nhl_update_start() runs the check on a background thread; the renderer's overlay polls nhl_update_state()
 * and draws nui_update() (ui/nhl_ui.h) over the game, paused, when an update is offered. Windows: nhl_update.c
 * (GitHub release + silent Setup). Linux: the AppImage's launcher checks and passes the result in. */
#ifndef NHL_UPDATE_H
#define NHL_UPDATE_H

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NHL_UPD_NONE,           /* nothing to show (no update, offline, turned off, dismissed) */
    NHL_UPD_OFFER,          /* a newer version is ready: ask */
    NHL_UPD_DOWNLOADING,    /* nhl_update_progress() */
    NHL_UPD_READY,          /* downloaded and verified: call nhl_update_install() */
    NHL_UPD_FAILED          /* nhl_update_error() says why; the game goes on as it is */
};

void nhl_update_start(const char *cmdline);   /* once at start-up; returns at once */
int nhl_update_state(void);
const char *nhl_update_version(void);         /* the new version, "1.1.4" */
const char *nhl_update_have(void);            /* this one */
void nhl_update_progress(long long *done, long long *total);
const char *nhl_update_error(void);

void nhl_update_later(void);      /* Not now / Keep playing: asks again tomorrow */
void nhl_update_skip(void);       /* Skip this version */
void nhl_update_download(void);   /* Update now */
void nhl_update_cancel(void);     /* stops the download; nothing is changed */
int nhl_update_install(void);     /* starts the update; 1: the game must exit now (it starts again by itself) */

#ifdef __cplusplus
}
#endif

#endif
