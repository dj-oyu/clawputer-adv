#pragma once

#include "cp_core.h"
#include "cp_note.h"

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CP_UI_WIDTH 240
#define CP_UI_HEIGHT 135

typedef void (*cp_ui_strip_cb_t)(int x, int y, int w, int h, const uint16_t *rgb565, void *user);

typedef struct {
    bool ready;
    bool on;
    int mode;
    char preedit[64];
    int cand_count;
    int sel;
    char cands[4][32];
} cp_ui_ime_state_t;

/* Create a virtual esp_lcd_panel_t for MU_PANEL_GRAM that forwards every
 * rendered RGB565 strip to cb (used by QEMU UART0 framebuffer streaming). */
esp_err_t cp_emu_panel_new(int width, int height, cp_ui_strip_cb_t cb, void *user,
                           esp_lcd_panel_handle_t *out_panel);

/* Initialize mu UI engine on the given GRAM panel (real ST7789V2 or cp_emu_panel). */
esp_err_t cp_ui_init(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io, bool swap_bytes,
                     const cp_world_t *initial_world, const cp_note_t *initial_note);

/* Push latest cp_world_t + cp_note_t snapshot and invalidate the mu screen. */
void cp_ui_sync(const cp_world_t *w, const cp_note_t *note);

/* Push latest IME composition / candidate overlay snapshot and invalidate. */
void cp_ui_sync_ime(const cp_ui_ime_state_t *ime);

/* Returns true if the Japanese TrueType font partition was mapped via mu_ttf. */
bool cp_ui_has_jp_font(void);

/* Trigger a full-screen redraw (used by QEMU `FRAME` command). */
void cp_ui_invalidate_all(void);

#ifdef __cplusplus
}
#endif
