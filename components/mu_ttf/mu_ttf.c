// Small TrueType rasterizer (see mu_ttf.h).

#include <math.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "mu_ttf.h"

#define TTF_HOT IRAM_ATTR  // runs per edge / per pixel

static inline uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}
static inline uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ---------- tables ---------- */

static uint32_t find_table(const uint8_t *d, uint32_t size, const char *tag, uint32_t *len)
{
    int n = rd16(d + 4);
    for (int i = 0; i < n; i++) {
        const uint8_t *r = d + 12 + 16 * i;
        if (memcmp(r, tag, 4) == 0) {
            uint32_t off = rd32(r + 8), l = rd32(r + 12);
            if (off + l > size) return 0;
            if (len) *len = l;
            return off;
        }
    }
    return 0;
}

bool mu_ttf_open(mu_ttf_t *f, const uint8_t *d, size_t size)
{
    memset(f, 0, sizeof(*f));
    if (size < 12 || rd32(d) != 0x00010000) return false;
    f->data = d;
    f->size = size;
    uint32_t head = find_table(d, size, "head", NULL), hhea = find_table(d, size, "hhea", NULL);
    uint32_t maxp = find_table(d, size, "maxp", NULL), cmap = find_table(d, size, "cmap", NULL);
    f->loca = find_table(d, size, "loca", NULL);
    f->glyf = find_table(d, size, "glyf", NULL);
    f->hmtx = find_table(d, size, "hmtx", NULL);
    if (!head || !hhea || !maxp || !cmap || !f->loca || !f->glyf || !f->hmtx) return false;
    f->upem = rd16(d + head + 18);
    f->loca_long = rd16(d + head + 50) != 0;
    f->ascender = (int16_t)rd16(d + hhea + 4);
    f->descender = (int16_t)rd16(d + hhea + 6);
    f->line_gap = (int16_t)rd16(d + hhea + 8);
    f->num_hmetrics = rd16(d + hhea + 34);
    f->num_glyphs = rd16(d + maxp + 4);
    f->max_points = rd16(d + maxp + 6);
    int n = rd16(d + cmap + 2);
    for (int i = 0; i < n; i++) {
        const uint8_t *r = d + cmap + 4 + 8 * i;
        int plat = rd16(r), enc = rd16(r + 2);
        uint32_t sub = cmap + rd32(r + 4);
        if (((plat == 3 && enc == 1) || plat == 0) && rd16(d + sub) == 4) {
            f->cmap4 = sub;
            break;
        }
    }
    return f->cmap4 && f->upem && f->num_hmetrics;
}

static int round_px(float v)
{
    return (int)floorf(v + 0.5f);
}

void mu_ttf_line_metrics(const mu_ttf_t *f, int px, int *line_h, int *base)
{
    // as FreeType's scaled size metrics: height rounded, descender floored
    float s = (float)px / f->upem;
    *line_h = round_px((f->ascender - f->descender + f->line_gap) * s);
    *base = *line_h + (int)floorf(f->descender * s);
}

static uint16_t glyph_index(const mu_ttf_t *f, uint32_t cp)
{
    if (cp > 0xFFFF) return 0;
    const uint8_t *t = f->data + f->cmap4;
    int segs = rd16(t + 6) / 2;
    const uint8_t *ends = t + 14, *starts = ends + 2 * segs + 2;
    const uint8_t *deltas = starts + 2 * segs, *ranges = deltas + 2 * segs;
    int lo = 0, hi = segs;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (rd16(ends + 2 * mid) < cp) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= segs) return 0;
    uint16_t start = rd16(starts + 2 * lo);
    if (cp < start) return 0;
    uint16_t delta = rd16(deltas + 2 * lo), ro = rd16(ranges + 2 * lo);
    if (!ro) return (uint16_t)(cp + delta);
    const uint8_t *p = ranges + 2 * lo + ro + 2 * (cp - start);
    if (p + 2 > f->data + f->size) return 0;
    uint16_t g = rd16(p);
    return g ? (uint16_t)(g + delta) : 0;
}

bool mu_ttf_has(const mu_ttf_t *f, uint32_t cp)
{
    return glyph_index(f, cp) != 0;
}

bool mu_ttf_find(const mu_ttf_t *f, uint32_t cp, int px, mu_ttf_glyph_t *g)
{
    // A missing character gets glyph 0, the font's "missing" box, as FreeType does.
    uint16_t gi = glyph_index(f, cp);
    if (gi >= f->num_glyphs) gi = 0;
    memset(g, 0, sizeof(*g));
    g->scale = (float)px / f->upem;
    int hm = gi < f->num_hmetrics ? gi : f->num_hmetrics - 1;
    g->adv = round_px(rd16(f->data + f->hmtx + 4 * hm) * g->scale);
    const uint8_t *loca = f->data + f->loca;
    uint32_t a, b;
    if (f->loca_long) {
        a = rd32(loca + 4 * gi);
        b = rd32(loca + 4 * gi + 4);
    } else {
        a = 2u * rd16(loca + 2 * gi);
        b = 2u * rd16(loca + 2 * gi + 2);
    }
    if (b <= a || f->glyf + b > f->size) return true;  // nothing to draw
    const uint8_t *p = f->data + f->glyf + a;
    if ((int16_t)rd16(p) <= 0) return true;  // composite glyphs: the fonts have none
    g->off = a;
    g->len = b - a;
    // the box of the outline points, floored/ceiled to whole pixels (as FreeType's cbox)
    float s = g->scale;
    int x0 = (int)floorf((int16_t)rd16(p + 2) * s), y0 = (int)floorf((int16_t)rd16(p + 4) * s);
    int x1 = (int)ceilf((int16_t)rd16(p + 6) * s), y1 = (int)ceilf((int16_t)rd16(p + 8) * s);
    g->left = x0;
    g->top = y1;
    g->w = x1 - x0;
    g->h = y1 - y0;
    if (g->w <= 0 || g->h <= 0) g->w = g->h = g->len = 0;
    return true;
}

