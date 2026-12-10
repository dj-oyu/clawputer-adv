// Frame buffers and strips (see mu.h).
//
// The panel (RGB, or MIPI DSI on the P4) has three frame buffers in PSRAM. A
// frame is drawn into the one that is neither shown nor about to be shown
// ("back"):
//  1. back misses what the two previous frames changed: those areas are drawn
//     again, with the dirty areas;
//  2. each area is drawn in strips into internal RAM (two strips: one is
//     drawn while the other is copied into back);
//  3. back is handed to the panel, which switches to it at the next frame.
// PSRAM is only ever written here, never read: the panel reads it all the
// time, and when it cannot get its pixels in time (an LCD underrun) the S31
// panel's picture stays shifted, wrapped around like tiles, from then on.
//
// How the strips get to back, the first that works:
//  - DMA2D driven directly (mu_dma.c), leaving the CPU cache alone (read why
//    there): S31, P4;
//  - DMA2D through the IDF driver: S31, P4, if mu_dma cannot have channels;
//  - the CPU (memcpy, then the cache written back): chips without DMA2D (S3).

#include <stdio.h>
#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mu_priv.h"
#include "soc/soc_caps.h"
#if SOC_DMA2D_SUPPORTED
#include "esp_async_color_convert.h"
#endif
#if SOC_LCD_RGB_SUPPORTED
#include "esp_lcd_panel_rgb.h"
#include "hal/lcd_ll.h"
#include "hal/lcd_periph.h"
#endif
#if SOC_MIPI_DSI_SUPPORTED
#include "esp_lcd_mipi_dsi.h"
#endif

// The S31 and the P4 count LCD underruns; the S3 has no such interrupt (and
// its RGB driver recovers from them by itself).
#if SOC_LCD_RGB_SUPPORTED && defined(LCD_LL_EVENT_UNDERRUN)
#define UNDERRUN_WATCH 1
#else
#define UNDERRUN_WATCH 0
#endif

static const char *TAG = "mu_disp";

#define NFB 3

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;
static int s_w, s_h;
static uint16_t *s_fb[NFB];
static int s_last, s_prev = -1;      // newest frame; the one shown before it
static volatile bool s_switching;    // the panel has not taken the last frame shown yet
static int64_t s_switch_t;           // when it was shown
static int s_pending = -1;           // a frame drawn while the panel had not taken the one before
static uint32_t s_missed_switch;     // no switch event within 100 ms
static uint16_t *s_strip[2];
static int s_strip_px;               // pixels per strip: width x strip_rows
#if SOC_DMA2D_SUPPORTED
static async_color_convert_handle_t s_dma;  // the IDF driver, if mu_dma has no channels
#endif
static TaskHandle_t s_task;
static volatile int s_busy[2];       // DMA jobs in flight: strip 0, strip 1
static volatile uint32_t s_underruns;  // LCD underruns seen
static volatile int64_t s_first_underrun_us;
static volatile uint32_t s_frames;    // frames handed to the panel
static volatile uint32_t s_underrun_frame; // s_frames at the first underrun

static int s_nch;                    // mu_dma channel pairs (0: not driven directly)
static int8_t s_strip_ch[2] = {-1, -1};  // the channel each strip's last copy went to
static int8_t s_ch_strip[2] = {-1, -1};  // the strip each channel's last copy came from

// areas each of the last two frames changed (what the back buffer misses)
typedef struct {
    mu_area_t a[MU_MAX_DIRTY];
    int n;
} hist_t;
static hist_t s_hist[2];

int mu_hres(void) { return s_w; }
int mu_vres(void) { return s_h; }
void *mu_front_buffer(void) { return s_fb[s_last]; }  // NULL with MU_PANEL_GRAM

// The panel has taken the frame shown last.
static IRAM_ATTR bool switched(void)
{
    BaseType_t woken = pdFALSE;
    s_switching = false;
    if (s_task) vTaskNotifyGiveFromISR(s_task, &woken);
    return woken == pdTRUE;
}

#if SOC_LCD_RGB_SUPPORTED
static IRAM_ATTR bool on_rgb_switched(esp_lcd_panel_handle_t panel, const esp_lcd_rgb_panel_event_data_t *e, void *ctx)
{
    (void)panel;
    (void)e;
    (void)ctx;
    return switched();
}
#endif

#if SOC_MIPI_DSI_SUPPORTED
static IRAM_ATTR bool on_dpi_switched(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *e, void *ctx)
{
    (void)panel;
    (void)e;
    (void)ctx;
    return switched();
}
#endif

