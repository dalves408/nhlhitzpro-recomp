/* nhl_update_linux.c -- the AppImage game's update check (see nhl_update.h), shown in the game's own menu.
 *
 * The work is done by the AppImage's helper, updater.py, run with the AppImage's own Python: appimage.py sets
 * HITZ_UPDATE_PY (that Python), HITZ_UPDATE_SCRIPT (updater.py) and HITZ_UPDATE_IMAGE (the AppImage it may
 * replace) only when updating is allowed, so without them nothing happens. Each step runs on its own thread and
 * reads the helper's output: "offer <version> <have>", "progress <done> <total>", "ready", "ok", "error <msg>". */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "nhl_update.h"

static volatile int s_state = NHL_UPD_NONE, s_cancel;
static volatile long long s_done, s_total;
static volatile pid_t s_child;
static char s_version[32], s_have[32], s_error[160];
static int s_started;

static void set_state(int st) { __atomic_store_n(&s_state, st, __ATOMIC_SEQ_CST); }
int nhl_update_state(void) { return __atomic_load_n(&s_state, __ATOMIC_SEQ_CST); }
const char *nhl_update_version(void) { return s_version; }
const char *nhl_update_have(void) { return s_have; }
const char *nhl_update_error(void) { return s_error; }

void nhl_update_progress(long long *done, long long *total)
{
    if (done) *done = __atomic_load_n(&s_done, __ATOMIC_SEQ_CST);
    if (total) *total = __atomic_load_n(&s_total, __ATOMIC_SEQ_CST);
}

static void fail(const char *msg)
{
    snprintf(s_error, sizeof s_error, "%s", msg);
    set_state(NHL_UPD_FAILED);
}

/* Starts "<python> <updater.py> a1 a2"; its output comes through *out. Returns the pid, or -1. */
static pid_t helper(const char *a1, const char *a2, FILE **out)
{
    const char *py = getenv("HITZ_UPDATE_PY"), *script = getenv("HITZ_UPDATE_SCRIPT");
    int fd[2];
    pid_t pid;
    if (!py || !script || pipe(fd)) return -1;
    pid = fork();
    if (pid == 0) {
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, 0);
        dup2(fd[1], 1);
        close(fd[0]); close(fd[1]);
        for (int i = 3; i < 1024; i++) close(i);
        execl(py, py, script, a1, a2, (char *)NULL);
        _exit(127);
    }
    close(fd[1]);
    if (pid < 0) { close(fd[0]); return -1; }
    *out = fdopen(fd[0], "r");
    if (!*out) { close(fd[0]); kill(pid, SIGKILL); waitpid(pid, NULL, 0); return -1; }
    return pid;
}

static int finish(pid_t pid, FILE *out)
{
    int status = 0;
    fclose(out);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void *check_thread(void *arg)
{
    FILE *out;
    char line[256], v[32], h[32];
    pid_t pid = helper("check", NULL, &out);
    (void)arg;
    if (pid < 0) return NULL;
    while (fgets(line, sizeof line, out))
        if (sscanf(line, "offer %31s %31s", v, h) == 2) {
            memcpy(s_version, v, sizeof v);
            memcpy(s_have, h, sizeof h);
            set_state(NHL_UPD_OFFER);
        }
    finish(pid, out);
    return NULL;
}

static void *download_thread(void *arg)
{
    FILE *out;
    char line[256];
    long long d, t;
    int ready = 0;
    pid_t pid = helper("download", s_version, &out);
    (void)arg;
    if (pid < 0) { fail("The download could not start."); return NULL; }
    __atomic_store_n(&s_child, pid, __ATOMIC_SEQ_CST);
    s_error[0] = 0;
    while (fgets(line, sizeof line, out)) {
        if (sscanf(line, "progress %lld %lld", &d, &t) == 2) {
            __atomic_store_n(&s_total, t, __ATOMIC_SEQ_CST);
            __atomic_store_n(&s_done, d, __ATOMIC_SEQ_CST);
        } else if (!strncmp(line, "ready", 5)) {
            ready = 1;
        } else if (!strncmp(line, "error ", 6)) {
            line[strcspn(line, "\n")] = 0;
            snprintf(s_error, sizeof s_error, "%s", line + 6);
        }
    }
    finish(pid, out);
    __atomic_store_n(&s_child, 0, __ATOMIC_SEQ_CST);
    if (s_cancel) set_state(NHL_UPD_NONE);
    else if (ready) set_state(NHL_UPD_READY);
    else fail(s_error[0] ? s_error : "The download stopped.");
    return NULL;
}

static int run_thread(void *(*fn)(void *))
{
    pthread_t t;
    if (pthread_create(&t, NULL, fn, NULL)) return 0;
    pthread_detach(t);
    return 1;
}

void nhl_update_later(void) { set_state(NHL_UPD_NONE); }

void nhl_update_skip(void)
{
    FILE *out;
    pid_t pid = helper("skip", s_version, &out);
    if (pid > 0) finish(pid, out);
    set_state(NHL_UPD_NONE);
}

void nhl_update_download(void)
{
    if (nhl_update_state() != NHL_UPD_OFFER) return;
    s_cancel = 0;
    __atomic_store_n(&s_done, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&s_total, 0, __ATOMIC_SEQ_CST);
    set_state(NHL_UPD_DOWNLOADING);
    if (!run_thread(download_thread)) fail("The download could not start.");
}

void nhl_update_cancel(void)
{
    pid_t pid = __atomic_load_n(&s_child, __ATOMIC_SEQ_CST);
    if (nhl_update_state() != NHL_UPD_DOWNLOADING) { if (nhl_update_state() == NHL_UPD_READY) set_state(NHL_UPD_NONE); return; }
    s_cancel = 1;
    if (pid > 0) kill(pid, SIGTERM);     /* the helper deletes its part file; the thread then goes to NONE */
}

int nhl_update_install(void)
{
    FILE *out;
    char line[256], pid_text[24];
    int ok = 0;
    pid_t pid;
    if (nhl_update_state() != NHL_UPD_READY) return 0;
    snprintf(pid_text, sizeof pid_text, "%d", (int)getpid());
    pid = helper("install", pid_text, &out);
    if (pid < 0) { fail("The update could not be started."); return 0; }
    s_error[0] = 0;
    while (fgets(line, sizeof line, out)) {
        if (!strncmp(line, "ok", 2)) ok = 1;
        else if (!strncmp(line, "error ", 6)) {
            line[strcspn(line, "\n")] = 0;
            snprintf(s_error, sizeof s_error, "%s", line + 6);
        }
    }
    finish(pid, out);
    if (!ok) fail(s_error[0] ? s_error : "The update could not be put in place.");
    return ok;
}

void nhl_update_start(const char *cmdline)
{
    (void)cmdline;
    if (s_started) return;
    s_started = 1;
    if (!getenv("HITZ_UPDATE_PY") || !getenv("HITZ_UPDATE_SCRIPT") || !getenv("HITZ_UPDATE_IMAGE") ||
        getenv("NHL_NO_UPDATE_CHECK"))
        return;
    run_thread(check_thread);
}
