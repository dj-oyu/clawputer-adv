#pragma once

// mu: a small retained-mode UI engine for ESP32-S31 RGB panels (and panels
// that keep the picture in their own memory: SPI / QSPI, MU_PANEL_GRAM).
//
// Objects form a tree; each has a rectangle relative to its parent, an optional
// draw callback and an optional event callback. Children are drawn after (above)
// their parent and are clipped to it. Changing something marks its rectangle
// dirty; the engine task redraws the dirty rectangles into a strip of internal
// RAM and DMA-copies the strips into one of three PSRAM frame buffers, then
// shows that buffer at the next frame (no tearing). A panel with its own
// memory (MU_PANEL_GRAM) gets the strips straight from internal RAM instead.
//
// The drawing code (mu_draw.c, mu_pie.S, the text drawing in mu_text.c and the
// render walk in mu_core.c) lives in internal RAM: code run from PSRAM misses
// the 16 KB instruction cache, which cost LVGL about a quarter of its time.
//
// Threads: everything runs on the engine task. Other tasks take mu_lock()
// first, or hand work over with mu_async().
//
// mu_debug.h has what a debug console or a benchmark needs on top of this.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MU_HOT IRAM_ATTR  // code that runs per pixel / per glyph / per object drawn

/* ---------- geometry and colour ---------- */

typedef struct {
    int16_t x1, y1, x2, y2;  // inclusive
} mu_area_t;

typedef uint16_t mu_color_t;  // RGB565
#define MU_RGB(hex) ((mu_color_t)((((hex) >> 8) & 0xF800) | (((hex) >> 5) & 0x07E0) | (((hex) >> 3) & 0x001F)))

static inline int mu_w(const mu_area_t *a) { return a->x2 - a->x1 + 1; }
static inline int mu_h(const mu_area_t *a) { return a->y2 - a->y1 + 1; }
static inline bool mu_intersect(mu_area_t *out, const mu_area_t *a, const mu_area_t *b)
{
    out->x1 = a->x1 > b->x1 ? a->x1 : b->x1;
    out->y1 = a->y1 > b->y1 ? a->y1 : b->y1;
    out->x2 = a->x2 < b->x2 ? a->x2 : b->x2;
    out->y2 = a->y2 < b->y2 ? a->y2 : b->y2;
    return out->x1 <= out->x2 && out->y1 <= out->y2;
}
static inline bool mu_contains(const mu_area_t *outer, const mu_area_t *in)
{
    return in->x1 >= outer->x1 && in->y1 >= outer->y1 && in->x2 <= outer->x2 && in->y2 <= outer->y2;
}
static inline bool mu_has_point(const mu_area_t *a, int x, int y)
{
    return x >= a->x1 && x <= a->x2 && y >= a->y1 && y <= a->y2;
}
static inline mu_area_t mu_rect(int x, int y, int w, int h)
{
    mu_area_t a = {(int16_t)x, (int16_t)y, (int16_t)(x + w - 1), (int16_t)(y + h - 1)};
    return a;
}

/* ---------- drawing (mu_draw.c) ---------- */

// Where a draw callback draws: a strip of the screen in internal RAM.
typedef struct {
    uint16_t *buf;    // pixel (buf_area.x1, buf_area.y1); stride = width of buf_area
    mu_area_t buf_area;
    mu_area_t clip;   // draw only here (inside buf_area)
} mu_dc_t;

enum { MU_SIDE_TOP = 1, MU_SIDE_BOTTOM = 2, MU_SIDE_LEFT = 4, MU_SIDE_RIGHT = 8, MU_SIDE_ALL = 15 };

