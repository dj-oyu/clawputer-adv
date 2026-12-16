#include "cp_assets.h"
#include "cp_audio.h"
#include "cp_books.h"
#include "cp_core.h"
#include "cp_endpoint_menu.h"
#include "cp_hw_monitor.h"
#include "cp_music.h"
#include "cp_net.h"
#include "cp_note.h"
#include "cp_qjs.h"
#include "cp_storage.h"
#include "cp_ui.h"
#include "cp_wifi_menu.h"
#include "ime_core.h"
#include "nvs.h"

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#else
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#endif

#ifndef CONFIG_CLAWPUTER_QEMU
#include "cp_keyboard.h"
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static esp_err_t display_init_result = ESP_ERR_INVALID_STATE;
static esp_err_t keyboard_init_result = ESP_ERR_INVALID_STATE;

#ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
static const char *const console_transport = "usb_serial_jtag";

static esp_err_t console_start(void) {
    usb_serial_jtag_driver_config_t usb = {.rx_buffer_size = 2048, .tx_buffer_size = 512};
    esp_err_t err = usb_serial_jtag_driver_install(&usb);
    if (err == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
    }
    return err;
}

static int console_read(uint8_t *byte, TickType_t timeout) {
    return usb_serial_jtag_read_bytes(byte, 1, timeout);
}
#else
static const char *const console_transport = "uart0";

static esp_err_t console_start(void) {
    esp_err_t err = uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0);
    if (err == ESP_OK) {
        uart_vfs_dev_use_driver(UART_NUM_0);
    }
    return err;
}

static int console_read(uint8_t *byte, TickType_t timeout) {
    return uart_read_bytes(UART_NUM_0, byte, 1, timeout);
}
#endif

#ifdef CONFIG_CLAWPUTER_QEMU
/* QEMU esp32s3 does not emulate I2C_MST_BBPLL_CAL_DONE polled by ESP-IDF v6.2
 * rtc_clk_bbpll_add_consumer(). Linked via -Wl,--wrap=rtc_clk_bbpll_add_consumer. */
void __wrap_rtc_clk_bbpll_add_consumer(void) {}
#endif

static const char *screen_name(cp_screen_t s) {
    switch (s) {
    case CP_SCREEN_HOME:
        return "home";
    case CP_SCREEN_AGENT:
        return "agent";
    case CP_SCREEN_NOTE:
        return "note";
    case CP_SCREEN_EPUB:
        return "epub";
    case CP_SCREEN_HW:
        return "hw";
    case CP_SCREEN_SIGNAGE:
        return "stage3d";
    default:
        return "home";
    }
}

static const char *scene_name(cp_bg_scene_t s) {
    switch (s) {
    case CP_SCENE_WAVE:
        return "wave";
    case CP_SCENE_OCEAN:
        return "ocean";
    case CP_SCENE_SOLAR:
        return "solar";
    case CP_SCENE_FLOWER:
        return "flower";
    default:
        return "wave";
    }
}

static const char *music_name(cp_music_state_t m) {
    switch (m) {
    case CP_MUSIC_STOPPED:
        return "stopped";
    case CP_MUSIC_PLAYING:
        return "playing";
    case CP_MUSIC_YIELDED:
        return "yielded";
    default:
        return "stopped";
    }
}

static const char *guard_name(cp_guard_policy_t g) {
    switch (g) {
    case CP_GUARD_EXT_ONLY:
        return "EXT_ONLY";
    case CP_GUARD_READ_ONLY:
        return "READ_ONLY";
    case CP_GUARD_LOCKED:
        return "LOCKED";
    default:
        return "EXT_ONLY";
    }
}

static cp_note_t g_note;
static char g_note_path[64] = CP_STORAGE_NOTES_DIR "/default.cpnote";
static cp_xmb_t g_xmb;
enum { SETTINGS_VERSION = 1 };
typedef struct {
    uint8_t version;
    uint8_t scene;
    uint8_t brightness;
    uint8_t time_manual;
    uint8_t volume;
    uint8_t guard;
} device_settings_t;
static const device_settings_t default_settings = {.version = SETTINGS_VERSION, .volume = 60};
static device_settings_t saved_settings;
static cp_audio_t g_audio;
static cp_audio_codec_t g_codec = CP_CODEC_MP3;
static ime_t g_ime;
static skk_dict_t g_skk_dict;
static volatile bool g_fb_stream = false;
#ifdef CONFIG_CLAWPUTER_QEMU
static bool g_fb_animate;
#endif

static bool valid_setting(cp_xmb_action_t action, uint8_t value) {
    return action == CP_XMB_PICK_VOLUME ? value <= 100 : value < cp_xmb_setting(action)->count;
}

static void load_device_settings(cp_world_t *world) {
    saved_settings = default_settings;
    nvs_handle_t handle;
    if (nvs_open("cp_settings", NVS_READONLY, &handle) == ESP_OK) {
        device_settings_t settings;
        size_t size = sizeof(settings);
        if (nvs_get_blob(handle, "device", &settings, &size) == ESP_OK &&
            size == sizeof(settings) && settings.version == SETTINGS_VERSION &&
            valid_setting(CP_XMB_PICK_SCENE, settings.scene) &&
            valid_setting(CP_XMB_PICK_BRIGHTNESS, settings.brightness) &&
            valid_setting(CP_XMB_PICK_TIME, settings.time_manual) &&
            valid_setting(CP_XMB_PICK_VOLUME, settings.volume) &&
            valid_setting(CP_XMB_PICK_GUARD, settings.guard)) {
            saved_settings = settings;
        }
        nvs_close(handle);
    }
    cp_apply(world, (cp_event_t){CP_EV_SET_SCENE, saved_settings.scene, 0});
    cp_apply(world, (cp_event_t){CP_EV_SET_GUARD, saved_settings.guard, 0});
    g_xmb.brightness = saved_settings.brightness;
    g_xmb.time_manual = saved_settings.time_manual != 0;
}

static bool save_device_setting(cp_xmb_action_t action, uint8_t value) {
    device_settings_t next = saved_settings;
    switch (action) {
    case CP_XMB_PICK_SCENE:
        next.scene = value;
        break;
    case CP_XMB_PICK_BRIGHTNESS:
        next.brightness = value;
        break;
    case CP_XMB_PICK_TIME:
        next.time_manual = value;
        break;
    case CP_XMB_PICK_VOLUME:
        next.volume = value;
        break;
    case CP_XMB_PICK_GUARD:
        next.guard = value;
        break;
    default:
        return false;
    }
    if (memcmp(&next, &saved_settings, sizeof(next)) == 0) {
        return true;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open("cp_settings", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, "device", &next, sizeof(next));
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        cp_ui_notify(CP_NOTIFY_ERR, "SETTINGS SAVE FAILED");
        return false;
    }
    saved_settings = next;
    return true;
}

static int selected_setting(const cp_world_t *w, cp_xmb_action_t action) {
    return g_xmb.picker == action && w->setting_edit == CP_EDIT_PICKING
               ? w->preview_value
               : cp_xmb_setting_current(&g_xmb, w, action);
}

static void emit_state(const char *tag, bool applied, const cp_world_t *w) {
    size_t free_b = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_b = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    char out[1024];
    size_t avatar_bytes = cp_ui_avatar_bytes();
    cp_ui_scene_status_t backdrop = cp_ui_scene_status();
    const cp_ui_books_t *books = cp_books_state();
    const cp_ui_music_t *music = cp_music_state();
    int len = snprintf(
        out, sizeof(out),
        "CPJSON:{\"tag\":\"%s\",\"applied\":%s,\"safety\":%s,"
        "\"heap_free\":%u,\"heap_largest\":%u,\"model_dram_kb\":%d,"
        "\"screen\":\"%s\",\"ext_lcd\":%s,\"scene\":\"%s\","
        "\"bg_scene\":\"%s\",\"bg_quiet\":%u,\"bg_phase_ms\":%u,"
        "\"avatar_3d\":%s,\"avatar_bytes\":%u,"
        "\"xmb_category\":%d,\"xmb_item\":%d,"
        "\"book_shelf\":%s,\"book_page\":%u,\"book_total\":%u,\"book_progress\":%u,"
        "\"notes_shelf\":%s,\"notes_sd\":%s,\"notes_rows\":%u,"
        "\"music_shelf\":%s,\"music_selected\":%s,\"music_ms\":%u,\"music_volume\":%u,"
        "\"wifi_on\":%s,\"wifi_connected\":%s,\"wifi_menu\":%s,\"wifi_text\":%s,"
        "\"wifi_saved\":%s,\"endpoint_text\":%s,"
        "\"brightness\":%u,\"brightness_saved\":%u,"
        "\"time_auto\":%s,\"time_auto_preview\":%s,\"sntp_active\":%s,"
        "\"music\":\"%s\",\"music_hud\":%s,"
        "\"guard\":\"%s\",\"endpoints\":%d,\"active_ep\":%d,"
        "\"note_cells\":%d,\"note_cursor\":%d,\"probes\":%d,"
        "\"tls\":%s,\"qjs\":%d,\"pin_blocked\":%d,"
        "\"jp_font\":%s,\"lfs_ready\":%s,\"ime_on\":%s}\n",
        tag, applied ? "true" : "false", cp_safety_ok(w) ? "true" : "false", (unsigned)free_b,
        (unsigned)largest_b, cp_dram_used_kb(w), screen_name(w->screen),
        w->ext_lcd ? "true" : "false", scene_name(w->scene), scene_name(backdrop.scene),
        (unsigned)backdrop.quiet, (unsigned)backdrop.phase_ms, avatar_bytes ? "true" : "false",
        (unsigned)avatar_bytes, g_xmb.category, g_xmb.item,
        books->shelf && !books->music && !books->notes ? "true" : "false", books->page,
        books->total, books->progress, books->shelf && books->notes ? "true" : "false",
        cp_media_notes_on_sd() ? "true" : "false", books->notes ? books->rows : 0u,
        books->shelf && books->music ? "true" : "false", music->selected ? "true" : "false",
        (unsigned)cp_music_position_ms(), (unsigned)music->volume, w->wifi_on ? "true" : "false",
        w->wifi_connected ? "true" : "false", cp_wifi_menu_visible() ? "true" : "false",
        cp_wifi_menu_text() ? "true" : "false", cp_wifi_remembered() ? "true" : "false",
        cp_endpoint_menu_text() ? "true" : "false",
        cp_xmb_brightness_percent(selected_setting(w, CP_XMB_PICK_BRIGHTNESS)),
        cp_xmb_brightness_percent(g_xmb.brightness), g_xmb.time_manual ? "false" : "true",
        selected_setting(w, CP_XMB_PICK_TIME) ? "false" : "true",
        cp_net_time_sync_active() ? "true" : "false", music_name(w->music),
        w->music_hud ? "true" : "false", guard_name(w->guard), w->endpoints_count,
        w->active_endpoint, w->note_cells, w->note_cursor, w->probes_active,
        w->tls_active ? "true" : "false", (int)w->qjs, w->pin_blocked_count,
        cp_ui_has_jp_font() ? "true" : "false", cp_storage_ready() ? "true" : "false",
        ime_on(&g_ime) ? "true" : "false");
    if (len > 0) {
        printf("%s", out);
        fflush(stdout);
    }
}