#if UNDERRUN_WATCH
// Counts LCD underruns (debug console "lcd"). Shares the LCD interrupt with
// the panel driver's handler and, registered later, runs before it; it is
// only called when the underrun bit is set and leaves it for the driver.
static IRAM_ATTR void on_underrun(void *arg)
{
    (void)arg;
    s_underruns++;
    if (!s_first_underrun_us) {
        s_first_underrun_us = esp_timer_get_time();
        s_underrun_frame = s_frames;
    }
}

static void watch_underruns(void)
{
    if (!LCD_LL_EVENT_UNDERRUN) return;  // some P4 revisions
    static intr_handle_t intr;
    lcd_cam_dev_t *lcd = LCD_LL_GET_HW(0);
    esp_err_t err = esp_intr_alloc_intrstatus(soc_lcd_rgb_signals[0].irq_id, ESP_INTR_FLAG_SHARED | ESP_INTR_FLAG_LOWMED,
                                              (uint32_t)lcd_ll_get_interrupt_status_reg(lcd), LCD_LL_EVENT_UNDERRUN,
                                              on_underrun, NULL, &intr);
    if (err != ESP_OK) ESP_LOGW(TAG, "no underrun watch (%s)", esp_err_to_name(err));
}
#endif

static void wait_zero(volatile int *c)
{
    while (*c > 0) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
}

// The CPU copy: w x h from (sx, sy) of src (stride sw) to (dx, dy) of a frame
// buffer, then the lines written back from the cache for the panel to see.
static void cpu_copy(const uint16_t *src, int sw, int sx, int sy, uint16_t *dst, int dx, int dy, int w, int h)
{
    if (w == s_w && sw == s_w) {
        memcpy(dst + (size_t)dy * s_w, src + (size_t)sy * sw, (size_t)w * h * 2);
    } else {
        for (int y = 0; y < h; y++) {
            memcpy(dst + (size_t)(dy + y) * s_w + dx, src + (size_t)(sy + y) * sw + sx, (size_t)w * 2);
        }
    }
    esp_cache_msync(dst + (size_t)dy * s_w, (size_t)h * s_w * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

#if SOC_DMA2D_SUPPORTED
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static IRAM_ATTR bool on_dma_done(async_color_convert_handle_t h, async_color_convert_event_data_t *e, void *arg)
{
    (void)h;
    (void)e;
    volatile int *c = arg;
    BaseType_t woken = pdFALSE;
    portENTER_CRITICAL_ISR(&s_mux);
    (*c)--;
    portEXIT_CRITICAL_ISR(&s_mux);
    vTaskNotifyGiveFromISR(s_task, &woken);
    return woken == pdTRUE;
}

// Through the IDF driver: 2D copy w x h from (sx, sy) of src (stride sw) to
// (dx, dy) of a frame buffer.
static void copy2d(const uint16_t *src, int sw, int sh, int sx, int sy, uint16_t *dst, int dx, int dy, int w, int h,
                   volatile int *counter)
{
    async_color_convert_request_t r = {
        .src_buffer = src, .src_stride = sw, .src_height = sh, .src_x = sx, .src_y = sy,
        .dst_buffer = dst, .dst_stride = s_w, .dst_height = s_h, .dst_x = dx, .dst_y = dy,
        .copy_width = w, .copy_height = h,
        .src_color_format = ESP_COLOR_FOURCC_RGB16, .dst_color_format = ESP_COLOR_FOURCC_RGB16,
    };
    portENTER_CRITICAL(&s_mux);
    (*counter)++;
    portEXIT_CRITICAL(&s_mux);
    for (int tries = 0;; tries++) {
        esp_err_t err = esp_async_color_convert(s_dma, &r, on_dma_done, (void *)counter);
        if (err == ESP_OK) return;
        if (err == ESP_ERR_INVALID_STATE && tries < 100) {  // queue full
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5));
            continue;
        }
        ESP_LOGE(TAG, "DMA2D copy failed (%s): CPU copy", esp_err_to_name(err));
        portENTER_CRITICAL(&s_mux);
        (*counter)--;
        portEXIT_CRITICAL(&s_mux);
        cpu_copy(src, sw, sx, sy, dst, dx, dy, w, h);
        return;
    }
}
#endif

