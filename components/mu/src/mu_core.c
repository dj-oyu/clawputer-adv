// Object tree, dirty areas, the render walk, input, timers and the engine task
// (see mu.h).

#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mu_debug.h"
#include "mu_priv.h"

void *mu_calloc(size_t n, size_t size)
{
    void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM);
    return p ? p : calloc(n, size);
}

void *mu_malloc(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    return p ? p : malloc(size);
}

// Keeps a block where it is (realloc moves it within its kind of memory).
void *mu_realloc(void *p, size_t size)
{
    if (!p) return mu_malloc(size);
    return heap_caps_realloc(p, size, esp_ptr_external_ram(p) ? MALLOC_CAP_SPIRAM : MALLOC_CAP_DEFAULT);
}


#define PERIOD_MS 10         // input read / frame check
#define SCROLL_SLOP 10       // px a finger moves before it scrolls
#define REPEAT_FIRST_MS 400
#define REPEAT_MS 100
#define MAX_ANIMS 8

static mu_obj_t *s_root, *s_screen;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static QueueHandle_t s_async;
static mu_area_t s_dirty[MU_MAX_DIRTY];
static int s_ndirty;
// Hooks: several users each (a window system, a probe, the app).
typedef struct {
    void (*fn)(void);  // the hook's own type, cast back where it is called
    void *user;
} hook_t;
enum { HOOK_PRESS, HOOK_FRAME, HOOK_INPUT, HOOK_KINDS };
static hook_t s_hooks[HOOK_KINDS][MU_MAX_HOOKS];

#define CALL_HOOKS(kind, type, ...)                                        for (int hk_ = 0; hk_ < MU_MAX_HOOKS; hk_++) {                             const hook_t *h_ = &s_hooks[kind][hk_];                                if (h_->fn) ((type)h_->fn)(__VA_ARGS__, h_->user);                 }

/* ---------- objects ---------- */

mu_obj_t *mu_obj_create(mu_obj_t *parent, int x, int y, int w, int h)
{
    mu_obj_t *o = mu_calloc(1, sizeof(*o));
    if (!o) return NULL;
    o->x = x;
    o->y = y;
    o->w = w;
    o->h = h;
    if (parent) {
        o->parent = parent;
        mu_obj_t **pp = &parent->child;
        while (*pp) pp = &(*pp)->next;
        *pp = o;
        mu_obj_invalidate(o);
    }
    return o;
}

bool mu_obj_visible(const mu_obj_t *o)
{
    for (; o; o = o->parent) {
        if (o->flags & MU_HIDDEN) return false;
    }
    return true;
}

void mu_obj_coords(const mu_obj_t *o, mu_area_t *a)
{
    int x = o->x, y = o->y;
    for (const mu_obj_t *p = o->parent; p; p = p->parent) {
        x += p->x;
        y += p->y - p->scroll_y;
    }
    *a = mu_rect(x, y, o->w, o->h);
}

static void add_dirty(const mu_area_t *in)
{
    mu_area_t a;
    mu_area_t scr = mu_rect(0, 0, mu_hres(), mu_vres());
    if (!mu_intersect(&a, in, &scr)) return;
    for (;;) {
        bool merged = false;
        for (int i = 0; i < s_ndirty; i++) {
            mu_area_t *d = &s_dirty[i];
            mu_area_t u = {d->x1 < a.x1 ? d->x1 : a.x1, d->y1 < a.y1 ? d->y1 : a.y1,
                           d->x2 > a.x2 ? d->x2 : a.x2, d->y2 > a.y2 ? d->y2 : a.y2};
            int32_t su = (int32_t)mu_w(&u) * mu_h(&u);
            int32_t sum = (int32_t)mu_w(d) * mu_h(d) + (int32_t)mu_w(&a) * mu_h(&a);
            if (su <= sum) {  // joining costs no more pixels than drawing both
                a = u;
                s_dirty[i] = s_dirty[--s_ndirty];
                merged = true;
                break;
            }
        }
        if (!merged) break;
    }
    if (s_ndirty == MU_MAX_DIRTY) {  // full: fold everything into one
        for (int i = 0; i < s_ndirty; i++) {
            mu_area_t *d = &s_dirty[i];
            if (d->x1 < a.x1) a.x1 = d->x1;
            if (d->y1 < a.y1) a.y1 = d->y1;
            if (d->x2 > a.x2) a.x2 = d->x2;
            if (d->y2 > a.y2) a.y2 = d->y2;
        }
        s_ndirty = 0;
    }
    s_dirty[s_ndirty++] = a;
}

