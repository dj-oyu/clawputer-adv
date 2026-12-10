// Fonts, glyph cache, line breaking and text labels (see mu.h).
//
// mu_ttf.c renders each glyph once into an 8-bit alpha bitmap kept in PSRAM.
// A label lays its text out once (when the text or width changes) into a list
// of positioned glyphs; drawing walks only the lines inside the clip and
// blends the glyph bitmaps. Line metrics are FreeType's, so the text sits
// where it did when FreeType drew it.
//
// The application adds its fonts (TrueType data and a pixel size each) with
// mu_font_add, and may give icons that stand in for some code points.

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mu_debug.h"
#include "mu_priv.h"
#include "mu_ttf.h"

static const char *TAG = "mu_text";

#define CACHE_BUDGET (3 * 1024 * 1024)  // glyph bitmaps; past this the cache starts over
#define BUCKETS 2048

struct mu_glyph {
    mu_glyph_t *next;
    uint32_t key;  // font << 24 | codepoint
    uint8_t w, h, adv;
    int8_t ox, top;
    uint8_t a8[];
};

#define MAX_FACES 4  // different TrueType files

typedef struct {
    const mu_ttf_t *ttf;
    uint8_t px;
    int line_h, base;  // line height; baseline from the line top
} font_t;

static font_t s_fonts[MU_MAX_FONTS];
static int s_nfonts;
static mu_ttf_t s_faces[MAX_FACES];
static int s_nfaces;
static const mu_icon_t *s_icons;
static mu_glyph_t **s_buckets;
static uint32_t s_gen = 1;  // bumps when the cache starts over: layouts must be redone
static uint32_t s_glyphs, s_bytes, s_misses;

/* ---------- fonts ---------- */

static void cache_clear(void);


esp_err_t mu_font_add(const uint8_t *ttf, size_t size, int px, mu_font_t *out)
{
    if (s_nfonts == MU_MAX_FONTS || px < 4 || px > 120) return ESP_ERR_INVALID_ARG;
    if (!s_buckets) {
        s_buckets = mu_calloc(BUCKETS, sizeof(*s_buckets));
        if (!s_buckets) return ESP_ERR_NO_MEM;
    }
    const mu_ttf_t *face = NULL;
    for (int i = 0; i < s_nfaces; i++) {
        if (s_faces[i].data == ttf) face = &s_faces[i];
    }
    if (!face) {
        if (s_nfaces == MAX_FACES) return ESP_ERR_NO_MEM;
        if (!mu_ttf_open(&s_faces[s_nfaces], ttf, size)) {
            ESP_LOGE(TAG, "not a TrueType font I can read");
            return ESP_ERR_INVALID_ARG;
        }
        face = &s_faces[s_nfaces++];
    }
    font_t *f = &s_fonts[s_nfonts];
    f->ttf = face;
    f->px = px;
    mu_ttf_line_metrics(face, px, &f->line_h, &f->base);
    *out = (mu_font_t)s_nfonts++;
    return ESP_OK;
}

void mu_font_set_icons(const mu_icon_t *icons)
{
    s_icons = icons;
    cache_clear();
}

int mu_font_line_h(mu_font_t f)
{
    return s_fonts[f].line_h;
}

int mu_font_base(mu_font_t f)
{
    return s_fonts[f].base;
}

static const mu_icon_t *find_icon(uint32_t cp, int px);

bool mu_font_has(mu_font_t f, uint32_t cp)
{
    return (s_icons && find_icon(cp, s_fonts[f].px)) || mu_ttf_has(s_fonts[f].ttf, cp);
}

/* ---------- glyph cache ---------- */

static void cache_clear(void)
{
    for (int i = 0; s_buckets && i < BUCKETS; i++) {
        mu_glyph_t *g = s_buckets[i];
        while (g) {
            mu_glyph_t *n = g->next;
            heap_caps_free(g);
            g = n;
        }
        s_buckets[i] = NULL;
    }
    s_glyphs = s_bytes = 0;
    s_gen++;
}

static mu_glyph_t *make_glyph(uint32_t key, int w, int h)
{
    mu_glyph_t *g = mu_malloc(sizeof(*g) + (size_t)w * h);
    if (!g) return NULL;
    memset(g, 0, sizeof(*g));
    g->key = key;
    g->w = w;
    g->h = h;
    return g;
}