/* ---------- rasterizer ---------- */

// Scratch memory, kept between glyphs (internal RAM: it is read and written per pixel).
static float *s_acc;  // coverage change per pixel, rows of s_stride
static int s_acc_cap, s_stride, s_h;
static float *s_px, *s_py;
static uint8_t *s_fl;
static int s_pts_cap;

static void *scratch(void *old, size_t size)
{
    heap_caps_free(old);
    void *p = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(size, MALLOC_CAP_8BIT);
}

// floor/ceil for values >= 0 (all coordinates are clamped into the bitmap)
static inline int ifloor(float v)
{
    return (int)v;
}
static inline int iceil(float v)
{
    int i = (int)v;
    return i + ((float)i < v);
}

// One straight edge (font-rs's draw_line): adds the signed area it sweeps,
// row by row, to the pixel where the edge is and the one after it.
static TTF_HOT void edge(float x0, float y0, float x1, float y1)
{
    if (y0 == y1) return;
    float dir = 1.0f;
    if (y0 > y1) {
        float t = x0;
        x0 = x1;
        x1 = t;
        t = y0;
        y0 = y1;
        y1 = t;
        dir = -1.0f;
    }
    float dxdy = (x1 - x0) / (y1 - y0);
    float x = x0;
    int ye = iceil(y1);
    if (ye > s_h) ye = s_h;
    for (int y = ifloor(y0); y < ye; y++) {
        float *row = s_acc + y * s_stride;
        float dy = fminf((float)(y + 1), y1) - fmaxf((float)y, y0);
        float xn = x + dxdy * dy;
        float d = dy * dir;
        float xa = x < xn ? x : xn, xb = x < xn ? xn : x;
        int ia = ifloor(xa), ib = iceil(xb);
        float fa = (float)ia;
        if (ib <= ia + 1) {
            float xm = 0.5f * (x + xn) - fa;
            row[ia] += d - d * xm;
            row[ia + 1] += d * xm;
        } else {
            float s = 1.0f / (xb - xa);
            float xaf = xa - fa;
            float a0 = 0.5f * s * (1.0f - xaf) * (1.0f - xaf);
            float xbf = xb - (float)ib + 1.0f;
            float am = 0.5f * s * xbf * xbf;
            row[ia] += d * a0;
            if (ib == ia + 2) {
                row[ia + 1] += d * (1.0f - a0 - am);
            } else {
                float a1 = s * (1.5f - xaf);
                row[ia + 1] += d * (a1 - a0);
                float ds = d * s;
                for (int i = ia + 2; i < ib - 1; i++) row[i] += ds;
                float a2 = a1 + (float)(ib - ia - 3) * s;
                row[ib - 1] += d * (1.0f - a2 - am);
            }
            row[ib] += d * am;
        }
        x = xn;
    }
}

// A quadratic Bezier, cut into straight edges (font-rs's draw_quad).
static TTF_HOT void curve(float x0, float y0, float cx, float cy, float x1, float y1)
{
    float ddx = x0 - 2.0f * cx + x1, ddy = y0 - 2.0f * cy + y1;
    float dd = ddx * ddx + ddy * ddy;
    if (dd < 0.333f) {
        edge(x0, y0, x1, y1);
        return;
    }
    int n = 1 + (int)sqrtf(sqrtf(3.0f * dd));
    float step = 1.0f / n, t = 0.0f;
    float px = x0, py = y0;
    for (int i = 1; i < n; i++) {
        t += step;
        float u = 1.0f - t;
        float nx = u * u * x0 + 2.0f * u * t * cx + t * t * x1;
        float ny = u * u * y0 + 2.0f * u * t * cy + t * t * y1;
        edge(px, py, nx, ny);
        px = nx;
        py = ny;
    }
    edge(px, py, x1, y1);
}