// Strip k is free to draw into once its last copy is done.
static void strip_wait(int k)
{
    if (s_nch) {
        int c = s_strip_ch[k];
        if (c >= 0 && s_ch_strip[c] == k) mu_dma_wait(c);
    } else {
        wait_zero(&s_busy[k]);
    }
}

static void strip_copy(int k, int w, int h, uint16_t *dst, int dx, int dy)
{
    if (s_nch) {
        int c = k % s_nch;
        mu_dma_wait(c);  // with one channel pair: the other strip's copy
        mu_dma_copy(c, s_strip[k], w, h, dst, s_w, s_h, dx, dy, w, h);
        s_strip_ch[k] = c;
        s_ch_strip[c] = k;
        return;
    }
#if SOC_DMA2D_SUPPORTED
    if (s_dma) {
        copy2d(s_strip[k], w, h, 0, 0, dst, dx, dy, w, h, &s_busy[k]);
        return;
    }
#endif
    cpu_copy(s_strip[k], w, 0, 0, dst, dx, dy, w, h);
}

/* ---------- panels that keep the picture (MU_PANEL_GRAM) ---------- */
// SPI / QSPI panels have their own memory: no frame buffers here, and a frame
// draws only the dirty areas. Each strip goes to the panel by
// esp_lcd_panel_draw_bitmap; one strip is drawn while the other is sent.

static bool s_gram;
static esp_lcd_panel_io_handle_t s_io;
static bool s_swap;
static int s_align = 1;
static mu_dcs_t s_dcs;
static volatile int s_inflight;  // strips handed to the panel and not sent yet
static int s_sent = -1;          // the strip handed over last

static IRAM_ATTR bool on_gram_sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    (void)io;
    (void)e;
    (void)ctx;
    __atomic_fetch_sub(&s_inflight, 1, __ATOMIC_RELAXED);
    BaseType_t woken = pdFALSE;
    if (s_task) vTaskNotifyGiveFromISR(s_task, &woken);
    if (woken) portYIELD_FROM_ISR();  // the SPI panel IO ignores the return value
    return false;
}

// Strip k is free once it has gone. Strips go in turn, so its last send is
// the newest one (then none may be left) or the one before (one may be).
static void gram_wait(int k)
{
    int left = s_sent == k ? 0 : 1;
    while (__atomic_load_n(&s_inflight, __ATOMIC_RELAXED) > left) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
}

#if SOC_CPU_HAS_PIE || CONFIG_IDF_TARGET_ESP32S3
// mu_pie.S: n blocks of 8 pixels, 16-byte aligned. The S3's cores both have
// the vector unit (its registers are saved per task, as the FPU's are).
void lvp_swap(uint32_t *p, const uint32_t *mask, int n);
#endif

int g_mu_swap = 1;

// High byte first for the panel. A full 480x480 screen took 2.5 ms here (a
// tenth of a face frame) before the vector and Zbb versions; on the boards the
// frame time was the same either way (2026-12-10), and so with the PPA.
static MU_HOT __attribute__((noinline)) void swap_bytes(uint16_t *p, int n)
{
    uint32_t *q = (uint32_t *)p;  // the strips are 64-byte aligned
    int i = 0;
#define SWAP2C(x) (((x) & 0x00FF00FFu) << 8 | ((x) >> 8 & 0x00FF00FFu))
    if (g_mu_swap) {
#if SOC_CPU_HAS_PIE || CONFIG_IDF_TARGET_ESP32S3
        static const uint32_t mask = 0x00FF00FFu;
#if SOC_CPU_HAS_PIE
        if (g_mu_pie && n >= 8)
#else
        if (n >= 8)
#endif
        {
            lvp_swap(q, &mask, n / 8);
            i = n / 8 * 4;
        }
#endif
#ifdef __riscv_zbb
#define SWAP2(x) (__builtin_bswap32(x) >> 16 | __builtin_bswap32(x) << 16)  // rev8 + rori
#else
#define SWAP2(x) SWAP2C(x)
#endif
        for (; i + 4 <= n / 2; i += 4) {  // four loads first: none waits on the one before
            uint32_t a = q[i], b = q[i + 1], c = q[i + 2], d = q[i + 3];
            q[i] = SWAP2(a), q[i + 1] = SWAP2(b), q[i + 2] = SWAP2(c), q[i + 3] = SWAP2(d);
        }
#undef SWAP2
    }
    for (; i < n / 2; i++) q[i] = SWAP2C(q[i]);
#undef SWAP2C
    if (n & 1) p[n - 1] = __builtin_bswap16(p[n - 1]);
}