void mu_fill(const mu_dc_t *dc, const mu_area_t *a, mu_color_t c);
void mu_fill_opa(const mu_dc_t *dc, const mu_area_t *a, mu_color_t c, uint8_t opa);
void mu_fill_vgrad(const mu_dc_t *dc, const mu_area_t *a, uint32_t top_hex, uint32_t bottom_hex);
void mu_fill_hgrad(const mu_dc_t *dc, const mu_area_t *a, uint32_t left_hex, uint32_t right_hex);
void mu_border(const mu_dc_t *dc, const mu_area_t *a, int width, mu_color_t c, int sides);
void mu_hline(const mu_dc_t *dc, int x1, int x2, int y, mu_color_t c);
void mu_vline(const mu_dc_t *dc, int x, int y1, int y2, mu_color_t c);
// Rounded rectangle (anti-aliased corners), solid or with a vertical gradient.
void mu_rrect(const mu_dc_t *dc, const mu_area_t *a, int radius, uint32_t top_hex, uint32_t bottom_hex);
// Ring of a rounded rectangle: width pixels inside a.
void mu_rrect_border(const mu_dc_t *dc, const mu_area_t *a, int radius, int width, mu_color_t c);
// 8-bit alpha mask (w x h, row stride) at x, y in colour c.
void mu_mask(const mu_dc_t *dc, int x, int y, int w, int h, int stride, const uint8_t *mask, mu_color_t c);
// Filled triangle (no anti-aliasing: small pixel-art arrows).
void mu_triangle(const mu_dc_t *dc, int x0, int y0, int x1, int y1, int x2, int y2, mu_color_t c);

/* ---------- fonts and text (mu_text.c) ---------- */

#define MU_MAX_FONTS 16

typedef uint8_t mu_font_t;  // from mu_font_add

typedef struct mu_glyph mu_glyph_t;

// Adds a font: TrueType data (kept, not copied: it must stay) drawn px pixels
// high. Fonts made from the same data share it. Call on the engine task.
// Labels cut short with MU_DOTS end in U+2026 …: a font used that way needs
// it. A code point the font lacks draws as the font's "missing" box.
esp_err_t mu_font_add(const uint8_t *ttf, size_t size, int px, mu_font_t *out);

// An 8-bit alpha bitmap drawn instead of the font's glyph for cp (icons in
// the private use area, say). Of the icons for one cp, the one whose size is
// closest to the font's px is used.
typedef struct {
    uint32_t cp;           // codepoint
    uint8_t size;          // font size it goes with
    uint8_t adv, w, h;
    int8_t ox;             // bitmap left from the pen
    int8_t top;            // bitmap top above the baseline
    const uint8_t *a8;
} mu_icon_t;
// icons: ended by an entry with cp 0; kept, not copied. NULL for none.
void mu_font_set_icons(const mu_icon_t *icons);

int mu_font_line_h(mu_font_t f);
int mu_font_base(mu_font_t f);  // baseline below the line top
bool mu_font_has(mu_font_t f, uint32_t cp);  // the font (or an icon) has cp
int mu_text_width(mu_font_t f, const char *s);
// One line of text with its line top at y (no wrapping; for buttons and keys).
void mu_draw_text(const mu_dc_t *dc, int x, int y, mu_font_t f, mu_color_t c, const char *s);
// The same, up to end (NULL: the whole string).
void mu_draw_text_n(const mu_dc_t *dc, int x, int y, mu_font_t f, mu_color_t c, const char *s, const char *end);
// Wraps s as a label does (at max_w px, at a newline, with the kinsoku rules):
// the first line is [s, *end) and the next starts at the returned pointer.
const char *mu_text_line(mu_font_t f, const char *s, int max_w, const char **end);
// The coverage (0-255) of one line, line top at y, into an 8-bit picture
// (stride x rows), keeping the larger value. Returns the pen x after it.
int mu_text_alpha(mu_font_t f, const char *s, uint8_t *out, int stride, int rows, int x, int y);

/* ---------- objects (mu_core.c) ---------- */

typedef struct mu_obj mu_obj_t;

