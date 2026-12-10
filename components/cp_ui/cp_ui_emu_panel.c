#include "cp_ui.h"

#include "esp_lcd_panel_interface.h"

#include <stdlib.h>

typedef struct {
    esp_lcd_panel_t base;
    int width;
    int height;
    cp_ui_strip_cb_t cb;
    void *user;
} cp_emu_panel_t;

static esp_err_t emu_reset(esp_lcd_panel_t *panel) {
    (void)panel;
    return ESP_OK;
}

static esp_err_t emu_init(esp_lcd_panel_t *panel) {
    (void)panel;
    return ESP_OK;
}

static esp_err_t emu_del(esp_lcd_panel_t *panel) {
    free(panel);
    return ESP_OK;
}

static esp_err_t emu_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end,
                                 int y_end, const void *color_data) {
    cp_emu_panel_t *ep = (cp_emu_panel_t *)panel;
    int w = x_end - x_start;
    int h = y_end - y_start;
    if (ep->cb && w > 0 && h > 0 && color_data) {
        ep->cb(x_start, y_start, w, h, (const uint16_t *)color_data, ep->user);
    }
    return ESP_OK;
}

static esp_err_t emu_noop_bool(esp_lcd_panel_t *panel, bool v) {
    (void)panel;
    (void)v;
    return ESP_OK;
}

static esp_err_t emu_mirror(esp_lcd_panel_t *panel, bool x, bool y) {
    (void)panel;
    (void)x;
    (void)y;
    return ESP_OK;
}

static esp_err_t emu_set_gap(esp_lcd_panel_t *panel, int x, int y) {
    (void)panel;
    (void)x;
    (void)y;
    return ESP_OK;
}

esp_err_t cp_emu_panel_new(int width, int height, cp_ui_strip_cb_t cb, void *user,
                           esp_lcd_panel_handle_t *out_panel) {
    if (!out_panel || width <= 0 || height <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    cp_emu_panel_t *ep = (cp_emu_panel_t *)calloc(1, sizeof(cp_emu_panel_t));
    if (!ep) {
        return ESP_ERR_NO_MEM;
    }
    ep->base.reset = emu_reset;
    ep->base.init = emu_init;
    ep->base.del = emu_del;
    ep->base.draw_bitmap = emu_draw_bitmap;
    ep->base.invert_color = emu_noop_bool;
    ep->base.mirror = emu_mirror;
    ep->base.swap_xy = emu_noop_bool;
    ep->base.set_gap = emu_set_gap;
    ep->base.disp_on_off = emu_noop_bool;
    ep->width = width;
    ep->height = height;
    ep->cb = cb;
    ep->user = user;
    *out_panel = &ep->base;
    return ESP_OK;
}