static esp_err_t gram_init(const mu_config_t *cfg)
{
    s_gram = true;
    s_io = cfg->io;
    s_swap = cfg->swap_bytes;
    s_align = cfg->align > 1 ? cfg->align : 1;
    s_dcs = cfg->io ? cfg->dcs : MU_DCS_NONE;
    s_strip_px = s_w * (cfg->strip_rows > 0 ? cfg->strip_rows : 20);
    for (int i = 0; i < 2; i++) {
        s_strip[i] = heap_caps_aligned_alloc(64, (size_t)s_strip_px * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        if (!s_strip[i]) return ESP_ERR_NO_MEM;
    }
    if (s_io) {
        esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = on_gram_sent};
        esp_err_t err = esp_lcd_panel_io_register_event_callbacks(s_io, &cbs, NULL);
        if (err != ESP_OK) return err;
    }
    ESP_LOGI(TAG, "%dx%d, the panel keeps the picture, strips of %d px%s%s", s_w, s_h, s_strip_px,
             s_swap ? ", bytes swapped" : "", s_dcs ? ", one memory write per area" : "");
    return ESP_OK;
}

// Grows a to the panel's alignment (the screen size is a multiple of it).
static void align_area(mu_area_t *a)
{
    a->x1 -= a->x1 % s_align;
    a->y1 -= a->y1 % s_align;
    a->x2 += s_align - 1 - a->x2 % s_align;
    a->y2 += s_align - 1 - a->y2 % s_align;
    if (a->x2 >= s_w) a->x2 = s_w - 1;
    if (a->y2 >= s_h) a->y2 = s_h - 1;
}

static int dcs_cmd(int c, bool pixels)
{
    return s_dcs == MU_DCS_QSPI ? (pixels ? 0x32 : 0x02) << 24 | c << 8 : c;
}

// The strip at row y of area a (w x h pixels) to the panel.
static esp_err_t gram_put(const mu_area_t *a, int y, int w, int h, const uint16_t *px)
{
    if (!s_dcs) return esp_lcd_panel_draw_bitmap(s_panel, a->x1, y, a->x1 + w, y + h, px);
    if (y == a->y1) {  // the window, once: tx_param waits until the strips before have gone
        uint8_t c[4] = {a->x1 >> 8, a->x1 & 0xFF, a->x2 >> 8, a->x2 & 0xFF};
        uint8_t r[4] = {a->y1 >> 8, a->y1 & 0xFF, a->y2 >> 8, a->y2 & 0xFF};
        esp_err_t err = esp_lcd_panel_io_tx_param(s_io, dcs_cmd(0x2A, false), c, 4);
        if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(s_io, dcs_cmd(0x2B, false), r, 4);
        if (err != ESP_OK) return err;
    }
    return esp_lcd_panel_io_tx_color(s_io, dcs_cmd(y == a->y1 ? 0x2C : 0x3C, true), px, (size_t)w * h * 2);
}

static void gram_frame(const mu_area_t *areas, int n, void (*render)(const mu_dc_t *dc), mu_frame_stats_t *st)
{
    static int errors;
    int64_t t0 = esp_timer_get_time(), render_us = 0;
    uint32_t px = 0;
    for (int i = 0; i < n; i++) {
        mu_area_t a = areas[i];
        align_area(&a);
        int w = mu_w(&a), rows = s_strip_px / w;
        if (rows > s_align) rows -= rows % s_align;
        px += (uint32_t)w * mu_h(&a);
        for (int y = a.y1; y <= a.y2; y += rows) {
            int k = s_sent < 0 ? 0 : s_sent ^ 1, h = a.y2 - y + 1 < rows ? a.y2 - y + 1 : rows;
            gram_wait(k);
            mu_dc_t dc = {.buf = s_strip[k], .buf_area = mu_rect(a.x1, y, w, h)};
            dc.clip = dc.buf_area;
            int64_t r0 = esp_timer_get_time();
            render(&dc);
            render_us += esp_timer_get_time() - r0;
            if (s_swap) swap_bytes(s_strip[k], w * h);
            if (s_io) __atomic_fetch_add(&s_inflight, 1, __ATOMIC_RELAXED);
            s_sent = k;
            esp_err_t err = gram_put(&a, y, w, h, s_strip[k]);
            if (err != ESP_OK) {
                if (s_io) __atomic_fetch_sub(&s_inflight, 1, __ATOMIC_RELAXED);
                if (errors++ < 5) ESP_LOGW(TAG, "draw_bitmap %d,%d %dx%d: %s", a.x1, y, w, h, esp_err_to_name(err));
            }
        }
    }
    s_frames++;
    st->total_us = (uint32_t)(esp_timer_get_time() - t0);
    st->copy_us = 0;
    st->render_us = (uint32_t)render_us;
    st->wait_us = 0;  // waiting for the strips to go is total_us - render_us
    st->px = px;
    st->areas = n;
}

