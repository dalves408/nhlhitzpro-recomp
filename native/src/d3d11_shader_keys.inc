/* d3d11_shader_keys.inc -- shader prebuild and shader keys for the D3D11 back end
 * (#included by backend_d3d11.c after d3d11_gvs.inc). Same key format and the same
 * shader_keys.txt as the GL back end (gl_shader_prewarm.inc):
 *   V <fixed> <hash> <nslots> <input_mask> <program words...>   a GPU vertex program
 *   Q <vref> <36 combiner words>                                a combiner pixel shader
 * (vref names the vertex program the GL back end links it with; D3D11 builds the pixel
 * shader on its own and ignores it). A key is only register-combiner and vertex-program
 * state the game set: no paths, names or hardware details.
 *
 *   shader_keys.txt          starter list beside the game (Setup and ZIP; grown from players'
 *                            logs by scripts/merge_shader_keys.py, not committed)
 *   <shadercache>\keys.txt   this PC's list: every key the game builds here is appended
 *   <shadercache>\prebuilt.txt  hashes of the keys whose prebuild finished on this PC: a starter
 *                            list with many keys not in it means a first start (build_screen)
 *
 * At the first frame every listed key is compiled on two low-priority worker threads into
 * the in-memory tables (and the on-disk bytecode cache), so a shader is ready before the game
 * first needs it instead of stalling that frame. The render thread never waits for them: a
 * pixel shader still being built draws with the generic combiner shader meanwhile, and a
 * vertex program still compiling draws on the CPU path, as on a first encounter.
 * Every key of this PC that the starter list lacks is written into the log at start-up as
 * "[SHADER-KEY] HZK1 <key>", and a key built for the first time during play is logged the
 * same way at once, so logs sent with reports carry the player's whole collection. */

#define K_LOG_MAX 3000
static CRITICAL_SECTION k_cs;
static volatile LONG k_cs_state;
static FILE *k_out;
static uint64_t *k_known; static unsigned k_known_cap, k_known_n;
static unsigned k_logged, k_extra;
static __declspec(thread) int k_in_prebuild;
static char **k_queue; static unsigned k_nqueue; static volatile LONG k_next, k_workers_left;
static volatile LONG k_built_ps, k_built_vs;
static volatile LONG k_done, k_hurry;
static unsigned k_missing;   /* starter-list keys this PC has never built: a first start when many */   /* keys finished; 1 while the "Preparing Shaders" screen waits */
static DWORD k_t0;

