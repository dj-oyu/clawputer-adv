#include "cp_ui.h"

#include "esp_log.h"
#include "esp_partition.h"
#include "mu.h"
#include "skk_core.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "cp_ui";
static cp_world_t s_world;
static cp_note_t s_note;
static cp_ui_ime_state_t s_ime;
static mu_obj_t *s_screen = NULL;
static bool s_has_ttf = false;
static mu_font_t s_font_sm = 0;
static mu_font_t s_font_md = 0;
static esp_partition_mmap_handle_t s_font_mmap = 0;

/* Compact 5x7 uppercase + digits + key symbols bitmap font (column-major, 5 bytes/glyph) */
static const uint8_t *glyph5x7(char ch) {
    static const uint8_t BLANK[5] = {0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t DIGITS[10][5] = {
        {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* 0 */
        {0x00, 0x42, 0x7F, 0x40, 0x00}, /* 1 */
        {0x42, 0x61, 0x51, 0x49, 0x46}, /* 2 */
        {0x21, 0x41, 0x45, 0x4B, 0x31}, /* 3 */
        {0x18, 0x14, 0x12, 0x7F, 0x10}, /* 4 */
        {0x27, 0x45, 0x45, 0x45, 0x39}, /* 5 */
        {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* 6 */
        {0x01, 0x71, 0x09, 0x05, 0x03}, /* 7 */
        {0x36, 0x49, 0x49, 0x49, 0x36}, /* 8 */
        {0x06, 0x49, 0x49, 0x29, 0x1E}, /* 9 */
    };
    static const uint8_t ALPHA[26][5] = {
        {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* A */
        {0x7F, 0x49, 0x49, 0x49, 0x36}, /* B */
        {0x3E, 0x41, 0x41, 0x41, 0x22}, /* C */
        {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* D */
        {0x7F, 0x49, 0x49, 0x49, 0x41}, /* E */
        {0x7F, 0x09, 0x09, 0x09, 0x01}, /* F */
        {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* G */
        {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* H */
        {0x00, 0x41, 0x7F, 0x41, 0x00}, /* I */
        {0x20, 0x40, 0x41, 0x3F, 0x01}, /* J */
        {0x7F, 0x08, 0x14, 0x22, 0x41}, /* K */
        {0x7F, 0x40, 0x40, 0x40, 0x40}, /* L */
        {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* M */
        {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* N */
        {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* O */
        {0x7F, 0x09, 0x09, 0x09, 0x06}, /* P */
        {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* Q */
        {0x7F, 0x09, 0x19, 0x29, 0x46}, /* R */
        {0x46, 0x49, 0x49, 0x49, 0x31}, /* S */
        {0x01, 0x01, 0x7F, 0x01, 0x01}, /* T */
        {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* U */
        {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* V */
        {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* W */
        {0x63, 0x14, 0x08, 0x14, 0x63}, /* X */
        {0x07, 0x08, 0x70, 0x08, 0x07}, /* Y */
        {0x61, 0x51, 0x49, 0x45, 0x43}, /* Z */
    };
    static const uint8_t EQ[5] = {0x14, 0x14, 0x14, 0x14, 0x14};
    static const uint8_t GT[5] = {0x41, 0x22, 0x14, 0x08, 0x00};
    static const uint8_t COLON[5] = {0x00, 0x36, 0x36, 0x00, 0x00};
    static const uint8_t DOT[5] = {0x00, 0x60, 0x60, 0x00, 0x00};
    static const uint8_t HASH[5] = {0x14, 0x7F, 0x14, 0x7F, 0x14};
    static const uint8_t DASH[5] = {0x08, 0x08, 0x08, 0x08, 0x08};
    static const uint8_t PLUS[5] = {0x08, 0x08, 0x3E, 0x08, 0x08};
    static const uint8_t SLASH[5] = {0x20, 0x10, 0x08, 0x04, 0x02};
    static const uint8_t LPAREN[5] = {0x00, 0x1C, 0x22, 0x41, 0x00};
    static const uint8_t RPAREN[5] = {0x00, 0x41, 0x22, 0x1C, 0x00};
    static const uint8_t EXCL[5] = {0x00, 0x00, 0x5F, 0x00, 0x00};
    static const uint8_t STAR[5] = {0x14, 0x08, 0x3E, 0x08, 0x14};
    static const uint8_t COMMA[5] = {0x00, 0x50, 0x30, 0x00, 0x00};
    static const uint8_t QUOTE[5] = {0x00, 0x00, 0x07, 0x00, 0x00};
    static const uint8_t SEMI[5] = {0x00, 0x56, 0x36, 0x00, 0x00};
    static const uint8_t UNDER[5] = {0x40, 0x40, 0x40, 0x40, 0x40};

    if (ch >= 'a' && ch <= 'z') {
        ch = (char)(ch - 'a' + 'A');
    }
    if (ch >= 'A' && ch <= 'Z') {
        return ALPHA[ch - 'A'];
    }
    if (ch >= '0' && ch <= '9') {
        return DIGITS[ch - '0'];
    }
    switch (ch) {
    case '=':
        return EQ;
    case '>':
        return GT;
    case ':':
        return COLON;
    case '.':
        return DOT;
    case '#':
        return HASH;
    case '-':
        return DASH;
    case '+':
        return PLUS;
    case '/':
        return SLASH;
    case '(':
        return LPAREN;
    case ')':
        return RPAREN;
    case '!':
        return EXCL;
    case '*':
        return STAR;
    case ',':
        return COMMA;
    case '\'':
        return QUOTE;
    case ';':
        return SEMI;
    case '_':
        return UNDER;
    default:
        return BLANK;
    }
}

static void draw_str(const mu_dc_t *dc, int x, int y, mu_color_t col, const char *s,
                     int max_chars) {
    int cx = x;
    for (int i = 0; s && s[i] != '\0' && i < max_chars; i++) {
        const uint8_t *g = glyph5x7(s[i]);
        for (int col_i = 0; col_i < 5; col_i++) {
            uint8_t bits = g[col_i];
            for (int row_i = 0; row_i < 7; row_i++) {
                if (bits & (1u << row_i)) {
                    mu_area_t px = mu_rect(cx + col_i, y + row_i, 1, 1);
                    mu_fill(dc, &px, col);
                }
            }
        }
        cx += 6;
    }
}

static void draw_text_utf8(const mu_dc_t *dc, int x, int y, bool medium, mu_color_t col,
                           const char *s, int fallback_max_chars) {
    if (!s || s[0] == '\0') {
        return;
    }
    if (s_has_ttf) {
        mu_draw_text(dc, x, y, medium ? s_font_md : s_font_sm, col, s);
    } else {
        draw_str(dc, x, y + (medium ? 2 : 1), col, s, fallback_max_chars);
    }
}

static void draw_avatar_2d(const mu_dc_t *dc, int cx, int cy, bool peek_mode,
                           cp_notify_level_t notify) {
    /* Ears (cyan triangles) */
    mu_color_t ear_col = MU_RGB(0x5CE1E6);
    mu_triangle(dc, cx - 14, cy - 12, cx - 8, cy - 12, cx - 11, cy - 20, ear_col);
    mu_triangle(dc, cx + 8, cy - 12, cx + 14, cy - 12, cx + 11, cy - 20, ear_col);

    /* Head shell */
    mu_area_t head = mu_rect(cx - 18, cy - 12, 36, 26);
    mu_rrect(dc, &head, 6, 0xE8F1FF, 0xB8CBE8);

    /* Face visor */
    mu_area_t visor = mu_rect(cx - 13, cy - 8, 26, 17);
    mu_rrect(dc, &visor, 4, 0x161B2E, 0x0E1220);

    /* Eyes (mood color reflects cp_core notify level) */
    mu_color_t eye_col = MU_RGB(0x5CE1E6);
    if (notify == CP_NOTIFY_ERR) {
        eye_col = MU_RGB(0xFF5C77);
    } else if (notify == CP_NOTIFY_WARN) {
        eye_col = MU_RGB(0xFFD166);
    } else if (notify == CP_NOTIFY_OK) {
        eye_col = MU_RGB(0x5EF29D);
    }
    mu_area_t eye_l = mu_rect(cx - 8, cy - 3, 5, 5);
    mu_area_t eye_r = mu_rect(cx + 3, cy - 3, 5, 5);
    mu_fill(dc, &eye_l, eye_col);
    mu_fill(dc, &eye_r, eye_col);

    /* Mouth */
    mu_hline(dc, cx - 3, cx + 3, cy + 5, eye_col);

    if (!peek_mode) {
        /* Torso visible only in Expressive Home mode; hidden below neck in Quiet mode */
        mu_area_t body = mu_rect(cx - 11, cy + 15, 22, 16);
        mu_rrect(dc, &body, 5, 0xD2E2FA, 0x99B4DC);
        mu_area_t core = mu_rect(cx - 4, cy + 20, 8, 5);
        mu_fill(dc, &core, ear_col);
    }
}

static void draw_screen_cb(mu_obj_t *o, const mu_dc_t *dc, const mu_area_t *a) {
    (void)o;
    cp_bg_mode_t mode = cp_bg_mode(&s_world);
    bool quiet = (mode == CP_BG_QUIET);

    /* 1. Continuous World Background (Expressive vs dimmed Quiet) */
    uint32_t top_c = 0x1B274A;
    uint32_t bot_c = 0x0D1326;
    if (s_world.scene == CP_SCENE_OCEAN) {
        top_c = 0x1C1E42;
        bot_c = 0x4A2E3B;
    } else if (s_world.scene == CP_SCENE_SOLAR) {
        top_c = 0x263B5E;
        bot_c = 0x6A4030;
    } else if (s_world.scene == CP_SCENE_FLOWER) {
        top_c = 0x1A2E2A;
        bot_c = 0x0F1C22;
    }
    mu_fill_vgrad(dc, a, top_c, bot_c);
    if (quiet) {
        mu_fill_opa(dc, a, MU_RGB(0x060912), 140);
    }

    /* 2. Top Status Bar (14px) */
    mu_area_t bar = mu_rect(0, 0, CP_UI_WIDTH, 14);
    mu_fill_opa(dc, &bar, MU_RGB(0x090D18), 185);
    mu_hline(dc, 0, CP_UI_WIDTH - 1, 14, MU_RGB(0x2B3A5E));

    const char *title = "CLAWPUTER // XMB";
    if (s_world.screen == CP_SCREEN_NOTE) {
        title = "NOTES // QUICKJS";
    } else if (s_world.screen == CP_SCREEN_AGENT) {
        title = "AGENT // ZCLAW";
    } else if (s_world.screen == CP_SCREEN_EPUB) {
        title = "BOOKS // EPUB";
    } else if (s_world.screen == CP_SCREEN_HW) {
        title = "HW // PROBES";
    } else if (s_world.screen == CP_SCREEN_SIGNAGE) {
        title = "SIGNAGE // 3D";
    }
    draw_text_utf8(dc, 6, 1, false, MU_RGB(0x5CE1E6), title, 20);

    if (s_ime.on) {
        mu_area_t badge = mu_rect(158, 1, 20, 12);
        mu_rrect(dc, &badge, 3, 0x264A7A, 0x1A3359);
        const char *mode_lbl = (s_ime.mode == SKK_MODE_KATA) ? "ア" : "あ";
        draw_text_utf8(dc, 162, 1, false, MU_RGB(0xFFD166), s_has_ttf ? mode_lbl : "JP", 2);
    }

    char dram_lbl[16];
    snprintf(dram_lbl, sizeof(dram_lbl), "%dK", cp_dram_used_kb(&s_world));
    draw_text_utf8(dc, 198, 1, false, MU_RGB(0x5EF29D), dram_lbl, 6);
    if (s_world.music == CP_MUSIC_PLAYING) {
        mu_area_t dot = mu_rect(184, 5, 5, 5);
        mu_fill(dc, &dot, MU_RGB(0x5EF29D));
    } else if (s_world.music == CP_MUSIC_YIELDED) {
        mu_area_t dot = mu_rect(184, 5, 5, 5);
        mu_fill(dc, &dot, MU_RGB(0xFFD166));
    }

    /* 3. Screen Content */
    if (s_world.screen == CP_SCREEN_HOME) {
        /* XMB Menu Cards on left, Expressive 2D Avatar on right */
        static const char *ITEMS[4] = {"AGENT", "HARDWARE", "MEDIA / NOTES", "SETTINGS"};
        for (int i = 0; i < 4; i++) {
            mu_area_t card = mu_rect(8, 22 + i * 26, 140, 22);
            if (i == 2) {
                mu_rrect(dc, &card, 4, 0x20355E, 0x162442);
                mu_rrect_border(dc, &card, 4, 1, MU_RGB(0x5CE1E6));
                draw_text_utf8(dc, 16, 26 + i * 26, true, MU_RGB(0xFFFFFF), ITEMS[i], 18);
            } else {
                mu_fill_opa(dc, &card, MU_RGB(0x10182B), 160);
                draw_text_utf8(dc, 16, 26 + i * 26, true, MU_RGB(0x9FB2D6), ITEMS[i], 18);
            }
        }
        draw_avatar_2d(dc, 196, 70, false, s_world.notify);
    } else if (s_world.screen == CP_SCREEN_NOTE) {
        /* Quiet translucent notebook sheet + cells with = code gutter & immutable => output */
        bool show_ime = s_ime.on && (s_ime.preedit[0] != '\0' || s_ime.cand_count > 0);
        int sheet_h = show_ime ? 84 : 112;
        mu_area_t sheet = mu_rect(6, 18, 192, sheet_h);
        mu_fill_opa(dc, &sheet, MU_RGB(0x0D1324), 210);
        mu_rrect_border(dc, &sheet, 4, 1, MU_RGB(0x2D406B));

        int row_h = s_has_ttf ? 13 : 11;
        int max_y = 18 + sheet_h - row_h;
        int y = 21;
        int start_idx = 0;
        if (s_note.cursor >= 4) {
            start_idx = s_note.cursor - 3;
        }
        for (int i = start_idx; i < s_note.count && y <= max_y; i++) {
            const cp_note_cell_t *c = &s_note.cells[i];
            bool is_code = cp_note_is_code_cell(c);
            bool active = (i == s_note.cursor);
            int cell_h = c->has_output ? (row_h * 2 + 1) : (row_h + 1);
            if (active) {
                mu_area_t hi = mu_rect(9, y - 1, 186, cell_h);
                mu_fill_opa(dc, &hi, MU_RGB(0x1F355C), 160);
            }
            if (is_code) {
                /* Distinct '=' gutter accent */
                draw_text_utf8(dc, 11, y, false, MU_RGB(0x5CE1E6), "=", 1);
                draw_text_utf8(dc, 20, y, false, MU_RGB(0xE8F1FF), cp_note_code_body(c), 28);
            } else {
                draw_text_utf8(dc, 11, y, false, MU_RGB(0xFFD166), c->source, 30);
            }
            y += row_h;
            if (c->has_output && y <= max_y) {
                mu_color_t out_col = c->output_is_error ? MU_RGB(0xFF5C77) : MU_RGB(0x5EF29D);
                draw_text_utf8(dc, 14, y, false, out_col, "=>", 2);
                draw_text_utf8(dc, 30, y, false, out_col, c->output, 26);
                y += row_h;
            }
            y += 2;
        }
        if (show_ime) {
            mu_area_t bar_ime = mu_rect(6, 104, 192, 28);
            mu_fill_opa(dc, &bar_ime, MU_RGB(0x121D36), 235);
            mu_rrect_border(dc, &bar_ime, 4, 1, MU_RGB(0x5CE1E6));
            if (s_ime.preedit[0] != '\0') {
                draw_text_utf8(dc, 11, 105, false, MU_RGB(0xFFD166), s_ime.preedit, 28);
                mu_hline(dc, 11, 120, 117, MU_RGB(0xFFD166));
            }
            int cx = 11;
            for (int k = 0; k < s_ime.cand_count && k < 4 && cx < 182; k++) {
                bool picked = (k == s_ime.sel);
                if (picked) {
                    mu_area_t sel_bg = mu_rect(cx - 2, 118, 42, 12);
                    mu_fill_opa(dc, &sel_bg, MU_RGB(0x28558A), 210);
                }
                draw_text_utf8(dc, cx, 118, false, picked ? MU_RGB(0xFFFFFF) : MU_RGB(0x9FB2D6),
                               s_ime.cands[k], 8);
                cx += 44;
            }
        }
        /* Avatar peeks from below the neck at bottom-right in Quiet mode */
        draw_avatar_2d(dc, 218, 124, true, s_world.notify);
    } else {
        /* Other Quiet/Signage screens */
        mu_area_t sheet = mu_rect(8, 22, 184, 96);
        mu_fill_opa(dc, &sheet, MU_RGB(0x0D1324), 205);
        mu_rrect_border(dc, &sheet, 4, 1, MU_RGB(0x2D406B));
        draw_text_utf8(dc, 16, 34, true, MU_RGB(0xE8F1FF), title, 24);
        draw_text_utf8(dc, 16, 52, false, MU_RGB(0x9FB2D6), "MU ENGINE LIVE RGB565", 24);
        draw_avatar_2d(dc, 214, s_world.screen == CP_SCREEN_SIGNAGE ? 78 : 124,
                       s_world.screen != CP_SCREEN_SIGNAGE, s_world.notify);
    }
}

esp_err_t cp_ui_init(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io, bool swap_bytes,
                     const cp_world_t *initial_world, const cp_note_t *initial_note) {
    if (!panel || !initial_world || !initial_note) {
        return ESP_ERR_INVALID_ARG;
    }
    s_world = *initial_world;
    s_note = *initial_note;

    mu_config_t cfg = MU_CONFIG_DEFAULT();
    cfg.panel = panel;
    cfg.panel_kind = MU_PANEL_GRAM;
    cfg.touch = NULL;
    cfg.width = CP_UI_WIDTH;
    cfg.height = CP_UI_HEIGHT;
    cfg.strip_rows = 15; /* 240 * 15 * 2 = 7.2 KiB x 2 strips = 14.4 KiB DRAM */
    cfg.task_core = 0;
    cfg.task_prio = 4;
    cfg.task_stack = 6144;
    cfg.io = io;
    cfg.swap_bytes = swap_bytes;
    cfg.dcs = io ? MU_DCS_SPI : MU_DCS_NONE;

    esp_err_t err = mu_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }

    if (mu_lock(1000)) {
        const esp_partition_t *fp =
            esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "jp_font");
        const void *ttf_ptr = NULL;
        if (fp && esp_partition_mmap(fp, 0, fp->size, ESP_PARTITION_MMAP_DATA, &ttf_ptr,
                                     &s_font_mmap) == ESP_OK) {
            if (mu_font_add((const uint8_t *)ttf_ptr, fp->size, 11, &s_font_sm) == ESP_OK &&
                mu_font_add((const uint8_t *)ttf_ptr, fp->size, 13, &s_font_md) == ESP_OK) {
                s_has_ttf = true;
                ESP_LOGI(TAG, "Mapped jp_font (%u bytes) via mu_ttf (11px/13px)",
                         (unsigned)fp->size);
            } else {
                ESP_LOGW(TAG, "jp_font partition present but not a valid TrueType font");
            }
        } else {
            ESP_LOGW(TAG, "jp_font partition unavailable; using built-in 5x7 fallback");
        }
        s_screen = mu_screen_create();
        s_screen->flags |= MU_OPAQUE;
        s_screen->draw = draw_screen_cb;
        mu_screen_load(s_screen);
        mu_unlock();
    }
    return ESP_OK;
}

void cp_ui_sync(const cp_world_t *w, const cp_note_t *note) {
    if (!s_screen || !w || !note) {
        return;
    }
    if (mu_lock(200)) {
        s_world = *w;
        s_note = *note;
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}

void cp_ui_sync_ime(const cp_ui_ime_state_t *ime) {
    if (!s_screen || !ime) {
        return;
    }
    if (mu_lock(200)) {
        s_ime = *ime;
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}

bool cp_ui_has_jp_font(void) { return s_has_ttf; }

void cp_ui_invalidate_all(void) {
    if (!s_screen) {
        return;
    }
    if (mu_lock(200)) {
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}