void mu_obj_invalidate_area(const mu_area_t *a)
{
    add_dirty(a);
}

// a, an area of o (screen coordinates), clipped by o's parents.
static bool clip_to_parents(const mu_obj_t *o, mu_area_t *a)
{
    const mu_obj_t *c = o;
    for (const mu_obj_t *p = o->parent; p; c = p, p = p->parent) {
        if (c->flags & MU_NO_CLIP) continue;
        mu_area_t pa;
        mu_obj_coords(p, &pa);
        if (!mu_intersect(a, a, &pa)) return false;
    }
    return true;
}

/* ---------- window manager ---------- */

// The shown windows in drawing order (back first) with their rectangles as
// shown. Rebuilt from the tree when s_wm_gen has moved on: windows added,
// removed, moved, hidden or raised.
static mu_obj_t *s_wm[MU_MAX_WINDOWS];
static mu_area_t s_wm_area[MU_MAX_WINDOWS];
static int s_nwm;
static uint32_t s_wm_gen = 1, s_wm_built;
static mu_wm_stats_t s_wm_st;

// A change to o that may change the windows (call after the change).
static inline void wm_touch(const mu_obj_t *o)
{
    if (o->flags & (MU_WINDOW | MU_HAS_WINDOW)) s_wm_gen++;
}

static void wm_collect(const mu_obj_t *o)
{
    for (mu_obj_t *c = o->child; c; c = c->next) {
        if (c->flags & MU_HIDDEN) continue;
        if (c->flags & MU_WINDOW) {
            mu_area_t a;
            mu_obj_coords(c, &a);
            if (clip_to_parents(c, &a)) {
                if (s_nwm == MU_MAX_WINDOWS) {  // leave out the backmost
                    memmove(s_wm, s_wm + 1, (MU_MAX_WINDOWS - 1) * sizeof(s_wm[0]));
                    memmove(s_wm_area, s_wm_area + 1, (MU_MAX_WINDOWS - 1) * sizeof(s_wm_area[0]));
                    s_nwm--;
                }
                s_wm[s_nwm] = c;
                s_wm_area[s_nwm++] = a;
            }
        }
        if (c->flags & MU_HAS_WINDOW) wm_collect(c);
    }
}

// Takes from a what r covers when that leaves a rectangle; false when r covers all of a.
static bool wm_cut(mu_area_t *a, const mu_area_t *r, bool *changed)
{
    mu_area_t b = *a;
    if (r->x1 <= a->x1 && r->x2 >= a->x2) {         // r spans a's width
        if (r->y1 <= a->y1 && r->y2 >= a->y2) return false;
        if (r->y1 <= a->y1 && r->y2 >= a->y1) a->y1 = r->y2 + 1;
        else if (r->y2 >= a->y2 && r->y1 <= a->y2) a->y2 = r->y1 - 1;
    } else if (r->y1 <= a->y1 && r->y2 >= a->y2) {  // r spans a's height
        if (r->x1 <= a->x1 && r->x2 >= a->x1) a->x1 = r->x2 + 1;
        else if (r->x2 >= a->x2 && r->x1 <= a->x2) a->x2 = r->x1 - 1;
    }
    if (memcmp(&b, a, sizeof(b))) *changed = true;
    return true;
}

// What of a (a change to o) the windows in front of o's window leave to redraw;
// false for nothing.
static bool wm_visible(const mu_obj_t *o, mu_area_t *a)
{
    const mu_obj_t *w = o;
    while (w && !(w->flags & MU_WINDOW)) w = w->parent;
    if (!w) return true;
    if (s_wm_built != s_wm_gen) {
        s_nwm = 0;
        wm_collect(s_root);
        s_wm_built = s_wm_gen;
    }
    int i = s_nwm - 1;
    while (i >= 0 && s_wm[i] != w) i--;
    if (i < 0) return true;
    s_wm_st.redraws++;
    bool cut = false, changed;
    do {  // a side cut off may leave a inside a window already passed
        changed = false;
        for (int j = i + 1; j < s_nwm; j++) {
            if (!wm_cut(a, &s_wm_area[j], &changed)) {
                s_wm_st.dropped++;
                return false;
            }
        }
        cut |= changed;
    } while (changed);
    if (cut) s_wm_st.cut++;
    uint32_t over = 0;
    for (int j = i + 1; j < s_nwm; j++) {
        mu_area_t x;
        if (mu_intersect(&x, a, &s_wm_area[j])) over += (uint32_t)mu_w(&x) * mu_h(&x);
    }
    if (over) s_wm_st.partial++;
    s_wm_st.overdraw += over;
    s_wm_st.px += (uint32_t)mu_w(a) * mu_h(a);
    return true;
}