typedef enum {
    MU_EV_PRESSED,      // finger down on it
    MU_EV_PRESSING,     // finger still down (every input read)
    MU_EV_RELEASED,     // finger up after PRESSED (also after PRESS_LOST? no)
    MU_EV_CLICKED,      // released on it without scrolling
    MU_EV_PRESS_LOST,   // the press turned into a scroll
    MU_EV_REPEAT,       // held: after 400 ms, then every 100 ms
    MU_EV_SCROLL,       // its scroll position changed
    MU_EV_DELETE,
} mu_ev_t;

typedef void (*mu_draw_cb_t)(mu_obj_t *o, const mu_dc_t *dc, const mu_area_t *a);
typedef void (*mu_event_cb_t)(mu_obj_t *o, mu_ev_t ev);

enum {
    MU_HIDDEN = 1 << 0,
    MU_CLICKABLE = 1 << 1,
    MU_SCROLLABLE = 1 << 2,   // vertical; children move by -scroll_y
    MU_OPAQUE = 1 << 3,       // draws every pixel of its rectangle: what is below is skipped
    MU_PRESS_REDRAW = 1 << 4, // redraw when pressed / released
    MU_NO_CLIP = 1 << 5,      // children may draw outside it (within its parent)
    MU_TOUCH_ONLY = 1 << 6,   // draws nothing (only catches touches): invalidating it means its children
    MU_WINDOW = 1 << 7,       // a window (mu_obj_set_window)
    MU_HAS_WINDOW = 1 << 8,   // set by mu: a window is somewhere below it
};

enum { MU_ST_PRESSED = 1, MU_ST_DISABLED = 2, MU_ST_CHECKED = 4 };

struct mu_obj {
    mu_obj_t *parent, *child, *next;  // children in drawing order
    int16_t x, y, w, h;               // relative to the parent's top left (minus its scroll)
    uint16_t flags;
    uint8_t state;
    uint8_t ext;          // extra touch margin around it
    int8_t ext_draw;      // it draws this far outside its rectangle (shadow)
    int32_t scroll_y, content_h;
    mu_draw_cb_t draw;
    mu_event_cb_t event;
    void *user;           // for the event callback
    void *data;           // widget data, freed with the object (heap_caps_free)
};

mu_obj_t *mu_obj_create(mu_obj_t *parent, int x, int y, int w, int h);
void mu_obj_delete(mu_obj_t *o);           // also its children; not from its own event (use mu_obj_delete_async)
void mu_obj_delete_async(mu_obj_t *o);
void mu_obj_clean(mu_obj_t *o);            // delete the children
void mu_obj_set_pos(mu_obj_t *o, int x, int y);
void mu_obj_set_size(mu_obj_t *o, int w, int h);
void mu_obj_set_hidden(mu_obj_t *o, bool hidden);
void mu_obj_set_state(mu_obj_t *o, uint8_t st, bool on);
void mu_obj_invalidate(mu_obj_t *o);
void mu_obj_invalidate_area(const mu_area_t *a);  // screen coordinates
void mu_obj_coords(const mu_obj_t *o, mu_area_t *a);  // screen coordinates
void mu_obj_to_front(mu_obj_t *o);
mu_obj_t *mu_obj_child(const mu_obj_t *o, int i);
int mu_obj_child_count(const mu_obj_t *o);
bool mu_obj_visible(const mu_obj_t *o);    // it and all its parents shown
static inline void *mu_obj_data(const mu_obj_t *o) { return o->data; }

// Windows. A window paints every pixel of its rectangle (it gets MU_OPAQUE).
// mu keeps the shown windows in an array in drawing order; when something in
// a window changes, the part of it that the windows drawn after it (in front)
// cover is not redrawn: wholly covered, nothing is; covered across a whole
// side, that side is cut off. Moving, hiding, raising or deleting a window
// redraws what it uncovers as before. A window must not sit in a scrolling
// object, nor move with a parent that is not a window or a screen.
#define MU_MAX_WINDOWS 16  // past this the backmost ones are left out (drawn as before)
void mu_obj_set_window(mu_obj_t *o, bool on);