static const mu_icon_t *find_icon(uint32_t cp, int px)
{
    const mu_icon_t *best = NULL;
    for (const mu_icon_t *i = s_icons; i && i->cp; i++) {
        if (i->cp != cp) continue;
        if (!best || abs(i->size - px) < abs(best->size - px)) best = i;
    }
    return best;
}

static mu_glyph_t *render_glyph(mu_font_t fi, uint32_t cp, uint32_t key)
{
    s_misses++;
    font_t *f = &s_fonts[fi];
    mu_glyph_t *g = NULL;
    const mu_icon_t *icon = s_icons ? find_icon(cp, f->px) : NULL;
    if (icon) {
        g = make_glyph(key, icon->w, icon->h);
        if (!g) return NULL;
        memcpy(g->a8, icon->a8, (size_t)icon->w * icon->h);
        g->adv = icon->adv;
        g->ox = icon->ox;
        g->top = icon->top;
        return g;
    }
    mu_ttf_glyph_t tg;
    const mu_ttf_t *tf = f->ttf;
    if (!mu_ttf_find(tf, cp, f->px, &tg) || tg.w > 255 || tg.h > 255) return make_glyph(key, 0, 0);
    g = make_glyph(key, tg.w, tg.h);
    if (!g) return NULL;
    if (!mu_ttf_render(tf, &tg, g->a8, tg.w)) g->w = g->h = 0;
    g->adv = (uint8_t)tg.adv;
    g->ox = (int8_t)tg.left;
    g->top = (int8_t)tg.top;
    return g;
}

static MU_HOT mu_glyph_t *glyph(mu_font_t f, uint32_t cp)
{
    uint32_t key = ((uint32_t)f << 24) | (cp & 0xFFFFFF);
    uint32_t b = (key * 2654435761u) >> 21;  // 11 bits
    for (mu_glyph_t *g = s_buckets[b]; g; g = g->next) {
        if (g->key == key) return g;
    }
    if (s_bytes > CACHE_BUDGET) cache_clear();
    mu_glyph_t *g = render_glyph(f, cp, key);
    if (!g) return NULL;
    g->next = s_buckets[b];
    s_buckets[b] = g;
    s_glyphs++;
    s_bytes += sizeof(*g) + g->w * g->h;
    return g;
}

void mu_font_stats(uint32_t *glyphs, uint32_t *bytes, uint32_t *misses)
{
    *glyphs = s_glyphs;
    *bytes = s_bytes;
    *misses = s_misses;
}

/* ---------- UTF-8 and line breaking ---------- */

static MU_HOT uint32_t utf8_next(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    uint32_t c = s[0];
    int n = 1;
    if (c >= 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        c = ((c & 7) << 18) | ((s[1] & 63) << 12) | ((s[2] & 63) << 6) | (s[3] & 63);
        n = 4;
    } else if (c >= 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        c = ((c & 15) << 12) | ((s[1] & 63) << 6) | (s[2] & 63);
        n = 3;
    } else if (c >= 0xC0 && (s[1] & 0xC0) == 0x80) {
        c = ((c & 31) << 6) | (s[1] & 63);
        n = 2;
    } else if (c >= 0x80) {
        c = 0xFFFD;
    }
    *p += n;
    return c;
}

static bool is_wide(uint32_t c)
{
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF) ||
           (c >= 0x2000 && c <= 0x206F && c != 0x2010 && c != 0x2011);
}

static bool in_list(uint32_t c, const char *list)
{
    const char *p = list;
    while (*p) {
        if (utf8_next(&p) == c) return true;
    }
    return false;
}

// kinsoku: not at the start / end of a line
static const char NO_START[] = "、。，．・：；？！ー）」』】〕〉》’”〜…‥ぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮヵヶ,.!?:;)]}%";
static const char NO_END[] = "（「『【〔〈《‘“([{";

static bool can_break(uint32_t a, uint32_t b)
{
    if (b == ' ') return false;
    if (in_list(b, NO_START) || in_list(a, NO_END)) return false;
    if (a == ' ') return true;
    return is_wide(a) || is_wide(b);
}

/* ---------- labels ---------- */

typedef struct {
    const mu_glyph_t *g;
    int16_t x, y;  // bitmap top left, from the label's top left
} pg_t;