typedef struct {
    const char *name;
    cp_event_kind_t kind;
} ev_map_t;

static const ev_map_t EV_MAP[] = {
    {"OPEN_AGENT", CP_EV_OPEN_AGENT},
    {"OPEN_NOTE", CP_EV_OPEN_NOTE},
    {"OPEN_EPUB", CP_EV_OPEN_EPUB},
    {"OPEN_HW", CP_EV_OPEN_HW},
    {"TOGGLE_SIGNAGE", CP_EV_TOGGLE_SIGNAGE},
    {"GO_BACK", CP_EV_GO_BACK},
    {"TOGGLE_EXT_LCD", CP_EV_TOGGLE_EXT_LCD},
    {"MUSIC_PLAY", CP_EV_MUSIC_PLAY},
    {"MUSIC_STOP", CP_EV_MUSIC_STOP},
    {"TOGGLE_MUSIC_HUD", CP_EV_TOGGLE_MUSIC_HUD},
    {"BEGIN_SETTING_EDIT", CP_EV_BEGIN_SETTING_EDIT},
    {"PREVIEW_SETTING", CP_EV_PREVIEW_SETTING},
    {"COMMIT_SETTING", CP_EV_COMMIT_SETTING},
    {"CANCEL_SETTING", CP_EV_CANCEL_SETTING},
    {"SET_WIFI", CP_EV_SET_WIFI},
    {"SET_SCENE", CP_EV_SET_SCENE},
    {"SET_GUARD", CP_EV_SET_GUARD},
    {"ADD_ENDPOINT", CP_EV_ADD_ENDPOINT},
    {"SELECT_ENDPOINT", CP_EV_SELECT_ENDPOINT},
    {"DELETE_ENDPOINT", CP_EV_DELETE_ENDPOINT},
    {"NOTE_ADD_CELL", CP_EV_NOTE_ADD_CELL},
    {"NOTE_MOVE_CELL", CP_EV_NOTE_MOVE_CELL},
    {"NOTE_SHARE_TO_AGENT", CP_EV_NOTE_SHARE_TO_AGENT},
    {"TOGGLE_PROBE", CP_EV_TOGGLE_PROBE},
    {"ZCLAW_START_TLS", CP_EV_ZCLAW_START_TLS},
    {"ZCLAW_FINISH_TLS", CP_EV_ZCLAW_FINISH_TLS},
    {"QJS_START", CP_EV_QJS_START},
    {"QJS_FINISH", CP_EV_QJS_FINISH},
    {"ATTEMPT_PIN", CP_EV_ATTEMPT_PIN},
};

static void copy_ime_label(char *dst, size_t capacity, const char *src, size_t length) {
    size_t copy = length < capacity ? length : capacity - 1;
    while (copy < length && copy > 0 && ((unsigned char)src[copy] & 0xc0) == 0x80) {
        copy--;
    }
    if (copy > 0) {
        memcpy(dst, src, copy);
    }
    dst[copy] = '\0';
}

static void sync_ime_to_ui(void) {
    cp_ui_ime_state_t st;
    memset(&st, 0, sizeof(st));
    st.ready = ime_ready(&g_ime);
    st.on = ime_on(&g_ime);
    st.mode = ime_mode(&g_ime);
    size_t plen = 0u;
    const char *pre = ime_preedit(&g_ime, &plen);
    copy_ime_label(st.preedit, sizeof(st.preedit), pre, plen);
    int nc = ime_cand_count(&g_ime);
    int first = 0;
    int selected = ime_sel(&g_ime);
    if (nc > 4) {
        first = selected > 0 ? selected - 1 : 0;
        if (first > nc - 4) {
            first = nc - 4;
        }
        nc = 4;
    }
    st.cand_count = nc;
    st.sel = selected - first;
    for (int i = 0; i < nc; i++) {
        size_t clen = 0u;
        const char *cs = ime_cand(&g_ime, first + i, &clen);
        copy_ime_label(st.cands[i], sizeof(st.cands[i]), cs, clen);
    }
    ime_view_clear(&g_ime);
    cp_ui_sync_ime(&st);
}

static bool emit_rgb565_strip(const char *tag, int x, int y, int w, int h, const uint16_t *rgb565) {
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t *src = (const uint8_t *)rgb565;
    size_t nbytes = (size_t)w * (size_t)h * 2u;
    // The render task and the command task share stdout. Keep the strip in one record.
    flockfile(stdout);
    printf("%s:%d,%d,%d,%d,", tag, x, y, w, h);
    for (size_t i = 0; i < nbytes; i += 3u) {
        uint32_t v = (uint32_t)src[i] << 16;
        if (i + 1u < nbytes) {
            v |= (uint32_t)src[i + 1u] << 8;
        }
        if (i + 2u < nbytes) {
            v |= (uint32_t)src[i + 2u];
        }
        putchar(B64[(v >> 18) & 0x3Fu]);
        putchar(B64[(v >> 12) & 0x3Fu]);
        putchar((i + 1u < nbytes) ? B64[(v >> 6) & 0x3Fu] : '=');
        putchar((i + 2u < nbytes) ? B64[v & 0x3Fu] : '=');
    }
    putchar('\n');
    bool ok = fflush(stdout) == 0 && !ferror(stdout);
    funlockfile(stdout);
    return ok;
}

static void capture_strip(int x, int y, int w, int h, const uint16_t *rgb565, void *user) {
    bool *ok = user;
    if (*ok) {
        *ok = emit_rgb565_strip("CPCAP", x, y, w, h, rgb565);
    }
}

#ifdef CONFIG_CLAWPUTER_QEMU
static void emu_strip_cb(int x, int y, int w, int h, const uint16_t *rgb565, void *user) {
    if (g_fb_stream && rgb565 && w > 0 && h > 0) {
        emit_rgb565_strip(user ? (const char *)user : "CPFB", x, y, w, h, rgb565);
    }
}
#endif

