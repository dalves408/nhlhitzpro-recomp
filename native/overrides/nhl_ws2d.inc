/* PROJECT OVERRIDE (NHL Hitz Pro): widescreen 2D. #included by nv2a_pb_exec.c (the Windows
 * and Linux copies) before backend_flush().
 *
 * In a widescreen mode the 640x480 surface is shown k times wider than 4:3 (k = 4/3 for
 * 16:9). The 3D cameras are widened to match (src/widescreen.c). Menus and the HUD are
 * drawn in screen pixels, so without this they would be stretched. For such a batch:
 *   - everything is narrowed by 1/k about the middle, so art keeps its shape;
 *   - a full-screen picture (the menu backdrop) fills the whole width: its middle keeps
 *     its shape and it widens smoothly towards the sides, so there is no seam or repeat;
 *   - a long bar that runs off a screen edge has its edge column carried on to the new edge;
 *   - flat full-screen colour (fades) still covers everything; video is pillarboxed;
 *   - passes that sample a render target (screen effects) are left alone.
 * Art the title draws beyond the 4:3 screen shows in the side strips of a menu. */

volatile float nhl_ws_k = 1.0f;          /* set by src/widescreen.c; 1 = 4:3, nothing changes */

#define WS_TARGETS 32
static uint32_t s_ws_targets[WS_TARGETS];   /* colour surfaces drawn to, as physical offsets */
static int s_ws_ntargets, s_ws_next;
static uint32_t s_ws_backdrop_frame = 0xFFFFFFFFu;   /* the last frame with a menu backdrop */

/* A surface the GPU wrote: drawn into, or copied into by an image blit (a screen copy). */
static void ws_note_surface(uint32_t va)
{
    int i;
    va &= 0x03FFFFFFu;
    for (i = 0; i < s_ws_ntargets; i++)
        if (s_ws_targets[i] == va)
            return;
    s_ws_targets[s_ws_next] = va;
    s_ws_next = (s_ws_next + 1) % WS_TARGETS;
    if (s_ws_ntargets < WS_TARGETS)
        s_ws_ntargets++;
}

static void ws_note_target(void)
{
    ws_note_surface(dma_resolve(s_gpu.color_offset));
}

/* Does the batch sample a surface the GPU wrote? Only the stages in use count: unused ones
 * keep stale screen-effect buffers all through a match. */
static int ws_samples_surface(void)
{
    int st, k;
    for (st = 0; st < 4; st++) {
        uint32_t off = s_gpu.texs[st].offset & 0x03FFFFFFu;
        if (!s_gpu.texs[st].valid || (st && !((s_gpu.rc.stage_program >> (st * 5)) & 0x1F)))
            continue;
        for (k = 0; k < s_ws_ntargets; k++)
            if (s_ws_targets[k] == off)
                return 1;
    }
    return 0;
}

/* Could the current batch be screen art? Drawn to the whole screen without a depth test. */
static int ws_candidate(void)
{
    if (!(nhl_ws_k > 1.001f) || !backend_draws() || s_gpu.depth_test || s_gpu.clip_x || s_gpu.clip_y)
        return 0;
    return fabsf((float)s_gpu.clip_w / aa_scale_x() - 640.0f) < 1.0f
        && fabsf((float)s_gpu.clip_h / aa_scale_y() - 480.0f) < 1.0f;
}

/* Screen art has w = 1 at every vertex; a perspective draw does not. */
static int ws_flat_w(float w)
{
    return fabsf(w - 1.0f) < 1e-4f;
}

static float ws_x(float x, float mid)
{
    return mid + (x - mid) / nhl_ws_k;
}

/* Append a copy of vertex `from` (and its combiner inputs) at a new position. */
static void ws_emit(uint32_t from, float x, float y)
{
    Nv2aVertex *o = &s_bverts[s_bcount];
    *o = s_bverts[from];
    o->x = x;
    o->y = y;
    if (s_bext)
        s_bext[s_bcount] = s_bext[from];
    s_bcount++;
}

#define WS_KEEP   220.0f    /* logical pixels in from each side where the backdrop starts to widen */
#define WS_SLICES 24

static float ws_lerp(float a, float b, float f)
{
    return a + (b - a) * f;
}