typedef struct {
    char *text;
    mu_font_t font;
    uint32_t color_hex;
    mu_color_t color;
    uint32_t bg_hex;
    int8_t line_space, pad_x, pad_y, radius;
    uint8_t mode, max_lines, align;
    bool auto_h;
    // layout
    pg_t *pg;
    int npg, cap;
    uint16_t *line_first;  // first glyph of each line, nlines + 1 entries
    int nlines, text_w, layout_w, layout_h;
    uint32_t gen;
} label_t;

static int text_width_n(mu_font_t f, const char *s, const char *end)
{
    int w = 0;
    while (s < end && *s) w += glyph(f, utf8_next(&s))->adv;
    return w;
}

int mu_text_width(mu_font_t f, const char *s)
{
    return text_width_n(f, s, s + strlen(s));
}

// One line from p, at most max_w wide: [p, *end) is drawn, the next line
// starts at *next.
static void measure_line(mu_font_t f, const char *p, int max_w, const char **end, const char **next)
{
    const char *q = p, *brk = NULL;
    uint32_t prev = 0;
    int x = 0;
    while (*q && *q != '\n') {
        const char *qn = q;
        uint32_t c = utf8_next(&qn);
        if (q != p && can_break(prev, c)) brk = q;
        int adv = glyph(f, c)->adv;
        if (x + adv > max_w && q != p) {
            const char *e = brk ? brk : q;
            *next = e;
            while (e > p && e[-1] == ' ') e--;
            while (**next == ' ') (*next)++;
            *end = e;
            return;
        }
        x += adv;
        prev = c;
        q = qn;
    }
    *end = q;
    while (*end > p && (*end)[-1] == ' ') (*end)--;
    *next = *q == '\n' ? q + 1 : q;
}

const char *mu_text_line(mu_font_t f, const char *s, int max_w, const char **end)
{
    const char *next;
    measure_line(f, s, max_w, end, &next);
    return next;
}

static bool pg_push(label_t *t, const mu_glyph_t *g, int x, int y)
{
    if (t->npg == t->cap) {
        int cap = t->cap ? t->cap * 2 : 32;
        pg_t *n = mu_realloc(t->pg, cap * sizeof(pg_t));
        if (!n) return false;
        t->pg = n;
        t->cap = cap;
    }
    t->pg[t->npg++] = (pg_t){g, (int16_t)x, (int16_t)y};
    return true;
}

static void layout(mu_obj_t *o)
{
    label_t *t = o->data;
    const font_t *f = &s_fonts[t->font];
    int max_w = o->w - 2 * t->pad_x;
    if (t->mode == MU_CLIP || max_w <= 0) max_w = 0x7FFF;
    int step = f->line_h + t->line_space;
    int max_lines = t->max_lines ? t->max_lines : 0x7FFF;
    if (!t->auto_h && t->mode == MU_DOTS) {
        int fit = (o->h - 2 * t->pad_y + t->line_space) / step;
        if (fit < 1) fit = 1;
        if (fit < max_lines) max_lines = fit;
    }
    // count lines first (for line_first)
    t->npg = 0;
    t->nlines = 0;
    t->text_w = 0;
    heap_caps_free(t->line_first);
    t->line_first = NULL;
    const char *p = t->text ? t->text : "";
    int lines_cap = 16;
    t->line_first = mu_malloc(lines_cap * sizeof(uint16_t));
    const mu_glyph_t *dots = glyph(t->font, 0x2026);
    while (t->line_first) {
        if (!*p && t->nlines > 0) break;
        const char *end, *next;
        measure_line(t->font, p, max_w, &end, &next);
        bool last = t->nlines + 1 >= max_lines && *next;
        if (last && t->mode == MU_DOTS) {
            // cut the line so "…" fits after it
            const char *q = p;
            int x = 0;
            end = p;
            while (*q && *q != '\n') {
                const char *qn = q;
                int adv = glyph(t->font, utf8_next(&qn))->adv;
                if (x + adv + dots->adv > max_w) break;
                x += adv;
                q = qn;
                end = q;
            }
            while (end > p && end[-1] == ' ') end--;
        }
        if (t->nlines + 2 > lines_cap) {
            lines_cap *= 2;
            uint16_t *n = mu_realloc(t->line_first, lines_cap * sizeof(uint16_t));
            if (!n) break;
            t->line_first = n;
        }
        t->line_first[t->nlines] = t->npg;
        int w = text_width_n(t->font, p, end) + (last && t->mode == MU_DOTS ? dots->adv : 0);
        if (w > t->text_w) t->text_w = w;
        int x = t->pad_x;
        if (t->align == MU_ALIGN_CENTER) x += (o->w - 2 * t->pad_x - w) / 2;
        else if (t->align == MU_ALIGN_RIGHT) x += o->w - 2 * t->pad_x - w;
        int base = t->pad_y + t->nlines * step + f->base;
        for (const char *q = p; q < end;) {
            const mu_glyph_t *g = glyph(t->font, utf8_next(&q));
            if (g->w) pg_push(t, g, x + g->ox, base - g->top);
            x += g->adv;
        }
        if (last && t->mode == MU_DOTS) pg_push(t, dots, x + dots->ox, base - dots->top);
        t->nlines++;
        if (last || !*next) break;
        p = next;
    }
    if (t->line_first) t->line_first[t->nlines] = t->npg;
    t->layout_w = o->w;
    t->layout_h = t->nlines * step - t->line_space + 2 * t->pad_y;
    t->gen = s_gen;
    if (t->auto_h) o->h = t->layout_h;
}

