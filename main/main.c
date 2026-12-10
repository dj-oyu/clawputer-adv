#include "cp_audio.h"
#include "cp_core.h"
#include "cp_net.h"
#include "cp_note.h"
#include "cp_qjs.h"
#include "cp_storage.h"
#include "cp_ui.h"
#include "ime_core.h"

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
static cp_audio_t g_audio;
static cp_audio_codec_t g_codec = CP_CODEC_MP3;
static ime_t g_ime;
static skk_dict_t g_skk_dict;
static esp_partition_mmap_handle_t g_skk_mmap = 0;
static volatile bool g_fb_stream = false;

static void emit_state(const char *tag, bool applied, const cp_world_t *w) {
    size_t free_b = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_b = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    char out[512];
    int len =
        snprintf(out, sizeof(out),
                 "CPJSON:{\"tag\":\"%s\",\"applied\":%s,\"safety\":%s,"
                 "\"heap_free\":%u,\"heap_largest\":%u,\"model_dram_kb\":%d,"
                 "\"screen\":\"%s\",\"ext_lcd\":%s,\"scene\":\"%s\","
                 "\"wifi_on\":%s,\"music\":\"%s\",\"music_hud\":%s,"
                 "\"guard\":\"%s\",\"endpoints\":%d,\"active_ep\":%d,"
                 "\"note_cells\":%d,\"note_cursor\":%d,\"probes\":%d,"
                 "\"tls\":%s,\"qjs\":%d,\"pin_blocked\":%d,"
                 "\"jp_font\":%s,\"lfs_ready\":%s,\"ime_on\":%s}\n",
                 tag, applied ? "true" : "false", cp_safety_ok(w) ? "true" : "false",
                 (unsigned)free_b, (unsigned)largest_b, cp_dram_used_kb(w), screen_name(w->screen),
                 w->ext_lcd ? "true" : "false", scene_name(w->scene), w->wifi_on ? "true" : "false",
                 music_name(w->music), w->music_hud ? "true" : "false", guard_name(w->guard),
                 w->endpoints_count, w->active_endpoint, w->note_cells, w->note_cursor,
                 w->probes_active, w->tls_active ? "true" : "false", (int)w->qjs,
                 w->pin_blocked_count, cp_ui_has_jp_font() ? "true" : "false",
                 cp_storage_ready() ? "true" : "false", ime_on(&g_ime) ? "true" : "false");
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

static void sync_ime_to_ui(void) {
    cp_ui_ime_state_t st;
    memset(&st, 0, sizeof(st));
    st.ready = ime_ready(&g_ime);
    st.on = ime_on(&g_ime);
    st.mode = ime_mode(&g_ime);
    size_t plen = 0u;
    const char *pre = ime_preedit(&g_ime, &plen);
    if (pre && plen > 0u) {
        size_t copy = plen < sizeof(st.preedit) - 1u ? plen : sizeof(st.preedit) - 1u;
        memcpy(st.preedit, pre, copy);
        st.preedit[copy] = '\0';
    }
    int nc = ime_cand_count(&g_ime);
    if (nc > 4) {
        nc = 4;
    }
    st.cand_count = nc;
    st.sel = ime_sel(&g_ime);
    for (int i = 0; i < nc; i++) {
        size_t clen = 0u;
        const char *cs = ime_cand(&g_ime, i, &clen);
        if (cs && clen > 0u) {
            size_t copy = clen < sizeof(st.cands[i]) - 1u ? clen : sizeof(st.cands[i]) - 1u;
            memcpy(st.cands[i], cs, copy);
            st.cands[i][copy] = '\0';
        }
    }
    ime_view_clear(&g_ime);
    cp_ui_sync_ime(&st);
}

static void emu_strip_cb(int x, int y, int w, int h, const uint16_t *rgb565, void *user) {
    (void)user;
    if (!g_fb_stream || !rgb565 || w <= 0 || h <= 0) {
        return;
    }
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t *src = (const uint8_t *)rgb565;
    size_t nbytes = (size_t)w * (size_t)h * 2u;
    printf("CPFB:%d,%d,%d,%d,", x, y, w, h);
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
    fflush(stdout);
}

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
                 "\"output\":\"%s\",\"heap_free\":%u,\"heap_largest\":%u,"
                 "\"model_dram_kb\":%d,\"screen\":\"%s\",\"note_cells\":%d,\"note_cursor\":%d,"
                 "\"pin_blocked\":%d}\n",
                 (res && !res->rejected_by_core) ? "true" : "false", ok ? "true" : "false",
                 cp_safety_ok(w) ? "true" : "false", cell_idx, ok ? "false" : "true",
                 res ? (unsigned)res->elapsed_ms : 0u, res ? (unsigned)res->mem_used_bytes : 0u,
                 esc_out, (unsigned)free_b, (unsigned)largest_b, cp_dram_used_kb(w),
                 screen_name(w->screen), w->note_cells, w->note_cursor, w->pin_blocked_count);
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
           "\"elapsed_ms\":%u,\"qjs_mem\":%u,\"output\":\"%s\",\"stdout\":\"%s\","
           "\"heap_free\":%u,\"heap_largest\":%u,\"pin_blocked\":%d}\n",
           !res->rejected_by_core ? "true" : "false", ok ? "true" : "false",
           cp_safety_ok(w) ? "true" : "false", (unsigned)res->elapsed_ms,
           (unsigned)res->mem_used_bytes, esc_val, esc_out, (unsigned)free_b, (unsigned)largest_b,
           w->pin_blocked_count);
    fflush(stdout);
}

