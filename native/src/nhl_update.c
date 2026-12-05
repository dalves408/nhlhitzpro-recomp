/* nhl_update.c -- the Windows game's update check, shown in the game's own menus (see nhl_update.h).
 *
 * At most once a day, on a background thread at start-up: asks GitHub for the latest release
 * (api.github.com/repos/<repo>/releases/latest) with short timeouts, so an offline start shows nothing. When that
 * release is newer than this program (its version resource) and has NHLHitzPro-Setup-<version>.exe, the state
 * becomes NHL_UPD_OFFER and the renderer shows the in-game update menu (Update now, Not now, Skip this version).
 * Update now downloads that Setup into %TEMP% (progress in the menu), checks its SHA-256 against the digest GitHub
 * lists for the file, then runs it silently over this program's own folder (/DIR) and closes the game; Setup
 * starts the game again when it is done (/RELAUNCH=1). Saves, settings and game files stay. No window is shown,
 * so Steam Big Picture and other full-screen launchers stay in the game.
 *
 * Only for a folder that Setup installed (it has version.txt). Off when settings.ini has [update] check=0 (the
 * settings' "Check for updates"), when the command line has --no-update-check, or NHL_NO_UPDATE_CHECK or
 * RECOMPLAUNCHER_MODE is set (RecompLauncher updates the game itself). settings.ini [update] last_check (a time)
 * and skip (a version) are written here.
 * For tests: NHL_UPDATE_AS_VERSION=1.1.2 acts as that version (and skips the version.txt test); delete
 * last_check to check again at once. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nhl_update.h"
#include "../overrides/nhl_data_dir.h"

#define REPO "dalves408/nhlhitzpro-recomp"
#define CHECK_EVERY (20 * 60 * 60)          /* seconds: about once a day */

/* ---- small helpers ---------------------------------------------------------------------------------------- */
static void settings_path(char *out, size_t n)
{
    if (!nhl_data_path(out, n, "settings.ini")) snprintf(out, n, "settings.ini");
}

/* "1.1.3" from this program's version resource */
static int own_version(char *out, size_t n)
{
    char exe[MAX_PATH];
    DWORD handle = 0, size;
    void *block;
    VS_FIXEDFILEINFO *info;
    UINT len;
    int ok = 0;
    if (!GetModuleFileNameA(NULL, exe, sizeof exe)) return 0;
    size = GetFileVersionInfoSizeA(exe, &handle);
    if (!size || !(block = malloc(size))) return 0;
    if (GetFileVersionInfoA(exe, 0, size, block) && VerQueryValueA(block, "\\", (void **)&info, &len) && info) {
        snprintf(out, n, "%u.%u.%u", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                 HIWORD(info->dwFileVersionLS));
        ok = 1;
    }
    free(block);
    return ok;
}

/* <0, 0, >0 like strcmp, number by number ("1.1.10" > "1.1.9") */
static int compare_versions(const char *a, const char *b)
{
    while (*a || *b) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
        if ((*a && (*a < '0' || *a > '9')) || (*b && (*b < '0' || *b > '9'))) break;   /* "-test" and such */
    }
    return 0;
}