void mu_obj_set_window(mu_obj_t *o, bool on)
{
    if (on) {
        o->flags |= MU_WINDOW | MU_OPAQUE;
        for (mu_obj_t *p = o->parent; p; p = p->parent) p->flags |= MU_HAS_WINDOW;
    } else {
        o->flags &= ~MU_WINDOW;
    }
    s_wm_gen++;
}

void mu_wm_stats(mu_wm_stats_t *st, bool reset)
{
    if (s_wm_built != s_wm_gen) {
        s_nwm = 0;
        wm_collect(s_root);
        s_wm_built = s_wm_gen;
    }
    s_wm_st.windows = s_nwm;
    *st = s_wm_st;
    if (reset) s_wm_st = (mu_wm_stats_t){0};
}

/* ---------- changes ---------- */

void mu_obj_invalidate(mu_obj_t *o)
{
    if (!o || !mu_obj_visible(o)) return;
    if (o->flags & MU_TOUCH_ONLY) {
        for (mu_obj_t *c = o->child; c; c = c->next) mu_obj_invalidate(c);
        return;
    }
    mu_area_t a;
    mu_obj_coords(o, &a);
    a.x1 -= o->ext_draw;
    a.y1 -= o->ext_draw;
    a.x2 += o->ext_draw;
    a.y2 += o->ext_draw;
    if (!clip_to_parents(o, &a) || !wm_visible(o, &a)) return;
    add_dirty(&a);
}

void mu_obj_set_pos(mu_obj_t *o, int x, int y)
{
    if (o->x == x && o->y == y) return;
    mu_obj_invalidate(o);
    o->x = x;
    o->y = y;
    wm_touch(o);
    mu_obj_invalidate(o);
}

void mu_obj_set_size(mu_obj_t *o, int w, int h)
{
    if (o->w == w && o->h == h) return;
    mu_obj_invalidate(o);
    o->w = w;
    o->h = h;
    wm_touch(o);
    mu_obj_invalidate(o);
}

void mu_obj_set_hidden(mu_obj_t *o, bool hidden)
{
    if (!!(o->flags & MU_HIDDEN) == hidden) return;
    if (hidden) {
        mu_obj_invalidate(o);
        o->flags |= MU_HIDDEN;
        wm_touch(o);
    } else {
        o->flags &= ~MU_HIDDEN;
        wm_touch(o);
        mu_obj_invalidate(o);
    }
}

void mu_obj_set_state(mu_obj_t *o, uint8_t st, bool on)
{
    uint8_t n = on ? (o->state | st) : (o->state & ~st);
    if (n == o->state) return;
    o->state = n;
    mu_obj_invalidate(o);
}

void mu_obj_to_front(mu_obj_t *o)
{
    mu_obj_t *p = o->parent;
    if (!p || !o->next) return;
    mu_obj_t **pp = &p->child;
    while (*pp != o) pp = &(*pp)->next;
    *pp = o->next;
    o->next = NULL;
    while (*pp) pp = &(*pp)->next;
    *pp = o;
    wm_touch(o);
    mu_obj_invalidate(o);
}

mu_obj_t *mu_obj_child(const mu_obj_t *o, int i)
{
    mu_obj_t *c = o->child;
    while (c && i-- > 0) c = c->next;
    return c;
}

int mu_obj_child_count(const mu_obj_t *o)
{
    int n = 0;
    for (mu_obj_t *c = o->child; c; c = c->next) n++;
    return n;
}

/* ---------- input state (needed by delete) ---------- */

typedef struct {
    mu_obj_t *obj;
    int32_t from, to;
    uint32_t t0, dur;
} anim_t;

static anim_t s_anims[MAX_ANIMS];
static mu_obj_t *s_act;        // object being pressed
static mu_obj_t *s_scroll_obj; // object being scrolled by the finger or a throw
static bool s_scrolling;
static float s_throw;          // px per period, after the finger left
static int s_px, s_py;         // pointer now