static void k_lock(int on)
{
    if (k_cs_state != 2) {
        if (InterlockedCompareExchange(&k_cs_state, 1, 0) == 0) {
            InitializeCriticalSection(&k_cs);
            InterlockedExchange(&k_cs_state, 2);
        }
        while (k_cs_state != 2) Sleep(0);
    }
    if (on) EnterCriticalSection(&k_cs); else LeaveCriticalSection(&k_cs);
}
static uint64_t k_hash(const char *s)
{
    uint64_t h = 1469598103934665603ull;
    for (; *s && *s != '\n' && *s != '\r'; s++) h = (h ^ (unsigned char)*s) * 1099511628211ull;
    return h ? h : 1;
}
static int k_set_has(const uint64_t *set, unsigned cap, uint64_t h)
{
    unsigned i;
    if (!cap) return 0;
    for (i = (unsigned)h & (cap - 1); set[i]; i = (i + 1) & (cap - 1))
        if (set[i] == h) return 1;
    return 0;
}
static int k_set_add(uint64_t **set, unsigned *cap, unsigned *n, uint64_t h)
{
    unsigned i, j;
    if (k_set_has(*set, *cap, h)) return 0;
    if ((*n + 1) * 2 > *cap) {
        unsigned c = *cap ? *cap * 2 : 4096;
        uint64_t *m = (uint64_t *)calloc(c, sizeof *m);
        if (!m) return 0;
        for (i = 0; i < *cap; i++)
            if ((*set)[i]) { j = (unsigned)(*set)[i] & (c - 1); while (m[j]) j = (j + 1) & (c - 1); m[j] = (*set)[i]; }
        free(*set); *set = m; *cap = c;
    }
    j = (unsigned)h & (*cap - 1);
    while ((*set)[j]) j = (j + 1) & (*cap - 1);
    (*set)[j] = h; (*n)++;
    return 1;
}
/* A key this PC built: into its own list, and into the log if the starter list lacks it. */
static void k_record(const char *line)
{
    k_lock(1);
    if (k_out) { fputs(line, k_out); fputc('\n', k_out); fflush(k_out); }
    if (!k_set_has(k_known, k_known_cap, k_hash(line))) {
        k_extra++;
        if (k_logged < K_LOG_MAX) { fprintf(stderr, "[SHADER-KEY] HZK1 %s\n", line); k_logged++; }
    }
    k_lock(0);
}
static int k_line_vs(const Nv2aGpuVs *e, char *out, size_t cap)
{
    uint32_t i;
    int j, n = snprintf(out, cap, "V %u %u %u %u", e->fixed_function, e->hash, e->nslots, e->input_mask);
    for (i = 0; i < e->nslots && n > 0 && (size_t)n < cap; i++)
        for (j = 0; j < 4; j++) n += snprintf(out + n, cap - (size_t)n, " %x", e->prog[i][j]);
    return n > 0 && (size_t)n < cap;
}
static void k_note_vs(const Nv2aGpuVs *e)
{
    static char line[8192];
    if (k_in_prebuild || !e || e->fixed_function) return;
    k_lock(1);   /* the static buffer: one writer at a time */
    if (k_line_vs(e, line, sizeof line)) { k_lock(0); k_record(line); return; }
    k_lock(0);
}
static void k_note_ps(const RcConsts *c, const Nv2aGpuVs *gpu)
{
    char line[512];
    int n, st, k;
    if (k_in_prebuild) return;
    if (gpu) n = snprintf(line, sizeof line, "Q %u/%x/%u", gpu->fixed_function ? 1u : 0u,
                          gpu->fixed_function ? 0u : gpu->hash, gpu->fixed_function ? 0u : gpu->nslots);
    else n = snprintf(line, sizeof line, "Q c");
    for (k = 0; k < 4; k++) n += snprintf(line + n, sizeof line - (size_t)n, " %x", c->hdr[k]);
    for (st = 0; st < 8; st++)
        for (k = 0; k < 4; k++) n += snprintf(line + n, sizeof line - (size_t)n, " %x", c->stg[2 * st][k]);
    if (n > 0 && (size_t)n < sizeof line) k_record(line);
}

/* ---- the lists -------------------------------------------------------------------------- */
static char *k_read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *t;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    t = n >= 0 ? (char *)malloc((size_t)n + 1) : NULL;
    if (t && fread(t, 1, (size_t)n, f) != (size_t)n) { free(t); t = NULL; }
    if (t) t[n] = 0;
    fclose(f);
    return t;
}
typedef struct { char **line; unsigned n, cap; } KLines;
static void k_push(KLines *k, const char *s)
{
    char *d;
    if (k->n == k->cap) {
        unsigned c = k->cap ? k->cap * 2 : 256;
        char **m = (char **)realloc(k->line, c * sizeof *m);
        if (!m) return;
        k->line = m; k->cap = c;
    }
    d = _strdup(s);
    if (d) k->line[k->n++] = d;
}
/* V and Q lines of a list, normalised to single spaces (other lines are skipped). */
static void k_read_list(char *text, int starter, KLines *vq, KLines *qq)
{
    static char line[8192];
    char *s, *eol, *p, *ctx;
    for (s = text; s && *s; s = eol ? eol + 1 : NULL) {
        size_t n = 0;
        int nt = 0;
        eol = strchr(s, '\n');
        if (eol) *eol = 0;
        for (p = strtok_s(s, " \t\r", &ctx); p && n < sizeof line; p = strtok_s(NULL, " \t\r", &ctx), nt++)
            n += (size_t)snprintf(line + n, sizeof line - n, "%s%s", nt ? " " : "", p);
        if (!nt || n >= sizeof line || (line[0] != 'V' && line[0] != 'Q') || line[1] != ' ')
            continue;
        if (starter) k_set_add(&k_known, &k_known_cap, &k_known_n, k_hash(line));
        k_push(line[0] == 'V' ? vq : qq, line);
    }
}