static void json_escape(const char *src, char *dst, size_t dst_size) {
    if (dst_size == 0u) {
        return;
    }
    size_t j = 0u;
    for (size_t i = 0u; src && src[i] != '\0' && j + 2u < dst_size; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (j + 2u >= dst_size) {
                break;
            }
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c == '\n') {
            if (j + 2u >= dst_size) {
                break;
            }
            dst[j++] = '\\';
            dst[j++] = 'n';
        } else if (c == '\r' || c == '\t') {
            dst[j++] = ' ';
        } else if (c >= 0x20u) {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static void emit_note_eval(int cell_idx, bool ok, const cp_qjs_result_t *res, const cp_note_t *note,
                           const cp_world_t *w) {
    size_t free_b = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_b = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    char esc_out[384];
    const char *raw = (cell_idx >= 0 && cell_idx < note->count && note->cells[cell_idx].has_output)
                          ? note->cells[cell_idx].output
                          : (res ? res->error : "");
    json_escape(raw, esc_out, sizeof(esc_out));
    char out[768];
    int len =
        snprintf(out, sizeof(out),
                 "CPJSON:{\"tag\":\"NOTE_EVAL\",\"applied\":%s,\"ok\":%s,\"safety\":%s,"
                 "\"cell\":%d,\"is_error\":%s,\"elapsed_ms\":%u,\"qjs_mem\":%u,"
                 "\"qjs_backing_peak\":%u,\"qjs_backing_retained\":%u,"
                 "\"output\":\"%s\",\"heap_free\":%u,\"heap_largest\":%u,"
                 "\"model_dram_kb\":%d,\"screen\":\"%s\",\"note_cells\":%d,\"note_cursor\":%d,"
                 "\"pin_blocked\":%d}\n",
                 (res && !res->rejected_by_core) ? "true" : "false", ok ? "true" : "false",
                 cp_safety_ok(w) ? "true" : "false", cell_idx, ok ? "false" : "true",
                 res ? (unsigned)res->elapsed_ms : 0u, res ? (unsigned)res->mem_used_bytes : 0u,
                 res ? (unsigned)res->backing_peak_bytes : 0u,
                 res ? (unsigned)res->backing_retained_bytes : 0u, esc_out, (unsigned)free_b,
                 (unsigned)largest_b, cp_dram_used_kb(w), screen_name(w->screen), w->note_cells,
                 w->note_cursor, w->pin_blocked_count);
    if (len > 0) {
        printf("%s", out);
        fflush(stdout);
    }
}

static size_t b64_decode(const char *src, char *dst, size_t dst_cap, bool *overflow) {
    static const int8_t T[256] = {
        ['A'] = 0,  ['B'] = 1,  ['C'] = 2,  ['D'] = 3,  ['E'] = 4,  ['F'] = 5,  ['G'] = 6,
        ['H'] = 7,  ['I'] = 8,  ['J'] = 9,  ['K'] = 10, ['L'] = 11, ['M'] = 12, ['N'] = 13,
        ['O'] = 14, ['P'] = 15, ['Q'] = 16, ['R'] = 17, ['S'] = 18, ['T'] = 19, ['U'] = 20,
        ['V'] = 21, ['W'] = 22, ['X'] = 23, ['Y'] = 24, ['Z'] = 25, ['a'] = 26, ['b'] = 27,
        ['c'] = 28, ['d'] = 29, ['e'] = 30, ['f'] = 31, ['g'] = 32, ['h'] = 33, ['i'] = 34,
        ['j'] = 35, ['k'] = 36, ['l'] = 37, ['m'] = 38, ['n'] = 39, ['o'] = 40, ['p'] = 41,
        ['q'] = 42, ['r'] = 43, ['s'] = 44, ['t'] = 45, ['u'] = 46, ['v'] = 47, ['w'] = 48,
        ['x'] = 49, ['y'] = 50, ['z'] = 51, ['0'] = 52, ['1'] = 53, ['2'] = 54, ['3'] = 55,
        ['4'] = 56, ['5'] = 57, ['6'] = 58, ['7'] = 59, ['8'] = 60, ['9'] = 61, ['+'] = 62,
        ['/'] = 63,
    };
    size_t out = 0u;
    uint32_t acc = 0u;
    int bits = 0;
    if (overflow) {
        *overflow = false;
    }
    for (size_t i = 0u; src[i] != '\0' && src[i] != '='; i++) {
        unsigned char c = (unsigned char)src[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '+' || c == '/') {
            acc = (acc << 6) | (uint32_t)T[c];
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                if (out + 1u < dst_cap) {
                    dst[out++] = (char)((acc >> bits) & 0xFFu);
                } else if (overflow) {
                    *overflow = true;
                }
            }
        }
    }
    dst[out] = '\0';
    return out;
}

static void emit_qjs_eval(bool ok, const cp_qjs_result_t *res, const cp_world_t *w) {
    size_t free_b = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_b = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    char esc_val[384];
    char esc_out[384];
    const char *raw = ok ? res->value : res->error;
    json_escape(raw, esc_val, sizeof(esc_val));
    json_escape(res->stdout_buf, esc_out, sizeof(esc_out));
    printf("CPJSON:{\"tag\":\"EVAL_B64\",\"applied\":%s,\"ok\":%s,\"safety\":%s,"
           "\"elapsed_ms\":%u,\"qjs_mem\":%u,\"qjs_backing_peak\":%u,"
           "\"qjs_backing_retained\":%u,\"output\":\"%s\",\"stdout\":\"%s\","
           "\"heap_free\":%u,\"heap_largest\":%u,\"music_ms\":%u,\"pin_blocked\":%d}\n",
           !res->rejected_by_core ? "true" : "false", ok ? "true" : "false",
           cp_safety_ok(w) ? "true" : "false", (unsigned)res->elapsed_ms,
           (unsigned)res->mem_used_bytes, (unsigned)res->backing_peak_bytes,
           (unsigned)res->backing_retained_bytes, esc_val, esc_out, (unsigned)free_b,
           (unsigned)largest_b, (unsigned)cp_music_position_ms(), w->pin_blocked_count);
    fflush(stdout);
}

#define WATCH_TIMEOUT_MS 60000u
#define WATCH_NOTIFY_INTERVAL_MS 250u

static cp_qjs_watch_t *g_watch;
static cp_qjs_result_t g_watch_result;
static uint64_t g_watch_poll_at;
static uint64_t g_watch_notify_at;

static uint64_t watch_now_ms(void) { return (uint64_t)esp_timer_get_time() / 1000u; }

static bool emit_watch_notification(const char *message, void *user) {
    (void)user;
    uint64_t now = watch_now_ms();
    if (now < g_watch_notify_at) {
        return false;
    }
    g_watch_notify_at = now + WATCH_NOTIFY_INTERVAL_MS;
    cp_ui_notify(CP_NOTIFY_INFO, message);
    cp_ui_remote_note_log(message);
    char escaped[6u * CP_QJS_MAX_NOTIFY_BYTES + 1u];
    json_escape(message, escaped, sizeof(escaped));
    printf("CPJSON:{\"tag\":\"WATCH_NOTIFY\",\"message\":\"%s\"}\n", escaped);
    fflush(stdout);
    return true;
}

static void emit_watch_result(void) {
    const cp_qjs_result_t *result = &g_watch_result;
    cp_ui_remote_note_finish(result->ok, result->stdout_buf,
                             result->ok ? result->value : result->error);
    char escaped[6u * CP_QJS_MAX_ERROR_LEN + 1u];
    json_escape(result->ok ? result->value : result->error, escaped, sizeof(escaped));
    printf("CPJSON:{\"tag\":\"WATCH_DONE\",\"ok\":%s,\"timed_out\":%s,"
           "\"elapsed_ms\":%u,\"qjs_mem\":%u,\"qjs_backing_peak\":%u,"
           "\"qjs_backing_retained\":%u,\"output\":\"%s\"}\n",
           result->ok ? "true" : "false", result->timed_out ? "true" : "false",
           (unsigned)result->elapsed_ms, (unsigned)result->mem_used_bytes,
           (unsigned)result->backing_peak_bytes, (unsigned)result->backing_retained_bytes, escaped);
    fflush(stdout);
}

static void notify_pin_guard(const cp_world_t *world, int previously_blocked) {
    if (world->pin_blocked_count > previously_blocked) {
        cp_ui_notify(CP_NOTIFY_ERR, "PIN ACCESS BLOCKED");
    }
}

static bool sync_audio_world(cp_world_t *w) {
    if (cp_music_selected()) {
        cp_audio_deinit(&g_audio);
        cp_music_sync(w);
        return true;
    }
    return cp_audio_sync_world(&g_audio, w, g_codec);
}

static void sync_watch_world(cp_world_t *w) {
    if (w->screen != CP_SCREEN_HOME && w->screen != CP_SCREEN_SIGNAGE) {
        g_xmb.zclaw_menu = false;
        if (cp_endpoint_menu_visible()) {
            cp_endpoint_menu_close();
        }
    }
    sync_audio_world(w);
    cp_net_time_sync(!g_xmb.time_manual);
    cp_ui_sync(w, &g_note, g_xmb);
}

static void close_external_display(void) {
#ifdef CONFIG_CLAWPUTER_QEMU
    cp_ui_ext_enable(false);
    cp_qjs_reserve_ext_lcd_pins(false);
#else
    cp_ui_msp2807_close();
    cp_qjs_reserve_ext_lcd_pins(cp_ui_msp2807_claimed());
#endif
}

static bool toggle_external_display(cp_world_t *world) {
    cp_world_t next = *world;
    if (!cp_apply(&next, (cp_event_t){CP_EV_TOGGLE_EXT_LCD, 0, 0})) {
        return false;
    }
    if (next.ext_lcd) {
        esp_err_t err = ESP_OK;
#ifndef CONFIG_CLAWPUTER_QEMU
        cp_qjs_reserve_ext_lcd_pins(true);
        err = cp_ui_msp2807_open();
        if (err != ESP_OK) {
            cp_qjs_reserve_ext_lcd_pins(cp_ui_msp2807_claimed());
        }
#endif
        if (err == ESP_OK) {
            err = cp_ui_ext_enable(true);
            if (err != ESP_OK) {
                close_external_display();
            }
        }
        if (err != ESP_OK) {
            ESP_LOGW("clawputer", "External display unavailable: %s", esp_err_to_name(err));
            return false;
        }
        cp_qjs_reserve_ext_lcd_pins(true);
    } else {
        close_external_display();
    }
    *world = next;
    sync_watch_world(world);
    return true;
}

static void poll_watch(cp_world_t *w) {
    if (!g_watch || watch_now_ms() < g_watch_poll_at) {
        return;
    }
    int blocked = w->pin_blocked_count;
    uint32_t delay_ms = cp_qjs_watch_poll(&g_watch);
    if (!g_watch) {
        if (!g_watch_result.ok) {
            cp_ui_notify(CP_NOTIFY_ERR,
                         g_watch_result.timed_out ? "WATCH TIMED OUT" : "WATCH FAILED");
        }
        notify_pin_guard(w, blocked);
        sync_watch_world(w);
        emit_watch_result();
        return;
    }
    notify_pin_guard(w, blocked);
    /* Let the UART task and idle watchdog run when JS keeps producing immediate jobs. */
    g_watch_poll_at = watch_now_ms() + (delay_ms ? delay_ms : 1u);
}

static bool apply_ui_event(cp_world_t *w, cp_event_kind_t kind) {
    if (!cp_apply(w, (cp_event_t){kind, 0, 0})) {
        return false;
    }
    sync_watch_world(w);
    return true;
}

static bool toggle_signage(cp_world_t *w) {
    if (cp_wifi_menu_text() || cp_endpoint_menu_text() ||
        !cp_apply(w, (cp_event_t){CP_EV_TOGGLE_SIGNAGE, 0, 0})) {
        return false;
    }
    cp_books_leave_reader();
    sync_watch_world(w);
    return true;
}

static bool toggle_music_hud(cp_world_t *w) {
    cp_apply(w, (cp_event_t){CP_EV_TOGGLE_MUSIC_HUD, 0, 0});
    if (w->music_hud && w->music == CP_MUSIC_STOPPED && cp_music_selected()) {
        if (!cp_apply(w, (cp_event_t){CP_EV_MUSIC_PLAY, 0, 0})) {
            cp_ui_notify(CP_NOTIFY_WARN, "PLAYBACK MEMORY BUSY");
        }
    }
    sync_watch_world(w);
    return true;
}

static bool finish_probe_action(cp_world_t *w, bool handled) {
    if (handled && w->probes_active == 0 && g_watch) {
        cp_qjs_watch_stop(&g_watch);
        sync_watch_world(w);
        emit_watch_result();
    }
    return handled;
}

static bool apply_picker_event(cp_world_t *w, cp_event_t ev) {
    const cp_xmb_setting_t *setting = cp_xmb_setting(g_xmb.picker);
    cp_world_t next = *w;
    int selection = ev.kind == CP_EV_PREVIEW_SETTING ? ev.arg0 : w->preview_value;
    if (!setting || selection < 0 || selection >= setting->count || !cp_apply(&next, ev)) {
        return false;
    }
#ifndef CONFIG_CLAWPUTER_QEMU
    if (g_xmb.picker == CP_XMB_PICK_BRIGHTNESS && ev.kind != CP_EV_COMMIT_SETTING) {
        int brightness = ev.kind == CP_EV_CANCEL_SETTING ? g_xmb.brightness : selection;
        if (cp_ui_set_backlight(cp_xmb_brightness_percent(brightness)) != ESP_OK) {
            return false;
        }
    }
#endif
    if (ev.kind == CP_EV_COMMIT_SETTING) {
        if (g_xmb.picker == CP_XMB_PICK_SCENE &&
            !cp_apply(&next, (cp_event_t){CP_EV_SET_SCENE, selection, 0})) {
            return false;
        }
        if (g_xmb.picker == CP_XMB_PICK_GUARD &&
            !cp_apply(&next, (cp_event_t){CP_EV_SET_GUARD, selection, 0})) {
            return false;
        }
        if (!save_device_setting(g_xmb.picker, (uint8_t)selection)) {
            return false;
        }
        if (g_xmb.picker == CP_XMB_PICK_BRIGHTNESS) {
            g_xmb.brightness = selection;
        } else if (g_xmb.picker == CP_XMB_PICK_TIME) {
            g_xmb.time_manual = selection != 0;
        }
        char message[72];
        snprintf(message, sizeof(message), "%s: %s", setting->title, setting->options[selection]);
        cp_ui_notify(CP_NOTIFY_OK, message);
    }
    if (ev.kind != CP_EV_PREVIEW_SETTING) {
        g_xmb.picker = CP_XMB_UNAVAILABLE;
    }
    *w = next;
    return true;
}

static bool apply_volume_event(cp_world_t *w, cp_event_t ev) {
    cp_world_t next = *w;
    uint8_t volume = cp_music_state()->volume;
    bool commit = ev.kind == CP_EV_COMMIT_SETTING;
    if (commit && !cp_apply(&next, (cp_event_t){CP_EV_PREVIEW_SETTING, volume, 0})) {
        return false;
    }
    if (!cp_apply(&next, ev) || (commit && !save_device_setting(CP_XMB_PICK_VOLUME, volume))) {
        return false;
    }
    *w = next;
    if (ev.kind == CP_EV_PREVIEW_SETTING) {
        cp_music_set_volume((uint8_t)ev.arg0);
    } else {
        cp_music_volume_end(commit);
    }
    return true;
}

static bool handle_picker_key(cp_world_t *w, cp_key_t key) {
    bool volume = cp_music_state()->editing_volume;
    const cp_xmb_setting_t *setting = cp_xmb_setting(g_xmb.picker);
    cp_event_t ev;
    if (key == CP_KEY_UP || key == CP_KEY_DOWN) {
        int step = key == CP_KEY_UP ? -1 : 1;
        int value;
        if (volume) {
            value = cp_music_state()->volume - step * 10;
            value = value < 0 ? 0 : value > 100 ? 100 : value;
        } else {
            value = (w->preview_value + setting->count + step) % setting->count;
        }
        ev = (cp_event_t){CP_EV_PREVIEW_SETTING, value, 0};
    } else if (key == CP_KEY_ENTER) {
        ev = (cp_event_t){CP_EV_COMMIT_SETTING, 0, 0};
    } else if (key == CP_KEY_BACK || key == CP_KEY_LEFT) {
        ev = (cp_event_t){CP_EV_CANCEL_SETTING, 0, 0};
    } else {
        return false;
    }
    if (!(volume ? apply_volume_event(w, ev) : apply_picker_event(w, ev))) {
        return false;
    }
    sync_watch_world(w);
    return true;
}

static bool begin_picker(cp_world_t *w, cp_xmb_action_t action) {
    cp_world_t next = *w;
    int current = cp_xmb_setting_current(&g_xmb, w, action);
    if (!cp_apply(&next, (cp_event_t){CP_EV_BEGIN_SETTING_EDIT, CP_EDIT_PICKING, 0}) ||
        !cp_apply(&next, (cp_event_t){CP_EV_PREVIEW_SETTING, current, 0})) {
        return false;
    }
    *w = next;
    g_xmb.picker = action;
    sync_watch_world(w);
    return true;
}

static bool handle_zclaw_menu_key(cp_world_t *w, cp_key_t key) {
    if (key == CP_KEY_ENTER) {
        cp_xmb_action_t action = cp_xmb_zclaw_items[g_xmb.zclaw_item].action;
        if (action == CP_XMB_OPEN_ENDPOINTS && w->setting_edit == CP_EDIT_NONE) {
            cp_endpoint_menu_open(w);
            return true;
        }
        return cp_xmb_setting(action) && begin_picker(w, action);
    }
    if (key == CP_KEY_BACK || key == CP_KEY_LEFT) {
        g_xmb.zclaw_menu = false;
    } else if (key == CP_KEY_UP || key == CP_KEY_DOWN) {
        int step = key == CP_KEY_UP ? -1 : 1;
        g_xmb.zclaw_item =
            (g_xmb.zclaw_item + CP_XMB_ZCLAW_ITEM_COUNT + step) % CP_XMB_ZCLAW_ITEM_COUNT;
    } else {
        return false;
    }
    cp_ui_sync(w, &g_note, g_xmb);
    return true;
}

static bool run_note_cell(cp_world_t *w, int index, bool run_down) {
    cp_qjs_result_t result = {0};
    bool handled = false;
    bool ok = false;
    if (run_down && index >= 0) {
        while (index < g_note.count && !cp_note_is_code_cell(&g_note.cells[index]))
            index++;
    }
    if (index >= 0 && index < g_note.count && cp_note_is_code_cell(&g_note.cells[index])) {
        cp_music_prepare_qjs(w, CP_QJS_NOTE);
        cp_ui_prepare_qjs(w, CP_QJS_NOTE);
        int blocked = w->pin_blocked_count;
        cp_music_note_cue(CP_CUE_START);
        ok = cp_note_eval_cell(&g_note, w, index, run_down, NULL, &result);
        cp_music_note_cue(ok ? CP_CUE_SUCCESS : CP_CUE_ERROR);
        if (result.rejected_by_core)
            cp_ui_notify(CP_NOTIFY_WARN, "JS BUSY");
        else
            index = g_note.cursor;
        handled = !result.rejected_by_core;
        notify_pin_guard(w, blocked);
        sync_watch_world(w);
    }
    emit_note_eval(index, ok, handled ? &result : NULL, &g_note, w);
    return handled;
}

static bool save_note(cp_world_t *w, const char *path, bool keyboard) {
    bool ok = cp_storage_ready() && cp_note_save_file(&g_note, path);
    if (strcmp(path, g_note_path) == 0) {
        g_note.save_failed = !ok;
        if (ok) {
            g_note.dirty = false;
        }
        cp_ui_sync(w, &g_note, g_xmb);
    }
    if (keyboard) {
        cp_ui_notify_note_save(ok);
    } else {
        cp_ui_notify(ok ? CP_NOTIFY_OK : CP_NOTIFY_ERR, ok ? "NOTE SAVED" : "NOTE SAVE FAILED");
    }
    return ok;
}

static bool sd_note_destination(const char *path, char *destination, size_t size) {
    const char *base = strrchr(path, '/') + 1;
    const size_t stem = (size_t)(strrchr(base, '.') - base);
    for (unsigned suffix = 1; suffix <= 99; suffix++) {
        char name[32];
        snprintf(name, sizeof(name), "sd-%.*s-%u", (int)(stem > 23 ? 23 : stem), base, suffix);
        if (!cp_storage_note_path(name, destination, size)) {
            return false;
        }
        struct stat info;
        if (stat(destination, &info) != 0) {
            return errno == ENOENT;
        }
    }
    return false;
}

static bool open_note_from_shelf(cp_world_t *w, const char *path, bool from_sd) {
    const cp_event_t enter = {CP_EV_OPEN_NOTE, 0, 0};
    if (!cp_can(w, enter) || !cp_storage_ready()) {
        return false;
    }
    if ((g_note.dirty || g_note.save_failed) && !save_note(w, g_note_path, true)) {
        return false;
    }
    char destination[sizeof(g_note_path)];
    if (from_sd) {
        if (!sd_note_destination(path, destination, sizeof(destination))) {
            return false;
        }
    } else {
        if (strlen(path) >= sizeof(destination)) {
            return false;
        }
        memcpy(destination, path, strlen(path) + 1);
    }

    if (!cp_note_load_file(&g_note, w, path)) {
        struct stat info;
        if (from_sd || strcmp(path, CP_STORAGE_NOTES_DIR "/default.cpnote") ||
            stat(path, &info) == 0 || errno != ENOENT) {
            return false;
        }
        cp_note_reset_session(&g_note);
        cp_note_init(&g_note);
        w->note_cells = g_note.count;
        w->note_cursor = g_note.cursor;
    }
    memcpy(g_note_path, destination, strlen(destination) + 1);
    if (from_sd) {
        cp_ui_notify(CP_NOTIFY_INFO, "SD EDITS SAVE TO DEVICE");
    }
    return cp_apply(w, enter);
}

static bool note_has_preedit(void) {
    size_t length = 0;
    ime_preedit(&g_ime, &length);
    return length > 0 || ime_cand_count(&g_ime) > 0;
}

static ime_disp_t feed_note_ime(cp_key_event_t event) {
    static const char *const tokens[] = {
        [CP_KEY_LEFT] = "left",    [CP_KEY_RIGHT] = "right",       [CP_KEY_UP] = "up",
        [CP_KEY_DOWN] = "down",    [CP_KEY_BACK] = "esc",          [CP_KEY_NOTE_HOME] = "home",
        [CP_KEY_NOTE_END] = "end", [CP_KEY_NOTE_CELL_UP] = "pgup", [CP_KEY_NOTE_CELL_DOWN] = "pgdn",
    };
    if (event.key == CP_KEY_NOTE_IME) {
        return ime_feed(&g_ime, "\0ime", 4);
    }
    if (!ime_on(&g_ime)) {
        return IME_PASS;
    }
    if (event.text) {
        return ime_feed(&g_ime, &event.text, 1);
    }
    switch (event.key) {
    case CP_KEY_ENTER:
        return ime_feed(&g_ime, "\n", 1);
    case CP_KEY_ERASE:
        return ime_feed(&g_ime, "\b", 1);
    case CP_KEY_TAB:
        return note_has_preedit() ? ime_feed(&g_ime, "\t", 1) : IME_PASS;
    default:
        break;
    }
    if (event.key < sizeof(tokens) / sizeof(tokens[0]) && tokens[event.key]) {
        char input[6] = {0};
        size_t length = strlen(tokens[event.key]);
        memcpy(input + 1, tokens[event.key], length);
        return ime_feed(&g_ime, input, 1 + length);
    }
    return IME_PASS;
}

static bool handle_note_key(cp_world_t *w, cp_key_event_t event) {
    cp_key_t key = event.key;
    bool changed;
    if (event.text) {
        changed = cp_note_insert_at_caret(&g_note, &event.text, 1);
    } else if (key == CP_KEY_UP || key == CP_KEY_DOWN) {
        changed = cp_note_move_caret(&g_note, w, 0, key == CP_KEY_UP ? -1 : 1);
    } else if (key == CP_KEY_LEFT || key == CP_KEY_RIGHT) {
        changed = cp_note_move_caret(&g_note, w, key == CP_KEY_LEFT ? -1 : 1, 0);
    } else if (key == CP_KEY_NOTE_HOME || key == CP_KEY_NOTE_END) {
        changed = cp_note_caret_line_edge(&g_note, key == CP_KEY_NOTE_END);
    } else if (key == CP_KEY_NOTE_CELL_UP || key == CP_KEY_NOTE_CELL_DOWN) {
        changed = cp_note_move_cursor(&g_note, w, key == CP_KEY_NOTE_CELL_UP ? -1 : 1);
    } else if (key == CP_KEY_ENTER) {
        changed = cp_note_insert_at_caret(&g_note, "\n", 1);
    } else if (key == CP_KEY_ERASE) {
        changed = cp_note_erase_at_caret(&g_note);
    } else if (key == CP_KEY_NOTE_NEW) {
        changed = cp_note_add_cell(&g_note, w, "") >= 0;
        if (!changed)
            cp_ui_notify(CP_NOTIFY_WARN, "NOTE FULL");
    } else if (key == CP_KEY_NOTE_RESET) {
        cp_note_reset_session(&g_note);
        sync_watch_world(w);
        cp_ui_notify(CP_NOTIFY_OK, "JS RESET");
        return true;
    } else if (key == CP_KEY_NOTE_NAMES) {
        cp_note_next_name(&g_note);
        changed = true;
    } else if (key == CP_KEY_NOTE_RUN || key == CP_KEY_NOTE_RUN_NEXT) {
        return run_note_cell(w, g_note.cursor, key == CP_KEY_NOTE_RUN_NEXT);
    } else {
        return false;
    }
    if (changed) {
        cp_ui_sync(w, &g_note, g_xmb);
    }
    return changed;
}

static bool handle_key(cp_world_t *w, cp_key_event_t event) {
    if (cp_ui_remote_note_key(event.key)) {
        return true;
    }
    if (event.key == CP_KEY_FN_ENTER) {
        event.key =
            w->screen == CP_SCREEN_NOTE && !w->music_hud ? CP_KEY_NOTE_RUN_NEXT : CP_KEY_ENTER;
    }
    cp_key_t key = event.key;
    if (key == CP_KEY_EXT_LCD) {
        return toggle_external_display(w);
    }
    if (key == CP_KEY_MUSIC) {
        return toggle_music_hud(w);
    }
    if (w->screen == CP_SCREEN_AGENT && (event.text == 'n' || event.text == 'N')) {
        return apply_ui_event(w, CP_EV_OPEN_NOTE);
    }
    if (w->screen == CP_SCREEN_NOTE && !w->music_hud) {
        ime_disp_t disp = feed_note_ime(event);
        bool applied = true;
        if (disp == IME_TEXT) {
            size_t length = 0;
            const char *text = ime_text(&g_ime, &length);
            applied = length == 0 || cp_note_insert_at_caret(&g_note, text, length);
            if (applied) {
                cp_ui_sync(w, &g_note, g_xmb);
            } else {
                cp_ui_notify(CP_NOTIFY_WARN, "NOTE CELL FULL");
            }
        }
        if (ime_on(&g_ime) && ime_mode(&g_ime) == SKK_MODE_ASCII) {
            ime_set_on(&g_ime, false);
        }
        if (ime_view(&g_ime)) {
            sync_ime_to_ui();
        }
        if (disp != IME_PASS) {
            return applied;
        }
    }
    if (key == CP_KEY_TAB) {
        return toggle_signage(w);
    }
    if (w->screen == CP_SCREEN_NOTE &&
        (key == CP_KEY_NOTE_NEW || key == CP_KEY_NOTE_RESET || key == CP_KEY_NOTE_SAVE ||
         key == CP_KEY_NOTE_RUN || key == CP_KEY_NOTE_RUN_NEXT) &&
        note_has_preedit()) {
        cp_ui_notify(CP_NOTIFY_WARN, "FINISH CONVERSION");
        return false;
    }
    if (w->screen == CP_SCREEN_NOTE && key == CP_KEY_NOTE_SAVE) {
        return save_note(w, g_note_path, true);
    }
    bool music_keys = w->music_hud && !cp_wifi_menu_text() && !cp_endpoint_menu_text();
    const cp_ui_books_t *shelf = cp_books_state();
    if ((music_keys || (w->screen == CP_SCREEN_HOME && shelf->shelf && shelf->music)) &&
        (event.text == '-' || event.text == '=' || event.text == '+')) {
        int volume = cp_music_state()->volume + (event.text == '-' ? -5 : 5);
        cp_music_set_volume((uint8_t)(volume < 0 ? 0 : volume > 100 ? 100 : volume));
        return true;
    }
    if (music_keys) {
        if (key == CP_KEY_BACK) {
            return toggle_music_hud(w);
        }
        if (key == CP_KEY_ENTER || event.text == ' ') {
            bool start = w->music == CP_MUSIC_STOPPED;
            if (start && !cp_music_selected()) {
                return false;
            }
            bool applied = apply_ui_event(w, start ? CP_EV_MUSIC_PLAY : CP_EV_MUSIC_STOP);
            return applied && (!start || w->music == CP_MUSIC_PLAYING);
        }
        return cp_music_key(w, key);
    }
    if (w->screen == CP_SCREEN_SIGNAGE) {
        if (key == CP_KEY_LEFT || key == CP_KEY_RIGHT) {
            cp_ui_turn_avatar(key == CP_KEY_RIGHT);
            return true;
        }
        return key == CP_KEY_BACK && toggle_signage(w);
    }
    if (cp_endpoint_menu_visible()) {
        return cp_endpoint_menu_key(w, event);
    }
    if (cp_wifi_menu_visible()) {
        if (!cp_wifi_menu_text()) {
            event.text = '\0';
        }
        bool handled = cp_wifi_menu_key(w, event, watch_now_ms());
        if (handled) {
            sync_watch_world(w);
        }
        return handled;
    }
    if (cp_books_visible()) {
        const cp_ui_books_t *books = cp_books_state();
        if ((books->shelf && w->screen == CP_SCREEN_HOME) ||
            (books->reading && w->screen == CP_SCREEN_EPUB)) {
            cp_screen_t previous_screen = w->screen;
            bool handled = cp_books_key(w, key, open_note_from_shelf);
            if (handled || w->screen != previous_screen) {
                sync_watch_world(w);
            }
            return handled;
        }
        cp_books_close();
    }
    if (w->setting_edit == CP_EDIT_PICKING &&
        (cp_xmb_setting(g_xmb.picker) || cp_music_state()->editing_volume)) {
        return handle_picker_key(w, key);
    }
    if (g_xmb.zclaw_menu) {
        return handle_zclaw_menu_key(w, key);
    }
    if (w->screen == CP_SCREEN_NOTE && (key != CP_KEY_BACK || event.text)) {
        return handle_note_key(w, event);
    }
    if (key == CP_KEY_BACK) {
        if (w->screen == CP_SCREEN_NOTE && (g_note.dirty || g_note.save_failed) &&
            !save_note(w, g_note_path, true)) {
            return false;
        }
        bool was_note = w->screen == CP_SCREEN_NOTE;
        if (was_note)
            cp_note_reset_session(&g_note);
        bool applied = apply_ui_event(w, CP_EV_GO_BACK);
        if (applied && was_note) {
            cp_media_leave_note();
        }
        if (applied && was_note && ime_on(&g_ime)) {
            ime_set_on(&g_ime, false);
            sync_ime_to_ui();
        }
        return applied;
    }
    if (w->screen == CP_SCREEN_HW) {
        return finish_probe_action(w, cp_hw_key(w, key, watch_now_ms()));
    }
    if (w->screen != CP_SCREEN_HOME) {
        return false;
    }
    if (cp_xmb_move(&g_xmb, key)) {
        cp_ui_gaze_at(key);
        cp_ui_sync(w, &g_note, g_xmb);
        return true;
    }
    const cp_xmb_item_t *item = &cp_xmb_categories[g_xmb.category].items[g_xmb.item];
    if (key != CP_KEY_ENTER) {
        return false;
    }
    if (item->action == CP_XMB_OPEN_BOOKS && w->setting_edit == CP_EDIT_NONE) {
        cp_books_open_shelf();
        return true;
    }
    if (item->action == CP_XMB_OPEN_SCREEN && item->open_event == CP_EV_OPEN_NOTE &&
        cp_can(w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0})) {
        cp_media_open_notes();
        return true;
    }
    if (item->action == CP_XMB_OPEN_MUSIC && w->setting_edit == CP_EDIT_NONE) {
        cp_media_open_music();
        return true;
    }
    if (item->action == CP_XMB_PICK_VOLUME) {
        return cp_music_volume_begin(w);
    }
    if (item->action == CP_XMB_OPEN_WIFI) {
        if (w->setting_edit != CP_EDIT_NONE) {
            return false;
        }
        cp_wifi_menu_open(w);
        return true;
    }
    if (item->action == CP_XMB_OPEN_ZCLAW && w->setting_edit == CP_EDIT_NONE) {
        g_xmb.zclaw_menu = true;
        g_xmb.zclaw_item = 0;
        cp_ui_sync(w, &g_note, g_xmb);
        return true;
    }
    if (item->action == CP_XMB_SCAN_I2C) {
        bool handled = cp_hw_scan_once(w);
        sync_watch_world(w);
        return handled;
    }
    if (item->action == CP_XMB_TOGGLE_ADC_PROBE) {
        bool handled = finish_probe_action(w, cp_hw_toggle(w, CP_HW_ADC, watch_now_ms()));
        cp_ui_invalidate_all();
        return handled;
    }
    if (item->action == CP_XMB_TEST_PIN_GUARD) {
        bool pass = cp_hw_test_guard(w);
        sync_watch_world(w);
        return pass;
    }
    if (cp_xmb_setting(item->action)) {
        return begin_picker(w, item->action);
    }
    return item->action == CP_XMB_OPEN_SCREEN && apply_ui_event(w, item->open_event);
}