static void relayout(mu_obj_t *o)
{
    label_t *t = o->data;
    int old_h = o->h;
    if (t->auto_h) mu_obj_invalidate(o);
    layout(o);
    if (t->auto_h && o->h != old_h) mu_obj_invalidate(o);
    mu_obj_invalidate(o);
}

static MU_HOT void label_draw(mu_obj_t *o, const mu_dc_t *dc, const mu_area_t *a)
{
    label_t *t = o->data;
    if (t->gen != s_gen || t->layout_w != o->w) layout(o);
    if (!t->line_first || !t->nlines) return;
    const font_t *f = &s_fonts[t->font];
    int step = f->line_h + t->line_space;
    int top = a->y1 + t->pad_y;
    // lines that can reach the clip (glyphs may stick out of their line a little)
    int first = (dc->clip.y1 - top - f->line_h) / step;
    int last = (dc->clip.y2 - top + f->line_h) / step;
    if (first < 0) first = 0;
    if (last >= t->nlines) last = t->nlines - 1;
    for (int l = first; l <= last; l++) {
        for (int i = t->line_first[l]; i < t->line_first[l + 1]; i++) {
            const pg_t *p = &t->pg[i];
            int x = a->x1 + p->x, y = a->y1 + p->y;
            if (x > dc->clip.x2 || x + p->g->w <= dc->clip.x1) continue;
            mu_mask(dc, x, y, p->g->w, p->g->h, p->g->w, p->g->a8, t->color);
        }
    }
}

static void label_bg_draw(mu_obj_t *o, const mu_dc_t *dc, const mu_area_t *a);

mu_obj_t *mu_label_create(mu_obj_t *parent, int x, int y, int w, mu_font_t f, uint32_t color_hex)
{
    mu_obj_t *o = mu_obj_create(parent, x, y, w, 0);
    if (!o) return NULL;
    label_t *t = mu_calloc(1, sizeof(*t));
    if (!t) return o;
    t->font = f;
    t->color_hex = color_hex;
    t->color = MU_RGB(color_hex);
    t->auto_h = true;
    t->mode = MU_WRAP;
    o->data = t;
    o->draw = label_draw;
    layout(o);
    return o;
}

static void label_free_layout(label_t *t)
{
    heap_caps_free(t->pg);
    heap_caps_free(t->line_first);
    t->pg = NULL;
    t->line_first = NULL;
    t->npg = t->cap = t->nlines = 0;
}

// Frees the label's own buffers (called by mu_core when the object goes).
void mu_label_free(mu_obj_t *o)
{
    if (o->draw != label_draw && o->draw != label_bg_draw) return;
    label_t *t = o->data;
    if (!t) return;
    heap_caps_free(t->text);
    label_free_layout(t);
}

void mu_label_set_text(mu_obj_t *o, const char *text)
{
    label_t *t = o->data;
    if (!t) return;
    if (t->text && strcmp(t->text, text) == 0) return;
    size_t n = strlen(text) + 1;
    char *s = mu_realloc(t->text, n);
    if (!s) return;
    memcpy(s, text, n);
    t->text = s;
    relayout(o);
}

void mu_label_set_fmt(mu_obj_t *o, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    mu_label_set_text(o, buf);
}

void mu_label_set_color(mu_obj_t *o, uint32_t hex)
{
    label_t *t = o->data;
    if (!t || t->color_hex == hex) return;
    t->color_hex = hex;
    t->color = MU_RGB(hex);
    mu_obj_invalidate(o);
}