/* The point a fraction f along the edge from corner a to corner b, drawn at x. */
static void ws_point(const Nv2aVertex *q, const Nv2aVertexExt *e, int a, int b, float f, float x,
                     Nv2aVertex *o, Nv2aVertexExt *oe)
{
    *o = q[a];
    o->x = x;
    o->y = ws_lerp(q[a].y, q[b].y, f);
    o->z = ws_lerp(q[a].z, q[b].z, f);
    o->u = ws_lerp(q[a].u, q[b].u, f);
    o->v = ws_lerp(q[a].v, q[b].v, f);
    if (e) {
        const float *pa = (const float *)&e[a], *pb = (const float *)&e[b];
        float *po = (float *)oe;
        size_t i;
        for (i = 0; i < sizeof *oe / sizeof(float); i++)     /* the struct is all floats */
            po[i] = ws_lerp(pa[i], pb[i], f);
    }
}

/* Replace a full-screen quad (6 vertices, x from lx to hx, not yet narrowed) with columns
 * that fill the widened screen. In widened pixels the picture runs from lx - m to hx + m:
 * between the two joins it is unchanged; outside them a point d past the join shows the
 * source pixel s(d) = d - m t^p past it (t = d / length), which starts at slope 1, so
 * nothing creases at the join, and reaches the picture's edge at the screen's edge. */
static int ws_backdrop(float lx, float hx, float ly, float hy, float mid, float unit)
{
    Nv2aVertex q[4];
    Nv2aVertexExt qe[4], pe[4], *ext = s_bext ? qe : NULL;
    Nv2aVertex p[4];
    float keep = WS_KEEP * unit, m = mid * (nhl_ws_k - 1.0f), len = keep + m;
    float pw = len / m * 0.98f;
    int c, i, col, cols = 2 * WS_SLICES + 1;

    if (s_bcount != 6 || hx - lx <= 2.0f * keep || cols * 6 > NV_BACKEND_MAX_VERTS)
        return 0;
    if (pw > 2.0f)
        pw = 2.0f;
    for (c = 0; c < 4; c++) {                 /* corners: top left, top right, bottom left, bottom right */
        float cx = (c & 1) ? hx : lx, cy = (c & 2) ? hy : ly, best = 1e30f;
        int pick = 0;
        for (i = 0; i < 6; i++) {
            float dx = s_bverts[i].x - cx, dy = s_bverts[i].y - cy, dd = dx * dx + dy * dy;
            if (dd < best) { best = dd; pick = i; }
        }
        if (best > 4.0f * unit * unit)
            return 0;                         /* not an upright rectangle */
        q[c] = s_bverts[pick];
        if (s_bext)
            qe[c] = s_bext[pick];
    }
    s_bcount = 0;
    for (col = 0; col < cols; col++) {
        for (c = 0; c < 4; c++) {
            int edge = col + (c & 1);         /* column boundary 0 .. cols */
            float src, wide;
            if (edge <= WS_SLICES) {          /* left side, from the screen edge to the join */
                float t = 1.0f - (float)edge / WS_SLICES, d = len * t;
                src = lx + keep - (d - m * powf(t, pw));
                wide = lx + keep - d;
            } else {                          /* right side, from the join to the screen edge */
                float t = (float)(edge - WS_SLICES - 1) / WS_SLICES, d = len * t;
                src = hx - keep + (d - m * powf(t, pw));
                wide = hx - keep + d;
            }
            ws_point(q, ext, c & 2, (c & 2) + 1, (src - lx) / (hx - lx), ws_x(wide, mid),
                     &p[c], ext ? &pe[c] : NULL);
        }
        {
            static const int order[6] = { 0, 1, 3, 0, 3, 2 };
            for (i = 0; i < 6; i++) {
                s_bverts[s_bcount] = p[order[i]];
                if (s_bext)
                    s_bext[s_bcount] = pe[order[i]];
                s_bcount++;
            }
        }
    }
    return 1;
}

/* Carry the quad's edge, now narrowed to x = `at`, on to the screen edge `to`. The art's
 * outermost texels are filtered darker, so the edge is first pulled in by `inset` (a
 * fraction of the quad's width) and the colour there is what is carried on. */