static esp_err_t get_frame_buffers(const mu_config_t *cfg, void **fb)
{
    switch (cfg->panel_kind) {
#if SOC_LCD_RGB_SUPPORTED
    case MU_PANEL_RGB: {
        esp_err_t err = esp_lcd_rgb_panel_get_frame_buffer(s_panel, NFB, &fb[0], &fb[1], &fb[2]);
        if (err != ESP_OK) return err;
        esp_lcd_rgb_panel_event_callbacks_t cbs = {.on_frame_buf_complete = on_rgb_switched};
        return esp_lcd_rgb_panel_register_event_callbacks(s_panel, &cbs, NULL);
    }
#endif
#if SOC_MIPI_DSI_SUPPORTED
    case MU_PANEL_DPI: {
        esp_err_t err = esp_lcd_dpi_panel_get_frame_buffer(s_panel, NFB, &fb[0], &fb[1], &fb[2]);
        if (err != ESP_OK) return err;
        esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_frame_buf_complete = on_dpi_switched};
        return esp_lcd_dpi_panel_register_event_callbacks(s_panel, &cbs, NULL);
    }
#endif
    default:
        ESP_LOGE(TAG, "panel kind %d not on this chip", (int)cfg->panel_kind);
        return ESP_ERR_NOT_SUPPORTED;
    }
}