// Scrolling (MU_SCROLLABLE). content_h is the height of what scrolls.
void mu_scroll_to(mu_obj_t *o, int32_t y, bool anim);
int32_t mu_scroll_max(const mu_obj_t *o);
void mu_scroll_to_view(mu_obj_t *child, bool anim);  // into its scrollable parent
bool mu_scrolling(void);   // a finger or a throw is moving something

// Screens: children of the root, one shown at a time.
mu_obj_t *mu_screen_create(void);
void mu_screen_load(mu_obj_t *scr);
mu_obj_t *mu_screen_active(void);

// A drag down from the top edge of the screen, for a pull-down panel: a press
// within px of the top that moves down takes the touch from what it started on
// (which gets MU_EV_PRESS_LOST) and goes to cb instead: START, then MOVE at
// every input read, then END, each with the finger's y. A press that does not
// move down stays a press. cb NULL: none.
typedef enum { MU_EDGE_START, MU_EDGE_MOVE, MU_EDGE_END } mu_edge_ev_t;
typedef void (*mu_edge_cb_t)(mu_edge_ev_t ev, int y, void *user);
void mu_set_top_edge(int px, mu_edge_cb_t cb, void *user);

// Where the finger (or the debug console's pointer) is.
void mu_input_point(int *x, int *y);

// Hooks: functions mu calls on the engine task. Each kind takes up to
// MU_MAX_HOOKS (fn, user) pairs; adding one twice keeps one. Callable from any
// task once mu_init has run.
#define MU_MAX_HOOKS 4

// On every press, with the clickable object pressed (or NULL), before the
// object gets MU_EV_PRESSED.
typedef void (*mu_press_hook_t)(mu_obj_t *o, void *user);
esp_err_t mu_add_press_hook(mu_press_hook_t fn, void *user);  // ESP_ERR_NO_MEM: all taken
void mu_remove_press_hook(mu_press_hook_t fn, void *user);

/* ---------- labels (mu_text.c) ---------- */

typedef enum { MU_WRAP, MU_DOTS, MU_CLIP } mu_long_t;
typedef enum { MU_ALIGN_LEFT, MU_ALIGN_CENTER, MU_ALIGN_RIGHT } mu_align_t;

