// Drawing primitives into the engine's RGB565 strip (see mu.h). The whole file
// is placed in internal RAM by main/linker.lf.
//
// Blending uses LVGL's RGB565 formula (m5 = (m + 4) >> 3, per channel
// bg + ((fg - bg) * m5 >> 5)), the one mu_pie.S implements 16 pixels at a time.

#include <math.h>
#include <string.h>
#include "soc/soc_caps.h"
#include "mu_debug.h"

bool g_mu_pie = true;

#define PIE_MIN_W 32  // narrower rows cost more to set up than PIE saves

#if SOC_CPU_HAS_PIE
void lvp_fill(uint16_t *dst, const uint16_t *color, int n);
void lvp_mask(uint16_t *dst, const uint8_t *mask, int n, const uint16_t *k);
#endif

static inline uint16_t *px_at(const mu_dc_t *dc, int x, int y)
{
    return dc->buf + (y - dc->buf_area.y1) * mu_w(&dc->buf_area) + (x - dc->buf_area.x1);
}

static inline int stride_of(const mu_dc_t *dc)
{
    return mu_w(&dc->buf_area);
}

static inline uint32_t prep(uint16_t c)
{
    return (c | ((uint32_t)c << 16)) & 0x07E0F81F;
}

static inline uint16_t mix_prep(uint32_t fg_prep, uint16_t bg, uint32_t m)
{
    uint32_t m5 = (m + 4) >> 3;
    uint32_t b = prep(bg);
    uint32_t r = ((((fg_prep - b) * m5) >> 5) + b) & 0x07E0F81F;
    return (uint16_t)(r | (r >> 16));
}

static inline void blend_px(uint16_t *p, uint16_t c, uint32_t fg_prep, uint32_t m)
{
    if (!m) return;
    if (m >= 253) {
        *p = c;
        return;
    }
    *p = mix_prep(fg_prep, *p, m);
}

static uint32_t hex_to_565(uint32_t hex)
{
    return MU_RGB(hex);
}