#ifdef CONFIG_CLAWPUTER_QEMU
static cp_key_event_t parse_emu_key(const char *line) {
    static const char *const names[] = {
        [CP_KEY_LEFT] = "LEFT",
        [CP_KEY_RIGHT] = "RIGHT",
        [CP_KEY_UP] = "UP",
        [CP_KEY_DOWN] = "DOWN",
        [CP_KEY_ENTER] = "ENTER",
        [CP_KEY_BACK] = "BACK",
        [CP_KEY_TAB] = "TAB",
        [CP_KEY_MUSIC] = "MUSIC",
        [CP_KEY_ERASE] = "ERASE",
        [CP_KEY_EXT_LCD] = "EXT_LCD",
        [CP_KEY_NOTE_NAMES] = "NAMES",
        [CP_KEY_NOTE_NEW] = "NEW",
        [CP_KEY_NOTE_RESET] = "JSRESET",
        [CP_KEY_NOTE_RUN] = "RUN",
        [CP_KEY_NOTE_RUN_NEXT] = "RUNNEXT",
        [CP_KEY_NOTE_HOME] = "HOME",
        [CP_KEY_NOTE_END] = "END",
        [CP_KEY_NOTE_CELL_UP] = "JUMPUP",
        [CP_KEY_NOTE_CELL_DOWN] = "JUMPDN",
        [CP_KEY_NOTE_SAVE] = "SAVE",
        [CP_KEY_NOTE_IME] = "IME",
        [CP_KEY_FN_ENTER] = "FNENTER",
        [CP_KEY_PC_NOTE] = "PCNOTE",
    };
    char name[8];
    char extra;
    int value;
    if (sscanf(line, "KEY CHAR %d %c", &value, &extra) == 1 && value >= 32 && value <= 126) {
        return (cp_key_event_t){.text = (char)value};
    }
    if (sscanf(line, "%*s %7s %c", name, &extra) == 1) {
        for (size_t key = CP_KEY_LEFT; key < sizeof(names) / sizeof(names[0]); key++) {
            if (strcmp(name, names[key]) == 0) {
                return (cp_key_event_t){.key = (cp_key_t)key};
            }
        }
    }
    return (cp_key_event_t){0};
}
#endif

