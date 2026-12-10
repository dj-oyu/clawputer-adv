#pragma once

// Between mu_core.c, mu_disp.c and mu_dma.c.

#include "mu_debug.h"

#define MU_MAX_DIRTY 24

esp_err_t mu_disp_init(const mu_config_t *cfg);

// Whether a frame can be drawn: one drawn earlier is shown here once the panel
// has taken the frame before it (wait: wait up to 100 ms for that).
bool mu_disp_ready(bool wait);

// Draw the dirty areas with render() into strips, copy them into the back
// frame buffer and show it, now or from mu_disp_ready. Only when mu_disp_ready
// says so. Fills st (except start).
void mu_disp_frame(const mu_area_t *areas, int n, void (*render)(const mu_dc_t *dc), mu_frame_stats_t *st);

// Touch panel, read on the engine task.
bool mu_disp_touch(int *x, int *y);

// mu_dma.c: copies from internal RAM into a picture in PSRAM on DMA2D
// channel pairs 0 and 1, driven directly. Takes the pairs and says how many
// (2, or 1 where the chip has only two RX channels); 0 if it could not, or
// the chip has no DMA2D.
int mu_dma_init(void);
// Starts copying the top left w x h of src (src_w x src_h pixels, RGB565) to
// (dx, dy) of dst (dst_w x dst_h). Channel c must be idle (mu_dma_wait).
void mu_dma_copy(int c, const uint16_t *src, int src_w, int src_h, uint16_t *dst, int dst_w, int dst_h, int dx,
                 int dy, int w, int h);
// Waits until channel c's copy is done; spins (a full strip takes ~230 us).
void mu_dma_wait(int c);

// Memory for objects, timers, labels and glyphs: PSRAM if there is any, else
// wherever malloc finds it.
void *mu_calloc(size_t n, size_t size);
void *mu_malloc(size_t size);
void *mu_realloc(void *p, size_t size);