static void ws_extend(uint32_t n, float at, float to, float slack, float inset)
{
    uint32_t i, j, top = n, bot = n, edge[6], ne = 0;
    Nv2aVertex moved[6];
    Nv2aVertexExt moved_ext[6];
    float ty, by;

    for (i = 0; i < n; i++) {
        uint32_t other = n;
        if (fabsf(s_bverts[i].x - at) > slack)
            continue;
        for (j = 0; j < n; j++)                  /* the vertex across the quad from it */
            if (fabsf(s_bverts[j].y - s_bverts[i].y) <= slack && fabsf(s_bverts[j].x - at) > slack)
                other = j;
        if (other == n)
            return;                              /* not an upright rectangle */
        ws_point(s_bverts, s_bext, (int)i, (int)other, inset,
                 ws_lerp(s_bverts[i].x, s_bverts[other].x, inset),
                 &moved[ne], s_bext ? &moved_ext[ne] : NULL);
        edge[ne++] = i;
        if (top == n || s_bverts[i].y < s_bverts[top].y) top = i;
        if (bot == n || s_bverts[i].y > s_bverts[bot].y) bot = i;
    }
    if (top == n || top == bot || s_bcount + 6 > NV_BACKEND_MAX_VERTS)
        return;
    for (i = 0; i < ne; i++) {
        s_bverts[edge[i]] = moved[i];
        if (s_bext)
            s_bext[edge[i]] = moved_ext[i];
    }
    at = s_bverts[top].x;
    ty = s_bverts[top].y;
    by = s_bverts[bot].y;
    ws_emit(top, at, ty); ws_emit(top, to, ty); ws_emit(bot, to, by);
    ws_emit(top, at, ty); ws_emit(bot, to, by); ws_emit(bot, at, by);
}

/* Rework the collected triangles of a screen-art batch just before they go to the back end. */
static void ws_apply(int textured)
{
    uint32_t i, n = s_bcount;
    float lx, hx, ly, hy, w, mid, u;
    int full, video;

    if (!n || !ws_candidate())
        return;
    lx = hx = s_bverts[0].x;
    ly = hy = s_bverts[0].y;
    for (i = 0; i < n; i++) {
        const Nv2aVertex *v = &s_bverts[i];
        if (!ws_flat_w(1.0f / v->rhw))
            return;
        if (v->x < lx) lx = v->x;
        if (v->x > hx) hx = v->x;
        if (v->y < ly) ly = v->y;
        if (v->y > hy) hy = v->y;
    }
    if (textured && ws_samples_surface())
        return;                                      /* a screen effect */
    w = (float)s_gpu.clip_w;
    mid = w * 0.5f;
    u = w / 640.0f;                                  /* one logical pixel */
    full = lx <= 2 * u && hx >= 638 * u
        && ly <= 2 * aa_scale_y() && hy >= 478 * aa_scale_y();
    /* Linear (not swizzled or DXT) textures are what the video player writes. */
    video = textured && s_gpu.texs[0].valid && !tex_size_from_format(s_gpu.texs[0].color);
    if (full && (!textured || !s_gpu.texs[0].valid
                 || (s_gpu.texs[0].width <= 16 && s_gpu.texs[0].height <= 16)))
        return;                                      /* flat colour: keeps covering everything */

    if (full && !video && ws_backdrop(lx, hx, ly, hy, mid, u)) {
        s_ws_backdrop_frame = s_gpu.flips;
        return;
    }
    /* Over a match, panels slide in from parking places beyond the 4:3 screen; one wholly
     * out there was never meant to be seen. (Menus keep theirs: their scrolling names
     * fill the sides.) */
    if ((hx <= 0.0f || lx >= w) && s_ws_backdrop_frame != s_gpu.flips) {
        s_bcount = 0;
        return;
    }
    for (i = 0; i < n; i++)
        s_bverts[i].x = ws_x(s_bverts[i].x, mid);

    if (full)
        return;                                      /* video: pillarbox */
    if (n == 6 && hx - lx >= 2.5f * (hy - ly)) {
        float inset = 2.5f * u / (hx - lx);
        if (hx >= 638 * u && hx <= 660 * u)
            ws_extend(n, ws_x(hx, mid), w, 0.75f * u, inset);
        if (lx <= 2 * u && lx >= -24 * u)
            ws_extend(n, ws_x(lx, mid), 0.0f, 0.75f * u, inset);
    }
}