// A text object. Its width is fixed (w); with h = 0 its height follows the text.
mu_obj_t *mu_label_create(mu_obj_t *parent, int x, int y, int w, mu_font_t f, uint32_t color_hex);
void mu_label_set_text(mu_obj_t *l, const char *text);
void mu_label_set_fmt(mu_obj_t *l, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void mu_label_set_color(mu_obj_t *l, uint32_t color_hex);
void mu_label_set_long(mu_obj_t *l, mu_long_t mode, int max_lines);  // MU_DOTS: "…" at the end of max_lines
void mu_label_set_line_space(mu_obj_t *l, int px);
void mu_label_set_align(mu_obj_t *l, mu_align_t a);
void mu_label_set_bg(mu_obj_t *l, uint32_t color_hex, int pad_x, int pad_y, int radius);  // filled background
void mu_label_set_fixed_h(mu_obj_t *l, int h);  // height fixed (MU_DOTS: as many lines as fit)
void mu_label_free(mu_obj_t *l);                // (mu_core.c, on delete)
const char *mu_label_text(const mu_obj_t *l);
int mu_label_text_w(const mu_obj_t *l);   // widest line
void mu_label_fit(mu_obj_t *l);           // width to the text (single line labels)

/* ---------- timers, locking ---------- */

typedef struct mu_timer mu_timer_t;
typedef void (*mu_timer_cb_t)(mu_timer_t *t);
mu_timer_t *mu_timer_create(mu_timer_cb_t cb, uint32_t period_ms, void *user);
void mu_timer_delete(mu_timer_t *t);
void *mu_timer_user(const mu_timer_t *t);
uint32_t mu_tick(void);  // ms since boot

bool mu_lock(int timeout_ms);
void mu_unlock(void);
void mu_async(void (*fn)(void *), void *arg);  // run on the engine task

/* ---------- display and input (mu_disp.c, mu_core.c) ---------- */

typedef enum {
    MU_PANEL_RGB,  // esp_lcd_new_rgb_panel (S31, P4, S3)
    MU_PANEL_DPI,  // esp_lcd_new_panel_dpi: MIPI DSI (P4)
    MU_PANEL_GRAM, // the panel keeps the picture (SPI, QSPI, i80): each strip
                   // goes to it by esp_lcd_panel_draw_bitmap, no frame buffers
} mu_panel_kind_t;

// A MIPI DCS panel (MU_PANEL_GRAM with io): mu sets the window once per area
// (CASET, RASET) and sends its strips as one memory write (RAMWR, then
// RAMWRC), so the bus does not wait between strips as it does around
// draw_bitmap's window commands.
typedef enum {
    MU_DCS_NONE,  // each strip by esp_lcd_panel_draw_bitmap
    MU_DCS_SPI,   // the command byte as the panel IO's command
    MU_DCS_QSPI,  // commands with opcode 0x02, pixels with 0x32 (CO5300, SH8601)
} mu_dcs_t;

typedef struct {
    esp_lcd_panel_handle_t panel;
    mu_panel_kind_t panel_kind;
    esp_lcd_touch_handle_t touch;  // may be NULL
    int width, height;
    // The panel must have 3 frame buffers (num_fbs) in PSRAM, RGB565. Start
    // from MU_CONFIG_DEFAULT(); 0 in the strip, priority or stack means the
    // default.
    int strip_rows;    // rows per strip; two strips in internal RAM (20)
    int task_core;     // core of the engine task (1; -1: any). On the S31 only
                       // core 1 has PIE (the SIMD unit mu uses for wide fills)
    int task_prio;     // its priority (5)
    int task_stack;    // its stack in bytes (8 KB; mu uses under 2 KB)
    // MU_PANEL_GRAM only. A strip (width x strip_rows x 2 bytes) must fit in
    // one transfer of the panel's bus (max_transfer_sz).
    esp_lcd_panel_io_handle_t io;  // tells when a strip has gone (its
                       // on_color_trans_done is mu's); NULL: draw_bitmap
                       // has sent it when it returns
    bool swap_bytes;   // send each pixel high byte first (SPI panels)
    int align;         // areas start and end on multiples of this (CO5300: 2)
    mu_dcs_t dcs;      // with io: mu sends the panel's MIPI DCS commands itself
} mu_config_t;

#define MU_CONFIG_DEFAULT() {.strip_rows = 20, .task_core = 1, .task_prio = 5, .task_stack = 8 * 1024}

esp_err_t mu_init(const mu_config_t *cfg);  // creates the engine task
int mu_hres(void);
int mu_vres(void);

// Second pointer for the debug console's tap / drag / hold.
void mu_virtual_touch(int x, int y, bool pressed);

// Per-frame timing (a frame hook gets it after each frame)
typedef struct {
    int64_t start;              // us
    uint32_t total_us, copy_us, render_us, wait_us;
    uint32_t px, areas;
} mu_frame_stats_t;
typedef void (*mu_frame_hook_t)(const mu_frame_stats_t *f, void *user);
esp_err_t mu_add_frame_hook(mu_frame_hook_t fn, void *user);
void mu_remove_frame_hook(mu_frame_hook_t fn, void *user);

// Finger (source 1) or debug pointer (source 0) going down or up.
typedef void (*mu_input_hook_t)(bool pressed, int x, int y, int source, void *user);
esp_err_t mu_add_input_hook(mu_input_hook_t fn, void *user);
void mu_remove_input_hook(mu_input_hook_t fn, void *user);

#ifdef __cplusplus
}
#endif