static void forget(mu_obj_t *o)
{
    if (s_act == o) s_act = NULL;
    if (s_scroll_obj == o) {
        s_scroll_obj = NULL;
        s_scrolling = false;
        s_throw = 0;
    }
    for (int i = 0; i < MAX_ANIMS; i++) {
        if (s_anims[i].obj == o) s_anims[i].obj = NULL;
    }
}

static void delete_tree(mu_obj_t *o)
{
    mu_obj_t *c = o->child;
    while (c) {
        mu_obj_t *n = c->next;
        delete_tree(c);
        c = n;
    }
    if (o->event) o->event(o, MU_EV_DELETE);
    forget(o);
    mu_label_free(o);
    heap_caps_free(o->data);
    heap_caps_free(o);
}

void mu_obj_delete(mu_obj_t *o)
{
    if (!o) return;
    mu_obj_invalidate(o);
    mu_obj_t *p = o->parent;
    if (p) {
        mu_obj_t **pp = &p->child;
        while (*pp && *pp != o) pp = &(*pp)->next;
        if (*pp) *pp = o->next;
    }
    wm_touch(o);
    delete_tree(o);
}

void mu_obj_clean(mu_obj_t *o)
{
    while (o->child) mu_obj_delete(o->child);
}

static mu_obj_t *s_del_q[8];
static int s_ndel;

void mu_obj_delete_async(mu_obj_t *o)
{
    for (int i = 0; i < s_ndel; i++) {
        if (s_del_q[i] == o) return;
    }
    if (s_ndel < 8) s_del_q[s_ndel++] = o;
}

/* ---------- screens ---------- */

mu_obj_t *mu_screen_create(void)
{
    mu_obj_t *s = mu_obj_create(s_root, 0, 0, mu_hres(), mu_vres());
    if (s && s_screen) s->flags |= MU_HIDDEN;
    if (s && !s_screen) s_screen = s;
    return s;
}

void mu_screen_load(mu_obj_t *scr)
{
    if (scr == s_screen) return;
    if (s_screen) s_screen->flags |= MU_HIDDEN;
    scr->flags &= ~MU_HIDDEN;
    s_screen = scr;
    s_wm_gen++;
    add_dirty(&(mu_area_t){0, 0, (int16_t)(mu_hres() - 1), (int16_t)(mu_vres() - 1)});
}

mu_obj_t *mu_screen_active(void)
{
    return s_screen;
}

static esp_err_t hook_add(int kind, void (*fn)(void), void *user)
{
    esp_err_t err = ESP_ERR_NO_MEM;
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    for (int i = 0; i < MU_MAX_HOOKS; i++) {
        if (s_hooks[kind][i].fn == fn && s_hooks[kind][i].user == user) {
            err = ESP_OK;  // already there
            break;
        }
    }
    for (int i = 0; err != ESP_OK && i < MU_MAX_HOOKS; i++) {
        if (!s_hooks[kind][i].fn) {
            s_hooks[kind][i] = (hook_t){fn, user};
            err = ESP_OK;
        }
    }
    xSemaphoreGiveRecursive(s_lock);
    return err;
}

static void hook_remove(int kind, void (*fn)(void), void *user)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    for (int i = 0; i < MU_MAX_HOOKS; i++) {
        if (s_hooks[kind][i].fn == fn && s_hooks[kind][i].user == user) s_hooks[kind][i] = (hook_t){0};
    }
    xSemaphoreGiveRecursive(s_lock);
}

esp_err_t mu_add_press_hook(mu_press_hook_t fn, void *user) { return hook_add(HOOK_PRESS, (void (*)(void))fn, user); }
void mu_remove_press_hook(mu_press_hook_t fn, void *user) { hook_remove(HOOK_PRESS, (void (*)(void))fn, user); }
esp_err_t mu_add_frame_hook(mu_frame_hook_t fn, void *user) { return hook_add(HOOK_FRAME, (void (*)(void))fn, user); }
void mu_remove_frame_hook(mu_frame_hook_t fn, void *user) { hook_remove(HOOK_FRAME, (void (*)(void))fn, user); }
esp_err_t mu_add_input_hook(mu_input_hook_t fn, void *user) { return hook_add(HOOK_INPUT, (void (*)(void))fn, user); }
void mu_remove_input_hook(mu_input_hook_t fn, void *user) { hook_remove(HOOK_INPUT, (void (*)(void))fn, user); }

/* ---------- rendering ---------- */

static const mu_obj_t *s_cover;  // topmost opaque object covering the whole clip
static bool s_drawing;