/* ---- building ---------------------------------------------------------------------------- */
static void k_build_line(char *line)
{
    static __declspec(thread) Nv2aGpuVs e;
    char *p = line + 2, *q;
    uint32_t i, j, w[36];
    if (line[0] == 'V') {
        memset(&e, 0, sizeof e);
        e.fixed_function = (uint32_t)strtoul(p, &q, 10); p = q;
        e.hash = (uint32_t)strtoul(p, &q, 10); p = q;
        e.nslots = (uint32_t)strtoul(p, &q, 10); p = q;
        e.input_mask = (uint32_t)strtoul(p, &q, 10); p = q;
        if (e.fixed_function || e.nslots > NV2A_VSH_SLOTS_MAX) return;
        for (i = 0; i < e.nslots; i++)
            for (j = 0; j < 4; j++) { e.prog[i][j] = (uint32_t)strtoul(p, &q, 16); if (q == p) return; p = q; }
        if (gvs_init()) { gvs_get(&e, 0); InterlockedIncrement(&k_built_vs); }   /* compiles on a gvs worker (async) */
        return;
    }
    while (*p && *p != ' ') p++;                         /* vref: not needed here */
    for (i = 0; i < 36; i++) { w[i] = (uint32_t)strtoul(p, &q, 16); if (q == p) return; p = q; }
    {
        RcConsts c;
        int created = 0;
        memset(&c, 0, sizeof c);
        for (i = 0; i < 4; i++) c.hdr[i] = w[i];
        for (i = 0; i < 8; i++)
            for (j = 0; j < 4; j++) c.stg[2 * i][j] = w[4 + 4 * i + j];
        rc_get_ps_x(&c, &created);
        if (created) InterlockedIncrement(&k_built_ps);
    }
}
static DWORD WINAPI k_worker(LPVOID arg)
{
    LONG i;
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);   /* never ahead of the game or the desktop */
    k_in_prebuild = 1;
    while ((i = InterlockedIncrement(&k_next) - 1) < (LONG)k_nqueue) {
        k_build_line(k_queue[i]);
        InterlockedIncrement(&k_done);
    }
    if (InterlockedDecrement(&k_workers_left) == 0) {
        char path[MAX_PATH + 32];
        FILE *f;
        unsigned j;
        snprintf(path, sizeof path, "%s\\prebuilt.txt", sc_dir());
        if ((f = fopen(path, "w")) != NULL) {
            fputs("# HZP1 shader prebuild finished for these keys (hashes)\n", f);
            for (j = 0; j < k_nqueue; j++) fprintf(f, "%016llx\n", (unsigned long long)k_hash(k_queue[j]));
            fclose(f);
        }
        fprintf(stderr, "[SHADER-KEYS] prebuild: %ld pixel shaders built, %ld vertex programs started (%u known), %.1f s after the first frame\n",
                (long)k_built_ps, (long)k_built_vs, (unsigned)s_ngspec, (GetTickCount() - k_t0) / 1000.0);
    }
    return 0;
}
/* Once, at the first frame: read both lists, rewrite this PC's list (current format, duplicates
   dropped) while logging what the starter list lacks, then start the workers. */
/* How much of the starter list (sv, sq) this PC lacks: not in its own list (mv, mq) nor built by an
 * earlier prebuild (prebuilt.txt). */
