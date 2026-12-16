#pragma once

#include "cp_core.h"
#include "cp_note.h"
#include "cp_xmb.h"

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CP_UI_WIDTH 240
#define CP_UI_HEIGHT 135
#define CP_UI_LCD_STRIP_ROWS 8
#define CP_UI_EXT_WIDTH 320
#define CP_UI_EXT_HEIGHT 240
#define CP_UI_EXT_STRIP_ROWS 16

enum {
    CP_HW_ADC,
    CP_HW_I2C,
    CP_HW_PIR,
    CP_HW_PROBE_COUNT,
};

enum { CP_HW_ADC_HISTORY = 24, CP_HW_ADC_WINDOW_MS = 120000 };
enum { CP_HW_ADC_WAITING, CP_HW_ADC_CURRENT, CP_HW_ADC_ERROR };

typedef struct {
    bool active;
    uint8_t interval_s;
    uint32_t elapsed_ms;
    char result[20];
} cp_ui_probe_t;

typedef struct {
    uint32_t time_ms;
    uint16_t mv;
    bool joins_previous;
} cp_ui_adc_sample_t;

typedef struct {
    unsigned selected;
    const char *guard_result;
    cp_ui_probe_t probes[CP_HW_PROBE_COUNT];
    cp_ui_adc_sample_t adc_history[CP_HW_ADC_HISTORY];
    uint8_t adc_next;
    uint8_t adc_count;
    uint8_t adc_status;
} cp_ui_hardware_t;

enum { CP_UI_MENU_ROWS = 4 };

typedef struct {
    char name[34];
    char detail[28];
    bool selected;
} cp_ui_menu_row_t;

typedef struct {
    bool visible;
    bool prompt;
    unsigned rows;
    char title[24];
    char field[40];
    char status[35];
    cp_ui_menu_row_t row[CP_UI_MENU_ROWS];
} cp_ui_menu_t;

enum { CP_UI_WIFI_AP_ROWS = 8 };

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secured;
} cp_ui_wifi_ap_t;

typedef enum {
    CP_UI_WIFI_RADIO_NO_PREVIEW,
    CP_UI_WIFI_RADIO_PREVIEW_ON,
    CP_UI_WIFI_RADIO_PREVIEW_OFF,
} cp_ui_wifi_radio_preview_t;

typedef struct {
    cp_ui_menu_t menu;
    char link[52];
    cp_ui_wifi_radio_preview_t radio_preview;
    bool show_scan;
    uint8_t count;
    uint8_t selected;
    cp_ui_wifi_ap_t aps[CP_UI_WIFI_AP_ROWS];
} cp_ui_wifi_t;

typedef struct {
    cp_ui_menu_t menu;
    char active_name[32];
    char selected_value[161];
} cp_ui_endpoints_t;

void cp_ui_sync_endpoints(const cp_ui_endpoints_t *endpoints);

enum { CP_BOOK_SHELF_ROWS = 4, CP_BOOK_TEXT_ROWS = 7, CP_BOOK_LINE_CAP = 101 };

typedef struct {
    bool shelf;
    bool music;
    bool notes;
    bool reading;
    bool folders[CP_BOOK_SHELF_ROWS];
    unsigned rows;
    unsigned selected_row;
    unsigned page;
    unsigned total;
    unsigned chapter;
    unsigned chapters;
    unsigned progress;
    uint8_t code_lines;
    char title[82];
    char chapter_title[64];
    char status[34];
    char lines[CP_BOOK_TEXT_ROWS][CP_BOOK_LINE_CAP];
} cp_ui_books_t;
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

/* Initialize the Cardputer ADV LCD and start the UI on it. */
esp_err_t cp_ui_start_cardputer(const cp_world_t *initial_world, const cp_note_t *initial_note,
                                unsigned brightness);
esp_err_t cp_ui_set_backlight(unsigned percent);

/* Initialize mu UI engine on the given GRAM panel (real ST7789V2 or cp_emu_panel). */
esp_err_t cp_ui_init(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io, bool swap_bytes,
                     const cp_world_t *initial_world, const cp_note_t *initial_note);