static MU_HOT void find_cover(const mu_obj_t *o, const mu_area_t *vis, const mu_area_t *clip, int ox, int oy)
{
    for (const mu_obj_t *c = o->child; c; c = c->next) {
        if (c->flags & MU_HIDDEN) continue;
        mu_area_t a = mu_rect(ox + c->x, oy + c->y, c->w, c->h), cv;
        if (!mu_intersect(&cv, &a, vis) || !mu_intersect(&(mu_area_t){0}, &cv, clip)) continue;
        if ((c->flags & MU_OPAQUE) && mu_contains(&cv, clip)) s_cover = c;
        if (c->child) find_cover(c, (c->flags & MU_NO_CLIP) ? vis : &cv, clip, a.x1, a.y1 - c->scroll_y);
    }
}

static MU_HOT void draw_tree(const mu_obj_t *o, const mu_dc_t *dc, const mu_area_t *vis, int ox, int oy)
{
    for (const mu_obj_t *c = o->child; c; c = c->next) {
        if (c->flags & MU_HIDDEN) continue;
        mu_area_t a = mu_rect(ox + c->x, oy + c->y, c->w, c->h);
        if (c == s_cover) s_drawing = true;
        if (s_drawing && c->draw) {
            mu_area_t e = {(int16_t)(a.x1 - c->ext_draw), (int16_t)(a.y1 - c->ext_draw), (int16_t)(a.x2 + c->ext_draw),
                           (int16_t)(a.y2 + c->ext_draw)};
            mu_dc_t d = *dc;
            if (mu_intersect(&d.clip, &dc->clip, vis) && mu_intersect(&d.clip, &d.clip, &e)) c->draw((mu_obj_t *)c, &d, &a);
        }
        if (!c->child) continue;
        mu_area_t cv;
        const mu_area_t *v = vis;
        if (!(c->flags & MU_NO_CLIP)) {
            if (!mu_intersect(&cv, &a, vis)) continue;
            v = &cv;
        }
        if (!mu_intersect(&(mu_area_t){0}, v, &dc->clip)) continue;
        draw_tree(c, dc, v, a.x1, a.y1 - c->scroll_y);
    }
}

static MU_HOT void render(const mu_dc_t *dc)
{
    mu_area_t scr = {0, 0, (int16_t)(mu_hres() - 1), (int16_t)(mu_vres() - 1)};
    s_cover = NULL;
    find_cover(s_root, &scr, &dc->clip, 0, 0);
    s_drawing = s_cover == NULL;
    if (!s_cover) mu_fill(dc, &dc->clip, 0);  // nothing covers it: start from black
    draw_tree(s_root, dc, &scr, 0, 0);
}

// Draws the dirty areas, unless the panel has a drawn frame still to take:
// then they wait (and gather) for the next pass of the engine loop, which the
// panel's switch event wakes. The engine task never waits for the panel.
static void refresh(void)
{
    if (!mu_disp_ready(false) || !s_ndirty) return;
    mu_area_t areas[MU_MAX_DIRTY];
    int n = s_ndirty;
    memcpy(areas, s_dirty, n * sizeof(mu_area_t));
    s_ndirty = 0;
    mu_frame_stats_t st = {.start = esp_timer_get_time()};
    mu_disp_frame(areas, n, render, &st);
    CALL_HOOKS(HOOK_FRAME, mu_frame_hook_t, &st);
    // anything invalidated while drawing (labels laid out again) waits for the next frame
}

uint32_t mu_redraw_all_now(void)
{
    add_dirty(&(mu_area_t){0, 0, (int16_t)(mu_hres() - 1), (int16_t)(mu_vres() - 1)});
    int64_t t0 = esp_timer_get_time();
    mu_disp_ready(true);
    refresh();
    return (uint32_t)(esp_timer_get_time() - t0);
}

/* ---------- scrolling ---------- */

int32_t mu_scroll_max(const mu_obj_t *o)
{
    int32_t m = o->content_h - o->h;
    return m > 0 ? m : 0;
}

static void set_scroll(mu_obj_t *o, int32_t y)
{
    int32_t m = mu_scroll_max(o);
    if (y > m) y = m;
    if (y < 0) y = 0;
    if (y == o->scroll_y) return;
    o->scroll_y = y;
    mu_obj_invalidate(o);  // its children moved
    if (o->event) o->event(o, MU_EV_SCROLL);
}