static unsigned k_count_missing(const KLines *sv, const KLines *sq, const KLines *mv, const KLines *mq)
{
    uint64_t *mine = NULL;
    unsigned mc = 0, mn = 0, i, n = 0;
    char path[MAX_PATH + 32], *text;
    for (i = 0; i < mv->n; i++) k_set_add(&mine, &mc, &mn, k_hash(mv->line[i]));
    for (i = 0; i < mq->n; i++) k_set_add(&mine, &mc, &mn, k_hash(mq->line[i]));
    snprintf(path, sizeof path, "%s\\prebuilt.txt", sc_dir());
    if ((text = k_read_file(path)) != NULL) {
        char *s = text, *e;
        while (*s) {
            unsigned long long h = _strtoui64(s, &e, 16);
            if (e != s && h) k_set_add(&mine, &mc, &mn, (uint64_t)h);
            s = strchr(e, '\n');
            if (!s) break;
            s++;
        }
        free(text);
    }
    for (i = 0; i < sv->n; i++) if (!k_set_has(mine, mc, k_hash(sv->line[i]))) n++;
    for (i = 0; i < sq->n; i++) if (!k_set_has(mine, mc, k_hash(sq->line[i]))) n++;
    free(mine);
    return n;
}

static void k_free_lines(KLines *k)
{
    unsigned i;
    for (i = 0; i < k->n; i++) free(k->line[i]);
    free(k->line);
    k->line = NULL; k->n = 0;
}

/* Before the game's first frame (the build starts there): will this be a first start? *total is
 * the starter list's size, for the screen until the real count takes over. */
static int k_first_start_ahead(int *total)
{
    char exe[MAX_PATH], path[MAX_PATH + 32], *sl, *text;
    KLines sv = {0}, sq = {0}, mv = {0}, mq = {0};
    unsigned miss;
    GetModuleFileNameA(NULL, exe, sizeof exe);
    sl = strrchr(exe, '\\');
    if (sl) *sl = 0;
    snprintf(path, sizeof path, "%s\\shader_keys.txt", exe);
    if ((text = k_read_file(path)) != NULL) { k_read_list(text, 0, &sv, &sq); free(text); }
    snprintf(path, sizeof path, "%s\\keys.txt", sc_dir());
    if ((text = k_read_file(path)) != NULL) { k_read_list(text, 0, &mv, &mq); free(text); }
    miss = k_count_missing(&sv, &sq, &mv, &mq);
    *total = (int)(sv.n + sq.n);
    k_free_lines(&sv); k_free_lines(&sq); k_free_lines(&mv); k_free_lines(&mq);
    return miss >= 10;
}