static void handle_line(cp_world_t *w, char *line) {
    static char js_source[4096];
    char cmd[32] = {0};
    int a0 = 0;
    int a1 = 0;
    int n = sscanf(line, "%31s %d %d", cmd, &a0, &a1);
    if (n <= 0) {
        return;
    }
    if (strcmp(cmd, "PING") == 0 || strcmp(cmd, "STATE") == 0) {
        emit_state("state", true, w);
        return;
    }
    if (strcmp(cmd, "CAPTURE_MAIN") == 0) {
        printf("CPJSON:{\"tag\":\"CAPTURE_BEGIN\",\"screen\":\"%s\",\"width\":%u,\"height\":%u}\n",
               screen_name(w->screen), CP_UI_WIDTH, CP_UI_HEIGHT);
        bool ok = fflush(stdout) == 0 && !ferror(stdout);
        esp_err_t err = ok ? cp_ui_capture_main(capture_strip, &ok) : ESP_FAIL;
        printf("CPJSON:{\"tag\":\"CAPTURE_END\",\"ok\":%s,\"error\":\"%s\"}\n",
               ok && err == ESP_OK ? "true" : "false", esp_err_to_name(ok ? err : ESP_FAIL));
        fflush(stdout);
        return;
    }
    if (strcmp(cmd, "DISPLAY_STATE") == 0) {
        const esp_app_desc_t *app = esp_app_get_description();
        static const char hex[] = "0123456789abcdef";
        char fingerprint[2 * sizeof(app->app_elf_sha256) + 1];
        for (size_t i = 0; i < sizeof(app->app_elf_sha256); i++) {
            uint8_t byte = app->app_elf_sha256[i];
            fingerprint[2 * i] = hex[byte >> 4];
            fingerprint[2 * i + 1] = hex[byte & 15u];
        }
        fingerprint[sizeof(fingerprint) - 1] = '\0';
        char version[65];
        json_escape(app->version, version, sizeof(version));
#ifdef CONFIG_CLAWPUTER_QEMU
        const char *panel = "emulated";
        const cp_ui_msp2807_stats_t external = {0};
#else
        const char *panel = "st7789";
        const cp_ui_msp2807_stats_t external = cp_ui_msp2807_stats();
#endif
        char clock[12];
        cp_ui_clock_text(clock);
        printf("CPJSON:{\"tag\":\"DISPLAY_STATE\",\"version\":\"%s\",\"elf_sha256\":\"%s\","
               "\"transport\":\"%s\","
               "\"panel\":\"%s\",\"display_init\":\"%s\",\"keyboard_init\":\"%s\","
               "\"ext_lcd\":%s,\"jp_font\":%s,\"brightness\":%u,\"screen\":\"%s\","
               "\"clock\":\"%s\",\"ext_write_hz\":%u,\"ext_frames\":%u,\"ext_bands\":%u,"
               "\"ext_spi_us\":%llu}\n",
               version, fingerprint, console_transport, panel, esp_err_to_name(display_init_result),
               esp_err_to_name(keyboard_init_result), w->ext_lcd ? "true" : "false",
               cp_ui_has_jp_font() ? "true" : "false",
               cp_xmb_brightness_percent(selected_setting(w, CP_XMB_PICK_BRIGHTNESS)),
               screen_name(w->screen), clock, external.write_hz, external.frames, external.bands,
               (unsigned long long)external.spi_us);
        fflush(stdout);
        return;
    }
    if (strcmp(cmd, "NOTICE_STATE") == 0) {
        const cp_ui_notice_t *notice = cp_ui_notice();
        char escaped[6 * CP_UI_NOTICE_MAX_BYTES + 1];
        json_escape(notice->text, escaped, sizeof(escaped));
        printf("CPJSON:{\"tag\":\"NOTICE_STATE\",\"level\":%d,\"offset_y\":%d,\"text\":\"%s\"}\n",
               notice->level, notice->offset_y, escaped);
        fflush(stdout);
        return;
    }
    if (strcmp(cmd, "HW_STATE") == 0) {
        const cp_ui_hardware_t *view = cp_hw_state();
        const cp_ui_probe_t *adc = &view->probes[CP_HW_ADC];
        const cp_ui_probe_t *i2c = &view->probes[CP_HW_I2C];
        const cp_ui_probe_t *pir = &view->probes[CP_HW_PIR];
        char adc_out[6 * sizeof(adc->result) + 1];
        char i2c_out[6 * sizeof(i2c->result) + 1];
        char pir_out[6 * sizeof(pir->result) + 1];
        json_escape(adc->result, adc_out, sizeof(adc_out));
        json_escape(i2c->result, i2c_out, sizeof(i2c_out));
        json_escape(pir->result, pir_out, sizeof(pir_out));
        printf("CPJSON:{\"tag\":\"HW_STATE\",\"selected\":%u,"
               "\"adc\":{\"active\":%s,\"result\":\"%s\",\"ms\":%u},"
               "\"i2c\":{\"active\":%s,\"result\":\"%s\",\"ms\":%u},"
               "\"pir\":{\"active\":%s,\"result\":\"%s\",\"ms\":%u}}\n",
               view->selected, adc->active ? "true" : "false", adc_out, (unsigned)adc->elapsed_ms,
               i2c->active ? "true" : "false", i2c_out, (unsigned)i2c->elapsed_ms,
               pir->active ? "true" : "false", pir_out, (unsigned)pir->elapsed_ms);
        fflush(stdout);
        return;
    }
#ifdef CONFIG_CLAWPUTER_QEMU
    if (strcmp(cmd, "KEY") == 0) {
        emit_state("KEY", handle_key(w, parse_emu_key(line)), w);
        return;
    }
#endif
    if (strcmp(cmd, "RESET") == 0) {
        bool active = g_watch != NULL;
        cp_qjs_watch_stop(&g_watch);
        cp_note_reset_session(&g_note);
        cp_wifi_menu_reset();
        cp_books_close();
        cp_music_reset(default_settings.volume);
        cp_ui_clear_notice();
        if (w->ext_lcd) {
            close_external_display();
        }
        cp_init(w);
        cp_endpoint_menu_load(w);
        w->wifi_on = cp_net_set_radio(true) == ESP_OK;
        w->wifi_connected = cp_net_connected();
        cp_note_init(&g_note);
        snprintf(g_note_path, sizeof(g_note_path), "%s/default.cpnote", CP_STORAGE_NOTES_DIR);
        g_xmb = (cp_xmb_t){0};
#ifndef CONFIG_CLAWPUTER_QEMU
        cp_ui_set_backlight(100);
#endif
        cp_hw_reset();
        sync_watch_world(w);
        if (active) {
            emit_watch_result();
        }
        cp_ui_remote_note_clear();
        emit_state("reset", true, w);
        return;
    }
    if (strcmp(cmd, "WATCH_START_B64") == 0) {
        if (g_watch || w->qjs != CP_QJS_NONE) {
            emit_state(cmd, false, w);
            return;
        }
        const char *payload = line + strlen(cmd);
        while (*payload == ' ') {
            payload++;
        }
        bool overflow = false;
        size_t length = b64_decode(payload, js_source, sizeof(js_source), &overflow);
        if (overflow || !length || memchr(js_source, '\0', length)) {
            emit_state(cmd, false, w);
            return;
        }
        cp_ui_remote_note_begin(js_source, true);
        g_watch_notify_at = 0u;
        cp_qjs_opts_t opts = {
            .timeout_ms = WATCH_TIMEOUT_MS,
            .notify = emit_watch_notification,
        };
        cp_music_prepare_qjs(w, CP_QJS_PROBE);
        cp_ui_prepare_qjs(w, CP_QJS_PROBE);
        int blocked = w->pin_blocked_count;
        g_watch = cp_qjs_watch_start(w, js_source, &opts, &g_watch_result);
        if (!g_watch) {
            cp_ui_notify(CP_NOTIFY_ERR, "WATCH COULD NOT START");
        }
        notify_pin_guard(w, blocked);
        g_watch_poll_at = 0u;
        sync_watch_world(w);
        emit_state(cmd, g_watch != NULL, w);
        if (!g_watch) {
            emit_watch_result();
        }
        return;
    }
    if (strcmp(cmd, "WATCH_STOP") == 0) {
        bool active = g_watch != NULL;
        cp_qjs_watch_stop(&g_watch);
        if (active) {
            sync_watch_world(w);
            emit_watch_result();
        }
        emit_state(cmd, active, w);
        return;
    }
    if (strcmp(cmd, "FB_ON") == 0) {
        g_fb_stream = true;
#ifdef CONFIG_CLAWPUTER_QEMU
        g_fb_animate = strcmp(line, "FB_ON STILL") != 0;
#endif
        cp_ui_ext_refresh();
        cp_ui_invalidate_all();
        emit_state("FB_ON", true, w);
        return;
    }
    if (strcmp(cmd, "FB_OFF") == 0) {
        g_fb_stream = false;
        emit_state("FB_OFF", true, w);
        return;
    }
    if (strcmp(cmd, "FRAME") == 0) {
        bool prev = g_fb_stream;
        g_fb_stream = true;
        cp_ui_invalidate_all();
        vTaskDelay(pdMS_TO_TICKS(60));
        g_fb_stream = prev;
        emit_state("FRAME", true, w);
        return;
    }
    if (strcmp(cmd, "EVAL_B64") == 0) {
        char *p = line;
        while (*p && *p != ' ') {
            p++;
        }
        while (*p == ' ') {
            p++;
        }
        bool overflow = false;
        b64_decode(p, js_source, sizeof(js_source), &overflow);
        if (overflow) {
            cp_qjs_result_t err_res;
            memset(&err_res, 0, sizeof(err_res));
            snprintf(err_res.error, sizeof(err_res.error),
                     "PayloadTooLarge: EVAL_B64 exceeds %u bytes",
                     (unsigned)(sizeof(js_source) - 1u));
            emit_qjs_eval(false, &err_res, w);
            return;
        }
        bool show_receipt = g_watch == NULL;
        if (show_receipt) {
            cp_ui_remote_note_begin(js_source, false);
        }
        if (w->screen != CP_SCREEN_NOTE) {
            cp_apply(w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0});
        }
        cp_qjs_result_t res;
        cp_music_prepare_qjs(w, CP_QJS_NOTE);
        cp_ui_prepare_qjs(w, CP_QJS_NOTE);
        int blocked = w->pin_blocked_count;
        bool ok = cp_qjs_eval(w, CP_QJS_NOTE, js_source, NULL, &res);
        notify_pin_guard(w, blocked);
        sync_watch_world(w);
        if (show_receipt) {
            cp_ui_remote_note_finish(ok, res.stdout_buf, ok ? res.value : res.error);
        }
        emit_qjs_eval(ok, &res, w);
        return;
    }
    if (strcmp(cmd, "NOTE_SET") == 0 && n >= 2) {
        /* Format: NOTE_SET <idx> <source text...> */
        char *p = line;
        while (*p && *p != ' ') {
            p++;
        }
        while (*p == ' ') {
            p++;
        }
        while (*p && *p != ' ') {
            p++;
        }
        if (*p == ' ') {
            p++;
        }
        while (g_note.count <= a0 && g_note.count < CP_NOTE_MAX_CELLS) {
            if (cp_note_add_cell(&g_note, w, "") < 0) {
                break;
            }
        }
        bool ok = cp_note_set_cell(&g_note, a0, p);
        cp_ui_sync(w, &g_note, g_xmb);
        emit_state("NOTE_SET", ok, w);
        return;
    }
    if (strcmp(cmd, "NOTE_SET_B64") == 0 && n >= 2) {
        /* Format: NOTE_SET_B64 <idx> <base64_utf8> */
        char *p = line;
        while (*p && *p != ' ') {
            p++;
        }
        while (*p == ' ') {
            p++;
        }
        while (*p && *p != ' ') {
            p++;
        }
        while (*p == ' ') {
            p++;
        }
        char decoded[CP_NOTE_MAX_SOURCE];
        bool overflow = false;
        b64_decode(p, decoded, sizeof(decoded), &overflow);
        while (g_note.count <= a0 && g_note.count < CP_NOTE_MAX_CELLS) {
            if (cp_note_add_cell(&g_note, w, "") < 0) {
                break;
            }
        }
        bool ok = !overflow && cp_note_set_cell(&g_note, a0, decoded);
        cp_ui_sync(w, &g_note, g_xmb);
        emit_state("NOTE_SET_B64", ok, w);
        return;
    }
    if (strcmp(cmd, "NOTE_SAVE") == 0) {
        char name[32] = "default";
        (void)sscanf(line, "%*31s %31s", name);
        char path[64];
        bool ok = cp_storage_note_path(name, path, sizeof(path)) && save_note(w, path, false);
        size_t total_b = 0u;
        size_t used_b = 0u;
        (void)cp_storage_info(&total_b, &used_b);
        printf("CPJSON:{\"tag\":\"NOTE_SAVE\",\"applied\":%s,\"name\":\"%s\","
               "\"fs_used\":%u,\"fs_total\":%u,\"note_cells\":%d,\"safety\":%s}\n",
               ok ? "true" : "false", name, (unsigned)used_b, (unsigned)total_b, g_note.count,
               cp_safety_ok(w) ? "true" : "false");
        fflush(stdout);
        return;
    }
    if (strcmp(cmd, "NOTES_LIST") == 0) {
        bool ok = w->screen == CP_SCREEN_HOME && w->setting_edit == CP_EDIT_NONE;
        if (ok) {
            cp_media_open_notes();
            if (n >= 2 && a0 == 1) {
                ok = cp_media_open_notes_sd();
            }
        }
        emit_state("NOTES_LIST", ok, w);
        return;
    }
    if (strcmp(cmd, "NOTE_LOAD") == 0) {
        char name[32] = "default";
        (void)sscanf(line, "%*31s %31s", name);
        char path[64];
        bool ok = cp_storage_ready() && cp_storage_note_path(name, path, sizeof(path)) &&
                  cp_note_load_file(&g_note, w, path);
        if (ok) {
            snprintf(g_note_path, sizeof(g_note_path), "%s", path);
            cp_ui_sync(w, &g_note, g_xmb);
        }
        char esc0[128] = "";
        if (ok && g_note.count > 0) {
            json_escape(g_note.cells[0].source, esc0, sizeof(esc0));
        }
        printf("CPJSON:{\"tag\":\"NOTE_LOAD\",\"applied\":%s,\"name\":\"%s\","
               "\"note_cells\":%d,\"note_cursor\":%d,\"cell0\":\"%s\",\"safety\":%s}\n",
               ok ? "true" : "false", name, g_note.count, g_note.cursor, esc0,
               cp_safety_ok(w) ? "true" : "false");
        fflush(stdout);
        return;
    }
    if (strcmp(cmd, "IME_TOGGLE") == 0) {
        (void)ime_feed(&g_ime, "\0ime", 4u);
        sync_ime_to_ui();
        emit_state("IME_TOGGLE", true, w);
        return;
    }
    if (strcmp(cmd, "IME_KEY") == 0) {
        char *p = line;
        while (*p && *p != ' ') {
            p++;
        }
        if (*p == ' ') {
            p++;
        }
        char committed[128] = "";
        size_t comm_len = 0u;
        for (size_t k = 0u; p[k] != '\0'; k++) {
            ime_disp_t d = ime_feed(&g_ime, &p[k], 1u);
            if (d == IME_TEXT) {
                size_t tlen = 0u;
                const char *txt = ime_text(&g_ime, &tlen);
                if (txt && tlen > 0u) {
                    cp_note_append_text(&g_note, g_note.cursor, txt, tlen);
                    size_t room = sizeof(committed) - 1u - comm_len;
                    size_t cpy = tlen < room ? tlen : room;
                    memcpy(committed + comm_len, txt, cpy);
                    comm_len += cpy;
                    committed[comm_len] = '\0';
                }
            } else if (d == IME_PASS) {
                cp_note_append_text(&g_note, g_note.cursor, &p[k], 1u);
            }
        }
        cp_ui_sync(w, &g_note, g_xmb);
        sync_ime_to_ui();
        size_t pre_len = 0u;
        const char *pre = ime_preedit(&g_ime, &pre_len);
        char esc_pre[128];
        char esc_comm[128];
        char esc_cell[256];
        json_escape(pre ? pre : "", esc_pre, sizeof(esc_pre));
        json_escape(committed, esc_comm, sizeof(esc_comm));
        json_escape(g_note.cells[g_note.cursor].source, esc_cell, sizeof(esc_cell));
        printf("CPJSON:{\"tag\":\"IME_KEY\",\"applied\":true,\"ime_on\":%s,"
               "\"preedit\":\"%s\",\"committed\":\"%s\",\"cell\":\"%s\",\"safety\":%s}\n",
               ime_on(&g_ime) ? "true" : "false", esc_pre, esc_comm, esc_cell,
               cp_safety_ok(w) ? "true" : "false");
        fflush(stdout);
        return;
    }
    if (strcmp(cmd, "NOTE_EVAL") == 0 && n >= 2) {
        run_note_cell(w, a0, n >= 3 && a1 != 0);
        return;
    }
    if (strcmp(cmd, "WIFI_SCAN") == 0) {
        cp_wifi_ap_t aps[4];
        size_t cnt = 0u;
        esp_err_t err = cp_net_scan(aps, 4u, &cnt);
        size_t free_b = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        printf("CPJSON:{\"tag\":\"WIFI_SCAN\",\"applied\":%s,\"count\":%u,\"first_ssid\":\"%s\","
               "\"heap_free\":%u,\"safety\":%s}\n",
               err == ESP_OK ? "true" : "false", (unsigned)cnt, cnt > 0u ? aps[0].ssid : "",
               (unsigned)free_b, cp_safety_ok(w) ? "true" : "false");
        fflush(stdout);
        return;
    }
    if (strcmp(cmd, "AUDIO_CODEC") == 0 && n >= 2) {
        g_codec = (a0 == 2) ? CP_CODEC_OPUS : CP_CODEC_MP3;
        bool ok = sync_audio_world(w);
        emit_state("AUDIO_CODEC", ok, w);
        return;
    }
    for (size_t i = 0; i < sizeof(EV_MAP) / sizeof(EV_MAP[0]); i++) {
        if (strcmp(cmd, EV_MAP[i].name) == 0) {
            cp_event_t ev = {EV_MAP[i].kind, a0, a1};
            if (ev.kind == CP_EV_TOGGLE_MUSIC_HUD) {
                emit_state(cmd, toggle_music_hud(w), w);
                return;
            }
            if (ev.kind == CP_EV_TOGGLE_SIGNAGE ||
                (ev.kind == CP_EV_GO_BACK && w->screen == CP_SCREEN_SIGNAGE)) {
                emit_state(cmd, toggle_signage(w), w);
                return;
            }
            if (ev.kind == CP_EV_GO_BACK || ev.kind == CP_EV_NOTE_SHARE_TO_AGENT)
                cp_note_reset_session(&g_note);
            if ((g_watch || g_note.session) && ev.kind == CP_EV_QJS_FINISH) {
                emit_state(cmd, false, w);
                return;
            }
            int blocked = w->pin_blocked_count;
            bool ok;
            if (ev.kind == CP_EV_SET_WIFI) {
                ok = cp_can(w, ev) && cp_wifi_apply_radio(w, ev.arg0 != 0);
            } else if (ev.kind == CP_EV_ADD_ENDPOINT || ev.kind == CP_EV_SELECT_ENDPOINT ||
                       ev.kind == CP_EV_DELETE_ENDPOINT) {
                ok = cp_endpoint_menu_event(w, ev);
            } else if (cp_endpoint_menu_visible() &&
                       (ev.kind == CP_EV_BEGIN_SETTING_EDIT || ev.kind == CP_EV_PREVIEW_SETTING ||
                        ev.kind == CP_EV_COMMIT_SETTING || ev.kind == CP_EV_CANCEL_SETTING)) {
                ok = false;
            } else if (ev.kind == CP_EV_TOGGLE_EXT_LCD) {
                ok = toggle_external_display(w);
                emit_state(cmd, ok, w);
                return;
            } else if (ev.kind == CP_EV_NOTE_ADD_CELL) {
                ok = cp_note_add_cell(&g_note, w, "") >= 0;
            } else if (ev.kind == CP_EV_NOTE_MOVE_CELL) {
                ok = cp_note_move_cursor(&g_note, w, ev.arg0);
            } else if (ev.kind == CP_EV_PREVIEW_SETTING || ev.kind == CP_EV_COMMIT_SETTING ||
                       ev.kind == CP_EV_CANCEL_SETTING) {
                if (cp_music_state()->editing_volume) {
                    ok = apply_volume_event(w, ev);
                } else {
                    ok = cp_xmb_setting(g_xmb.picker) ? apply_picker_event(w, ev) : cp_apply(w, ev);
                }
            } else {
                ok = cp_apply(w, ev);
            }
            if (ok && ev.kind == CP_EV_GO_BACK && cp_media_note_editor()) {
                cp_media_leave_note();
            } else if (ok && cp_books_visible() &&
                       (ev.kind == CP_EV_GO_BACK || ev.kind == CP_EV_OPEN_EPUB ||
                        (w->screen != CP_SCREEN_HOME && w->screen != CP_SCREEN_EPUB &&
                         w->screen != CP_SCREEN_SIGNAGE))) {
                cp_books_close();
            }
            if (w->screen != CP_SCREEN_HOME && w->screen != CP_SCREEN_SIGNAGE &&
                cp_wifi_menu_visible()) {
                cp_wifi_menu_reset();
            }
            if (ok && ev.kind == CP_EV_TOGGLE_PROBE && !ev.arg0) {
                cp_hw_legacy_disabled(w);
            }
            if (ok && ev.kind == CP_EV_TOGGLE_PROBE && w->probes_active == 0 && g_watch) {
                cp_qjs_watch_stop(&g_watch);
                emit_watch_result();
            }
            notify_pin_guard(w, blocked);
            sync_watch_world(w);
            emit_state(cmd, ok, w);
            return;
        }
    }
    emit_state("unknown", false, w);
}