void mu_scroll_to(mu_obj_t *o, int32_t y, bool anim)
{
    for (int i = 0; i < MAX_ANIMS; i++) {
        if (s_anims[i].obj == o) s_anims[i].obj = NULL;
    }
    int32_t m = mu_scroll_max(o);
    if (y > m) y = m;
    if (y < 0) y = 0;
    if (!anim || y == o->scroll_y) {
        set_scroll(o, y);
        return;
    }
    for (int i = 0; i < MAX_ANIMS; i++) {
        if (!s_anims[i].obj) {
            int32_t d = abs(y - o->scroll_y);
            s_anims[i] = (anim_t){o, o->scroll_y, y, mu_tick(), (uint32_t)(d < 300 ? 200 : d > 900 ? 400 : 200 + (d - 300) / 3)};
            return;
        }
    }
    set_scroll(o, y);
}

void mu_scroll_to_view(mu_obj_t *child, bool anim)
{
    mu_obj_t *p = child->parent;
    if (!p) return;
    int32_t top = child->y, bottom = child->y + child->h;
    int32_t y = p->scroll_y;
    if (top < y) y = top;
    else if (bottom > y + p->h) y = bottom - p->h;
    mu_scroll_to(p, y, anim);
}

bool mu_scrolling(void)
{
    return s_scrolling || s_throw != 0;
}

static void run_anims(void)
{
    uint32_t now = mu_tick();
    for (int i = 0; i < MAX_ANIMS; i++) {
        anim_t *a = &s_anims[i];
        if (!a->obj) continue;
        uint32_t t = now - a->t0;
        if (t >= a->dur) {
            mu_obj_t *o = a->obj;
            a->obj = NULL;
            set_scroll(o, a->to);
            continue;
        }
        float x = 1.0f - (float)t / a->dur;  // ease out (cubic)
        float p = 1.0f - x * x * x;
        set_scroll(a->obj, a->from + (int32_t)((a->to - a->from) * p));
    }
}

/* ---------- input ---------- */

static volatile int s_vx, s_vy;
static volatile bool s_vpressed;
static bool s_was, s_vwas, s_twas;
static int s_press_x, s_press_y, s_last_y;
static uint32_t s_press_t, s_repeat_t;

void mu_virtual_touch(int x, int y, bool pressed)
{
    s_vx = x;
    s_vy = y;
    s_vpressed = pressed;
}

void mu_input_point(int *x, int *y)
{
    *x = s_px;
    *y = s_py;
}

static mu_obj_t *hit(mu_obj_t *o, int px, int py, const mu_area_t *vis, int ox, int oy, uint16_t want)
{
    mu_obj_t *found = NULL;
    for (mu_obj_t *c = o->child; c; c = c->next) {
        if (c->flags & MU_HIDDEN) continue;
        mu_area_t a = mu_rect(ox + c->x, oy + c->y, c->w, c->h), cv;
        mu_obj_t *r = NULL;
        const mu_area_t *v = &cv;
        if (c->flags & MU_NO_CLIP) v = vis;
        else if (!mu_intersect(&cv, &a, vis)) v = NULL;
        if (v && c->child && mu_has_point(v, px, py)) {
            r = hit(c, px, py, v, a.x1, a.y1 - c->scroll_y, want);
        }
        if (!r && (c->flags & want)) {
            mu_area_t e = {(int16_t)(a.x1 - c->ext), (int16_t)(a.y1 - c->ext), (int16_t)(a.x2 + c->ext),
                           (int16_t)(a.y2 + c->ext)};
            if (mu_has_point(&e, px, py) && (c->ext || (v && mu_has_point(v, px, py)))) r = c;
        }
        if (r) found = r;
    }
    return found;
}

static mu_obj_t *hit_at(int x, int y, uint16_t want)
{
    mu_area_t scr = {0, 0, (int16_t)(mu_hres() - 1), (int16_t)(mu_vres() - 1)};
    return hit(s_root, x, y, &scr, 0, 0, want);
}

static void send(mu_obj_t *o, mu_ev_t ev)
{
    if (o && o->event) o->event(o, ev);
}

static void set_pressed(mu_obj_t *o, bool on)
{
    if (!o) return;
    if (o->flags & MU_PRESS_REDRAW) mu_obj_set_state(o, MU_ST_PRESSED, on);
    else if (on) o->state |= MU_ST_PRESSED;
    else o->state &= ~MU_ST_PRESSED;
}

static mu_edge_cb_t s_edge_cb;
static void *s_edge_user;
static int s_edge_px;
static bool s_edge_maybe, s_edge_on;  // the press started at the top edge; it is an edge drag