static void k_start(void)
{
    static int started;
    char exe[MAX_PATH], path[MAX_PATH + 32], *sl, *text;
    KLines sv = {0}, sq = {0}, mv = {0}, mq = {0};
    KLines *order[4];
    uint64_t *seen = NULL;
    unsigned seen_cap = 0, seen_n = 0, i, mine_n;
    int l, nw;

    if (started || !g.dev || !g.rc_ok) return;
    started = 1;
    k_t0 = GetTickCount();
    GetModuleFileNameA(NULL, exe, sizeof exe);
    sl = strrchr(exe, '\\');
    if (sl) *sl = 0;
    snprintf(path, sizeof path, "%s\\shader_keys.txt", exe);
    if ((text = k_read_file(path)) != NULL) { k_read_list(text, 1, &sv, &sq); free(text); }
    snprintf(path, sizeof path, "%s\\keys.txt", sc_dir());
    if ((text = k_read_file(path)) != NULL) { k_read_list(text, 0, &mv, &mq); free(text); }
    mine_n = mv.n + mq.n;
    k_missing = k_count_missing(&sv, &sq, &mv, &mq);

    /* this PC's list, rewritten; k_record also logs each key the starter list lacks */
    snprintf(path, sizeof path, "%s\\keys.txt", sc_dir());
    k_out = fopen(path, "w");
    order[0] = &mv; order[1] = &mq;
    for (l = 0; l < 2; l++)
        for (i = 0; i < order[l]->n; i++)
            if (k_set_add(&seen, &seen_cap, &seen_n, k_hash(order[l]->line[i])))
                k_record(order[l]->line[i]);
    free(seen);

    /* build queue: vertex programs before pixel shaders, starter list first, each key once */
    seen = NULL; seen_cap = seen_n = 0;
    order[0] = &sv; order[1] = &mv; order[2] = &sq; order[3] = &mq;
    for (l = 0; l < 4; l++)
        for (i = 0; i < order[l]->n; i++)
            if (k_set_add(&seen, &seen_cap, &seen_n, k_hash(order[l]->line[i]))) {
                char **m = (char **)realloc(k_queue, (k_nqueue + 1) * sizeof *m);
                if (!m) break;
                k_queue = m;
                k_queue[k_nqueue++] = order[l]->line[i];
                order[l]->line[i] = NULL;               /* now owned by the queue */
            }
    free(seen);
    for (l = 0; l < 4; l++) {
        for (i = 0; i < order[l]->n; i++) free(order[l]->line[i]);
        free(order[l]->line);
    }
    fprintf(stderr, "[SHADER-KEYS] %u keys from shader_keys.txt, %u from this PC, %u to build in the background\n",
            k_known_n, mine_n, k_nqueue);
    fprintf(stderr, "[SHADER-KEYS] %u shader%s built on this PC that shader_keys.txt does not have (%u in this log)\n",
            k_extra, k_extra == 1 ? "" : "s", k_logged);

    nw = k_nqueue ? 2 : 0;
    k_workers_left = nw;
    for (l = 0; l < nw; l++) {
        HANDLE h = CreateThread(NULL, 0, k_worker, NULL, 0, NULL);
        if (h) CloseHandle(h); else InterlockedDecrement(&k_workers_left);
    }
}

/* ---- the "Preparing Shaders" screen (backend_d3d11.c build_screen) ---------------------------- */
/* Vertex programs handed to the gvs workers and not compiled yet. */
static int k_vs_waiting(void)
{
    uint32_t i, n = s_ngspec;
    int w = 0;
    for (i = 0; i < n && i < GVS_SPEC_MAX; i++)
        if (s_gspec[i].pending && !s_gspec[i].ready) w++;
    return w;
}
/* 1 while the prebuild is still running; *done of *total keys finished (a vertex program counts
 * once it has compiled). */
static int k_progress(int *done, int *total)
{
    int w = k_vs_waiting(), d = (int)k_done - w;
    if (d < 0) d = 0;
    if (d > (int)k_nqueue) d = (int)k_nqueue;
    *done = d; *total = (int)k_nqueue;
    return k_workers_left > 0 || w > 0;
}
/* The screen is up: every core joins in (up to 8), still below normal priority. */
static void k_hurry_on(void)
{
    SYSTEM_INFO si;
    int n, i;
    InterlockedExchange(&k_hurry, 1);
    GetSystemInfo(&si);
    n = (int)si.dwNumberOfProcessors;
    if (n > 8) n = 8;
    n -= 2;                                       /* two are already at work */
    for (i = 0; i < n && k_workers_left > 0 && k_next < (LONG)k_nqueue; i++) {
        HANDLE h;
        InterlockedIncrement(&k_workers_left);
        h = CreateThread(NULL, 0, k_worker, NULL, 0, NULL);
        if (h) CloseHandle(h); else InterlockedDecrement(&k_workers_left);
    }
}
/* A first start (or the first after the starter list grew): enough to build that it shows. */
static int k_first_start(void) { return k_missing >= 10 && k_workers_left > 0; }
static void k_hurry_off(void) { InterlockedExchange(&k_hurry, 0); }