void mu_label_set_long(mu_obj_t *o, mu_long_t mode, int max_lines)
{
    label_t *t = o->data;
    t->mode = mode;
    t->max_lines = max_lines;
    relayout(o);
}

void mu_label_set_line_space(mu_obj_t *o, int px)
{
    label_t *t = o->data;
    t->line_space = px;
    relayout(o);
}

void mu_label_set_align(mu_obj_t *o, mu_align_t a)
{
    label_t *t = o->data;
    t->align = a;
    relayout(o);
}

void mu_label_set_fixed_h(mu_obj_t *o, int h)
{
    label_t *t = o->data;
    mu_obj_invalidate(o);
    t->auto_h = false;
    o->h = h;
    relayout(o);
}

static MU_HOT void label_bg_draw(mu_obj_t *o, const mu_dc_t *dc, const mu_area_t *a)
{
    label_t *t = o->data;
    mu_rrect(dc, a, t->radius, t->bg_hex, t->bg_hex);
    label_draw(o, dc, a);
}

void mu_label_set_bg(mu_obj_t *o, uint32_t hex, int pad_x, int pad_y, int radius)
{
    label_t *t = o->data;
    t->bg_hex = hex;
    t->pad_x = pad_x;
    t->pad_y = pad_y;
    t->radius = radius;
    o->draw = label_bg_draw;
    relayout(o);
}

const char *mu_label_text(const mu_obj_t *o)
{
    const label_t *t = o->data;
    return t && t->text ? t->text : "";
}

int mu_label_text_w(const mu_obj_t *o)
{
    const label_t *t = o->data;
    return t ? t->text_w : 0;
}

void mu_label_fit(mu_obj_t *o)
{
    label_t *t = o->data;
    mu_obj_invalidate(o);
    o->w = mu_text_width(t->font, mu_label_text(o)) + 2 * t->pad_x;
    relayout(o);
}

MU_HOT void mu_draw_text(const mu_dc_t *dc, int x, int y, mu_font_t f, mu_color_t c, const char *s)
{
    mu_draw_text_n(dc, x, y, f, c, s, NULL);
}

MU_HOT void mu_draw_text_n(const mu_dc_t *dc, int x, int y, mu_font_t f, mu_color_t c, const char *s, const char *end)
{
    int base = y + s_fonts[f].base;
    if (y > dc->clip.y2 || y + s_fonts[f].line_h + 8 < dc->clip.y1) return;
    while (*s && s != end) {
        const mu_glyph_t *g = glyph(f, utf8_next(&s));
        if (x > dc->clip.x2) return;
        if (g->w) mu_mask(dc, x + g->ox, base - g->top, g->w, g->h, g->w, g->a8, c);
        x += g->adv;
    }
}

int mu_text_alpha(mu_font_t f, const char *s, uint8_t *out, int stride, int rows, int x, int y)
{
    int base = y + s_fonts[f].base;
    while (*s) {
        const mu_glyph_t *g = glyph(f, utf8_next(&s));
        if (!g) continue;
        int gx = x + g->ox, gy = base - g->top;
        for (int r = gy < 0 ? -gy : 0; r < g->h && gy + r < rows; r++) {
            for (int c = gx < 0 ? -gx : 0; c < g->w && gx + c < stride; c++) {
                uint8_t *o = &out[(gy + r) * stride + gx + c], a = g->a8[r * g->w + c];
                if (a > *o) *o = a;
            }
        }
        x += g->adv;
    }
    return x;
}

/* ---------- debug console "fontbench" ---------- */

void mu_font_bench(mu_font_t f)
{
    static const char *text = "The quick brown fox jumps over the lazy dog 0123456789 "
                              "Microsoft published its advisory and security updates. "
                              "記事一覧最優先でパッチ続きを読む日本語の表示";
    uint32_t us[3];
    int glyphs = 0;
    for (int pass = 0; pass < 3; pass++) {
        int64_t t0 = esp_timer_get_time();
        glyphs = 0;
        for (const char *p = text; *p;) {
            glyph(f, utf8_next(&p));
            glyphs++;
        }
        us[pass] = (uint32_t)(esp_timer_get_time() - t0);
    }
    printf("OK fontbench glyphs=%d pass0=%lu us pass1=%lu us pass2=%lu us\n", glyphs, (unsigned long)us[0],
           (unsigned long)us[1], (unsigned long)us[2]);
}