static void handle_line(cp_world_t *w, char *line) {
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
    if (strcmp(cmd, "RESET") == 0) {
        cp_init(w);
        cp_note_init(&g_note);
        cp_ui_sync(w, &g_note);
        emit_state("reset", true, w);
        return;
    }
    if (strcmp(cmd, "FB_ON") == 0) {
        g_fb_stream = true;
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
        static char js_buf[4096];
        bool overflow = false;
        b64_decode(p, js_buf, sizeof(js_buf), &overflow);
        if (overflow) {
            cp_qjs_result_t err_res;
            memset(&err_res, 0, sizeof(err_res));
            snprintf(err_res.error, sizeof(err_res.error),
                     "PayloadTooLarge: EVAL_B64 exceeds %u bytes", (unsigned)(sizeof(js_buf) - 1u));
            emit_qjs_eval(false, &err_res, w);
            return;
        }
        if (w->screen != CP_SCREEN_NOTE) {
            cp_apply(w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0});
        }
        cp_qjs_result_t res;
        bool ok = cp_qjs_eval(w, CP_QJS_NOTE, js_buf, NULL, &res);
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
        cp_ui_sync(w, &g_note);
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
        cp_ui_sync(w, &g_note);
        emit_state("NOTE_SET_B64", ok, w);
        return;
    }
    if (strcmp(cmd, "NOTE_SAVE") == 0) {
        char name[32] = "default";
        (void)sscanf(line, "%*31s %31s", name);
        char path[64];
        bool ok = cp_storage_ready() && cp_storage_note_path(name, path, sizeof(path)) &&
                  cp_note_save_file(&g_note, path);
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
    if (strcmp(cmd, "NOTE_LOAD") == 0) {
        char name[32] = "default";
        (void)sscanf(line, "%*31s %31s", name);
        char path[64];
        bool ok = cp_storage_ready() && cp_storage_note_path(name, path, sizeof(path)) &&
                  cp_note_load_file(&g_note, w, path);
        if (ok) {
            cp_ui_sync(w, &g_note);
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
        cp_ui_sync(w, &g_note);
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
        cp_qjs_result_t res;
        memset(&res, 0, sizeof(res));
        bool ok = cp_note_eval_cell(&g_note, w, a0, (n >= 3 && a1 != 0), NULL, &res);
        cp_ui_sync(w, &g_note);
        emit_note_eval(a0, ok, &res, &g_note, w);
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
        bool ok = cp_audio_sync_world(&g_audio, w, g_codec);
        emit_state("AUDIO_CODEC", ok, w);
        return;
    }
    for (size_t i = 0; i < sizeof(EV_MAP) / sizeof(EV_MAP[0]); i++) {
        if (strcmp(cmd, EV_MAP[i].name) == 0) {
            cp_event_t ev = {EV_MAP[i].kind, a0, a1};
            bool ok = cp_apply(w, ev);
            cp_audio_sync_world(&g_audio, w, g_codec);
            cp_ui_sync(w, &g_note);
            emit_state(cmd, ok, w);
            return;
        }
    }
    emit_state("unknown", false, w);
}

void app_main(void) {
    uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0);
    uart_vfs_dev_use_driver(UART_NUM_0);

    cp_world_t world;
    cp_init(&world);
    cp_note_init(&g_note);
    cp_audio_init(&g_audio);
    ime_init(&g_ime);
    memset(&g_skk_dict, 0, sizeof(g_skk_dict));
    const esp_partition_t *skk_p =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "skk_dict");
    const void *skk_ptr = NULL;
    if (skk_p && esp_partition_mmap(skk_p, 0, skk_p->size, ESP_PARTITION_MMAP_DATA, &skk_ptr,
                                    &g_skk_mmap) == ESP_OK) {
        skk_blob_t blob = {(const uint8_t *)skk_ptr, skk_p->size};
        if (skk_dict_open(&g_skk_dict, blob, SKK_OPEN_VERIFY) != SKK_OK) {
            memset(&g_skk_dict, 0, sizeof(g_skk_dict));
        }
    }
    /* Always attach g_skk_dict so romaji->kana works even before skk_dict.bin is flashed */
    ime_attach(&g_ime, &g_skk_dict);

    if (cp_storage_init() == ESP_OK) {
        char def_path[64];
        if (cp_storage_note_path("default", def_path, sizeof(def_path))) {
            (void)cp_note_load_file(&g_note, &world, def_path);
        }
    }
    cp_net_init();

    esp_lcd_panel_handle_t panel = NULL;
    if (cp_emu_panel_new(CP_UI_WIDTH, CP_UI_HEIGHT, emu_strip_cb, NULL, &panel) == ESP_OK) {
        cp_ui_init(panel, NULL, false, &world, &g_note);
    }
    emit_state("ready", true, &world);

    static char buf[6000];
    size_t pos = 0;
    bool line_overflow = false;
    while (1) {
        uint8_t ch = 0;
        int r = uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(50));
        if (r == 1) {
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