void mu_set_top_edge(int px, mu_edge_cb_t cb, void *user)
{
    s_edge_px = px;
    s_edge_cb = cb;
    s_edge_user = user;
}

static void read_input(void)
{
    int tx = 0, ty = 0;
    bool tp = mu_disp_touch(&tx, &ty);
    if (tp != s_twas) {
        s_twas = tp;
        CALL_HOOKS(HOOK_INPUT, mu_input_hook_t, tp, tx, ty, 1);
    }
    bool vp = s_vpressed;
    if (vp != s_vwas) {
        s_vwas = vp;
        CALL_HOOKS(HOOK_INPUT, mu_input_hook_t, vp, s_vx, s_vy, 0);
    }
    bool pressed = tp || vp;
    if (vp) {
        s_px = s_vx;
        s_py = s_vy;
    } else if (tp) {
        s_px = tx;
        s_py = ty;
    }
    uint32_t now = mu_tick();

    if (pressed && !s_was) {
        s_act = hit_at(s_px, s_py, MU_CLICKABLE);
        mu_obj_t *sc = hit_at(s_px, s_py, MU_SCROLLABLE);
        s_scroll_obj = sc && mu_scroll_max(sc) > 0 ? sc : NULL;
        if (s_scroll_obj) {
            for (int i = 0; i < MAX_ANIMS; i++) {
                if (s_anims[i].obj == s_scroll_obj) s_anims[i].obj = NULL;
            }
        }
        s_throw = 0;
        s_scrolling = false;
        s_press_x = s_px;
        s_press_y = s_last_y = s_py;
        s_press_t = s_repeat_t = now;
        s_edge_maybe = s_edge_cb && s_py < s_edge_px;
        s_edge_on = false;
        CALL_HOOKS(HOOK_PRESS, mu_press_hook_t, s_act);
        set_pressed(s_act, true);
        send(s_act, MU_EV_PRESSED);
    } else if (pressed && s_was && (s_edge_on || (s_edge_maybe && s_py - s_press_y > SCROLL_SLOP))) {
        if (!s_edge_on) {  // the drag from the top edge takes the touch
            s_edge_on = true;
            s_scroll_obj = NULL;
            s_scrolling = false;
            if (s_act) {
                mu_obj_t *a = s_act;
                set_pressed(a, false);
                s_act = NULL;
                send(a, MU_EV_PRESS_LOST);
            }
            s_edge_cb(MU_EDGE_START, s_py, s_edge_user);
        }
        s_edge_cb(MU_EDGE_MOVE, s_py, s_edge_user);
        s_last_y = s_py;
    } else if (pressed && s_was) {
        if (!s_scrolling && s_scroll_obj && abs(s_py - s_press_y) > SCROLL_SLOP) {
            s_scrolling = true;
            s_last_y = s_py;
            if (s_act) {
                mu_obj_t *a = s_act;
                set_pressed(a, false);
                s_act = NULL;
                send(a, MU_EV_PRESS_LOST);
            }
        }
        if (s_scrolling && s_scroll_obj) {
            int dy = s_py - s_last_y;
            s_throw = s_throw * 0.5f + (float)-dy * 0.5f;  // smoothed finger speed
            set_scroll(s_scroll_obj, s_scroll_obj->scroll_y - dy);
        } else if (s_act) {
            send(s_act, MU_EV_PRESSING);
            if (s_act && now - s_press_t >= REPEAT_FIRST_MS && now - s_repeat_t >= REPEAT_MS) {
                s_repeat_t = now;
                send(s_act, MU_EV_REPEAT);
            }
        }
        s_last_y = s_py;
    } else if (!pressed && s_was) {
        if (s_edge_on) {
            s_edge_on = false;
            if (s_edge_cb) s_edge_cb(MU_EDGE_END, s_py, s_edge_user);
        }
        if (!s_scrolling) s_throw = 0;
        s_scrolling = false;
        if (s_act) {
            mu_obj_t *a = s_act;
            s_act = NULL;
            set_pressed(a, false);
            send(a, MU_EV_RELEASED);
            mu_area_t r;
            mu_obj_coords(a, &r);
            r.x1 -= a->ext;
            r.y1 -= a->ext;
            r.x2 += a->ext;
            r.y2 += a->ext;
            if (mu_has_point(&r, s_px, s_py)) send(a, MU_EV_CLICKED);
        }
    }
    s_was = pressed;

    // throw after the finger left: slows down by 10 % per period
    if (!pressed && s_throw != 0 && s_scroll_obj) {
        int32_t before = s_scroll_obj->scroll_y;
        set_scroll(s_scroll_obj, before + (int32_t)s_throw);
        s_throw *= 0.9f;
        if ((s_throw > -1.0f && s_throw < 1.0f) || s_scroll_obj->scroll_y == before) s_throw = 0;
    } else if (!pressed) {
        s_throw = 0;
    }
}