void app_main(void) {
    esp_err_t console_err = console_start();
    if (console_err != ESP_OK) {
        ESP_LOGE("clawputer", "Console startup failed: %s", esp_err_to_name(console_err));
    }

    cp_world_t world;
    cp_init(&world);
    cp_note_init(&g_note);
    cp_audio_init(&g_audio);
    ime_init(&g_ime);
    memset(&g_skk_dict, 0, sizeof(g_skk_dict));
    int dictionary_result =
        skk_dict_open(&g_skk_dict, (skk_blob_t){cp_skk_data, cp_skk_size}, SKK_OPEN_VERIFY);
    if (dictionary_result == SKK_OK) {
        ESP_LOGI("clawputer", "Embedded SKK dictionary ready (%u bytes)", (unsigned)cp_skk_size);
    } else {
        memset(&g_skk_dict, 0, sizeof(g_skk_dict));
        ESP_LOGW("clawputer", "Embedded SKK dictionary unavailable (%d); kana only",
                 dictionary_result);
    }
    ime_attach(&g_ime, &g_skk_dict);

    if (cp_storage_init() == ESP_OK) {
        (void)cp_note_load_file(&g_note, &world, g_note_path);
    }
    world.wifi_on = world.wifi_connected = false;
    if (cp_net_init() == ESP_OK) {
        cp_wifi_restore(&world, watch_now_ms());
    }
    load_device_settings(&world);

#ifdef CONFIG_CLAWPUTER_QEMU
    keyboard_init_result = ESP_OK;
    esp_lcd_panel_handle_t panel = NULL;
    esp_err_t ui_err = cp_emu_panel_new(CP_UI_WIDTH, CP_UI_HEIGHT, emu_strip_cb, NULL, &panel);
    if (ui_err == ESP_OK) {
        ui_err = cp_ui_init(panel, NULL, false, &world, &g_note);
        if (ui_err == ESP_OK) {
            cp_ui_ext_attach(emu_strip_cb, "CPFB_EXT", false);
        }
    }
#else
    esp_err_t ui_err =
        cp_ui_start_cardputer(&world, &g_note, cp_xmb_brightness_percent(g_xmb.brightness));
    keyboard_init_result = cp_keyboard_init();
    if (keyboard_init_result != ESP_OK) {
        ESP_LOGE("clawputer", "Keyboard startup failed: %s", esp_err_to_name(keyboard_init_result));
    }
    uint64_t next_keyboard_poll = 0;
    unsigned display_misses = 0;
#endif
    display_init_result = ui_err;
    if (ui_err != ESP_OK) {
        ESP_LOGE("clawputer", "Display startup failed: %s", esp_err_to_name(ui_err));
    }
    cp_endpoint_menu_load(&world);
    cp_ui_sync(&world, &g_note, g_xmb);
    cp_hw_reset();
    cp_music_reset(saved_settings.volume);
    emit_state("ready", true, &world);

    static char buf[6000];
    size_t pos = 0;
    bool line_overflow = false;
    uint64_t next_clock_poll = 0;
    while (1) {
        poll_watch(&world);
        cp_hw_poll(&world, watch_now_ms());
        if (cp_music_service(&world)) {
            sync_watch_world(&world);
        }
        if (cp_wifi_menu_poll(&world, watch_now_ms())) {
            sync_watch_world(&world);
        }
        uint64_t now_ms = watch_now_ms();
        cp_books_poll(now_ms);
#ifdef CONFIG_CLAWPUTER_QEMU
        bool animate = g_fb_stream && g_fb_animate;
#else
        bool animate = true;
#endif
        cp_ui_poll_avatar(now_ms, animate);
        cp_ui_poll_scene(now_ms, animate);
        cp_ui_poll_notice(now_ms, animate);
        if (now_ms >= next_clock_poll) {
            next_clock_poll = now_ms + 1000;
            cp_net_time_sync(!g_xmb.time_manual);
            cp_ui_poll_clock();
#ifndef CONFIG_CLAWPUTER_QEMU
            if (world.ext_lcd && !cp_ui_msp2807_detected()) {
                if (++display_misses >= 2) {
                    toggle_external_display(&world);
                    display_misses = 0;
                }
            } else {
                display_misses = 0;
            }
#endif
        }
        uint8_t ch = 0;
        uint32_t uart_wait_ms = 50u;
#ifndef CONFIG_CLAWPUTER_QEMU
        if (keyboard_init_result == ESP_OK) {
            uint64_t now = watch_now_ms();
            if (now >= next_keyboard_poll) {
                next_keyboard_poll = now + 20;
                cp_key_event_t keys[CP_KEYBOARD_FIFO_SIZE];
                size_t count = cp_keyboard_poll(keys);
                for (size_t i = 0; i < count; i++) {
                    handle_key(&world, keys[i]);
                }
            }
            if (uart_wait_ms > 20u) {
                uart_wait_ms = 20u;
            }
        }
#endif
#ifdef CONFIG_CLAWPUTER_QEMU
        if (g_fb_stream && cp_ui_ext_poll()) {
#else
        if (cp_ui_ext_poll()) {
#endif
            uart_wait_ms = 1u;
        }
        if (g_watch) {
            uint64_t now = watch_now_ms();
            uint64_t until_poll = g_watch_poll_at > now ? g_watch_poll_at - now : 1u;
            if (until_poll < uart_wait_ms) {
                uart_wait_ms = (uint32_t)until_poll;
            }
        }
        TickType_t wait = pdMS_TO_TICKS(uart_wait_ms);
        if (console_err != ESP_OK) {
            vTaskDelay(wait ? wait : 1);
            continue;
        }
        // Drain a bounded burst so a command doesn't wait for another LCD band per byte.
        for (unsigned i = 0; i < 64; ++i) {
            if (console_read(&ch, i == 0 ? wait : 0) != 1) {
                break;
            }
            if (ch == '\n' || ch == '\r') {
                if (line_overflow) {
                    cp_qjs_result_t err_res;
                    memset(&err_res, 0, sizeof(err_res));
                    snprintf(err_res.error, sizeof(err_res.error),
                             "PayloadTooLarge: UART line exceeds %u bytes",
                             (unsigned)(sizeof(buf) - 1u));
                    emit_qjs_eval(false, &err_res, &world);
                    pos = 0;
                    line_overflow = false;
                } else if (pos > 0) {
                    buf[pos] = '\0';
                    clearerr(stdout);
                    handle_line(&world, buf);
                    pos = 0;
                }
            } else if (pos + 1 < sizeof(buf)) {
                buf[pos++] = (char)ch;
            } else {
                line_overflow = true;
            }
        }
    }
}