// Reads the points of a simple glyph into s_px/s_py (bitmap space: y down,
// clamped into the box) and s_fl. Returns the number of points, or -1.
static int read_points(const mu_ttf_t *f, const mu_ttf_glyph_t *g, const uint8_t **ends_out, int *ncont)
{
    const uint8_t *p = f->data + f->glyf + g->off, *end = p + g->len;
    int nc = (int16_t)rd16(p);
    const uint8_t *ends = p + 10;
    int n = rd16(ends + 2 * (nc - 1)) + 1;
    const uint8_t *q = ends + 2 * nc;
    q += 2 + rd16(q);  // skip the instructions
    if (n > s_pts_cap) {
        int cap = n > f->max_points ? n : f->max_points;
        s_px = scratch(s_px, cap * sizeof(float));
        s_py = scratch(s_py, cap * sizeof(float));
        s_fl = scratch(s_fl, cap);
        if (!s_px || !s_py || !s_fl) {
            s_pts_cap = 0;
            return -1;
        }
        s_pts_cap = cap;
    }
    for (int i = 0; i < n;) {
        if (q >= end) return -1;
        uint8_t fl = *q++;
        s_fl[i++] = fl;
        if (fl & 8) {
            int r = *q++;
            while (r-- > 0 && i < n) s_fl[i++] = fl;
        }
    }
    float s = g->scale, w = (float)g->w, h = (float)g->h, ox = (float)g->left, oy = (float)g->top;
    int v = 0;
    for (int i = 0; i < n; i++) {
        uint8_t fl = s_fl[i];
        if (fl & 2) v += (fl & 0x10) ? *q : -*q, q++;
        else if (!(fl & 0x10)) v += (int16_t)rd16(q), q += 2;
        float x = v * s - ox;
        s_px[i] = x < 0.0f ? 0.0f : x > w ? w : x;
    }
    v = 0;
    for (int i = 0; i < n; i++) {
        uint8_t fl = s_fl[i];
        if (fl & 4) v += (fl & 0x20) ? *q : -*q, q++;
        else if (!(fl & 0x20)) v += (int16_t)rd16(q), q += 2;
        float y = oy - v * s;
        s_py[i] = y < 0.0f ? 0.0f : y > h ? h : y;
    }
    if (q > end) return -1;
    *ends_out = ends;
    *ncont = nc;
    return n;
}

// Walks one contour: on-curve points end segments; between two off-curve
// points sits an implied on-curve point halfway.
static void contour(int a, int b)
{
    int n = b - a + 1;
    if (n < 2) return;
    int first = -1;
    for (int i = a; i <= b; i++) {
        if (s_fl[i] & 1) {
            first = i;
            break;
        }
    }
    float sx, sy;
    int from, steps;
    if (first >= 0) {
        sx = s_px[first];
        sy = s_py[first];
        from = first - a + 1;
        steps = n;  // ends back on the first point
    } else {
        sx = 0.5f * (s_px[b] + s_px[a]);
        sy = 0.5f * (s_py[b] + s_py[a]);
        from = 0;
        steps = n;
    }
    float cx = sx, cy = sy, kx = 0, ky = 0;
    bool ctrl = false;
    for (int k = 0; k < steps; k++) {
        int i = a + (from + k) % n;
        float x = s_px[i], y = s_py[i];
        if (s_fl[i] & 1) {
            if (ctrl) curve(cx, cy, kx, ky, x, y);
            else edge(cx, cy, x, y);
            cx = x;
            cy = y;
            ctrl = false;
        } else {
            if (ctrl) {
                float mx = 0.5f * (kx + x), my = 0.5f * (ky + y);
                curve(cx, cy, kx, ky, mx, my);
                cx = mx;
                cy = my;
            }
            kx = x;
            ky = y;
            ctrl = true;
        }
    }
    if (ctrl) curve(cx, cy, kx, ky, sx, sy);
    else if (cx != sx || cy != sy) edge(cx, cy, sx, sy);
}

// Running sum along each row; |sum| clamped to 1 is the coverage (nonzero
// winding: contours of the same direction may overlap in these fonts).
static TTF_HOT void resolve(uint8_t *out, int stride, int w)
{
    for (int y = 0; y < s_h; y++) {
        float *row = s_acc + y * s_stride;
        uint8_t *o = out + y * stride;
        float acc = 0.0f;
        for (int x = 0; x < w; x++) {
            acc += row[x];
            float v = fabsf(acc);
            o[x] = v >= 1.0f ? 255 : (uint8_t)(v * 255.0f + 0.5f);
            row[x] = 0.0f;
        }
        row[w] = row[w + 1] = 0.0f;
    }
}

bool mu_ttf_render(const mu_ttf_t *f, const mu_ttf_glyph_t *g, uint8_t *out, int stride)
{
    if (!g->len) return true;
    s_stride = g->w + 2;  // edges on the right border write up to two past it
    s_h = g->h;
    int need = s_stride * s_h;
    if (need > s_acc_cap) {
        s_acc = scratch(s_acc, need * sizeof(float));
        if (!s_acc) {
            s_acc_cap = 0;
            return false;
        }
        memset(s_acc, 0, need * sizeof(float));
        s_acc_cap = need;
    }
    const uint8_t *ends;
    int nc;
    int n = read_points(f, g, &ends, &nc);
    if (n < 0) return false;
    int a = 0;
    for (int c = 0; c < nc; c++) {
        int b = rd16(ends + 2 * c);
        if (b < a || b >= n) break;
        contour(a, b);
        a = b + 1;
    }
    resolve(out, stride, g->w);
    return true;
}