/* ---------- timers ---------- */

struct mu_timer {
    mu_timer_t *next;
    mu_timer_cb_t cb;
    uint32_t period, due;
    void *user;
    bool dead;
};
static mu_timer_t *s_timers;

uint32_t mu_tick(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

mu_timer_t *mu_timer_create(mu_timer_cb_t cb, uint32_t period_ms, void *user)
{
    mu_timer_t *t = mu_calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->cb = cb;
    t->period = period_ms;
    t->due = mu_tick() + period_ms;
    t->user = user;
    t->next = s_timers;
    s_timers = t;
    return t;
}

void mu_timer_delete(mu_timer_t *t)
{
    if (t) t->dead = true;
}

void *mu_timer_user(const mu_timer_t *t)
{
    return t->user;
}

static void run_timers(void)
{
    uint32_t now = mu_tick();
    for (mu_timer_t *t = s_timers; t; t = t->next) {
        if (t->dead || (int32_t)(now - t->due) < 0) continue;
        t->due = now + t->period;
        t->cb(t);
    }
    for (mu_timer_t **pp = &s_timers; *pp;) {
        if ((*pp)->dead) {
            mu_timer_t *d = *pp;
            *pp = d->next;
            heap_caps_free(d);
        } else {
            pp = &(*pp)->next;
        }
    }
}

/* ---------- task ---------- */

typedef struct {
    void (*fn)(void *);
    void *arg;
} async_t;

bool mu_lock(int timeout_ms)
{
    return xSemaphoreTakeRecursive(s_lock, timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void mu_unlock(void)
{
    xSemaphoreGiveRecursive(s_lock);
}

void mu_async(void (*fn)(void *), void *arg)
{
    async_t a = {fn, arg};
    xQueueSend(s_async, &a, portMAX_DELAY);
    if (s_task) xTaskNotifyGive(s_task);
}

static void task(void *arg)
{
    (void)arg;
    uint32_t next = mu_tick();
    for (;;) {
        mu_lock(-1);
        async_t a;
        while (xQueueReceive(s_async, &a, 0) == pdTRUE) a.fn(a.arg);
        uint32_t now = mu_tick();
        if ((int32_t)(now - next) >= 0) {
            next = now + PERIOD_MS;
            read_input();
            run_anims();
        }
        run_timers();
        while (s_ndel) mu_obj_delete(s_del_q[--s_ndel]);
        refresh();
        mu_unlock();
        int32_t wait = (int32_t)(next - mu_tick());
        if (wait > 0) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait));
    }
}

esp_err_t mu_init(const mu_config_t *cfg)
{
    esp_err_t err = mu_disp_init(cfg);
    if (err != ESP_OK) return err;
    s_lock = xSemaphoreCreateRecursiveMutex();
    s_async = xQueueCreate(8, sizeof(async_t));
    if (!s_lock || !s_async) return ESP_ERR_NO_MEM;
    s_root = mu_obj_create(NULL, 0, 0, cfg->width, cfg->height);
    if (!s_root) return ESP_ERR_NO_MEM;
    add_dirty(&(mu_area_t){0, 0, (int16_t)(cfg->width - 1), (int16_t)(cfg->height - 1)});
    // The engine task owns the display. Only core 1 of the S31 has the PIE
    // unit: elsewhere the fills and masks do without it (the P4 has it on
    // both cores; mu_draw.c leaves it out on chips without it).
    // It uses under 2 KB of stack (debug console "perf": mu_stack_free).
#if CONFIG_IDF_TARGET_ESP32S31
    if (cfg->task_core != 1) g_mu_pie = false;
#endif
    int core = cfg->task_core < 0 || cfg->task_core >= portNUM_PROCESSORS ? tskNO_AFFINITY : cfg->task_core;
    int prio = cfg->task_prio > 0 ? cfg->task_prio : 5;
    int stack = cfg->task_stack > 0 ? cfg->task_stack : 8 * 1024;
    if (xTaskCreatePinnedToCore(task, "mu", stack, NULL, prio, &s_task, core) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}
