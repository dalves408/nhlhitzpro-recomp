/* Online games start at the title screen: the three intro movies (D:\movies\Midway.xmv, nlg.xmv, FMV.xmv) are
 * skipped the way a player skips them on an Xbox, with a button press. While one is open, the game's own pad reads
 * outside its pad ring (the movie player's "skip?" check) see Start + A (recomp_manual.c sub_002F7831).
 * The file has to open and play as usual: a missing or cut-short movie leaves the game waiting forever.
 *
 * On in an online game (NHL_NETPLAY=host:... / join:...). NHL_SKIP_INTROS=1 turns it on in any game, =0 off.
 * Included by kernel_bridge.c (Windows and Linux copies): open notes the handle, NtClose forgets it. */
#ifndef NHL_SKIP_INTROS_H
#define NHL_SKIP_INTROS_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static int nhl_skip_intros_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("NHL_SKIP_INTROS"), *n = getenv("NHL_NETPLAY");
        if (v && *v) on = v[0] != '0';
        else on = n && (strncmp(n, "host:", 5) == 0 || strncmp(n, "join:", 5) == 0);
    }
    return on;
}

/* 1 when `path` (the guest's own, e.g. "D:\movies\Midway.xmv", any case) is an intro movie to skip now. */
static int nhl_skip_intro_movie(const char *path, unsigned len)
{
    static const char *const movies[] = { "\\movies\\midway.xmv", "\\movies\\nlg.xmv", "\\movies\\fmv.xmv" };
    unsigned i, k;
    if (!path || !nhl_skip_intros_on()) return 0;
    for (i = 0; i < sizeof movies / sizeof movies[0]; i++) {
        unsigned m = (unsigned)strlen(movies[i]);
        if (len < m) continue;
        for (k = 0; k < m; k++)
            if (tolower((unsigned char)path[len - m + k]) != movies[i][k]) break;
        if (k == m) return 1;
    }
    return 0;
}

/* The open intro movies: the guest's handle tokens. */
#define NHL_INTRO_MAX 4
static volatile uint32_t s_intro_tok[NHL_INTRO_MAX];

extern volatile LONG nhl_vt_frame;   /* kernel_hal.c: the lockstep frame */
volatile LONG nhl_intros_closed;      /* intro movies closed so far (netplay.c ends its startup race at 3) */
static void nhl_intro_note(uint32_t tok)
{
    int i;
    fprintf(stderr, "  [FILE] intro movie opened at frame %ld\n", (long)nhl_vt_frame);
    for (i = 0; i < NHL_INTRO_MAX; i++)
        if (!s_intro_tok[i]) { s_intro_tok[i] = tok; return; }
}

static void nhl_intro_forget(uint32_t tok)
{
    int i;
    for (i = 0; i < NHL_INTRO_MAX; i++)
        if (tok && s_intro_tok[i] == tok) {
            s_intro_tok[i] = 0;
            InterlockedIncrement(&nhl_intros_closed);
            fprintf(stderr, "  [FILE] intro movie closed at frame %ld\n", (long)nhl_vt_frame);
        }
}

/* 1 while an intro movie is open (to skip). Called by the pad read in recomp_manual.c. */
int nhl_intro_playing(void)
{
    int i;
    for (i = 0; i < NHL_INTRO_MAX; i++)
        if (s_intro_tok[i]) return 1;
    return 0;
}

#endif