esp_err_t mu_disp_init(const mu_config_t *cfg)
{
    s_panel = cfg->panel;
    s_touch = cfg->touch;
    s_w = cfg->width;
    s_h = cfg->height;
    if (cfg->panel_kind == MU_PANEL_GRAM) return gram_init(cfg);
    void *fb[NFB] = {0};
    esp_err_t err = get_frame_buffers(cfg, fb);
    if (err != ESP_OK) return err;
    for (int i = 0; i < NFB; i++) {
        if (!fb[i]) return ESP_ERR_INVALID_STATE;  // the panel needs num_fbs = 3
        s_fb[i] = fb[i];
    }
    s_strip_px = s_w * (cfg->strip_rows > 0 ? cfg->strip_rows : 20);
    for (int i = 0; i < 2; i++) {
        s_strip[i] = heap_caps_aligned_alloc(64, (size_t)s_strip_px * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        if (!s_strip[i]) return ESP_ERR_NO_MEM;
    }
#ifndef MU_COPY_CPU
#define MU_COPY_CPU 0  // debug: 1 copies the strips with the CPU, as on chips without DMA2D
#endif
    s_nch = MU_COPY_CPU ? 0 : mu_dma_init();
    const char *how = s_nch ? "DMA2D direct" : "CPU";
#if SOC_DMA2D_SUPPORTED
    if (!s_nch && !MU_COPY_CPU) {
        async_color_convert_config_t dc = {.backlog = 8};
        err = esp_async_color_convert_install_dma2d(&dc, &s_dma);
        if (err != ESP_OK) ESP_LOGW(TAG, "no DMA2D driver (%s)", esp_err_to_name(err));
        if (s_dma) how = "DMA2D through the driver";
    }
#endif
#if UNDERRUN_WATCH
    if (cfg->panel_kind == MU_PANEL_RGB) watch_underruns();
#endif
    // the panel shows buffer 0; nothing in the others is valid yet
    s_last = 0;
    for (int i = 0; i < 2; i++) {
        s_hist[i].a[0] = mu_rect(0, 0, s_w, s_h);
        s_hist[i].n = 1;
    }
    ESP_LOGI(TAG, "%dx%d, %d frame buffers, strips of %d px, copies: %s", s_w, s_h, NFB, s_strip_px, how);
    return ESP_OK;
}

static bool covered_by(const mu_area_t *a, const mu_area_t *areas, int n)
{
    for (int i = 0; i < n; i++) {
        if (mu_contains(&areas[i], a)) return true;
    }
    return false;
}

static void show(int b)
{
    s_switching = true;
    s_switch_t = esp_timer_get_time();
    esp_lcd_panel_draw_bitmap(s_panel, 0, 0, 1, 1, s_fb[b]);
    s_frames++;
}

bool mu_disp_ready(bool wait)
{
    s_task = xTaskGetCurrentTaskHandle();  // the engine task: DMA and panel events wake it
    if (s_gram || s_pending < 0) return true;
    for (int i = 0; wait && s_switching && i < 10; i++) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
    if (s_switching && esp_timer_get_time() - s_switch_t > 100000) {  // the event never came
        s_missed_switch++;
        s_switching = false;
    }
    if (s_switching) return false;
    show(s_pending);
    s_pending = -1;
    return true;
}

void mu_disp_frame(const mu_area_t *areas, int n, void (*render)(const mu_dc_t *dc), mu_frame_stats_t *st)
{
    int64_t t0 = esp_timer_get_time();
    s_task = xTaskGetCurrentTaskHandle();  // the engine task: DMA and panel events wake it
    if (s_gram) {
        gram_frame(areas, n, render, st);
        return;
    }
    int back = 0;
    while (back == s_last || back == s_prev) back++;

    // 1. what back misses (the areas the two previous frames changed) is drawn
    // again along with the dirty areas. Copying it from the newest frame
    // buffer instead (PSRAM to PSRAM) read and wrote PSRAM at once, and with
    // other traffic (TLS) the panel then ran out of pixels: an LCD underrun,
    // which on the S31 leaves the picture shifted for good.
    static mu_area_t todo[3 * MU_MAX_DIRTY];
    int nt = n;
    memcpy(todo, areas, n * sizeof(mu_area_t));
    for (int h = 0; h < 2; h++) {
        for (int i = 0; i < s_hist[h].n; i++) {
            const mu_area_t *a = &s_hist[h].a[i];
            if (covered_by(a, todo, nt)) continue;
            todo[nt++] = *a;
        }
    }
    int64_t t1 = esp_timer_get_time();

    // 2. the areas, in strips
    uint32_t px = 0;
    int k = 0;
    int64_t render_us = 0;
    for (int i = 0; i < nt; i++) {
        const mu_area_t *a = &todo[i];
        int w = mu_w(a), rows = s_strip_px / w;
        px += (uint32_t)w * mu_h(a);
        for (int y = a->y1; y <= a->y2; y += rows) {
            int h = a->y2 - y + 1 < rows ? a->y2 - y + 1 : rows;
            strip_wait(k);
            mu_dc_t dc = {.buf = s_strip[k], .buf_area = mu_rect(a->x1, y, w, h)};
            dc.clip = dc.buf_area;
            int64_t r0 = esp_timer_get_time();
            render(&dc);
            render_us += esp_timer_get_time() - r0;
            strip_copy(k, w, h, s_fb[back], a->x1, y);
            k ^= 1;
        }
    }
    strip_wait(0);
    strip_wait(1);
    int64_t t2 = esp_timer_get_time();

    // 3. show it now if the panel has taken the previous frame, else when it
    // has (mu_disp_ready): the engine task does not wait for it
    s_prev = s_last;
    s_last = back;
    s_hist[1] = s_hist[0];
    s_hist[0].n = n;
    memcpy(s_hist[0].a, areas, n * sizeof(mu_area_t));
    if (s_switching) s_pending = back;
    else show(back);

    st->total_us = (uint32_t)(esp_timer_get_time() - t0);
    st->copy_us = (uint32_t)(t1 - t0);
    st->render_us = (uint32_t)render_us;
    st->wait_us = (uint32_t)(esp_timer_get_time() - t2);
    st->px = px;
    st->areas = n;
}

bool mu_disp_touch(int *x, int *y)
{
    if (!s_touch) return false;
    esp_lcd_touch_point_data_t p[1];
    uint8_t cnt = 0;
    if (esp_lcd_touch_read_data(s_touch) != ESP_OK) return false;
    if (esp_lcd_touch_get_data(s_touch, p, &cnt, 1) != ESP_OK || cnt == 0) return false;
    *x = p[0].x;
    *y = p[0].y;
    return true;
}

void mu_disp_lcd_stats(uint32_t *underruns, uint32_t *first_ms, uint32_t *first_frame)
{
    *underruns = s_underruns;
    *first_ms = (uint32_t)(s_first_underrun_us / 1000);
    *first_frame = s_underrun_frame;
}

