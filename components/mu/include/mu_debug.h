#pragma once

// mu: what a debug console or a benchmark needs (see mu.h for the rest).

#include "mu.h"

#ifdef __cplusplus
extern "C" {
#endif

extern bool g_mu_pie;  // use the PIE SIMD unit for wide fills and masks (default true)
// How SPI / QSPI panels get each pixel high byte first: 0 plain C, 1 the CPU's
// fastest way (vector unit, rev8; the default). Change it any time.
extern int g_mu_swap;

// Fetches a test text's glyphs through the cache three times and prints the
// times ("OK fontbench ...").
void mu_font_bench(mu_font_t f);
void mu_font_stats(uint32_t *glyphs, uint32_t *bytes, uint32_t *misses);

// Redraw everything now (on the engine task); returns microseconds.
uint32_t mu_redraw_all_now(void);
// Frame buffer being shown. DMA2D writes the frame buffers past the CPU cache:
// read it only after esp_cache_msync(..., ESP_CACHE_MSYNC_FLAG_DIR_M2C), and
// never write it (see mu_dma.c).
void *mu_front_buffer(void);

// How the strips reach the frame buffers (debug console "dma").
typedef struct {
    bool direct;               // DMA2D driven directly (else the IDF driver, or the CPU without DMA2D)
    int channels;              // channel pairs driven directly
    bool sync, trace, check;   // MU_DMA_SYNC / MU_DMA_TRACE / MU_DMA_CHECK builds
    uint32_t copies, errors;   // direct copies; ones that failed or timed out
    uint32_t check_bad;        // MU_DMA_CHECK: copies whose pixels did not arrive
} mu_dma_stats_t;
void mu_dma_stats(mu_dma_stats_t *st);
void mu_dma_trace_dump(void);  // MU_DMA_TRACE: the last 256 copies
// Window manager counts since boot (or the last reset).
typedef struct {
    int windows;          // in the array now
    uint32_t redraws;     // redraws inside windows
    uint32_t dropped;     // wholly covered: not drawn
    uint32_t cut;         // covered across a side: cut down
    uint32_t partial;     // still partly covered after that: drawn whole
    uint64_t px;          // pixels of the redraws inside windows, as drawn
    uint64_t overdraw;    // of those, pixels under windows in front (at most)
} mu_wm_stats_t;
void mu_wm_stats(mu_wm_stats_t *st, bool reset);
// LCD underruns seen; when the first came (ms since boot, frames shown before it).
void mu_disp_lcd_stats(uint32_t *underruns, uint32_t *first_ms, uint32_t *first_frame);

#ifdef __cplusplus
}
#endif