// Colour between two 0xRRGGBB values, t of n.
static uint16_t lerp_hex(uint32_t a, uint32_t b, int t, int n)
{
    if (n <= 0) return MU_RGB(a);
    int r = (int)((a >> 16) & 255) + ((int)((b >> 16) & 255) - (int)((a >> 16) & 255)) * t / n;
    int g = (int)((a >> 8) & 255) + ((int)((b >> 8) & 255) - (int)((a >> 8) & 255)) * t / n;
    int bl = (int)(a & 255) + ((int)(b & 255) - (int)(a & 255)) * t / n;
    return MU_RGB(((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl);
}

static void fill_row(uint16_t *d, int n, uint16_t c)
{
#if SOC_CPU_HAS_PIE
    if (g_mu_pie && n >= PIE_MIN_W) {
        uint16_t *end = d + n;
        while (((uintptr_t)d & 15) && d < end) *d++ = c;
        int blocks = (int)(end - d) / 16;
        if (blocks > 0) {
            lvp_fill(d, &c, blocks);
            d += blocks * 16;
        }
        while (d < end) *d++ = c;
        return;
    }
#endif
    // two pixels per store once aligned
    if (n > 0 && ((uintptr_t)d & 2)) {
        *d++ = c;
        n--;
    }
    uint32_t cc = c | ((uint32_t)c << 16);
    uint32_t *d32 = (uint32_t *)d;
    for (int i = 0; i < n / 2; i++) d32[i] = cc;
    if (n & 1) d[n - 1] = c;
}

void mu_fill(const mu_dc_t *dc, const mu_area_t *a, mu_color_t c)
{
    mu_area_t r;
    if (!mu_intersect(&r, a, &dc->clip)) return;
    int w = mu_w(&r), h = mu_h(&r), stride = stride_of(dc);
    uint16_t *row = px_at(dc, r.x1, r.y1);
    if (w == stride) {
        fill_row(row, w * h, c);
        return;
    }
    for (int y = 0; y < h; y++, row += stride) fill_row(row, w, c);
}

void mu_fill_opa(const mu_dc_t *dc, const mu_area_t *a, mu_color_t c, uint8_t opa)
{
    if (opa >= 253) {
        mu_fill(dc, a, c);
        return;
    }
    mu_area_t r;
    if (!opa || !mu_intersect(&r, a, &dc->clip)) return;
    int w = mu_w(&r), stride = stride_of(dc);
    uint32_t fp = prep(c);
    uint16_t *row = px_at(dc, r.x1, r.y1);
    for (int y = r.y1; y <= r.y2; y++, row += stride) {
        for (int x = 0; x < w; x++) row[x] = mix_prep(fp, row[x], opa);
    }
}

void mu_fill_vgrad(const mu_dc_t *dc, const mu_area_t *a, uint32_t top, uint32_t bottom)
{
    mu_area_t r;
    if (!mu_intersect(&r, a, &dc->clip)) return;
    int w = mu_w(&r), stride = stride_of(dc), n = mu_h(a) - 1;
    uint16_t *row = px_at(dc, r.x1, r.y1);
    for (int y = r.y1; y <= r.y2; y++, row += stride) fill_row(row, w, lerp_hex(top, bottom, y - a->y1, n));
}

void mu_fill_hgrad(const mu_dc_t *dc, const mu_area_t *a, uint32_t left, uint32_t right)
{
    mu_area_t r;
    if (!mu_intersect(&r, a, &dc->clip)) return;
    int w = mu_w(&r), stride = stride_of(dc), n = mu_w(a) - 1;
    uint16_t cols[w];
    for (int x = 0; x < w; x++) cols[x] = lerp_hex(left, right, r.x1 + x - a->x1, n);
    uint16_t *row = px_at(dc, r.x1, r.y1);
    for (int y = r.y1; y <= r.y2; y++, row += stride) memcpy(row, cols, w * 2);
}

void mu_hline(const mu_dc_t *dc, int x1, int x2, int y, mu_color_t c)
{
    mu_area_t a = {(int16_t)x1, (int16_t)y, (int16_t)x2, (int16_t)y};
    mu_fill(dc, &a, c);
}

void mu_vline(const mu_dc_t *dc, int x, int y1, int y2, mu_color_t c)
{
    mu_area_t a = {(int16_t)x, (int16_t)y1, (int16_t)x, (int16_t)y2};
    mu_fill(dc, &a, c);
}

void mu_border(const mu_dc_t *dc, const mu_area_t *a, int width, mu_color_t c, int sides)
{
    mu_area_t e;
    if (sides & MU_SIDE_TOP) {
        e = (mu_area_t){a->x1, a->y1, a->x2, (int16_t)(a->y1 + width - 1)};
        mu_fill(dc, &e, c);
    }
    if (sides & MU_SIDE_BOTTOM) {
        e = (mu_area_t){a->x1, (int16_t)(a->y2 - width + 1), a->x2, a->y2};
        mu_fill(dc, &e, c);
    }
    if (sides & MU_SIDE_LEFT) {
        e = (mu_area_t){a->x1, a->y1, (int16_t)(a->x1 + width - 1), a->y2};
        mu_fill(dc, &e, c);
    }
    if (sides & MU_SIDE_RIGHT) {
        e = (mu_area_t){(int16_t)(a->x2 - width + 1), a->y1, a->x2, a->y2};
        mu_fill(dc, &e, c);
    }
}

/* ---------- rounded rectangles ---------- */

// Coverage (0..255) of pixel (px, py) by the rounded rectangle a with radius r.
static uint32_t rr_cov(int px, int py, const mu_area_t *a, int r)
{
    if (px < a->x1 || px > a->x2 || py < a->y1 || py > a->y2) return 0;
    if (r <= 0) return 255;
    float cx, cy;
    if (px < a->x1 + r) cx = a->x1 + r;
    else if (px > a->x2 - r) cx = a->x2 + 1 - r;
    else return 255;
    if (py < a->y1 + r) cy = a->y1 + r;
    else if (py > a->y2 - r) cy = a->y2 + 1 - r;
    else return 255;
    float dx = cx - (px + 0.5f), dy = cy - (py + 0.5f);
    float cov = (float)r + 0.5f - sqrtf(dx * dx + dy * dy);
    if (cov <= 0) return 0;
    if (cov >= 1) return 255;
    return (uint32_t)(cov * 255.0f);
}

static int clamp_radius(const mu_area_t *a, int r)
{
    int m = (mu_w(a) < mu_h(a) ? mu_w(a) : mu_h(a)) / 2;
    return r > m ? m : r < 0 ? 0 : r;
}

void mu_rrect(const mu_dc_t *dc, const mu_area_t *a, int radius, uint32_t top, uint32_t bottom)
{
    mu_area_t r;
    if (!mu_intersect(&r, a, &dc->clip)) return;
    radius = clamp_radius(a, radius);
    int stride = stride_of(dc), n = mu_h(a) - 1;
    uint16_t *row = px_at(dc, r.x1, r.y1);
    for (int y = r.y1; y <= r.y2; y++, row += stride) {
        uint16_t c = top == bottom ? hex_to_565(top) : lerp_hex(top, bottom, y - a->y1, n);
        bool corner_row = y < a->y1 + radius || y > a->y2 - radius;
        int x1 = r.x1, x2 = r.x2;
        if (corner_row) {
            uint32_t fp = prep(c);
            int le = a->x1 + radius - 1, rs = a->x2 - radius + 1;  // corner columns
            for (int x = x1; x <= x2 && x <= le; x++) blend_px(&row[x - r.x1], c, fp, rr_cov(x, y, a, radius));
            for (int x = rs > x1 ? rs : x1; x <= x2; x++) blend_px(&row[x - r.x1], c, fp, rr_cov(x, y, a, radius));
            if (x1 <= le) x1 = le + 1;
            if (x2 >= rs) x2 = rs - 1;
        }
        if (x1 <= x2) fill_row(&row[x1 - r.x1], x2 - x1 + 1, c);
    }
}

void mu_rrect_border(const mu_dc_t *dc, const mu_area_t *a, int radius, int width, mu_color_t c)
{
    mu_area_t r;
    if (!mu_intersect(&r, a, &dc->clip)) return;
    radius = clamp_radius(a, radius);
    mu_area_t in = {(int16_t)(a->x1 + width), (int16_t)(a->y1 + width), (int16_t)(a->x2 - width),
                    (int16_t)(a->y2 - width)};
    int rin = radius - width > 0 ? radius - width : 0;
    int band = radius > width ? radius : width;
    int stride = stride_of(dc);
    uint32_t fp = prep(c);
    uint16_t *row = px_at(dc, r.x1, r.y1);
    for (int y = r.y1; y <= r.y2; y++, row += stride) {
        if (y < a->y1 + band || y > a->y2 - band) {
            for (int x = r.x1; x <= r.x2; x++) {
                int m = (int)rr_cov(x, y, a, radius) - (int)rr_cov(x, y, &in, rin);
                if (m > 0) blend_px(&row[x - r.x1], c, fp, (uint32_t)m);
            }
        } else {
            for (int x = r.x1; x <= r.x2 && x < a->x1 + width; x++) row[x - r.x1] = c;
            for (int x = a->x2 - width + 1 > r.x1 ? a->x2 - width + 1 : r.x1; x <= r.x2; x++) row[x - r.x1] = c;
        }
    }
}

/* ---------- masks (text) ---------- */

void mu_mask(const mu_dc_t *dc, int x, int y, int w, int h, int stride, const uint8_t *mask, mu_color_t c)
{
    mu_area_t a = mu_rect(x, y, w, h), r;
    if (!mu_intersect(&r, &a, &dc->clip)) return;
    int cw = mu_w(&r), dstride = stride_of(dc);
    uint32_t fp = prep(c);
    const uint8_t *mrow = mask + (r.y1 - y) * stride + (r.x1 - x);
    uint16_t *row = px_at(dc, r.x1, r.y1);
#if SOC_CPU_HAS_PIE
    if (g_mu_pie && cw >= PIE_MIN_W) {
        // the constants lvp_mask reads, in its order
        uint16_t k[64] __attribute__((aligned(16)));
        const uint16_t vals[8] = {4, 1, 0x1f, c & 0x1f, 0x3f, (c >> 5) & 0x3f, 0x1f, c >> 11};
        for (int i = 0; i < 64; i++) k[i] = vals[i / 8];
        for (int yy = r.y1; yy <= r.y2; yy++, row += dstride, mrow += stride) {
            int xx = 0;
            while (((uintptr_t)&row[xx] & 15) && xx < cw) {
                blend_px(&row[xx], c, fp, mrow[xx]);
                xx++;
            }
            int n = (cw - xx) / 16;
            if (n > 0) {
                lvp_mask(&row[xx], &mrow[xx], n, k);
                xx += n * 16;
            }
            for (; xx < cw; xx++) blend_px(&row[xx], c, fp, mrow[xx]);
        }
        return;
    }
#endif
    for (int yy = r.y1; yy <= r.y2; yy++, row += dstride, mrow += stride) {
        for (int xx = 0; xx < cw; xx++) blend_px(&row[xx], c, fp, mrow[xx]);
    }
}

/* ---------- triangles ---------- */

void mu_triangle(const mu_dc_t *dc, int x0, int y0, int x1, int y1, int x2, int y2, mu_color_t c)
{
    int px[3] = {x0, x1, x2}, py[3] = {y0, y1, y2};
    int ymin = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int ymax = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    if (ymin < dc->clip.y1) ymin = dc->clip.y1;
    if (ymax > dc->clip.y2) ymax = dc->clip.y2;
    for (int y = ymin; y <= ymax; y++) {
        float yc = (float)y, lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < 3; i++) {
            int j = (i + 1) % 3;
            float ya = (float)py[i], yb = (float)py[j];
            if ((yc < ya) == (yc < yb) && yc != ya && yc != yb) continue;
            if (ya == yb) {
                if (yc != ya) continue;
                float xa = px[i], xb = px[j];
                if (xa < lo) lo = xa;
                if (xb < lo) lo = xb;
                if (xa > hi) hi = xa;
                if (xb > hi) hi = xb;
                continue;
            }
            float xv = px[i] + (px[j] - px[i]) * (yc - ya) / (yb - ya);
            if (xv < lo) lo = xv;
            if (xv > hi) hi = xv;
        }
        if (lo > hi) continue;
        int xs = (int)ceilf(lo - 0.01f), xe = (int)floorf(hi + 0.01f);
        mu_hline(dc, xs, xe, y, c);
    }
}