/* Push a snapshot of the world, editor, and menu, then invalidate the mu screen. */
void cp_ui_sync(const cp_world_t *w, const cp_note_t *note, cp_xmb_t xmb);
/* Transient, read-only Notes receipt for PC-submitted JavaScript. */
void cp_ui_remote_note_begin(const char *source, bool watching);
void cp_ui_remote_note_log(const char *text);
void cp_ui_remote_note_finish(bool ok, const char *out, const char *result);
void cp_ui_remote_note_clear(void);
bool cp_ui_remote_note_key(cp_key_t key);

/* Push latest IME composition / candidate overlay snapshot and invalidate. */
void cp_ui_sync_ime(const cp_ui_ime_state_t *ime);
void cp_ui_sync_hardware(const cp_ui_hardware_t *hardware);
void cp_ui_sync_wifi(const cp_ui_wifi_t *wifi);
void cp_ui_sync_books(const cp_ui_books_t *books);
void cp_ui_poll_clock(void);
void cp_ui_clock_text(char clock[12]);
enum { CP_UI_NOTICE_MAX_BYTES = 96 };
typedef struct {
    cp_notify_level_t level;
    int offset_y;
    char text[CP_UI_NOTICE_MAX_BYTES + 1];
    bool note_save_status;
} cp_ui_notice_t;

/* Producers run on the application task. The mailbox does not wait for a display transfer. */
void cp_ui_notify(cp_notify_level_t level, const char *text);
void cp_ui_notify_note_save(bool ok);
void cp_ui_clear_notice(void);
void cp_ui_poll_notice(uint64_t now_ms, bool animate);
const cp_ui_notice_t *cp_ui_notice(void);

void cp_ui_poll_scene(uint64_t now_ms, bool animate);
typedef struct {
    cp_bg_scene_t scene;
    uint8_t quiet;
    uint32_t phase_ms;
} cp_ui_scene_status_t;
cp_ui_scene_status_t cp_ui_scene_status(void);
void cp_ui_poll_avatar(uint64_t now_ms, bool animate);
void cp_ui_turn_avatar(bool right);
void cp_ui_gaze_at(cp_key_t key);
void cp_ui_prepare_qjs(const cp_world_t *world, cp_qjs_owner_t owner);
size_t cp_ui_avatar_bytes(void);

enum { CP_MUSIC_BANDS = 10, CP_MUSIC_BAND_BITS = 3, CP_MUSIC_BAND_MAX = 7 };

typedef struct {
    bool selected;
    bool editing_volume;
    uint8_t volume;
    uint8_t level;
    uint8_t progress;
    uint32_t position_ms;
    uint32_t spectrum;
    char title[48];
    const char *status;
} cp_ui_music_t;

void cp_ui_sync_music(const cp_ui_music_t *music);

/* Returns true if the Japanese TrueType font partition was mapped via mu_ttf. */
bool cp_ui_has_jp_font(void);

/* Trigger a full-screen redraw (used by QEMU `FRAME` command). */
void cp_ui_invalidate_all(void);

/* Synchronously redraw the internal LCD in native RGB565 before panel byte swapping.
 * The sink runs under the mu lock. Consume each band in place and do not re-enter UI. */
esp_err_t cp_ui_capture_main(cp_ui_strip_cb_t sink, void *user);

/* The sink consumes one RGB565 band before returning. Pipe management is on the app task. */
void cp_ui_ext_attach(cp_ui_strip_cb_t sink, void *user, bool swap_bytes);
esp_err_t cp_ui_ext_enable(bool on);
void cp_ui_ext_refresh(void);
bool cp_ui_ext_poll(void);

esp_err_t cp_ui_msp2807_open(void);
void cp_ui_msp2807_close(void);
bool cp_ui_msp2807_detected(void);
bool cp_ui_msp2807_claimed(void);
typedef struct {
    unsigned write_hz;
    unsigned frames;
    unsigned bands;
    uint64_t spi_us;
} cp_ui_msp2807_stats_t;
cp_ui_msp2807_stats_t cp_ui_msp2807_stats(void);

#ifdef __cplusplus
}
#endif