/* The string value of "key" in JSON text, searching from `from`: "key":"value". Returns the end, or NULL. */
static const char *json_string(const char *from, const char *key, char *out, size_t n)
{
    char pat[64];
    const char *p, *e;
    snprintf(pat, sizeof pat, "\"%s\":", key);
    p = strstr(from, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ') p++;
    if (*p != '"') return NULL;
    e = strchr(++p, '"');
    if (!e || (size_t)(e - p) >= n) return NULL;
    memcpy(out, p, (size_t)(e - p));
    out[e - p] = 0;
    return e;
}

/* ---- HTTP ------------------------------------------------------------------------------------------------- */
typedef struct {
    HINTERNET session, connect, request;
} Http;

static void http_close(Http *h)
{
    if (h->request) WinHttpCloseHandle(h->request);
    if (h->connect) WinHttpCloseHandle(h->connect);
    if (h->session) WinHttpCloseHandle(h->session);
    memset(h, 0, sizeof *h);
}

/* Opens an https GET (redirects followed); 1 when the server answered 200. timeout in milliseconds. */
static int http_get(Http *h, const wchar_t *url, int timeout, const wchar_t *accept)
{
    URL_COMPONENTSW parts;
    wchar_t host[256], path[2048];
    DWORD code = 0, size = sizeof code, policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    memset(h, 0, sizeof *h);
    memset(&parts, 0, sizeof parts);
    parts.dwStructSize = sizeof parts;
    parts.lpszHostName = host; parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path; parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url, 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) return 0;
    h->session = WinHttpOpen(L"NHLHitzPro-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h->session) return 0;
    WinHttpSetTimeouts(h->session, timeout, timeout, timeout, timeout);
    h->connect = WinHttpConnect(h->session, host, parts.nPort, 0);
    if (!h->connect) return 0;
    h->request = WinHttpOpenRequest(h->connect, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!h->request) return 0;
    WinHttpSetOption(h->request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof policy);
    if (accept) WinHttpAddRequestHeaders(h->request, accept, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
    if (!WinHttpSendRequest(h->request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) ||
        !WinHttpReceiveResponse(h->request, NULL) ||
        !WinHttpQueryHeaders(h->request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &size,
                             NULL))
        return 0;
    return code == 200;
}

/* ---- the latest release ----------------------------------------------------------------------------------- */
typedef struct {
    char version[32];
    char setup_url[512];
    char sha256[65];
    unsigned long long size;
} Release;

static int latest_release(Release *r)
{
    Http h;
    char *body = NULL, name[96], digest[80];
    const char *p;
    size_t len = 0, cap = 0;
    DWORD got;
    int ok = 0;
    memset(r, 0, sizeof *r);
    if (!http_get(&h, L"https://api.github.com/repos/" REPO L"/releases/latest", 2500,
                  L"Accept: application/vnd.github+json"))
        goto done;
    for (;;) {                                         /* the reply is about 10 KB */
        if (len + 16384 + 1 > cap) {
            char *more = (char *)realloc(body, cap = len + 65536);
            if (!more || cap > (1u << 22)) goto done;
            body = more;
        }
        if (!WinHttpReadData(h.request, body + len, 16384, &got)) goto done;
        if (!got) break;
        len += got;
    }
    body[len] = 0;
    if (!json_string(body, "tag_name", name, sizeof name) || name[0] != 'v') goto done;
    snprintf(r->version, sizeof r->version, "%s", name + 1);
    snprintf(name, sizeof name, "\"name\":\"NHLHitzPro-Setup-%s.exe\"", r->version);
    p = strstr(body, name);                            /* the Setup's asset; its fields follow its name */
    if (!p) goto done;
    if (!json_string(p, "browser_download_url", r->setup_url, sizeof r->setup_url)) goto done;
    if (!json_string(p, "digest", digest, sizeof digest) || strncmp(digest, "sha256:", 7) || strlen(digest) != 71)
        goto done;
    memcpy(r->sha256, digest + 7, 65);
    {
        const char *s = strstr(p, "\"size\":");
        if (s) r->size = _strtoui64(s + 7, NULL, 10);
    }
    {
        static const char prefix[] = "https://github.com/" REPO "/releases/download/";
        ok = strncmp(r->setup_url, prefix, sizeof prefix - 1) == 0;   /* only this project's own downloads */
    }
done:
    free(body);
    http_close(&h);
    return ok;
}

/* ---- the download --------------------------------------------------------------------------------------- */
static int sha256_file(const wchar_t *file, char hex[65])
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    HANDLE f = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    unsigned char buf[65536], out[32];
    DWORD got;
    int ok = 0, i;
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0 ||
        BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) < 0)
        goto done;
    while (ReadFile(f, buf, sizeof buf, &got, NULL) && got)
        if (BCryptHashData(hash, buf, got, 0) < 0) goto done;
    if (BCryptFinishHash(hash, out, sizeof out, 0) < 0) goto done;
    for (i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", out[i]);
    ok = 1;
done:
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    return ok;
}

/* ---- the state, shared with the renderer ---------------------------------------------------------------------- */
static volatile LONG s_state = NHL_UPD_NONE, s_cancel, s_started;
static volatile LONG64 s_done;
static Release s_rel;
static char s_have[32], s_error[160];
static wchar_t s_file[MAX_PATH];

static void set_state(LONG st) { InterlockedExchange(&s_state, st); }

int nhl_update_state(void) { return (int)InterlockedCompareExchange(&s_state, 0, 0); }
const char *nhl_update_version(void) { return s_rel.version; }
const char *nhl_update_have(void) { return s_have; }
const char *nhl_update_error(void) { return s_error; }

void nhl_update_progress(long long *done, long long *total)
{
    if (done) *done = InterlockedCompareExchange64(&s_done, 0, 0);
    if (total) *total = (long long)s_rel.size;
}

static void fail(const char *msg)
{
    snprintf(s_error, sizeof s_error, "%s", msg);
    set_state(NHL_UPD_FAILED);
}

static DWORD WINAPI download_thread(void *arg)
{
    Http h;
    wchar_t url[512];
    HANDLE f = INVALID_HANDLE_VALUE;
    unsigned char buf[65536];
    DWORD got, wrote;
    char hex[65];
    const char *err = NULL;
    (void)arg;
    MultiByteToWideChar(CP_UTF8, 0, s_rel.setup_url, -1, url, 512);
    if (!http_get(&h, url, 15000, NULL)) { err = "The download could not start. Check the internet connection."; goto done; }
    f = CreateFileW(s_file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { err = "The download could not be saved in the temporary folder."; goto done; }
    while (!s_cancel) {
        if (!WinHttpReadData(h.request, buf, sizeof buf, &got)) { err = "The download stopped. Check the internet connection."; goto done; }
        if (!got) break;
        if (!WriteFile(f, buf, got, &wrote, NULL) || wrote != got) { err = "The download could not be saved. Is the disk full?"; goto done; }
        InterlockedExchangeAdd64(&s_done, got);
    }
    CloseHandle(f);
    f = INVALID_HANDLE_VALUE;
    if (s_cancel) goto done;
    if (!sha256_file(s_file, hex) || _stricmp(hex, s_rel.sha256)) {
        err = "The download did not match the release, so it was not used.";
        goto done;
    }
done:
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    http_close(&h);
    if (s_cancel) { DeleteFileW(s_file); set_state(NHL_UPD_NONE); }
    else if (err) { DeleteFileW(s_file); fail(err); }
    else set_state(NHL_UPD_READY);
    return 0;
}

/* ---- what the menu does --------------------------------------------------------------------------------------- */
void nhl_update_later(void) { set_state(NHL_UPD_NONE); }

void nhl_update_skip(void)
{
    char ini[MAX_PATH];
    settings_path(ini, sizeof ini);
    WritePrivateProfileStringA("update", "skip", s_rel.version, ini);
    set_state(NHL_UPD_NONE);
}

void nhl_update_download(void)
{
    wchar_t temp[MAX_PATH];
    HANDLE t;
    if (nhl_update_state() != NHL_UPD_OFFER) return;
    if (!GetTempPathW(MAX_PATH, temp)) { fail("There is no temporary folder to download to."); return; }
    swprintf(s_file, MAX_PATH, L"%lsNHLHitzPro-Setup-%hs.exe", temp, s_rel.version);
    InterlockedExchange64(&s_done, 0);
    InterlockedExchange(&s_cancel, 0);
    set_state(NHL_UPD_DOWNLOADING);
    t = CreateThread(NULL, 0, download_thread, NULL, 0, NULL);
    if (!t) { fail("The download could not start."); return; }
    CloseHandle(t);
}

void nhl_update_cancel(void)
{
    if (nhl_update_state() == NHL_UPD_DOWNLOADING) InterlockedExchange(&s_cancel, 1);   /* the thread goes to NONE */
    else if (nhl_update_state() == NHL_UPD_READY) { DeleteFileW(s_file); set_state(NHL_UPD_NONE); }
}

int nhl_update_install(void)
{
    wchar_t dir[MAX_PATH], params[MAX_PATH + 128], *slash;
    if (nhl_update_state() != NHL_UPD_READY) return 0;
    if (!GetModuleFileNameW(NULL, dir, MAX_PATH) || !(slash = wcsrchr(dir, L'\\'))) {
        fail("The game's folder could not be found.");
        return 0;
    }
    *slash = 0;
    /* silent: no window at all (Big Picture stays in the game); Setup closes this game if it is still running,
     * updates this folder, and starts the game again */
    swprintf(params, sizeof params / sizeof *params,
             L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /SP- /DIR=\"%ls\" /RELAUNCH=1", dir);
    if ((INT_PTR)ShellExecuteW(NULL, L"open", s_file, params, NULL, SW_HIDE) <= 32) {
        fail("The update could not be started.");
        return 0;
    }
    return 1;
}

/* ---- the check ---------------------------------------------------------------------------------------------- */
static DWORD WINAPI check_thread(void *arg)
{
    char ini[MAX_PATH], skip[32];
    (void)arg;
    if (!own_version(s_have, sizeof s_have) || !latest_release(&s_rel)) return 0;
    if (getenv("NHL_UPDATE_AS_VERSION"))               /* testing: act as an older version */
        snprintf(s_have, sizeof s_have, "%s", getenv("NHL_UPDATE_AS_VERSION"));
    if (compare_versions(s_rel.version, s_have) <= 0) return 0;
    settings_path(ini, sizeof ini);
    GetPrivateProfileStringA("update", "skip", "", skip, sizeof skip, ini);
    if (!strcmp(skip, s_rel.version)) return 0;
    set_state(NHL_UPD_OFFER);
    return 0;
}

/* Setup wrote version.txt next to the program: only such a folder can be updated by Setup in place. */
static int installed_by_setup(void)
{
    char path[MAX_PATH], *slash;
    if (!GetModuleFileNameA(NULL, path, sizeof path) || !(slash = strrchr(path, '\\'))) return 0;
    snprintf(slash + 1, sizeof path - (size_t)(slash + 1 - path), "version.txt");
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

void nhl_update_start(const char *cmdline)
{
    char ini[MAX_PATH], stamp[32];
    long long last;
    time_t now = time(NULL);
    HANDLE t;
    if (InterlockedExchange(&s_started, 1)) return;
    if ((cmdline && strstr(cmdline, "--no-update-check")) || getenv("NHL_NO_UPDATE_CHECK") ||
        getenv("RECOMPLAUNCHER_MODE"))                 /* started by RecompLauncher, which updates the game */
        return;
    if (!getenv("NHL_UPDATE_AS_VERSION") && !installed_by_setup()) return;
    settings_path(ini, sizeof ini);
    if (!GetPrivateProfileIntA("update", "check", 1, ini)) return;
    GetPrivateProfileStringA("update", "last_check", "0", stamp, sizeof stamp, ini);
    last = _strtoi64(stamp, NULL, 10);
    if (last > 0 && now >= last && now - last < CHECK_EVERY) return;
    snprintf(stamp, sizeof stamp, "%lld", (long long)now);
    WritePrivateProfileStringA("update", "last_check", stamp, ini);      /* also when offline: once a day */
    t = CreateThread(NULL, 0, check_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
