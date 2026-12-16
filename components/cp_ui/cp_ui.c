#include "cp_ui.h"

#include "cp_assets.h"
#include "cp_remote_note.h"
#include "cp_ui_avatar.h"
#include "cp_ui_scene.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "mu.h"
#include "sdkconfig.h"
#include "skk_core.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "cp_ui";
static cp_world_t s_world;
static cp_note_t s_note;
static cp_remote_note_t s_remote_note;
enum { REMOTE_COLUMNS = 32 };
static cp_ui_ime_state_t s_ime;
static cp_ui_hardware_t s_hardware;
static cp_ui_wifi_t s_wifi;
static cp_ui_endpoints_t s_endpoints;
static cp_ui_books_t s_books;
static cp_ui_music_t s_music;
static cp_xmb_t s_xmb;
static mu_obj_t *s_screen = NULL;
static bool s_has_ttf = false;
static mu_font_t s_font_sm = 0;
static mu_font_t s_font_md = 0;
static int s_clock_minute = -1;
static cp_ui_scene_frame_t s_scene;
static cp_ui_scene_frame_t s_ext_scene;
static uint64_t s_bg_last_ms;
static uint64_t s_bg_next_ms;
static uint64_t s_bg_phase_hundredths;
static uint8_t s_bg_quiet;
static bool s_bg_pending_qjs;
static cp_ui_strip_cb_t s_ext_sink;
static void *s_ext_user;
static bool s_ext_swap_bytes;
static uint16_t *s_ext_strip;
static bool s_ext_dirty;
static int s_ext_y;
static cp_avatar_frame_t *s_stage;
static uint64_t s_next_stage_frame;
static float s_stage_yaw;
static bool s_stage_turn_pending;
static uint64_t s_next_2d_frame;
static cp_key_t s_gaze_key;
static int s_2d_bob;
static int s_gaze_x;
static int s_gaze_y;
static bool s_2d_blink;
static cp_ui_notice_t s_pending_notice;
static cp_ui_notice_t s_notice;
static uint64_t s_notice_until_ms;
static uint64_t s_notice_step_ms;
enum { NOTICE_MS = 4000, STAR_STEP_MS = 250 };
/* Index zero is at rest. Only a newly accepted success can start the sequence. */
static uint8_t s_star_step;
static const int8_t star_path[][2] = {
    {0, 0},    {0, 0},   {-30, -16}, {-16, -22}, {-16, -22},
    {-6, -19}, {3, -17}, {13, -21},  {13, -21},  {17, -27},
};
static float s_avatar_y;
static float s_avatar_vy;

enum { NOTICE_LINES = 3 };
typedef struct {
    int width;
    unsigned rows;
    struct {
        uint8_t first;
        uint8_t last;
    } line[NOTICE_LINES];
    bool more;
} notice_layout_t;

static notice_layout_t s_notice_layout[2];
static char s_notice_ascii[CP_UI_NOTICE_MAX_BYTES + 1];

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
    static const uint8_t QUESTION[5] = {0x02, 0x01, 0x51, 0x09, 0x06};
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
    case '?':
        return QUESTION;
    case '%': {
        static const uint8_t percent[] = {0x23, 0x13, 0x08, 0x64, 0x62};
        return percent;
    }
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

static void draw_bitmap_glyph(const mu_dc_t *dc, int x, int y, mu_color_t color,
                              const uint8_t glyph[5], int scale) {
    for (int col = 0; col < 5; col++) {
        for (int row = 0; row < 7; row++) {
            if (glyph[col] & (1u << row)) {
                mu_area_t px = mu_rect(x + col * scale, y + row * scale, scale, scale);
                mu_fill(dc, &px, color);
            }
        }
    }
}

static void draw_bitmap_text(const mu_dc_t *dc, int x, int y, mu_color_t col, const char *s,
                             int max_chars, int scale) {
    if (y + 7 * scale <= dc->clip.y1 || y > dc->clip.y2) {
        return;
    }
    for (int i = 0; s && s[i] != '\0' && i < max_chars; i++) {
        draw_bitmap_glyph(dc, x + i * 6 * scale, y, col, glyph5x7(s[i]), scale);
    }
}

static void draw_str(const mu_dc_t *dc, int x, int y, mu_color_t col, const char *s,
                     int max_chars) {
    draw_bitmap_text(dc, x, y, col, s, max_chars, 1);
}

enum {
    CP_KEYCAP_RED = 0xbd3619,
    CP_KEYCAP_BLUE = 0x285c91,
    CP_KEYCAP_GREEN = 0x38d49c,
    CP_KEYCAP_ARROW = 0xff743b,
};

static const uint8_t *keycap_glyph(char ch) {
    static const uint8_t lower[][5] = {
        {0x20, 0x54, 0x54, 0x54, 0x78}, // a
        {0x38, 0x44, 0x44, 0x44, 0x20}, // c
        {0x38, 0x44, 0x44, 0x48, 0x7f}, // d
        {0x38, 0x54, 0x54, 0x54, 0x18}, // e
        {0x08, 0x7e, 0x09, 0x01, 0x02}, // f
        {0x00, 0x41, 0x7f, 0x40, 0x00}, // l
        {0x7c, 0x08, 0x04, 0x04, 0x78}, // n
        {0x38, 0x44, 0x44, 0x44, 0x38}, // o
        {0x7c, 0x14, 0x14, 0x14, 0x08}, // p
        {0x48, 0x54, 0x54, 0x54, 0x20}, // s
        {0x04, 0x3f, 0x44, 0x40, 0x20}, // t
    };
    static const char letters[] = "acdeflnopst";
    const char *match = strchr(letters, ch);
    return match ? lower[match - letters] : glyph5x7(ch);
}

static void draw_key_hint(const mu_dc_t *dc, int x, int y, mu_color_t color, const char *text) {
    static const uint16_t enter[7] = {0x000, 0x180, 0x184, 0x186, 0x1ff, 0x006, 0x004};
    static const struct {
        const char *word;
        const char *label; // NULL uses the return arrow.
        uint32_t bg;
        uint32_t fg;
    } keys[] = {
        {"ENTER", NULL, 0x141414, 0xffffff},       {"FN", "fn", CP_KEYCAP_RED, 0xffffff},
        {"ESC", "esc", CP_KEYCAP_RED, 0xffffff},   {"DEL", "del", CP_KEYCAP_RED, 0xffffff},
        {"AA", "Aa", CP_KEYCAP_BLUE, 0xffffff},    {"SHIFT", "Aa", CP_KEYCAP_BLUE, 0xffffff},
        {"OPT", "opt", CP_KEYCAP_GREEN, 0x101810},
    };
    if (y + 8 <= dc->clip.y1 || y - 1 > dc->clip.y2) {
        return;
    }
    const int right = CP_UI_WIDTH - 8;
    const char *cursor = text;
    while (*cursor && x + 5 < right) {
        bool drawn = false;
        if (cursor == text || strchr(" +/", cursor[-1])) {
            for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
                const size_t len = strlen(keys[i].word);
                if (strncmp(cursor, keys[i].word, len) || !strchr(" +/:", cursor[len])) {
                    continue;
                }
                const char *label = keys[i].label;
                int width = label ? (int)strlen(label) * 6 + 1 : 11;
                if (x + width > right) {
                    return;
                }
                mu_area_t badge = mu_rect(x, y - 1, width, 9);
                mu_fill(dc, &badge, MU_RGB(keys[i].bg));
                const mu_color_t ink = MU_RGB(keys[i].fg);
                if (label) {
                    for (int j = 0; label[j]; j++) {
                        draw_bitmap_glyph(dc, x + 1 + j * 6, y, ink, keycap_glyph(label[j]), 1);
                    }
                } else {
                    for (int row = 0; row < 7; row++) {
                        for (int col = 0; col < 9; col++) {
                            if (enter[row] & (1u << col)) {
                                mu_area_t pixel = mu_rect(x + col + 1, y + row, 1, 1);
                                mu_fill(dc, &pixel, ink);
                            }
                        }
                    }
                }
                x += width + 1;
                cursor += len;
                drawn = true;
                break;
            }
        }
        if (!drawn) {
            draw_bitmap_text(dc, x, y, color, cursor++, 1, 1);
            x += 6;
        }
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

static uint32_t avatar_eye_color(cp_notify_level_t notify) {
    switch (notify) {
    case CP_NOTIFY_ERR:
        return 0xFF5C77;
    case CP_NOTIFY_WARN:
        return 0xFFD166;
    case CP_NOTIFY_OK:
        return 0x5EF29D;
    default:
        return 0x5CE1E6;
    }
}

/* A five-pixel eye, drawn in logical coordinates even on the external LCD.
 * A notice owns the expression until it expires, including during a blink. */
static void draw_mimi_eye(const mu_dc_t *dc, int x, int y, int scale, mu_color_t color,
                          cp_notify_level_t notify, int gaze_x, int gaze_y) {
    if (notify == CP_NOTIFY_WARN) {
        mu_area_t stem = mu_rect(x + scale, y - scale, 3 * scale, 4 * scale);
        mu_area_t dot = mu_rect(x + scale, y + 4 * scale, 3 * scale, 2 * scale);
        mu_fill(dc, &stem, color);
        mu_fill(dc, &dot, color);
    } else if (notify == CP_NOTIFY_ERR) {
        for (int i = 0; i < 5; ++i) {
            mu_area_t a = mu_rect(x + i * scale, y + i * scale, scale, 2 * scale);
            mu_area_t b = mu_rect(x + (4 - i) * scale, y + i * scale, scale, 2 * scale);
            mu_fill(dc, &a, color);
            mu_fill(dc, &b, color);
        }
    } else if (notify != CP_NOTIFY_NONE || gaze_x || gaze_y) {
        bool horizontal = gaze_x && notify == CP_NOTIFY_NONE;
        bool positive = notify == CP_NOTIFY_NONE && (gaze_x > 0 || gaze_y > 0);
        for (int i = 0; i < 5; ++i) {
            int edge = i < 2 ? 2 - i : i - 2;
            int inset = positive ? 2 - edge : edge;
            mu_area_t bar = horizontal
                                ? mu_rect(x + inset * scale, y + i * scale, 3 * scale, scale)
                                : mu_rect(x + i * scale, y + inset * scale, scale, 3 * scale);
            mu_fill(dc, &bar, color);
        }
    } else {
        mu_area_t eye =
            mu_rect(x, y + (s_2d_blink ? 2 * scale : 0), 5 * scale, (s_2d_blink ? 1 : 5) * scale);
        mu_fill(dc, &eye, color);
    }
}

static void draw_star(const mu_dc_t *dc, int x, int y) {
    const mu_color_t light = MU_RGB(0xFFF0A2);
    mu_area_t v = mu_rect(x, y - 3, 1, 7);
    mu_area_t h = mu_rect(x - 3, y, 7, 1);
    mu_area_t center = mu_rect(x - 1, y - 1, 3, 3);
    mu_fill(dc, &v, light);
    mu_fill(dc, &h, light);
    mu_fill(dc, &center, light);
}

static void draw_avatar_scaled(const mu_dc_t *dc, int cx, int cy, bool peek_mode,
                               cp_notify_level_t notify, int scale) {
    bool home = s_world.screen == CP_SCREEN_HOME;
    unsigned step = scale == 1 && notify == CP_NOTIFY_OK ? s_star_step : 0;
    /* Quiet only shows the handoff between the ears, never the approach or launch. */
    if (peek_mode && (step < 3 || step > 7)) {
        step = 0;
    }
    bool bobs = home && !peek_mode && step <= 1;
    cy += s_notice.offset_y + (bobs ? s_2d_bob * (scale > 1 ? 2 : 1) : 0);
    /* Anchor the torso. The head takes the weight of each catch, then eases back. */
    int torso_x = cx;
    if (!peek_mode) {
        if (step >= 2 && step <= 4) {
            cx -= step == 3 ? 2 : 1;
        } else if (step >= 6 && step <= 8) {
            cx += step == 7 ? 2 : 1;
        }
    }
    /* Mimi always has a tall left ear and a folded right ear. Only the tip follows gaze. */
    int gaze_x = home && !peek_mode && notify == CP_NOTIFY_NONE ? s_gaze_x : 0;
    int gaze_y = home && !peek_mode && notify == CP_NOTIFY_NONE ? s_gaze_y : 0;
    mu_color_t ear_col = MU_RGB(0x5CE1E6);
    bool catch_left = step >= 2 && step <= 4;
    bool flick_right = step == 7 || step == 8;
    mu_triangle(dc, cx - 15 * scale, cy - 11 * scale, cx - 7 * scale, cy - 11 * scale,
                cx + (gaze_x - 11) * scale - (catch_left ? 5 : 0), cy - 20 * scale,
                step == 3 || step == 4 ? MU_RGB(0xFFF0A2) : ear_col);
    mu_triangle(dc, cx + 6 * scale, cy - 11 * scale, cx + 15 * scale, cy - 11 * scale,
                cx + 13 * scale, cy - 16 * scale - (flick_right ? 3 : 0),
                flick_right ? MU_RGB(0xFFF0A2) : ear_col);
    if (step == 1 || step == 2) {
        /* Keep the glint on the tip as it turns, until the entire ear lights up. */
        int tip = cx - (catch_left ? 16 : 11);
        int base = cx - (catch_left ? 14 : 11);
        mu_triangle(dc, tip, cy - 20, base - 1, cy - 17, base + 1, cy - 17, MU_RGB(0xFFF0A2));
    }
    if (step >= 2) {
        draw_star(dc, cx + star_path[step][0], cy + star_path[step][1]);
    }

    /* Head shell */
    mu_area_t head = mu_rect(cx - 18 * scale, cy - 12 * scale, 36 * scale, 26 * scale);
    mu_rrect(dc, &head, 6 * scale, 0xE8F1FF, 0xB8CBE8);

    /* Face visor */
    mu_area_t visor = mu_rect(cx - 13 * scale, cy - 8 * scale, 26 * scale, 17 * scale);
    mu_rrect(dc, &visor, 4 * scale, 0x161B2E, 0x0E1220);

    /* Eyes (mood color reflects cp_core notify level) */
    mu_color_t eye_col = MU_RGB(avatar_eye_color(notify));
    int eye_x = cx + gaze_x * scale;
    int eye_y = cy + (gaze_y - 3) * scale;
    if (step && !peek_mode) {
        /* Look towards the incoming star, squeeze shut, then track the release. */
        int look = step == 1 ? 0 : step < 6 ? -2 : 2;
        int h = step == 3 ? 1 : 5;
        mu_area_t l = mu_rect(cx - 8 + look, cy - h + 1, 5, h);
        mu_area_t r = mu_rect(cx + 3 + look, cy - h + 1, 5, h);
        mu_fill(dc, &l, eye_col);
        mu_fill(dc, &r, eye_col);
    } else {
        draw_mimi_eye(dc, eye_x - 8 * scale, eye_y, scale, eye_col, notify, gaze_x, gaze_y);
        draw_mimi_eye(dc, eye_x + 3 * scale, eye_y, scale, eye_col, notify, gaze_x, gaze_y);
    }

    /* Mouth */
    int half = notify == CP_NOTIFY_NONE ? 3 : 2;
    int mouth_y = cy + 5 * scale - (peek_mode && scale == 1 ? 1 : 0);
    mu_area_t mouth = mu_rect(cx - half * scale, mouth_y, 2 * half * scale + 1, scale);
    mu_fill(dc, &mouth, eye_col);
    if (notify == CP_NOTIFY_INFO || notify == CP_NOTIFY_OK) {
        mu_area_t left = mu_rect(cx - 3 * scale, mouth_y - scale, scale, scale);
        mu_area_t right = mu_rect(cx + 3 * scale, mouth_y - scale, scale, scale);
        mu_fill(dc, &left, eye_col);
        mu_fill(dc, &right, eye_col);
    }

    if (!peek_mode) {
        /* Torso visible only in Expressive Home mode; hidden below neck in Quiet mode */
        cx = torso_x;
        mu_area_t body = mu_rect(cx - 11 * scale, cy + 15 * scale, 22 * scale, 16 * scale);
        mu_rrect(dc, &body, 5 * scale, 0xD2E2FA, 0x99B4DC);
        mu_area_t core = mu_rect(cx - 4 * scale, cy + 20 * scale, 8 * scale, 5 * scale);
        mu_fill(dc, &core, ear_col);
        mu_area_t fold = mu_rect(cx + 2 * scale, cy + 20 * scale, 2 * scale, 2 * scale);
        mu_fill(dc, &fold, MU_RGB(0x161B2E));
    }
}

static void draw_avatar_2d(const mu_dc_t *dc, int cx, int cy, bool peek_mode,
                           cp_notify_level_t notify) {
    draw_avatar_scaled(dc, cx, cy, peek_mode, notify, 1);
}

static const char *notice_text(void) { return s_has_ttf ? s_notice.text : s_notice_ascii; }

static bool editing_prompt(void) {
    return s_world.screen == CP_SCREEN_HOME && (s_wifi.menu.prompt || s_endpoints.menu.prompt);
}

static void layout_notice(notice_layout_t *layout, int limit, unsigned max_lines) {
    const char *text = notice_text();
    const char *line = text;
    *layout = (notice_layout_t){.width = limit};
    if (s_has_ttf) {
        int width = mu_text_width(s_font_sm, text);
        if (width < limit) {
            layout->width = width;
        }
    } else if (strlen(text) * 6 < (size_t)limit) {
        layout->width = (int)strlen(text) * 6;
    }
    while (*line && layout->rows < max_lines) {
        const char *end;
        const char *next;
        if (s_has_ttf) {
            next = mu_text_line(s_font_sm, line, limit, &end);
            if (*next && layout->rows == max_lines - 1) {
                mu_text_line(s_font_sm, line, limit - mu_text_width(s_font_sm, "..."), &end);
            }
        } else {
            size_t count = strlen(line);
            size_t capacity = (size_t)limit / 6;
            next = line + (count < capacity ? count : capacity);
            end = next;
            if (*next && layout->rows == max_lines - 1) {
                end -= 3;
            }
        }
        layout->line[layout->rows].first = (uint8_t)(line - text);
        layout->line[layout->rows].last = (uint8_t)(end - text);
        layout->rows++;
        line = next;
    }
    layout->more = *line != '\0';
}

static void draw_notice(const mu_dc_t *dc, int anchor_x, int head_top, int top_limit,
                        bool external) {
    if (s_notice.level == CP_NOTIFY_NONE) {
        return;
    }
    bool prompt = !external && editing_prompt();
    notice_layout_t prompt_layout;
    const notice_layout_t *layout = &s_notice_layout[external];
    if (prompt) {
        layout_notice(&prompt_layout, 200, 2);
        layout = &prompt_layout;
    }
    int display_width = external ? CP_UI_EXT_WIDTH : CP_UI_WIDTH;
    int line_height = s_has_ttf ? mu_font_line_h(s_font_sm) : 10;
    int width = layout->width + 12;
    int height = (int)layout->rows * line_height + 8;
    int x = anchor_x + 12 - width;
    if (x < 6) {
        x = 6;
    } else if (x > display_width - width - 6) {
        x = display_width - width - 6;
    }
    int y = prompt ? 76 : head_top + s_notice.offset_y - height - 6;
    if (y < top_limit) {
        y = top_limit;
    }
    uint32_t border = avatar_eye_color(s_notice.level);
    uint32_t top = s_notice.level == CP_NOTIFY_ERR ? 0x331C2A : 0x151F31;
    uint32_t bottom = s_notice.level == CP_NOTIFY_ERR ? 0x220F1A : 0x0D1423;
    mu_area_t bubble = mu_rect(x, y, width, height);
    mu_rrect(dc, &bubble, 4, top, bottom);
    mu_rrect_border(dc, &bubble, 4, 1, MU_RGB(border));
    int tail = x + width - 11;
    int base = y + height - 1;
    mu_triangle(dc, tail - 4, base, tail + 4, base, tail + 2, base + 5, MU_RGB(border));
    mu_triangle(dc, tail - 2, base, tail + 2, base, tail + 1, base + 3, MU_RGB(bottom));
    const char *text = notice_text();
    for (unsigned i = 0; i < layout->rows; i++) {
        int line_y = y + 4 + (int)i * line_height;
        if (line_y + line_height <= dc->clip.y1 || line_y > dc->clip.y2) {
            continue;
        }
        const char *first = text + layout->line[i].first;
        const char *last = text + layout->line[i].last;
        const bool dots = layout->more && i + 1 == layout->rows;
        if (s_has_ttf) {
            mu_draw_text_n(dc, x + 6, line_y, s_font_sm, MU_RGB(0xEEF4FF), first, last);
            if (dots) {
                mu_draw_text(dc, x + width - 6 - mu_text_width(s_font_sm, "..."), line_y, s_font_sm,
                             MU_RGB(0xEEF4FF), "...");
            }
        } else {
            draw_str(dc, x + 6, line_y + 1, MU_RGB(0xEEF4FF), first, (int)(last - first));
            if (dots) {
                draw_str(dc, x + width - 24, line_y + 1, MU_RGB(0xEEF4FF), "...", 3);
            }
        }
    }
}
static unsigned active_probe_count(const cp_ui_hardware_t *hardware) {
    unsigned active = 0;
    for (unsigned i = 0; i < CP_HW_PROBE_COUNT; i++) {
        active += hardware->probes[i].active;
    }
    return active;
}

static void draw_chevron(const mu_dc_t *dc, int tip, int y, int direction, mu_color_t ink) {
    for (int dy = -3; dy <= 3; dy++) {
        int x = tip - direction * (dy < 0 ? -dy : dy);
        mu_hline(dc, x, x + 1, y + dy, ink);
    }
}

static void draw_home_xmb(const mu_dc_t *dc) {
    mu_area_t backdrop = mu_rect(0, 15, 153, 120);
    mu_fill_opa(dc, &backdrop, MU_RGB(0x080C18), 100);

    const cp_xmb_category_t *category = &cp_xmb_categories[s_xmb.category];
    if (dc->clip.y1 <= 32 && dc->clip.y2 >= 21) {
        unsigned prev = (s_xmb.category + CP_XMB_CATEGORY_COUNT - 1) % CP_XMB_CATEGORY_COUNT;
        unsigned next = (s_xmb.category + 1) % CP_XMB_CATEGORY_COUNT;
        int half = 3 * (int)strlen(category->name);
        int left = 77 - half, right = 77 + half;
        const char *before = cp_xmb_categories[prev].name;
        draw_str(dc, left - 12 - 6 * (int)strlen(before), 21, MU_RGB(0x94ABC7), before, 8);
        draw_chevron(dc, left - 9, 24, -1, MU_RGB(CP_KEYCAP_ARROW));
        draw_str(dc, left, 21, MU_RGB(0xFFFFFF), category->name, 8);
        draw_chevron(dc, right + 6, 24, 1, MU_RGB(CP_KEYCAP_ARROW));
        draw_str(dc, right + 12, 21, MU_RGB(0x94ABC7), cp_xmb_categories[next].name, 8);
        mu_hline(dc, left, right - 2, 31, MU_RGB(0x5CE1E6));
    }
    for (int i = 0; i < category->count; i++) {
        int y = 51 + (i - s_xmb.item) * 23;
        if (y < 36 || y > 116) {
            continue;
        }
        const cp_xmb_item_t *item = &category->items[i];
        bool selected = i == s_xmb.item;
        if (selected) {
            mu_area_t selection = mu_rect(8, y - 3, 134, 20);
            mu_fill_opa(dc, &selection, MU_RGB(0x5CE1E6), 41);
            mu_area_t accent = mu_rect(8, y - 1, 2, 16);
            mu_fill(dc, &accent, MU_RGB(0x5CE1E6));
            char value_label[24];
            const char *description = item->description;
            const cp_xmb_setting_t *setting = cp_xmb_setting(item->action);
            if (setting) {
                int current = cp_xmb_setting_current(&s_xmb, &s_world, item->action);
                if (current >= 0 && current < setting->count) {
                    description = setting->options[current];
                }
            } else if (item->action == CP_XMB_OPEN_WIFI) {
                description = !s_world.wifi_on         ? "RADIO OFF"
                              : s_world.wifi_connected ? "CONNECTED"
                                                       : "RADIO ON";
            } else if (item->action == CP_XMB_OPEN_ZCLAW && s_endpoints.active_name[0]) {
                description = s_endpoints.active_name;
            } else if (item->action == CP_XMB_OPEN_MUSIC && s_music.selected) {
                description = s_music.title;
            } else if (item->action == CP_XMB_PICK_VOLUME) {
                snprintf(value_label, sizeof(value_label), "%u%%", (unsigned)s_music.volume);
                description = value_label;
            } else if (item->action == CP_XMB_OPEN_SCREEN && item->open_event == CP_EV_OPEN_HW) {
                snprintf(value_label, sizeof(value_label), "PINS + %u ACTIVE",
                         active_probe_count(&s_hardware));
                description = value_label;
            } else if (item->action == CP_XMB_SCAN_I2C && s_hardware.probes[CP_HW_I2C].result[0]) {
                description = s_hardware.probes[CP_HW_I2C].result;
            } else if (item->action == CP_XMB_TOGGLE_ADC_PROBE) {
                description =
                    s_hardware.probes[CP_HW_ADC].active ? "RUNNING EVERY 5S" : "ENTER TO ARM";
            } else if (item->action == CP_XMB_TEST_PIN_GUARD && s_hardware.guard_result) {
                description = s_hardware.guard_result;
            }
            if (item->action == CP_XMB_TOGGLE_ADC_PROBE && !s_hardware.probes[CP_HW_ADC].active) {
                draw_key_hint(dc, 15, y + 8, MU_RGB(0x9FD9E8), description);
            } else {
                draw_str(dc, 15, y + 8, MU_RGB(0x9FD9E8), description, 20);
            }
        }
        draw_str(dc, 15, y, selected ? MU_RGB(0xFFFFFF) : MU_RGB(0x9FB2D6), item->title, 20);
    }
    draw_key_hint(dc, 8, 122, MU_RGB(0x8192AE), "TAB:SIGNAGE OPT+M:MUSIC");
}

static const char *zclaw_item_detail(const cp_xmb_item_t *item) {
    if (item->action == CP_XMB_PICK_GUARD) {
        return cp_xmb_setting(CP_XMB_PICK_GUARD)->options[s_world.guard];
    }
    if (item->action == CP_XMB_OPEN_ENDPOINTS) {
        return s_endpoints.active_name;
    }
    return item->description;
}

static void draw_zclaw_menu(const mu_dc_t *dc) {
    mu_area_t sheet = mu_rect(0, 15, 190, 120);
    mu_fill_opa(dc, &sheet, MU_RGB(0x080C18), 164);
    draw_str(dc, 8, 20, MU_RGB(0xFFD166), "AI / ZCLAW", 16);
    mu_hline(dc, 8, 178, 30, MU_RGB(0x7D6948));
    for (int i = 0; i < CP_XMB_ZCLAW_ITEM_COUNT; i++) {
        int y = 43 + i * 26;
        bool selected = i == s_xmb.zclaw_item;
        if (selected) {
            mu_area_t row = mu_rect(8, y - 3, 172, 23);
            mu_fill_opa(dc, &row, MU_RGB(0x5CE1E6), 41);
        }
        const cp_xmb_item_t *item = &cp_xmb_zclaw_items[i];
        draw_str(dc, 15, y, selected ? MU_RGB(0xFFFFFF) : MU_RGB(0x9FB2D6), item->title, 20);
        draw_str(dc, 15, y + 9, MU_RGB(0x9FD9E8), zclaw_item_detail(item), 24);
    }
    draw_key_hint(dc, 8, 122, MU_RGB(0x9FB2D6), "ENTER:SELECT ESC:BACK");
}

static void draw_setting_picker(const mu_dc_t *dc, const cp_xmb_setting_t *setting, int selected,
                                int current) {
    mu_area_t sheet = mu_rect(0, 15, 190, 120);
    mu_fill_opa(dc, &sheet, MU_RGB(0x080C18), 164);
    draw_str(dc, 8, 20, MU_RGB(0xFFD166), setting->title, 24);
    if (s_xmb.picker == CP_XMB_PICK_BRIGHTNESS) {
        char original[16];
        snprintf(original, sizeof(original), "WAS: %u%%", cp_xmb_brightness_percent(current));
        draw_str(dc, 112, 20, MU_RGB(0x9FB2D6), original, 12);
    }
    mu_hline(dc, 8, 178, 30, MU_RGB(0x7D6948));
    for (int i = 0; i < setting->count; i++) {
        int y = setting->count <= 4 ? 40 + i * 21 : 47 + (i - selected) * 23;
        if (y < 35 || y > 116) {
            continue;
        }
        if (i == selected) {
            mu_area_t selection = mu_rect(8, y - 4, 172, 19);
            mu_fill_opa(dc, &selection, MU_RGB(0xFFD166), 41);
            mu_area_t accent = mu_rect(8, y - 2, 2, 15);
            mu_fill(dc, &accent, MU_RGB(0xFFD166));
        }
        if (i == current) {
            draw_str(dc, 15, y, MU_RGB(0xFFD166), "*", 1);
        }
        draw_str(dc, 23, y, i == selected ? MU_RGB(0xFFFFFF) : MU_RGB(0x9FB2D6),
                 setting->options[i], 21);
    }
    draw_key_hint(dc, 8, 122, MU_RGB(0x9FB2D6), "ENTER:SAVE ESC:CANCEL");
}

static void draw_music_spectrum(const mu_dc_t *dc, int x, int baseline, int width, int max_height,
                                unsigned bars, bool playing) {
    if (baseline <= dc->clip.y1 || baseline - max_height > dc->clip.y2) {
        return;
    }
    static const mu_color_t ink[CP_MUSIC_BANDS] = {
        MU_RGB(0x438DD8), MU_RGB(0x409BE0), MU_RGB(0x3CAAE4), MU_RGB(0x38B7E6), MU_RGB(0x37C6E6),
        MU_RGB(0x3AD2E4), MU_RGB(0x45DDDE), MU_RGB(0x55E6D3), MU_RGB(0x6AEBCA), MU_RGB(0x85F1C1),
    };
    int bar_width = (width / (int)bars) * 2 / 3;
    uint32_t spectrum = playing ? s_music.spectrum : 0;
    for (unsigned i = 0; i < bars; i++) {
        unsigned position = (CP_MUSIC_BANDS - 1u) * i;
        unsigned band = position / (bars - 1u);
        unsigned fraction = position % (bars - 1u);
        unsigned level = (spectrum >> (band * CP_MUSIC_BAND_BITS)) & CP_MUSIC_BAND_MAX;
        unsigned next =
            fraction ? (spectrum >> ((band + 1u) * CP_MUSIC_BAND_BITS)) & CP_MUSIC_BAND_MAX : level;
        unsigned blend = level * (bars - 1u - fraction) + next * fraction;
        int height = 2 + (max_height - 2) * (int)blend / (int)((bars - 1u) * CP_MUSIC_BAND_MAX);
        mu_area_t bar =
            mu_rect(x + width * (int)i / (int)bars, baseline - height, bar_width, height);
        mu_fill(dc, &bar, playing ? ink[band] : MU_RGB(0x526780));
        if (height > 3) {
            mu_hline(dc, bar.x1, bar.x2, bar.y1, MU_RGB(0xD7FFF6));
        }
    }
}

enum { MUSIC_HUD_HEIGHT = 30 };

static bool music_hud_visible(void) {
    return s_world.music_hud &&
           (!editing_prompt() || s_world.ext_lcd || s_notice.level == CP_NOTIFY_NONE);
}

static bool reader_music_hud(void) { return s_world.screen == CP_SCREEN_EPUB && s_books.reading; }

static mu_area_t music_hud_area(void) {
    if (reader_music_hud()) {
        return mu_rect(4, 120, 232, 14);
    }
    return mu_rect(8, editing_prompt() ? 84 : 14, 224, MUSIC_HUD_HEIGHT);
}

static const char *music_hud_action(void) {
    if (!s_music.selected) {
        return NULL;
    }
    return s_world.music == CP_MUSIC_PLAYING   ? "PAUSE"
           : s_world.music == CP_MUSIC_YIELDED ? "STOP"
           : s_music.position_ms               ? "RESUME"
                                               : "PLAY";
}

static void draw_music_hud(const mu_dc_t *dc, cp_music_state_t music) {
    mu_area_t hud = music_hud_area();
    int y = hud.y1;
    mu_rrect(dc, &hud, 6, 0x181E32, 0x0E1220);
    mu_rrect_border(dc, &hud, 6, 1, MU_RGB(0x459CAC));
    if (music == CP_MUSIC_PLAYING) {
        mu_triangle(dc, 15, y + 4, 15, y + 11, 22, y + 7, MU_RGB(0xFFFFFF));
    } else {
        mu_area_t left = mu_rect(15, y + 4, 2, 8);
        mu_area_t right = mu_rect(19, y + 4, 2, 8);
        mu_fill(dc, &left, MU_RGB(0xFFFFFF));
        mu_fill(dc, &right, MU_RGB(0xFFFFFF));
    }
    const char *title = s_music.selected ? s_music.title : "NO TRACK SELECTED";
    if (s_has_ttf) {
        const char *end;
        mu_text_line(s_font_sm, title, 135, &end);
        mu_draw_text_n(dc, 25, y + 3, s_font_sm, MU_RGB(0xFFFFFF), title, end);
    } else {
        draw_str(dc, 25, y + 4, MU_RGB(0xFFFFFF), title, 22);
    }
    unsigned seconds = s_music.position_ms / 1000;
    char detail[16];
    const char *status = music == CP_MUSIC_YIELDED ? "WAITING FOR MEMORY" : s_music.status;
    if (status) {
        draw_str(dc, 15, y + 15, MU_RGB(0xFFD166), status, 24);
    } else {
        snprintf(detail, sizeof(detail), "%u:%02u", seconds / 60, seconds % 60);
        draw_str(dc, 15, y + 15, MU_RGB(0x9FD9E8), detail, 8);
        mu_triangle(dc, 69, y + 15, 66, y + 17, 72, y + 17, MU_RGB(0x5CE1E6));
        mu_triangle(dc, 69, y + 21, 66, y + 19, 72, y + 19, MU_RGB(0x5CE1E6));
        snprintf(detail, sizeof(detail), "VOL %u%%", (unsigned)s_music.volume);
        draw_str(dc, 76, y + 15, MU_RGB(0xFFFFFF), detail, 8);
        if (s_music.selected) {
            draw_chevron(dc, 133, y + 18, -1, MU_RGB(CP_KEYCAP_ARROW));
            draw_chevron(dc, 151, y + 18, 1, MU_RGB(CP_KEYCAP_ARROW));
        }
    }
    if (s_music.selected) {
        mu_area_t track = mu_rect(15, y + 25, 142, 2);
        mu_fill(dc, &track, MU_RGB(0x364158));
        int width = (int)s_music.progress * 142 / 100;
        if (width) {
            mu_area_t progress = mu_rect(15, y + 25, width, 2);
            mu_fill(dc, &progress, MU_RGB(0x5CE1E6));
        }
    }
    draw_music_spectrum(dc, 166, y + 23, 54, 14, CP_MUSIC_BANDS, music == CP_MUSIC_PLAYING);
}

static void draw_volume_setting(const mu_dc_t *dc) {
    mu_area_t sheet = mu_rect(3, 16, 230, 116);
    mu_fill_opa(dc, &sheet, MU_RGB(0x0C101A), 204);
    draw_str(dc, 8, 22, MU_RGB(0xFFD166), "AUDIO VOL", 18);
    draw_str(dc, 121, 22, MU_RGB(0x9FB2D6), "UP:+10 DOWN:-10", 15);
    mu_hline(dc, 8, 225, 34, MU_RGB(0x7D6948));
    char value[7];
    snprintf(value, sizeof(value), "%u%%", (unsigned)s_music.volume);
    draw_text_utf8(dc, 12, 50, true, MU_RGB(0xFFFFFF), value, 6);
    mu_area_t bar = mu_rect(12, 74, 192, 8);
    mu_fill_opa(dc, &bar, MU_RGB(0xFFFFFF), 36);
    if (s_music.volume) {
        mu_area_t fill = mu_rect(12, 74, s_music.volume * 192 / 100, 8);
        mu_fill(dc, &fill, MU_RGB(0xFFD166));
    }
    draw_key_hint(dc, 8, 122, MU_RGB(0x9FB2D6), "ENTER:SAVE ESC:CANCEL");
}

static void draw_menu(const mu_dc_t *dc, const cp_ui_menu_t *menu, bool endpoints) {
    mu_area_t sheet = mu_rect(3, 16, 234, 117);
    mu_fill_opa(dc, &sheet, MU_RGB(0x0C101A), 222);
    draw_str(dc, 8, 20, MU_RGB(0x5CE1E6), menu->title, 35);
    mu_hline(dc, 8, 231, 30, MU_RGB(0x375171));
    if (menu->prompt) {
        mu_area_t field = mu_rect(8, 49, 223, 21);
        mu_rrect(dc, &field, 3, 0x27374A, 0x142236);
        size_t len = strlen(menu->field);
        const char *visible = menu->field + (len > 35 ? len - 35 : 0);
        if (endpoints) {
            draw_text_utf8(dc, 12, 52, false, MU_RGB(0xFFFFFF), visible, 35);
        } else {
            draw_str(dc, 12, 56, MU_RGB(0xFFFFFF), visible, 35);
        }
    } else {
        for (unsigned i = 0; i < menu->rows; i++) {
            const cp_ui_menu_row_t *row = &menu->row[i];
            int y = 34 + (int)i * 20;
            if (row->selected) {
                mu_area_t row_area = mu_rect(8, y, 223, 19);
                mu_fill_opa(dc, &row_area, MU_RGB(0x5CE1E6), 38);
                mu_area_t accent = mu_rect(8, y + 2, 2, 15);
                mu_fill(dc, &accent, MU_RGB(0x5CE1E6));
            }
            draw_text_utf8(dc, 13, y - 1, false,
                           row->selected ? MU_RGB(0xFFFFFF) : MU_RGB(0xB7C4E0), row->name, 34);
            if (endpoints) {
                draw_text_utf8(dc, 13, y + 8, false, MU_RGB(0x9FD9E8), row->detail, 34);
            } else {
                draw_str(dc, 13, y + 10, MU_RGB(0x9FD9E8), row->detail, 34);
            }
        }
    }
    const char *footer = menu->status[0] ? menu->status : "ENTER:SELECT  ESC:BACK";
    draw_key_hint(dc, 8, 122, menu->status[0] ? MU_RGB(0xFFD166) : MU_RGB(0x9FB2D6), footer);
}

static void draw_book_shelf(const mu_dc_t *dc) {
    bool hud = music_hud_visible();
    int top = hud ? 47 : 17;
    unsigned first = hud ? s_books.selected_row : 0;
    unsigned end = hud && first < s_books.rows ? first + 1 : s_books.rows;
    mu_area_t shade = mu_rect(0, 15, 230, 120);
    mu_fill_opa(dc, &shade, MU_RGB(0x080C18), 170);
    draw_text_utf8(dc, 8, top, false, MU_RGB(0x5CE1E6), s_books.title, 32);
    mu_hline(dc, 8, 222, top + 14, MU_RGB(0x375171));
    for (unsigned i = first; i < end; i++) {
        int y = top + 20 + (int)(i - first) * 19;
        bool chosen = i == s_books.selected_row;
        if (chosen) {
            mu_area_t row = mu_rect(8, y - 1, 214, 17);
            mu_fill_opa(dc, &row, MU_RGB(0x5CE1E6), 42);
        }
        draw_str(dc, 12, y + 3, MU_RGB(0x9FD9E8), s_books.folders[i] ? ">" : "*", 1);
        draw_text_utf8(dc, 23, y + 1, false, chosen ? MU_RGB(0xFFFFFF) : MU_RGB(0xB7C4E0),
                       s_books.lines[i], 30);
    }
    const char *footer = s_books.status;
    char controls[40];
    if (hud) {
        if (!s_books.rows) {
            draw_key_hint(dc, 8, top + 22, MU_RGB(0x9FB2D6), s_books.status);
        }
        const char *action = music_hud_action();
        footer = "ESC:CLOSE HUD";
        if (action) {
            snprintf(controls, sizeof(controls), "ENTER:%s  ESC:CLOSE HUD", action);
            footer = controls;
        }
    } else if (s_books.music && s_books.rows &&
               (!strcmp(footer, "PLAYING") || !strcmp(footer, "ENTER:OPEN  ESC:BACK"))) {
        snprintf(controls, sizeof(controls), "%s  -/+:VOL %u%%",
                 s_music.selected ? "OPT+M:HUD" : "ENTER:OPEN  ESC:BACK", (unsigned)s_music.volume);
        footer = s_music.selected && s_music.status ? s_music.status : controls;
    }
    draw_key_hint(dc, 8, 122, MU_RGB(0x9FB2D6), footer);
}

static void draw_fitted_line(const mu_dc_t *dc, int x, int y, int width, bool heading,
                             mu_color_t ink, const char *label) {
    if (!*label || y > dc->clip.y2 || y + 24 <= dc->clip.y1) {
        return;
    }
    if (s_has_ttf) {
        mu_font_t font = heading ? s_font_md : s_font_sm;
        const char *end;
        mu_text_line(font, label, width, &end);
        mu_draw_text_n(dc, x, y, font, ink, label, end);
    } else {
        draw_str(dc, x, y + 2, ink, label, width / 6);
    }
}

static void draw_reader_music_hud(const mu_dc_t *dc) {
    mu_area_t area = music_hud_area();
    mu_rrect(dc, &area, 3, 0x181E32, 0x0E1220);
    mu_rrect_border(dc, &area, 3, 1, MU_RGB(0x459CAC));
    const char *action = music_hud_action();
    draw_fitted_line(dc, 9, 121, 78, false, MU_RGB(0x9FD9E8),
                     action ? s_music.title : "NO TRACK SELECTED");
    char volume[8];
    snprintf(volume, sizeof(volume), "%u%%", (unsigned)s_music.volume);
    draw_str(dc, 89, 123, MU_RGB(0x5CE1E6), volume, 4);
    char controls[25];
    const char *hint = "ESC:CLOSE";
    if (action) {
        snprintf(controls, sizeof(controls), "ENTER:%s  ESC:CLOSE", action);
        hint = controls;
    }
    draw_key_hint(dc, 113, 123, MU_RGB(0xE5EBF7), hint);
}

enum { NOTE_SOURCE_ROWS = 3 };

static unsigned note_source_rows(const cp_note_cell_t *cell, const char *caret,
                                 const char *lines[NOTE_SOURCE_ROWS]) {
    const char *line = cp_note_is_code_cell(cell) ? cp_note_code_body(cell) : cell->source;
    unsigned count = 0;
    for (;;) {
        if (count == NOTE_SOURCE_ROWS) {
            if (line > caret) {
                break;
            }
            memmove(lines, lines + 1, (NOTE_SOURCE_ROWS - 1) * sizeof(*lines));
            count--;
        }
        lines[count++] = line;
        const char *newline = strchr(line, '\n');
        if (!newline) {
            break;
        }
        line = newline + 1;
    }
    return count;
}

static int note_glyph_width(const char *first, const char *end) {
    if (!s_has_ttf) {
        return 6;
    }
    char glyph[5] = {0};
    size_t bytes = (size_t)(end - first);
    if (bytes >= sizeof(glyph)) {
        return 6;
    }
    memcpy(glyph, first, bytes);
    return mu_text_width(s_font_sm, glyph);
}

static void draw_note_span(const mu_dc_t *dc, int x, int y, int right, const char *text,
                           const char *first, const char *end, bool code, mu_color_t base) {
    if (y > dc->clip.y2 || y + 16 <= dc->clip.y1)
        return;
    uint8_t ink[CP_NOTE_MAX_SOURCE];
    cp_note_highlight(text, code, ink);
    const mu_color_t colors[] = {base,
                                 MU_RGB(0x5CE1E6),
                                 MU_RGB(0x94C4FF),
                                 MU_RGB(0x80E6AC),
                                 MU_RGB(0xF6A7EE),
                                 MU_RGB(0xB2BEE0)};
    mu_dc_t clipped = *dc;
    if (clipped.clip.x2 > right)
        clipped.clip.x2 = right;
    if (clipped.clip.x1 > clipped.clip.x2)
        return;
    while (first < end && x < right) {
        uint8_t kind = ink[first - text];
        const char *next = first + 1;
        while (next < end && ink[next - text] == kind)
            next++;
        if (s_has_ttf)
            mu_draw_text_n(&clipped, x, y, s_font_sm, colors[kind], first, next);
        else
            draw_str(&clipped, x, y + 1, colors[kind], first, (int)(next - first));
        if (next == end)
            break;
        while (first < next) {
            const char *glyph = first++;
            while (first < next && ((unsigned char)*first & 0xc0) == 0x80)
                first++;
            x += note_glyph_width(glyph, first);
        }
    }
}

static void draw_note_line(const mu_dc_t *dc, int x, int y, int right, const char *text, bool code,
                           mu_color_t base) {
    draw_note_span(dc, x, y, right, text, text, text + strcspn(text, "\n"), code, base);
}

static void draw_note_source_row(const mu_dc_t *dc, int x, int y, const char *line,
                                 const char *caret, mu_color_t ink, const char *text, bool code) {
    enum { RIGHT = 187 };
    if (y > dc->clip.y2 || y + 16 <= dc->clip.y1) {
        return;
    }
    const char *end = line + strcspn(line, "\n");
    const char *first = line;
    int caret_width = 0;
    bool selected = caret >= line && caret <= end;
    if (selected) {
        first = caret;
        while (first > line) {
            const char *prior = first - 1;
            while (prior > line && ((unsigned char)*prior & 0xc0u) == 0x80u) {
                prior--;
            }
            int advance = note_glyph_width(prior, first);
            if (caret_width + advance > RIGHT - x - 3) {
                break;
            }
            caret_width += advance;
            first = prior;
        }
    }
    draw_note_span(dc, x, y, RIGHT, text, first, end, code, ink);
    if (first != line) {
        mu_vline(dc, 17, y + 3, y + 8, MU_RGB(0x9FB2D6));
    }
    if (selected) {
        mu_area_t cursor = mu_rect(x + caret_width, y + 2, 2, 9);
        mu_fill(dc, &cursor, MU_RGB(0xFFD166));
    }
}

static void draw_note_result(const mu_dc_t *dc, const cp_note_cell_t *cell, int x, int y,
                             int right) {
    mu_color_t ink = cell->output_is_error ? MU_RGB(0xFF5C77) : MU_RGB(0x5EF29D);
    if (cell->output_stale) {
        draw_text_utf8(dc, x, y, false, MU_RGB(0x9FB2D6), "LAST", 4);
        x += 29;
    }
    draw_text_utf8(dc, x, y, false, ink, cell->output_is_error ? "ERR" : "=>", 3);
    x += cell->output_is_error ? 26 : 16;
    if (cell->output_stale || cell->output_is_error)
        draw_fitted_line(dc, x, y, right - x, false, ink, cell->output);
    else
        draw_note_line(dc, x, y, right, cell->output, false, ink);
}

static void draw_remote_rows(const mu_dc_t *dc, const char *text, unsigned skip, int x,
                             int y, int right, unsigned rows, bool code, mu_color_t ink) {
    char line[CP_REMOTE_ROW_CAP];
    for (unsigned i = 0; text && *text && i < skip + rows; i++) {
        text = cp_remote_note_row(text, REMOTE_COLUMNS, line);
        if (i >= skip) {
            draw_note_line(dc, x, y + (int)(i - skip) * 13, right, line, code, ink);
        }
    }
}

static void draw_remote_note(const mu_dc_t *dc, int width, int height) {
    mu_area_t bg = mu_rect(0, 0, width, height);
    mu_fill(dc, &bg, MU_RGB(0x121D36));
    mu_hline(dc, 0, width - 1, 16, MU_RGB(0x2B3A5E));
    const char *title = s_remote_note.watching ? "NOTES // PC WATCH" : "NOTES // PC SCRIPT";
    draw_note_line(dc, 6, 2, width - 51, title, false, MU_RGB(0x5CE1E6));
    bool running = s_remote_note.status == CP_REMOTE_RUNNING;
    bool error = s_remote_note.status == CP_REMOTE_ERROR;
    mu_color_t status_ink = error ? MU_RGB(0xFF5C77) : MU_RGB(0x5EF29D);
    draw_note_line(dc, width - 48, 2, width - 4, running ? "RUN" : error ? "ERR" : "OK",
                   false, status_ink);
    if (!s_remote_note.output_view) {
        draw_note_line(dc, 6, 24, 18, "=", false, MU_RGB(0x5CE1E6));
        draw_remote_rows(dc, s_remote_note.source, s_remote_note.row, 19, 23, width - 5, 4,
                         true, MU_RGB(0xE8F1FF));
        mu_hline(dc, 5, width - 5, 77, MU_RGB(0x2B3A5E));
        draw_note_line(dc, 6, 79, width - 5,
                       s_remote_note.dropped ? "OUTPUT (LATEST ONLY)" : "OUTPUT",
                       false, MU_RGB(0x9FB2D6));
        unsigned total = cp_remote_note_rows(s_remote_note.output, REMOTE_COLUMNS);
        draw_remote_rows(dc, s_remote_note.output, total > 2 ? total - 2 : 0, 10, 92,
                         width - 5, 2, false, status_ink);
    } else {
        draw_note_line(dc, 6, 20, width - 5,
                       s_remote_note.dropped ? "OUTPUT (LATEST ONLY)" : "OUTPUT",
                       false, MU_RGB(0x9FB2D6));
        draw_remote_rows(dc, s_remote_note.output, s_remote_note.row, 8, 34, width - 5, 6,
                         false, status_ink);
    }
    draw_note_line(dc, 6, 122, width - 5, "UP/DOWN   ENTER:SWITCH   ESC:BACK", false,
                   MU_RGB(0x9FB2D6));
}

static void book_page_label(char *out, size_t size) {
    if (s_books.total) {
        snprintf(out, size, "%u / %u", s_books.page, s_books.total);
    } else {
        snprintf(out, size, "%u / --", s_books.page);
    }
}

static void draw_book_reader(const mu_dc_t *dc) {
    mu_area_t sheet = mu_rect(0, 15, CP_UI_WIDTH, 120);
    mu_fill_opa(dc, &sheet, MU_RGB(0x0E1119), s_world.ext_lcd ? 112 : 144);
    if (!s_books.reading) {
        draw_str(dc, 8, 23, MU_RGB(0x9FD9E8), "CHOOSE A BOOK FROM THE SHELF", 36);
        return;
    }
    char page[25];
    book_page_label(page, sizeof(page));
    if (s_world.ext_lcd) {
        draw_fitted_line(dc, 10, 22, 212, true, MU_RGB(0x7AD9E8), s_books.chapter_title);
        int scale = strlen(page) > 11 ? 1 : 2;
        draw_bitmap_text(dc, 10, 44, MU_RGB(0xFFFFFF), page, 132 / (6 * scale), scale);
        char percent[18];
        snprintf(percent, sizeof(percent), "%s%u%%", s_books.total ? "" : "EST. ",
                 s_books.progress);
        draw_str(dc, 148, 54, MU_RGB(0x5EF29D), percent, 11);
        mu_area_t track = mu_rect(10, 70, 174, 6);
        mu_rrect(dc, &track, 3, 0x33435C, 0x26344C);
        int filled = (int)(174u * s_books.progress / 100u);
        if (filled) {
            mu_area_t progress = mu_rect(10, 70, filled, 6);
            mu_rrect(dc, &progress, 3, 0x5CE1E6, 0x5CE1E6);
        }
        if (s_music.selected) {
            bool playing = s_world.music == CP_MUSIC_PLAYING;
            const char *status = playing                             ? "BGM"
                                 : s_world.music == CP_MUSIC_YIELDED ? "BGM WAITING"
                                                                     : "BGM PAUSED";
            mu_color_t ink = playing ? MU_RGB(0xFF9ECB) : MU_RGB(0x9FB2D6);
            draw_str(dc, 10, 88, ink, status, 12);
            draw_fitted_line(dc, 10, 99, 167, false, ink, s_music.title);
        } else {
            draw_str(dc, 10, 91, MU_RGB(0x9FB2D6), "BGM --", 6);
        }
    } else {
        char number[24];
        snprintf(number, sizeof(number), "%u", s_books.page);
        if (s_books.total) {
            snprintf(number, sizeof(number), "%u/%u", s_books.page, s_books.total);
        }
        int number_x = 232 - (int)strlen(number) * 6;
        draw_fitted_line(dc, 8, 15, number_x - 16, false, MU_RGB(0x9FD9E8), s_books.chapter_title);
        draw_str(dc, number_x, 19, MU_RGB(0x9FB2D6), number, 24);
        mu_hline(dc, 8, 232, 29, MU_RGB(0x375171));
        for (unsigned i = 0; i < s_books.rows; i++) {
            bool code = (s_books.code_lines & (1u << i)) != 0;
            draw_text_utf8(dc, 8, 33 + (int)i * 12, false,
                           code ? MU_RGB(0x5EF29D) : MU_RGB(0xE5EBF7), s_books.lines[i], 32);
        }
    }
    draw_str(dc, 8, 122, MU_RGB(0x9FB2D6), s_books.status, 33);
}

static void draw_external_book(const mu_dc_t *dc) {
    if (!s_books.reading) {
        return;
    }
    mu_area_t shade = mu_rect(0, 0, CP_UI_EXT_WIDTH, CP_UI_EXT_HEIGHT);
    mu_fill_opa(dc, &shade, MU_RGB(0x0E111A), 86);
    mu_area_t heading = mu_rect(0, 0, CP_UI_EXT_WIDTH, 23);
    mu_fill_opa(dc, &heading, MU_RGB(0x181E30), 198);
    char label[150];
    snprintf(label, sizeof(label), "%s / %s", s_books.title, s_books.chapter_title);
    char page[25];
    book_page_label(page, sizeof(page));
    int page_x = CP_UI_EXT_WIDTH - 12 - (int)strlen(page) * 6;
    draw_fitted_line(dc, 10, 4, page_x - 16, false, MU_RGB(0x7AD9E8), label);
    draw_str(dc, page_x, 8, MU_RGB(0x9FB2D6), page, 24);
    for (unsigned i = 0; i < s_books.rows; i++) {
        bool code = (s_books.code_lines & (1u << i)) != 0;
        draw_fitted_line(dc, 16, 37 + (int)i * 25, 284, true,
                         code ? MU_RGB(0x5EF29D) : MU_RGB(0xE5EBF7), s_books.lines[i]);
    }
}

static const cp_ui_adc_sample_t *latest_adc_sample(void) {
    unsigned last = (s_hardware.adc_next + CP_HW_ADC_HISTORY - 1) % CP_HW_ADC_HISTORY;
    return s_hardware.adc_count ? &s_hardware.adc_history[last] : NULL;
}

static void draw_hw_monitor(const mu_dc_t *dc) {
    static const char *const names[CP_HW_PROBE_COUNT] = {
        "GPIO1_ADC.JS",
        "I2C_PING",
        "EXT_PIR.JS",
    };
    static const char *const switch_names[] = {"GPIO1 ADC", "I2C PING", "GPIO2 INPUT"};
    bool switchboard = s_world.ext_lcd;
    bool blocked = !cp_pin_allowed(s_world.guard, CP_PIN_EXT, CP_PIN_OP_READ);
    const cp_ui_adc_sample_t *last_adc = latest_adc_sample();
    mu_area_t shade = mu_rect(0, 15, CP_UI_WIDTH, CP_UI_HEIGHT - 15);
    mu_fill_opa(dc, &shade, MU_RGB(0x0C101A), 100);
    if (switchboard) {
        draw_str(dc, 8, 20, MU_RGB(0xC792EA), "PROBE SWITCHBOARD", 22);
        if (blocked) {
            draw_str(dc, 157, 20, MU_RGB(0xFF8FA3), "LOCKED", 6);
        }
    } else {
        const cp_ui_probe_t *adc = &s_hardware.probes[CP_HW_ADC];
        const char *pir = s_hardware.probes[CP_HW_PIR].result;
        char g1[24];
        char g2[24];
        const char *g1_value = last_adc ? "LAST" : "--";
        if (adc->active && s_hardware.adc_status == CP_HW_ADC_CURRENT) {
            g1_value = adc->result;
        }
        snprintf(g1, sizeof(g1), "G1:%s", blocked ? "BLOCKED" : g1_value);
        snprintf(g2, sizeof(g2), "G2:%s", blocked ? "BLOCKED" : *pir ? pir : "--");
        const char *const pins[] = {g1, g2, "G8:SDA", "G9:SCL", "G37:LCD", "G40:SD"};
        draw_str(dc, 6, 17, MU_RGB(0x5EF29D), "GPIO / BUS", 12);
        for (int i = 0; i < 6; i++) {
            int x = 6 + (i % 3) * 76;
            int y = 26 + (i / 3) * 14;
            bool protected = i >= 4;
            mu_area_t chip = mu_rect(x, y, 72, 12);
            mu_rrect(dc, &chip, 3, protected ? 0x412332 : 0x142A3A,
                     protected ? 0x2A1925 : 0x101F2E);
            draw_str(dc, x + 4, y + 2, protected ? MU_RGB(0xFF8FA3) : MU_RGB(0x9EEAF2), pins[i],
                     11);
        }
        draw_str(dc, 6, 55, MU_RGB(0xC792EA), "SCHEDULED PROBES", 21);
    }
    for (unsigned i = 0; i < CP_HW_PROBE_COUNT; i++) {
        const cp_ui_probe_t *probe = &s_hardware.probes[i];
        bool selected = i == s_hardware.selected;
        int y = switchboard ? 35 + (int)i * 27 : 66 + (int)i * 18;
        mu_area_t row = mu_rect(6, y, 176, switchboard ? 22 : 17);
        if (selected || switchboard) {
            mu_fill_opa(dc, &row, MU_RGB(0xC792EA), selected ? 41 : 15);
        }
        if (switchboard) {
            mu_rrect_border(dc, &row, 4, 1, selected ? MU_RGB(0x5CE1E6) : MU_RGB(0x364158));
            mu_area_t pill = mu_rect(12, y + 5, 24, 12);
            uint32_t fill = probe->active ? 0x5EF29D : 0x4A5570;
            mu_rrect(dc, &pill, 6, fill, fill);
            draw_str(dc, probe->active ? 19 : 16, y + 8,
                     probe->active ? MU_RGB(0x0A1410) : MU_RGB(0xCDD6EB),
                     probe->active ? "ON" : "OFF", 3);
            draw_str(dc, 42, y + 8, MU_RGB(0xFFFFFF), switch_names[i], 20);
        } else {
            mu_area_t led = mu_rect(9, y + 3, 4, 8);
            mu_fill(dc, &led, probe->active ? MU_RGB(0x5EF29D) : MU_RGB(0x657391));
            draw_str(dc, 16, y + 1, selected ? MU_RGB(0xFFFFFF) : MU_RGB(0xB7C4E0), names[i], 23);
            char status[42];
            if (blocked) {
                snprintf(status, sizeof(status), "%s", probe->active ? "ON  BLOCKED" : "OFF");
            } else if (probe->active && i == CP_HW_ADC &&
                       s_hardware.adc_status == CP_HW_ADC_WAITING) {
                snprintf(status, sizeof(status), "ON  WAITING");
            } else if (probe->active && probe->result[0]) {
                snprintf(status, sizeof(status), "ON %uS %s %uMS", (unsigned)probe->interval_s,
                         probe->result, (unsigned)probe->elapsed_ms);
            } else if (!probe->active && i == CP_HW_ADC && last_adc) {
                snprintf(status, sizeof(status), "OFF LAST %u MV", last_adc->mv);
            } else if (probe->result[0]) {
                snprintf(status, sizeof(status), "OFF LAST %s", probe->result);
            } else {
                snprintf(status, sizeof(status), "%s", probe->active ? "ON  WAITING" : "OFF");
            }
            draw_str(dc, 16, y + 9, probe->active ? MU_RGB(0x7EE3B8) : MU_RGB(0x7784A3), status,
                     27);
        }
    }
    draw_key_hint(dc, 6, 124, MU_RGB(0x9FB2D6), "ENTER:TOGGLE ESC:BACK");
}

static const cp_xmb_setting_t *active_picker(void) {
    const cp_xmb_setting_t *picker = cp_xmb_setting(s_xmb.picker);
    int preview = s_world.preview_value;
    return s_world.setting_edit == CP_EDIT_PICKING && picker && preview >= 0 &&
                   preview < picker->count
               ? picker
               : NULL;
}

static cp_bg_scene_t visible_scene(void) {
    cp_bg_scene_t scene = active_picker() && s_xmb.picker == CP_XMB_PICK_SCENE
                              ? (cp_bg_scene_t)s_world.preview_value
                              : s_world.scene;
    if (scene == CP_SCENE_FLOWER && (s_bg_pending_qjs || s_world.heavy_bg_yielded ||
                                     s_world.qjs != CP_QJS_NONE || s_world.tls_active)) {
        return CP_SCENE_WAVE;
    }
    return scene;
}

static void rebuild_scene(void) {
    cp_bg_mode_t mode = cp_bg_mode(&s_world);
    cp_bg_scene_t scene = visible_scene();
    unsigned level = s_world.music == CP_MUSIC_PLAYING ? s_music.level : 0;
    uint64_t phase = s_bg_phase_hundredths / 100;
    cp_ui_scene_build(&s_scene, CP_UI_WIDTH, CP_UI_HEIGHT, scene, mode, s_bg_quiet, phase, level,
                      s_clock_minute);
    if (s_world.ext_lcd) {
        cp_ui_scene_build(&s_ext_scene, CP_UI_EXT_WIDTH, CP_UI_EXT_HEIGHT, scene, mode, s_bg_quiet,
                          phase, level, s_clock_minute);
    }
}

void cp_ui_clock_text(char clock[12]) {
    if (s_clock_minute >= 0) {
        snprintf(clock, 12, "%02u:%02u JST", (unsigned)s_clock_minute / 60 % 24,
                 (unsigned)s_clock_minute % 60);
    } else {
        memcpy(clock, "--:-- JST", sizeof("--:-- JST"));
    }
}

static void build_stage(uint64_t now_ms) {
    if (!s_stage) {
        s_stage = heap_caps_malloc(sizeof(*s_stage), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_stage) {
            return;
        }
    }
    int y = (s_world.ext_lcd ? 122 : 71) + s_notice.offset_y;
    cp_avatar_build(s_stage, s_world.ext_lcd ? 214 : 166, y, s_world.ext_lcd ? 70 : 40, now_ms,
                    s_stage_yaw, s_world.music == CP_MUSIC_PLAYING, s_music.level,
                    avatar_eye_color(s_notice.level));
}

static void release_stage(void) {
    heap_caps_free(s_stage);
    s_stage = NULL;
    s_next_stage_frame = 0;
}

/* In dual mode the large avatar speaks on the upper panel in HOME and SIGNAGE.
 * Quiet panes still have the small speaking avatar next to the controls. */
static bool avatar_on_external(void) {
    return s_world.ext_lcd &&
           (s_world.screen == CP_SCREEN_HOME || s_world.screen == CP_SCREEN_SIGNAGE);
}

static bool home_modal(void) {
    return s_wifi.menu.visible || s_books.shelf || s_music.editing_volume || s_xmb.zclaw_menu;
}

static void draw_cardputer_avatar(const mu_dc_t *dc, bool bubble_only) {
    if (avatar_on_external()) {
        return;
    }
    int x = 218;
    int y = 129;
    bool peek = true;
    if (s_world.screen == CP_SCREEN_HOME) {
        bool modal = home_modal();
        if (modal && s_notice.level == CP_NOTIFY_NONE) {
            return;
        }
        if (!modal) {
            x = 196;
            y = 70;
            peek = false;
        }
    } else if (s_world.screen == CP_SCREEN_SIGNAGE) {
        x = 166;
        y = 71;
        peek = false;
    }
    if (bubble_only) {
        if (s_world.screen == CP_SCREEN_NOTE && s_notice.note_save_status) {
            return;
        }
        bool music_shelf = s_world.screen == CP_SCREEN_HOME && s_books.shelf && s_books.music;
        if ((music_shelf || reader_music_hud()) && music_hud_visible() && s_music.selected &&
            s_notice.level == CP_NOTIFY_INFO && strcmp(s_notice.text, s_music.title) == 0) {
            return;
        }
        draw_notice(dc, x, y - (s_stage ? 38 : 20), s_world.music_hud ? 50 : 16, false);
    } else if (s_stage) {
        cp_avatar_draw(s_stage, dc);
    } else {
        draw_avatar_2d(dc, x, y, peek, s_notice.level);
    }
}

static void draw_screen_cb(mu_obj_t *o, const mu_dc_t *dc, const mu_area_t *a) {
    (void)o;
    (void)a;
    if (s_remote_note.visible) {
        draw_remote_note(dc, CP_UI_WIDTH, CP_UI_HEIGHT);
        return;
    }
    const cp_xmb_setting_t *picker = active_picker();
    int preview = s_world.preview_value;
    cp_ui_scene_draw(&s_scene, dc);

    /* 2. Top Status Bar (14px) */
    mu_area_t bar = mu_rect(0, 0, CP_UI_WIDTH, 14);
    mu_fill_opa(dc, &bar, MU_RGB(0x090D18), 185);
    mu_hline(dc, 0, CP_UI_WIDTH - 1, 14, MU_RGB(0x2B3A5E));

    const char *title = "CLAWPUTER // XMB";
    mu_color_t title_color = MU_RGB(0x5CE1E6);
    if (s_world.screen == CP_SCREEN_NOTE) {
        if (s_notice.level != CP_NOTIFY_NONE && s_notice.note_save_status &&
            (s_notice.level != CP_NOTIFY_OK || !s_note.dirty)) {
            title = s_notice.level == CP_NOTIFY_OK ? "NOTE SAVED" : "NOTE SAVE FAILED";
            title_color = MU_RGB(avatar_eye_color(s_notice.level));
        } else if (s_note.save_failed) {
            title = "NOTES* CTRL+S:RETRY";
        } else if (s_note.dirty) {
            title = "NOTES* CTRL+S:SAVE";
        } else {
            title = "NOTES // QUICKJS";
        }
    } else if (s_world.screen == CP_SCREEN_AGENT) {
        title = "AGENT // ZCLAW";
    } else if (s_world.screen == CP_SCREEN_EPUB) {
        title = s_books.reading ? s_books.title : "BOOKS // EPUB";
    } else if (s_world.screen == CP_SCREEN_HW) {
        title = "HW // PROBES";
    } else if (s_world.screen == CP_SCREEN_SIGNAGE) {
        title = s_stage ? "SIGNAGE // 3D" : "SIGNAGE // 2D";
    }
    if (s_world.screen == CP_SCREEN_EPUB && s_books.reading && s_has_ttf) {
        const char *end;
        mu_text_line(s_font_sm, title, 145, &end);
        mu_draw_text_n(dc, 6, 1, s_font_sm, MU_RGB(0x5CE1E6), title, end);
    } else {
        draw_text_utf8(dc, 6, 1, false, title_color, title, 20);
    }

    if (s_ime.on) {
        mu_area_t badge = mu_rect(158, 1, 20, 12);
        mu_rrect(dc, &badge, 3, 0x264A7A, 0x1A3359);
        const char *mode_lbl = (s_ime.mode == SKK_MODE_KATA) ? "ア" : "あ";
        draw_text_utf8(dc, 162, 1, false, MU_RGB(0xFFD166), s_has_ttf ? mode_lbl : "JP", 2);
    } else if (s_world.screen == CP_SCREEN_NOTE) {
        draw_key_hint(dc, 148, 3, MU_RGB(0x9FB2D6), "OPT+J");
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
        if (s_music.editing_volume) {
            draw_volume_setting(dc);
        } else if (s_wifi.menu.visible) {
            draw_menu(dc, &s_wifi.menu, false);
        } else if (s_endpoints.menu.visible) {
            draw_menu(dc, &s_endpoints.menu, true);
        } else if (s_books.shelf) {
            draw_book_shelf(dc);
        } else if (picker) {
            draw_setting_picker(dc, picker, preview,
                                cp_xmb_setting_current(&s_xmb, &s_world, s_xmb.picker));
        } else if (s_xmb.zclaw_menu) {
            draw_zclaw_menu(dc);
        } else {
            draw_home_xmb(dc);
        }
    } else if (s_world.screen == CP_SCREEN_NOTE) {
        /* Quiet translucent notebook sheet + cells with = code gutter & immutable => output */
        bool show_ime = s_ime.on && (s_ime.preedit[0] != '\0' || s_ime.cand_count > 0);
        bool show_names = !show_ime && s_note.names[0];
        int sheet_h = show_ime ? 84 : show_names ? 87 : 102;
        if (show_names) {
            draw_key_hint(dc, 9, 109, MU_RGB(0x5CE1E6), "^I");
            draw_fitted_line(dc, 26, 106, 169, false, MU_RGB(0xA8F2CD), s_note.names);
        }
        mu_area_t sheet = mu_rect(6, 18, 192, sheet_h);
        mu_fill_opa(dc, &sheet, MU_RGB(0x0D1324), 210);
        mu_rrect_border(dc, &sheet, 4, 1, MU_RGB(0x2D406B));

        int row_h = s_has_ttf ? 13 : 11;
        int max_y = 18 + sheet_h - row_h;
        int y = 21;
        int start_idx = s_note.cursor;
        int end_idx = s_note.count;
        const cp_note_cell_t *current = &s_note.cells[s_note.cursor];
        const char *caret = current->source + s_note.caret;
        const char *lines[NOTE_SOURCE_ROWS];
        unsigned current_rows = note_source_rows(current, caret, lines);
        if (s_world.ext_lcd) {
            end_idx = start_idx < s_note.count ? start_idx + 1 : s_note.count;
        } else if (start_idx < s_note.count) {
            int selected_last_y = y + row_h * ((int)current_rows - 1 + current->has_output);
            while (start_idx > 0) {
                int previous_height = row_h * (s_note.cells[start_idx - 1].has_output ? 2 : 1) + 2;
                if (selected_last_y + previous_height > max_y) {
                    break;
                }
                selected_last_y += previous_height;
                start_idx--;
            }
        }
        for (int i = start_idx; i < end_idx && y <= max_y; i++) {
            const cp_note_cell_t *c = &s_note.cells[i];
            bool is_code = cp_note_is_code_cell(c);
            bool active = (i == s_note.cursor);
            int source_rows = active ? (int)current_rows : 1;
            int cell_h = row_h * (source_rows + c->has_output) + 1;
            if (active) {
                mu_area_t hi = mu_rect(9, y - 1, 186, cell_h);
                mu_fill_opa(dc, &hi, MU_RGB(0x1F355C), 160);
            }
            if (active) {
                const char *first = is_code ? cp_note_code_body(c) : c->source;
                for (unsigned row = 0; row < current_rows; row++) {
                    int row_y = y + (int)row * row_h;
                    if (is_code && lines[row] == first) {
                        draw_text_utf8(dc, 11, row_y, false, MU_RGB(0x5CE1E6), "=", 1);
                    } else if (lines[row] != first) {
                        mu_vline(dc, 12, row_y + 2, row_y + 8, MU_RGB(0x7784A3));
                    }
                    draw_note_source_row(dc, 20, row_y, lines[row], caret,
                                         is_code ? MU_RGB(0xE8F1FF) : MU_RGB(0xFFD166), first,
                                         is_code);
                }
            } else if (is_code) {
                /* Distinct '=' gutter accent */
                draw_text_utf8(dc, 11, y, false, MU_RGB(0x5CE1E6), "=", 1);
                draw_note_line(dc, 20, y, 190, cp_note_code_body(c), true, MU_RGB(0xE8F1FF));
            } else {
                draw_note_line(dc, 11, y, 190, c->source, false, MU_RGB(0xFFD166));
            }
            y += row_h * source_rows;
            if (c->has_output && y <= max_y) {
                draw_note_result(dc, c, 14, y, 190);
                y += row_h;
            }
            y += 2;
        }
        if (!show_ime && s_note.cursor < s_note.count) {
            bool code = cp_note_is_code_cell(&s_note.cells[s_note.cursor]);
            draw_key_hint(dc, 6, 123, MU_RGB(0x9FB2D6),
                          code ? "^ENTER:ONE FN+ENTER:DOWN ^N:NEW"
                               : "FN+ENTER:DOWN ^N:NEW ^S:SAVE");
        }
        if (show_ime) {
            mu_area_t bar_ime = mu_rect(6, 104, 192, 28);
            mu_fill_opa(dc, &bar_ime, MU_RGB(0x121D36), 235);
            mu_rrect_border(dc, &bar_ime, 4, 1, MU_RGB(0x5CE1E6));
            if (s_ime.preedit[0] != '\0') {
                draw_fitted_line(dc, 11, 105, 182, false, MU_RGB(0xFFD166), s_ime.preedit);
                mu_hline(dc, 11, 191, 117, MU_RGB(0xFFD166));
            }
            int selected = s_ime.sel;
            if (selected >= 0 && selected < s_ime.cand_count) {
                int x = selected > 0 ? 49 : 11;
                int width = selected + 1 < s_ime.cand_count ? 151 - x : 192 - x;
                mu_area_t selection = mu_rect(x, 118, width, 13);
                mu_fill(dc, &selection, MU_RGB(0x5CE1E6));
                draw_fitted_line(dc, x + 2, 118, width - 4, false, MU_RGB(0x121D36),
                                 s_ime.cands[selected]);
                if (selected > 0) {
                    draw_fitted_line(dc, 11, 118, 36, false, MU_RGB(0x9FB2D6),
                                     s_ime.cands[selected - 1]);
                }
                if (selected + 1 < s_ime.cand_count) {
                    draw_fitted_line(dc, 155, 118, 37, false, MU_RGB(0x9FB2D6),
                                     s_ime.cands[selected + 1]);
                }
            }
        }
    } else if (s_world.screen == CP_SCREEN_HW) {
        draw_hw_monitor(dc);
    } else if (s_world.screen == CP_SCREEN_EPUB) {
        draw_book_reader(dc);
    } else if (s_world.screen == CP_SCREEN_SIGNAGE) {
        char clock[12];
        cp_ui_clock_text(clock);
        draw_bitmap_text(dc, 8, 22, MU_RGB(0xFFFFFF), clock, 5, 2);
        draw_str(dc, 73, 29, MU_RGB(0x9FD9E8), clock + 6, 3);
        const char *adc = s_hardware.probes[CP_HW_ADC].result;
        char sensor[28];
        snprintf(sensor, sizeof(sensor), "G1 %s", *adc ? adc : "--");
        draw_str(dc, 8, 47, MU_RGB(0x5EF29D), sensor, 25);
        if (s_world.music == CP_MUSIC_PLAYING && s_music.selected) {
            draw_text_utf8(dc, 8, 105, false, MU_RGB(0xFF9ECB), s_music.title, 23);
        }
        draw_str(dc, 8, 122, MU_RGB(0x9FB2D6), "TAB:HOME", 8);
    } else if (s_world.screen == CP_SCREEN_AGENT) {
        mu_area_t sheet = mu_rect(8, 22, 184, 96);
        mu_fill_opa(dc, &sheet, MU_RGB(0x0D1324), 205);
        mu_rrect_border(dc, &sheet, 4, 1, MU_RGB(0x2D406B));
        draw_text_utf8(dc, 16, 34, false, MU_RGB(0x5CE1E6), "N: OPEN NOTE", 24);
        draw_text_utf8(dc, 16, 52, false, MU_RGB(0x9FB2D6), "ESC: HOME", 24);
    }
    draw_cardputer_avatar(dc, false);
    if (music_hud_visible()) {
        if (reader_music_hud()) {
            draw_reader_music_hud(dc);
        } else {
            draw_music_hud(dc, s_world.music);
        }
    }
    draw_cardputer_avatar(dc, true);
#ifdef CONFIG_CLAWPUTER_QEMU
    int brightness = picker && s_xmb.picker == CP_XMB_PICK_BRIGHTNESS ? preview : s_xmb.brightness;
    if (brightness) {
        mu_area_t screen = mu_rect(0, 0, CP_UI_WIDTH, CP_UI_HEIGHT);
        mu_fill_opa(dc, &screen, MU_RGB(0x000000), (uint8_t)(35 * brightness));
    }
#endif
}

esp_err_t cp_ui_capture_main(cp_ui_strip_cb_t sink, void *user) {
    if (!sink) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_screen) {
        return ESP_ERR_INVALID_STATE;
    }
    const size_t bytes = CP_UI_WIDTH * CP_UI_LCD_STRIP_ROWS * sizeof(uint16_t);
    _Static_assert(CP_UI_WIDTH * CP_UI_LCD_STRIP_ROWS * sizeof(uint16_t) <= 4096,
                   "main capture band exceeds 4 KiB");
    uint16_t *strip = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!strip) {
        return ESP_ERR_NO_MEM;
    }
    if (!mu_lock(200)) {
        heap_caps_free(strip);
        return ESP_ERR_TIMEOUT;
    }
    const mu_area_t screen = mu_rect(0, 0, CP_UI_WIDTH, CP_UI_HEIGHT);
    for (int y = 0; y < CP_UI_HEIGHT; y += CP_UI_LCD_STRIP_ROWS) {
        int h = CP_UI_HEIGHT - y;
        if (h > CP_UI_LCD_STRIP_ROWS) {
            h = CP_UI_LCD_STRIP_ROWS;
        }
        mu_area_t band = mu_rect(0, y, CP_UI_WIDTH, h);
        mu_dc_t dc = {.buf = strip, .buf_area = band, .clip = band};
        draw_screen_cb(s_screen, &dc, &screen);
        sink(0, y, CP_UI_WIDTH, h, strip, user);
    }
    mu_unlock();
    heap_caps_free(strip);
    return ESP_OK;
}

static void draw_ext_line(const mu_dc_t *dc, int x, int y, bool heading, mu_color_t color,
                          const char *text) {
    if (!text || !*text || y + 16 <= dc->clip.y1 || y > dc->clip.y2) {
        return;
    }
    int width = CP_UI_EXT_WIDTH - x - 16;
    if (s_has_ttf) {
        mu_font_t font = heading ? s_font_md : s_font_sm;
        const char *end;
        mu_text_line(font, text, width, &end);
        mu_draw_text_n(dc, x, y, font, color, text, end);
    } else {
        draw_str(dc, x, y + 2, color, text, width / 6);
    }
}

static void draw_ext_notes(const mu_dc_t *dc) {
    const int first = s_note.cursor > 4 ? s_note.cursor - 4 : 0;
    draw_ext_line(dc, 16, 10, true, MU_RGB(0x5CE1E6), "NOTES");
    mu_hline(dc, 16, 303, 27, MU_RGB(0x375171));
    draw_fitted_line(dc, 80, 10, 224, false, MU_RGB(0xA8F2CD), s_note.names);
    for (int i = first, y = 36; i < s_note.count && y < 216; i++, y += 21) {
        const cp_note_cell_t *cell = &s_note.cells[i];
        bool code = cp_note_is_code_cell(cell);
        int height = cell->has_output && y < 200 ? 34 : 19;
        if (i == s_note.cursor) {
            mu_area_t selection = mu_rect(12, y - 1, 296, height);
            mu_fill_opa(dc, &selection, MU_RGB(0x5CE1E6), 28);
        }
        if (code) {
            draw_ext_line(dc, 16, y, false, MU_RGB(0x5CE1E6), "=");
        }
        const char *source = code ? cp_note_code_body(cell) : cell->source;
        bool more_lines = strchr(source, '\n') != NULL;
        draw_note_line(dc, 29, y, more_lines ? 278 : 304, source, code, MU_RGB(0xE5EBF7));
        if (more_lines) {
            draw_ext_line(dc, 283, y, false, MU_RGB(0x9FB2D6), "...");
        }
        if (height > 19) {
            draw_note_result(dc, cell, 29, y + 16, 304);
            y += 16;
        }
    }
}

static void draw_adc_trace(const mu_dc_t *dc, bool live, bool blocked) {
    enum { LEFT = 45, RIGHT = 298, TOP = 55, BOTTOM = 126, MAX_MV = 3300 };
    const mu_color_t grid = MU_RGB(0x263951);
    mu_color_t ink = live ? MU_RGB(0x5EF29D) : MU_RGB(0x7784A3);
    for (int i = 0; i <= 4; i++) {
        mu_hline(dc, LEFT, RIGHT, TOP + (BOTTOM - TOP) * i / 4, grid);
        mu_vline(dc, LEFT + (RIGHT - LEFT) * i / 4, TOP, BOTTOM, grid);
    }
    draw_str(dc, 18, TOP - 3, MU_RGB(0x9FB2D6), "3.3V", 4);
    draw_str(dc, 24, BOTTOM - 6, MU_RGB(0x9FB2D6), "0V", 2);
    draw_str(dc, LEFT, 132, MU_RGB(0x9FB2D6), "-120S", 5);
    draw_str(dc, RIGHT - 15, 132, MU_RGB(0x9FB2D6), "LAST", 4);
    if (blocked || !s_hardware.adc_count || dc->clip.y1 > BOTTOM + 1 || dc->clip.y2 < TOP - 1) {
        return;
    }
    unsigned slot = (s_hardware.adc_next + CP_HW_ADC_HISTORY - 1) % CP_HW_ADC_HISTORY;
    uint32_t latest = s_hardware.adc_history[slot].time_ms;
    int newer_x = RIGHT;
    int newer_y = TOP;
    bool connected = false;
    for (unsigned i = 0; i < s_hardware.adc_count; i++) {
        const cp_ui_adc_sample_t *sample = &s_hardware.adc_history[slot];
        uint32_t age = latest - sample->time_ms;
        if (age > CP_HW_ADC_WINDOW_MS) {
            break;
        }
        unsigned mv = sample->mv > MAX_MV ? MAX_MV : sample->mv;
        int x = RIGHT - (int)(age * (RIGHT - LEFT) / CP_HW_ADC_WINDOW_MS);
        int y = BOTTOM - (int)(mv * (BOTTOM - TOP) / MAX_MV);
        if (connected && x < newer_x) {
            int last_y = y;
            for (int px = x + 1; px <= newer_x; px++) {
                int next_y = y + (newer_y - y) * (px - x) / (newer_x - x);
                mu_vline(dc, px, last_y < next_y ? last_y : next_y,
                         last_y < next_y ? next_y : last_y, ink);
                last_y = next_y;
            }
        }
        mu_area_t dot = mu_rect(x - 1, y - 1, 3, 3);
        mu_fill(dc, &dot, ink);
        newer_x = x;
        newer_y = y;
        connected = sample->joins_previous;
        slot = (slot + CP_HW_ADC_HISTORY - 1) % CP_HW_ADC_HISTORY;
    }
}

static void draw_ext_hardware(const mu_dc_t *dc) {
    mu_area_t header = mu_rect(0, 0, CP_UI_EXT_WIDTH, 22);
    mu_fill_opa(dc, &header, MU_RGB(0x141C2C), 216);
    draw_ext_line(dc, 10, 3, true, MU_RGB(0x5EF29D), "GPIO1 / ADC & BUS MATRIX");

    mu_area_t graph = mu_rect(12, 30, 296, 116);
    mu_fill_opa(dc, &graph, MU_RGB(0x080C14), 213);
    mu_rrect_border(dc, &graph, 3, 1, MU_RGB(0x2C3B57));
    const cp_ui_probe_t *adc = &s_hardware.probes[CP_HW_ADC];
    const cp_ui_probe_t *i2c = &s_hardware.probes[CP_HW_I2C];
    const cp_ui_probe_t *pir = &s_hardware.probes[CP_HW_PIR];
    bool blocked = !cp_pin_allowed(s_world.guard, CP_PIN_EXT, CP_PIN_OP_READ);
    bool live = !blocked && adc->active && s_hardware.adc_status == CP_HW_ADC_CURRENT;
    static const char *const adc_modes[] = {
        [CP_HW_ADC_WAITING] = "WAITING",
        [CP_HW_ADC_CURRENT] = "LIVE",
        [CP_HW_ADC_ERROR] = "READ ERROR",
    };
    const char *sample_mode = adc->active ? adc_modes[s_hardware.adc_status] : "STOPPED";
    const char *mode = blocked ? "BLOCKED" : sample_mode;
    char voltage[12] = "--";
    const cp_ui_adc_sample_t *last_adc = latest_adc_sample();
    if (!blocked && last_adc) {
        snprintf(voltage, sizeof(voltage), "%u MV", last_adc->mv);
    }
    char status[30];
    snprintf(status, sizeof(status), "%s   %s%s", mode,
             !blocked && !live && s_hardware.adc_count ? "LAST " : "", voltage);
    mu_color_t status_ink = blocked ? MU_RGB(0xFF8FA3) : live ? MU_RGB(0x7EE3B8) : MU_RGB(0x9FB2D6);
    draw_str(dc, 20, 39, status_ink, status, 29);
    draw_adc_trace(dc, live, blocked);

    const char *const names[] = {"G1 (ADC)", "G2 (IN)",    "G8 (SDA)",
                                 "G9 (SCL)", "G37 (LOCK)", "G40 (LOCK)"};
    const char *const values[] = {voltage, pir->result, i2c->result, i2c->result, "LCD", "SD"};
    const bool historical[] = {s_hardware.adc_count && !live, !pir->active && pir->result[0],
                               !i2c->active && i2c->result[0], !i2c->active && i2c->result[0]};
    for (int i = 0; i < 6; i++) {
        bool internal = i >= 4;
        int x = 12 + 100 * (i % 3);
        int y = 154 + 34 * (i / 3);
        mu_area_t card = mu_rect(x, y, 96, 28);
        uint32_t color = internal || blocked ? 0xFF8FA3 : 0x8EF5FA;
        mu_rrect(dc, &card, 4, internal || blocked ? 0x412332 : 0x142A3A, 0x111C2B);
        draw_str(dc, x + 6, y + 5, MU_RGB(color), names[i], 14);
        if (!internal && !blocked && historical[i]) {
            draw_str(dc, x + 66, y + 5, MU_RGB(0x9FB2D6), "LAST", 4);
        }
        const char *value = blocked && !internal ? "BLOCKED" : *values[i] ? values[i] : "--";
        draw_str(dc, x + 6, y + 16, MU_RGB(0xDCE6FF), value, 14);
    }
}

static void draw_ext_setting_value(const mu_dc_t *dc, const char *title, bool editing,
                                   const char *value, const char *detail) {
    mu_area_t panel = mu_rect(0, 0, CP_UI_EXT_WIDTH, CP_UI_EXT_HEIGHT);
    mu_fill_opa(dc, &panel, MU_RGB(0x0A0E18), 137);
    mu_area_t header = mu_rect(0, 0, CP_UI_EXT_WIDTH, 28);
    mu_fill_opa(dc, &header, MU_RGB(0x141A2A), 217);
    draw_ext_line(dc, 14, 6, true, MU_RGB(0xFFD166), title);
    if (editing) {
        draw_str(dc, 253, 11, MU_RGB(0x5CE1E6), "EDITING", 7);
    }
    mu_area_t card = mu_rect(14, 55, 292, 74);
    mu_rrect(dc, &card, 6, 0x19263B, 0x0E1524);
    mu_rrect_border(dc, &card, 6, 1, editing ? MU_RGB(0xFFD166) : MU_RGB(0x354363));
    draw_str(dc, 24, 66, MU_RGB(0x9FB2D6), editing ? "PREVIEW" : "CURRENT VALUE", 15);
    draw_bitmap_text(dc, 24, 81, editing ? MU_RGB(0xFFD166) : MU_RGB(0xFFFFFF), value, 22, 2);
    draw_ext_line(dc, 24, 104, false, MU_RGB(0x9FD9E8), detail);
}

static void draw_ext_setting_meter(const mu_dc_t *dc, unsigned percent, uint32_t fill) {
    mu_area_t bar = mu_rect(14, 146, 292, 12);
    mu_rrect(dc, &bar, 6, 0x30394C, 0x202B3C);
    if (percent) {
        bar = mu_rect(14, 146, (int)(292u * percent / 100u), 12);
        mu_rrect(dc, &bar, 6, fill, fill);
    }
}

static void draw_ext_menu(const mu_dc_t *dc, const cp_ui_menu_t *menu) {
    mu_area_t shade = mu_rect(0, 0, CP_UI_EXT_WIDTH, CP_UI_EXT_HEIGHT);
    mu_fill_opa(dc, &shade, MU_RGB(0x0A0E18), 140);
    draw_ext_line(dc, 14, 7, true, MU_RGB(0xFFD166), menu->title);
    if (menu->prompt) {
        draw_ext_line(dc, 14, 34, false, MU_RGB(0x5CE1E6), "EDITING");
    } else {
        for (unsigned i = 0; i < menu->rows; i++) {
            int y = 33 + (int)i * 29;
            const cp_ui_menu_row_t *row = &menu->row[i];
            mu_area_t card = mu_rect(14, y, 292, 25);
            mu_fill_opa(dc, &card, MU_RGB(0x5CE1E6), row->selected ? 48 : 16);
            draw_ext_line(dc, 22, y, false, row->selected ? MU_RGB(0xFFFFFF) : MU_RGB(0x9FD9E8),
                          row->name);
            draw_ext_line(dc, 22, y + 12, false, MU_RGB(0x9FB2D6), row->detail);
        }
    }
    draw_ext_line(dc, 14, menu->prompt ? 111 : 155, false, MU_RGB(0x9FB2D6), menu->status);
}

static void draw_ext_wifi(const mu_dc_t *dc) {
    const cp_ui_menu_t *menu = &s_wifi.menu;
    if (s_wifi.radio_preview != CP_UI_WIFI_RADIO_NO_PREVIEW) {
        bool preview_on = s_wifi.radio_preview == CP_UI_WIFI_RADIO_PREVIEW_ON;
        draw_ext_setting_value(dc, "WI-FI RADIO", true, preview_on ? "ON" : "OFF",
                               preview_on ? "Allow Wi-Fi connections" : "Turn Wi-Fi off");
        draw_ext_line(dc, 16, 148, false, MU_RGB(0x9FD9E8),
                      s_world.wifi_on ? "CURRENT: ON" : "CURRENT: OFF");
        return;
    }
    if (!s_wifi.show_scan) {
        draw_ext_menu(dc, menu);
        if (menu->prompt) {
            draw_ext_line(dc, 16, 56, false, MU_RGB(0xEEF4FF), menu->field);
        } else {
            draw_ext_line(dc, 14, 183, false, MU_RGB(0x7EE3B8), s_wifi.link);
        }
        return;
    }

    mu_area_t shade = mu_rect(0, 0, CP_UI_EXT_WIDTH, CP_UI_EXT_HEIGHT);
    mu_fill_opa(dc, &shade, MU_RGB(0x0A0E18), 140);
    draw_ext_line(dc, 14, 6, true, MU_RGB(0xFFD166), "NEARBY 2.4 GHz NETWORKS");
    draw_ext_line(dc, 14, 25, false, MU_RGB(0x7EE3B8), s_wifi.link);
    for (unsigned i = 0; i < s_wifi.count; i++) {
        const cp_ui_wifi_ap_t *ap = &s_wifi.aps[i];
        bool selected = i == s_wifi.selected;
        int y = 45 + (int)i * 22;
        if (y + 20 <= dc->clip.y1 || y > dc->clip.y2) {
            continue;
        }
        mu_area_t card = mu_rect(14, y, 292, 20);
        mu_fill_opa(dc, &card, MU_RGB(0x5CE1E6), selected ? 54 : 16);
        if (selected) {
            mu_rrect_border(dc, &card, 3, 1, MU_RGB(0x5CE1E6));
        }
        mu_color_t ink = selected ? MU_RGB(0xFFFFFF) : MU_RGB(0x9FD9E8);
        const char *ssid = ap->ssid[0] ? ap->ssid : "(HIDDEN SSID)";
        if (s_has_ttf) {
            const char *end;
            mu_text_line(s_font_sm, ssid, 181, &end);
            mu_draw_text_n(dc, 22, y + 2, s_font_sm, ink, ssid, end);
        } else {
            draw_str(dc, 22, y + 6, ink, ssid, 30);
        }
        char detail[22];
        snprintf(detail, sizeof(detail), "%d dBm  %s", ap->rssi, ap->secured ? "LOCKED" : "OPEN");
        draw_ext_line(dc, 209, y + 2, false, MU_RGB(0x9FB2D6), detail);
    }
    draw_ext_line(dc, 14, 225, false, MU_RGB(0x9FB2D6), menu->status);
}

static void draw_ext_endpoints(const mu_dc_t *dc) {
    const cp_ui_menu_t *menu = &s_endpoints.menu;
    draw_ext_menu(dc, menu);
    int y = menu->prompt ? 56 : 156;
    const char *line = s_endpoints.selected_value;
    if (!menu->prompt && strlen(line) < sizeof(menu->row[0].detail)) {
        line = "";
    }
    for (unsigned i = 0; *line && i < 4; i++, y += 12) {
        if (s_has_ttf) {
            const char *end;
            const char *next = mu_text_line(s_font_sm, line, 284, &end);
            if (y + 12 > dc->clip.y1 && y <= dc->clip.y2) {
                mu_draw_text_n(dc, 16, y, s_font_sm, MU_RGB(0xEEF4FF), line, end);
            }
            line = next;
        } else {
            size_t count = strnlen(line, 46);
            draw_str(dc, 16, y, MU_RGB(0xEEF4FF), line, (int)count);
            line += count;
        }
    }
    char active[42];
    snprintf(active, sizeof(active), "ACTIVE: %s", s_endpoints.active_name);
    draw_ext_line(dc, 14, 214, false, MU_RGB(0x7EE3B8), active);
}

static void draw_ext_settings(const mu_dc_t *dc, const cp_xmb_setting_t *picker) {
    const cp_xmb_item_t *item = s_xmb.zclaw_menu
                                    ? &cp_xmb_zclaw_items[s_xmb.zclaw_item]
                                    : &cp_xmb_categories[s_xmb.category].items[s_xmb.item];
    cp_xmb_action_t action = picker ? s_xmb.picker : item->action;
    const cp_xmb_setting_t *setting = picker ? picker : cp_xmb_setting(action);
    int value = picker ? s_world.preview_value : cp_xmb_setting_current(&s_xmb, &s_world, action);
    if (s_endpoints.menu.visible) {
        draw_ext_endpoints(dc);
    } else if (action == CP_XMB_PICK_SCENE && value >= 0 && value < setting->count) {
        mu_area_t chip = mu_rect(14, 14, 190, 38);
        mu_fill_opa(dc, &chip, MU_RGB(0x0A0E18), 164);
        draw_ext_line(dc, 22, 16, true, MU_RGB(0xFFD166), setting->options[value]);
        draw_str(dc, 22, 37, MU_RGB(0xCFDFFF), picker ? "SCENE PREVIEW" : "CURRENT SCENE", 15);
    } else if (action == CP_XMB_PICK_BRIGHTNESS && value >= 0 && value < setting->count) {
        draw_ext_setting_value(dc, item->title, picker != NULL, setting->options[value],
                               "LCD backlight");
        draw_ext_setting_meter(dc, cp_xmb_brightness_percent(value), 0xFFD166);
    } else if (action == CP_XMB_PICK_TIME && value >= 0 && value < setting->count) {
        draw_ext_setting_value(dc, item->title, picker != NULL, setting->options[value],
                               value ? "Keep device clock without SNTP" : "Sync over Wi-Fi");
    } else if (action == CP_XMB_PICK_GUARD && value >= 0 && value < setting->count) {
        cp_guard_policy_t guard = (cp_guard_policy_t)value;
        bool can_read = cp_pin_allowed(guard, CP_PIN_EXT, CP_PIN_OP_READ);
        bool can_write = cp_pin_allowed(guard, CP_PIN_EXT, CP_PIN_OP_WRITE);
        const char *access = can_write ? "READ + WRITE" : can_read ? "READ ONLY" : "BLOCKED";
        draw_ext_setting_value(dc, setting->title, picker != NULL, setting->options[value],
                               "Hardware access for QuickJS");
        char line[40];
        snprintf(line, sizeof(line), "GROVE / EXT: %s", access);
        draw_str(dc, 16, 146, MU_RGB(0x7EE3B8), line, 40);
        draw_str(dc, 16, 168, MU_RGB(0xFF8FA3), "LCD / SD / KEYBOARD: ALWAYS PROTECTED", 40);
    } else if (action == CP_XMB_PICK_VOLUME) {
        char volume[12];
        snprintf(volume, sizeof(volume), "%u%%", (unsigned)s_music.volume);
        draw_ext_setting_value(dc, item->title, s_music.editing_volume, volume,
                               "Music playback volume");
        draw_ext_setting_meter(dc, s_music.volume, 0xFF7EB6);
    } else if (s_wifi.menu.visible) {
        draw_ext_wifi(dc);
    } else if (action == CP_XMB_OPEN_WIFI) {
        const char *radio = s_world.wifi_connected ? "CONNECTED"
                            : s_world.wifi_on      ? "RADIO ON"
                                                   : "RADIO OFF";
        draw_ext_setting_value(dc, item->title, false, radio, "Open for network details");
    } else if (s_xmb.zclaw_menu) {
        draw_ext_setting_value(dc, "AI / ZCLAW", false, item->title, zclaw_item_detail(item));
    } else {
        draw_ext_line(dc, 16, 12, true, MU_RGB(0xFFD166), item->title);
    }
}

static void draw_ext_stage(const mu_dc_t *dc) {
    bool signage = s_world.screen == CP_SCREEN_SIGNAGE;
    char clock[12];
    cp_ui_clock_text(clock);
    draw_bitmap_text(dc, 18, 21, MU_RGB(0xFFFFFF), clock, 5, 4);
    draw_str(dc, 145, 40, MU_RGB(0x9FD9E8), clock + 6, 3);
    if (signage && s_stage) {
        cp_avatar_draw(s_stage, dc);
    } else {
        draw_avatar_scaled(dc, 222, 117, false, s_notice.level, 3);
    }
    draw_notice(dc, s_stage ? 214 : 222, s_stage ? 54 : 57, 50, true);
    if (signage) {
        const char *adc = s_hardware.probes[CP_HW_ADC].result;
        const char *i2c = s_hardware.probes[CP_HW_I2C].result;
        char sensor[52];
        snprintf(sensor, sizeof(sensor), "G1 %s / I2C %s", *adc ? adc : "--", *i2c ? i2c : "--");
        draw_ext_line(dc, 18, 68, false, MU_RGB(0x5EF29D), sensor);
    } else if (s_notice.level == CP_NOTIFY_NONE) {
        const cp_xmb_setting_t *scenes = cp_xmb_setting(CP_XMB_PICK_SCENE);
        unsigned probes = active_probe_count(&s_hardware);
        char summary[56];
        snprintf(summary, sizeof(summary), "SCENE: %s / %u %s", scenes->options[visible_scene()],
                 probes, probes == 1 ? "PROBE" : "PROBES");
        draw_ext_line(dc, 18, 51, false, MU_RGB(0x9FD9E8), summary);
    }
    if (s_world.music == CP_MUSIC_PLAYING && s_music.selected) {
        int y = signage ? 176 : 170;
        int width = signage ? 154 : 174;
        mu_area_t card = mu_rect(14, y, width, 224 - y);
        mu_rrect(dc, &card, 6, 0x171B2E, 0x0C101C);
        mu_rrect_border(dc, &card, 6, 1, MU_RGB(0x366D80));
        if (y + 19 > dc->clip.y1 && y + 4 <= dc->clip.y2) {
            if (s_has_ttf) {
                const char *end;
                mu_text_line(s_font_sm, s_music.title, width - 16, &end);
                mu_draw_text_n(dc, 22, y + 5, s_font_sm, MU_RGB(0xC2F8F0), s_music.title, end);
            } else {
                draw_str(dc, 22, y + 7, MU_RGB(0xC2F8F0), s_music.title, (width - 16) / 6);
            }
        }
        draw_music_spectrum(dc, 22, 216, width - 16, signage ? 20 : 25, signage ? 16 : 18, true);
    }
}

static void draw_ext_note_shelf(const mu_dc_t *dc) {
    mu_area_t panel = mu_rect(0, 0, CP_UI_EXT_WIDTH, CP_UI_EXT_HEIGHT);
    mu_fill_opa(dc, &panel, MU_RGB(0x0A0E18), 150);
    draw_ext_line(dc, 16, 14, true, MU_RGB(0x5CE1E6), s_books.title);
    for (unsigned i = 0; i < s_books.rows; i++) {
        int y = 50 + 32 * (int)i;
        if (i == s_books.selected_row) {
            mu_area_t selection = mu_rect(12, y - 4, CP_UI_EXT_WIDTH - 24, 24);
            mu_fill_opa(dc, &selection, MU_RGB(0x5CE1E6), 50);
        }
        draw_str(dc, 20, y + 2, MU_RGB(0x9FD9E8), s_books.folders[i] ? ">" : "*", 1);
        draw_ext_line(dc, 32, y, false, MU_RGB(0xE5EBF7), s_books.lines[i]);
    }
    draw_key_hint(dc, 16, 219, MU_RGB(0x9FB2D6), s_books.status);
}

static void draw_external(const mu_dc_t *dc) {
    if (s_remote_note.visible) {
        draw_remote_note(dc, CP_UI_EXT_WIDTH, CP_UI_EXT_HEIGHT);
        return;
    }
    const cp_xmb_setting_t *picker = active_picker();
    cp_ui_scene_draw(&s_ext_scene, dc);
    switch (s_world.screen) {
    case CP_SCREEN_EPUB:
        draw_external_book(dc);
        break;
    case CP_SCREEN_NOTE:
        draw_ext_notes(dc);
        break;
    case CP_SCREEN_HW:
        draw_ext_hardware(dc);
        break;
    case CP_SCREEN_HOME:
        if (s_books.shelf && s_books.notes) {
            draw_ext_note_shelf(dc);
        } else if (s_xmb.category == CP_XMB_CATEGORY_COUNT - 1) {
            draw_ext_settings(dc, picker);
            if (s_notice.level != CP_NOTIFY_NONE) {
                draw_avatar_scaled(dc, 281, 215, true, s_notice.level, 2);
                draw_notice(dc, 281, 175, 16, true);
            }
        } else {
            draw_ext_stage(dc);
        }
        break;
    case CP_SCREEN_SIGNAGE:
        draw_ext_stage(dc);
        break;
    default:
        break;
    }
    int brightness =
        picker && s_xmb.picker == CP_XMB_PICK_BRIGHTNESS ? s_world.preview_value : s_xmb.brightness;
    if (brightness) {
        /* The external panel has fixed backlight wiring. Dim its RGB565 output in mu. */
        const mu_area_t screen = mu_rect(0, 0, CP_UI_EXT_WIDTH, CP_UI_EXT_HEIGHT);
        mu_fill_opa(dc, &screen, MU_RGB(0x000000), (uint8_t)(35 * brightness));
    }
}

void cp_ui_ext_attach(cp_ui_strip_cb_t sink, void *user, bool swap_bytes) {
    cp_ui_ext_enable(false);
    s_ext_sink = sink;
    s_ext_user = user;
    s_ext_swap_bytes = swap_bytes;
}

esp_err_t cp_ui_ext_enable(bool on) {
    if (on == (s_ext_strip != NULL)) {
        return ESP_OK;
    }
    if (on) {
        if (!s_ext_sink || !s_screen) {
            return ESP_ERR_INVALID_STATE;
        }
        s_ext_strip = heap_caps_malloc(CP_UI_EXT_WIDTH * CP_UI_EXT_STRIP_ROWS * sizeof(uint16_t),
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        if (!s_ext_strip) {
            return ESP_ERR_NO_MEM;
        }
    } else {
        heap_caps_free(s_ext_strip);
        s_ext_strip = NULL;
    }
    cp_ui_ext_refresh();
    return ESP_OK;
}

void cp_ui_ext_refresh(void) {
    s_ext_y = 0;
    s_ext_dirty = s_ext_strip != NULL;
}

bool cp_ui_ext_poll(void) {
    if (!s_ext_strip || (!s_ext_dirty && !s_ext_y)) {
        return false;
    }
    if (!mu_lock(0)) {
        return true;
    }
    int y = s_ext_y;
    if (!y) {
        s_ext_dirty = false;
    }
    mu_area_t band = mu_rect(0, y, CP_UI_EXT_WIDTH, CP_UI_EXT_STRIP_ROWS);
    mu_dc_t dc = {.buf = s_ext_strip, .buf_area = band, .clip = band};
    draw_external(&dc);
    mu_unlock();
    if (s_ext_swap_bytes) {
        for (unsigned i = 0; i < CP_UI_EXT_WIDTH * CP_UI_EXT_STRIP_ROWS; i++) {
            s_ext_strip[i] = __builtin_bswap16(s_ext_strip[i]);
        }
    }
    s_ext_sink(0, y, CP_UI_EXT_WIDTH, CP_UI_EXT_STRIP_ROWS, s_ext_strip, s_ext_user);
    s_ext_y = (y + CP_UI_EXT_STRIP_ROWS) % CP_UI_EXT_HEIGHT;
    return s_ext_y != 0 || s_ext_dirty;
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
    cfg.strip_rows = io ? CP_UI_LCD_STRIP_ROWS : 15;
    cfg.task_core = 0;
    cfg.task_prio = 4;
    cfg.task_stack = 6144;
    cfg.io = io;
    cfg.swap_bytes = swap_bytes;
    // The ST7789 driver applies the Cardputer's GRAM offset to every strip.
    cfg.dcs = MU_DCS_NONE;

    esp_err_t err = mu_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }

    if (mu_lock(1000)) {
        if (mu_font_add(cp_font_data, cp_font_size, 11, &s_font_sm) == ESP_OK &&
            mu_font_add(cp_font_data, cp_font_size, 13, &s_font_md) == ESP_OK) {
            s_has_ttf = true;
            ESP_LOGI(TAG, "Embedded Japanese font ready (%u bytes)", (unsigned)cp_font_size);
        } else {
            ESP_LOGW(TAG, "Embedded Japanese font unavailable; using built-in 5x7 fallback");
        }
        s_screen = mu_screen_create();
        s_screen->flags |= MU_OPAQUE;
        s_screen->draw = draw_screen_cb;
        rebuild_scene();
        mu_screen_load(s_screen);
        mu_unlock();
    }
    return ESP_OK;
}

static bool external_note_changed(const cp_note_t *note) {
    if (s_note.count != note->count || s_note.cursor != note->cursor ||
        s_note.name_offset != note->name_offset || strcmp(s_note.names, note->names)) {
        return true;
    }
    for (int i = 0; i < note->count; i++) {
        const cp_note_cell_t *before = &s_note.cells[i];
        const cp_note_cell_t *after = &note->cells[i];
        if (strcmp(before->source, after->source) || before->has_output != after->has_output ||
            (after->has_output && (before->output_is_error != after->output_is_error ||
                                   before->output_stale != after->output_stale ||
                                   strcmp(before->output, after->output)))) {
            return true;
        }
    }
    return false;
}

static bool external_settings_changed(const cp_world_t *w, cp_xmb_t xmb) {
    const int settings_category = CP_XMB_CATEGORY_COUNT - 1;
    bool was_settings = s_world.screen == CP_SCREEN_HOME && s_xmb.category == settings_category;
    bool is_settings = w->screen == CP_SCREEN_HOME && xmb.category == settings_category;
    if (was_settings != is_settings) {
        return true;
    }
    return is_settings &&
           (s_xmb.item != xmb.item || s_xmb.zclaw_menu != xmb.zclaw_menu ||
            s_xmb.zclaw_item != xmb.zclaw_item || s_xmb.picker != xmb.picker ||
            s_world.setting_edit != w->setting_edit || s_world.preview_value != w->preview_value ||
            s_xmb.brightness != xmb.brightness || s_xmb.time_manual != xmb.time_manual ||
            s_world.guard != w->guard);
}

void cp_ui_sync(const cp_world_t *w, const cp_note_t *note, cp_xmb_t xmb) {
    if (!s_screen || !w || !note) {
        return;
    }
    if (mu_lock(200)) {
        bool display_changed = s_world.ext_lcd != w->ext_lcd;
        bool note_changed =
            s_ext_y && w->ext_lcd && w->screen == CP_SCREEN_NOTE && external_note_changed(note);
        bool settings_changed = s_ext_y && w->ext_lcd && external_settings_changed(w, xmb);
        if (display_changed || s_world.screen != w->screen || w->music_hud) {
            s_star_step = 0;
        }
        cp_bg_scene_t previous_scene = visible_scene();
        cp_bg_mode_t previous_mode = cp_bg_mode(&s_world);
        bool playback_changed = s_world.music != w->music;
        s_bg_pending_qjs = false;
        s_world = *w;
        s_note = *note;
        s_xmb = xmb;
        if (display_changed || previous_scene != visible_scene() ||
            previous_mode != cp_bg_mode(w) || playback_changed) {
            rebuild_scene();
            cp_ui_ext_refresh();
        } else if (note_changed || settings_changed) {
            cp_ui_ext_refresh();
        }
        if (cp_avatar_pose(w) == CP_AVATAR_3D) {
            if (!s_stage || display_changed) {
                build_stage(0);
                cp_ui_ext_refresh();
            }
        } else if (s_stage) {
            release_stage();
            cp_ui_ext_refresh();
        }
        s_ext_dirty = true;
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}

static void invalidate_remote_note(void) {
    mu_obj_invalidate(s_screen);
    cp_ui_ext_refresh();
}

void cp_ui_remote_note_begin(const char *source, bool watching) {
    if (s_screen && mu_lock(200)) {
        cp_remote_note_begin(&s_remote_note, source, watching);
        invalidate_remote_note();
        mu_unlock();
    }
}

void cp_ui_remote_note_log(const char *text) {
    if (s_screen && mu_lock(200)) {
        cp_remote_note_log(&s_remote_note, text);
        if (s_remote_note.visible)
            invalidate_remote_note();
        mu_unlock();
    }
}

void cp_ui_remote_note_finish(bool ok, const char *out, const char *result) {
    if (s_screen && mu_lock(200)) {
        cp_remote_note_finish(&s_remote_note, ok, out, result);
        if (s_remote_note.visible)
            invalidate_remote_note();
        mu_unlock();
    }
}

void cp_ui_remote_note_clear(void) {
    if (s_screen && mu_lock(200)) {
        memset(&s_remote_note, 0, sizeof(s_remote_note));
        invalidate_remote_note();
        mu_unlock();
    }
}

bool cp_ui_remote_note_key(cp_key_t key) {
    if (!s_screen)
        return false;
    /* Visibility and keys are modified only by the main task. */
    if (key == CP_KEY_PC_NOTE) {
        if (mu_lock(200)) {
            if (s_remote_note.status != CP_REMOTE_EMPTY) {
                s_remote_note.visible = true;
                invalidate_remote_note();
            }
            mu_unlock();
        }
        return true;
    }
    if (!s_remote_note.visible)
        return false;
    if (mu_lock(200)) {
        int scroll = key == CP_KEY_UP ? -1 : key == CP_KEY_DOWN ? 1 : 0;
        bool toggle = key == CP_KEY_ENTER || key == CP_KEY_LEFT || key == CP_KEY_RIGHT;
        bool close = key == CP_KEY_BACK;
        cp_remote_note_key(&s_remote_note, scroll, toggle, close, REMOTE_COLUMNS);
        if (scroll || toggle || close)
            invalidate_remote_note();
        mu_unlock();
    }
    return true;
}

size_t cp_ui_avatar_bytes(void) { return s_stage ? sizeof(*s_stage) : 0; }

static void notify(cp_notify_level_t level, const char *text, bool note_save_status) {
    if (level <= CP_NOTIFY_NONE || level > CP_NOTIFY_ERR || !text || !*text ||
        level < s_pending_notice.level) {
        return;
    }
    size_t size = 0;
    while (size < CP_UI_NOTICE_MAX_BYTES && text[size]) {
        size++;
    }
    // If the limit bisects a UTF-8 code point, leave that entire code point out.
    while (size && ((unsigned char)text[size] & 0xc0u) == 0x80u) {
        size--;
    }
    while (size && ((unsigned char)text[size - 1] <= 32 || text[size - 1] == 127)) {
        size--;
    }
    if (!size) {
        return;
    }
    for (size_t i = 0; i < size; i++) {
        unsigned char c = (unsigned char)text[i];
        s_pending_notice.text[i] = c < 32 || c == 127 ? ' ' : (char)c;
    }
    s_pending_notice.text[size] = '\0';
    s_pending_notice.note_save_status = note_save_status;
    s_pending_notice.level = level;
}

void cp_ui_notify(cp_notify_level_t level, const char *text) { notify(level, text, false); }

void cp_ui_notify_note_save(bool ok) {
    notify(ok ? CP_NOTIFY_OK : CP_NOTIFY_ERR, ok ? "NOTE SAVED" : "NOTE SAVE FAILED", true);
}

const cp_ui_notice_t *cp_ui_notice(void) { return &s_notice; }

void cp_ui_clear_notice(void) {
    s_pending_notice.level = CP_NOTIFY_NONE;
    if (s_screen && mu_lock(-1)) {
        s_notice = (cp_ui_notice_t){0};
        s_star_step = 0;
        s_notice_until_ms = 0;
        s_avatar_y = s_avatar_vy = 0;
        cp_ui_ext_refresh();
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}

static void accept_notice(uint64_t now_ms) {
    s_notice = s_pending_notice;
    s_pending_notice.level = CP_NOTIFY_NONE;
    unsigned duration = s_notice.level == CP_NOTIFY_ERR ? 5200u : NOTICE_MS;
    if (s_world.screen == CP_SCREEN_NOTE && s_notice.note_save_status &&
        s_notice.level == CP_NOTIFY_OK) {
        duration = 2000u;
    }
    s_notice_until_ms = now_ms + duration;
    if (!s_has_ttf) {
        size_t index = 0;
        for (const unsigned char *ch = (const unsigned char *)s_notice.text; *ch; ch++) {
            if ((*ch & 0xc0u) != 0x80u) {
                s_notice_ascii[index++] = *ch < 128 ? (char)*ch : '?';
            }
        }
        s_notice_ascii[index] = '\0';
    }
    layout_notice(&s_notice_layout[0], 152, NOTICE_LINES);
    layout_notice(&s_notice_layout[1], 200, NOTICE_LINES);
}

void cp_ui_poll_notice(uint64_t now_ms, bool animate) {
    bool pending = s_pending_notice.level != CP_NOTIFY_NONE;
    bool expired = s_notice.level != CP_NOTIFY_NONE && now_ms >= s_notice_until_ms;
    float target = s_notice.level != CP_NOTIFY_NONE && cp_bg_mode(&s_world) == CP_BG_QUIET ? -8 : 0;
    bool moving = fabsf(s_avatar_y - target) >= .05f || fabsf(s_avatar_vy) >= .05f;
    if (!s_screen ||
        (!pending && !expired &&
         (!moving || (animate && now_ms - s_notice_step_ms < 40) || s_ext_y)) ||
        !mu_lock(0)) {
        return;
    }
    int old_offset = s_notice.offset_y;
    uint64_t elapsed = now_ms - s_notice_step_ms;
    if (pending) {
        accept_notice(now_ms);
        bool eligible =
            s_notice.level == CP_NOTIFY_OK && !s_world.music_hud &&
            !(s_world.screen == CP_SCREEN_NOTE && s_notice.note_save_status) &&
            s_world.screen != CP_SCREEN_SIGNAGE && !avatar_on_external() &&
            (s_world.screen != CP_SCREEN_HOME || (!home_modal() && s_notice_layout[0].rows == 1));
        s_star_step = animate && eligible ? 1 : 0;
        s_avatar_y = fminf(s_avatar_y, -3);
        s_avatar_vy = s_notice.level == CP_NOTIFY_ERR ? -105 : -76;
        elapsed = 0;
    } else if (expired) {
        s_notice = (cp_ui_notice_t){0};
        s_star_step = 0;
    }
    target = s_notice.level != CP_NOTIFY_NONE && cp_bg_mode(&s_world) == CP_BG_QUIET ? -8 : 0;
    /* The success cue has its own movement. Keep the bubble fixed from frame one. */
    if (!animate || s_star_step) {
        s_avatar_y = target;
        s_avatar_vy = 0;
    } else {
        unsigned remaining = elapsed > 100 ? 100u : (unsigned)elapsed;
        while (remaining) {
            unsigned step = remaining > 20 ? 20 : remaining;
            float dt = step / 1000.0f;
            s_avatar_vy += (-150 * (s_avatar_y - target) - 14 * s_avatar_vy) * dt;
            s_avatar_y += s_avatar_vy * dt;
            remaining -= step;
        }
    }
    s_notice.offset_y = (int)lroundf(fmaxf(-16, fminf(3, s_avatar_y)));
    s_notice_step_ms = now_ms;
    if (pending || expired || s_notice.offset_y != old_offset) {
        if (s_stage) {
            build_stage(now_ms);
        }
        if (pending || expired) {
            cp_ui_ext_refresh();
        } else {
            s_ext_dirty = true;
        }
        mu_obj_invalidate(s_screen);
    }
    mu_unlock();
}

cp_ui_scene_status_t cp_ui_scene_status(void) {
    return (cp_ui_scene_status_t){s_scene.scene, s_scene.quiet, (uint32_t)s_scene.phase_ms};
}

void cp_ui_prepare_qjs(const cp_world_t *world, cp_qjs_owner_t owner) {
    bool flower = visible_scene() == CP_SCENE_FLOWER;
    if ((s_stage || flower) && s_screen && cp_can(world, (cp_event_t){CP_EV_QJS_START, owner, 0}) &&
        mu_lock(-1)) {
        if (s_stage) {
            release_stage();
        }
        if (flower) {
            s_bg_pending_qjs = true;
            rebuild_scene();
        }
        cp_ui_ext_refresh();
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}

void cp_ui_turn_avatar(bool right) {
    const float full_turn = 6.2831853f;
    s_stage_yaw = fmodf(s_stage_yaw + (right ? .45f : -.45f), full_turn);
    s_stage_turn_pending = true;
}

void cp_ui_gaze_at(cp_key_t key) {
    s_gaze_key = key;
    s_next_2d_frame = 0;
}

static void poll_2d_avatar(uint64_t now_ms, bool animate) {
    if (!s_screen || (animate && now_ms < s_next_2d_frame) || s_ext_y) {
        return;
    }
    bool home = s_world.screen == CP_SCREEN_HOME;
    bool on_external = avatar_on_external();
    if (home && on_external && s_xmb.category == CP_XMB_CATEGORY_COUNT - 1 &&
        s_notice.level == CP_NOTIFY_NONE) {
        return;
    }
    s_next_2d_frame = now_ms + (on_external ? 50 : 70);
    bool playing = s_world.music == CP_MUSIC_PLAYING;
    int bob = 0;
    if (animate && home) {
        unsigned period = playing ? 780 : 2510;
        float angle = 6.2831853f * (float)(now_ms % period) / period;
        bob = (int)lroundf((playing ? 3 : 2) * sinf(angle));
    }
    bool blink = animate && now_ms % 3700 >= 3590;
    unsigned step = 0;
    if (s_star_step && animate && now_ms < s_notice_until_ms && !(home && home_modal())) {
        unsigned elapsed = NOTICE_MS - (unsigned)(s_notice_until_ms - now_ms);
        unsigned next = elapsed / STAR_STEP_MS + 1;
        if (next < sizeof(star_path) / sizeof(star_path[0])) {
            step = next;
        }
    }
    if (step == 1) {
        bob = s_2d_bob;
    }
    int gaze_x = 0;
    int gaze_y = 0;
    if (animate && home) {
        gaze_x = s_gaze_key == CP_KEY_LEFT ? -2 : s_gaze_key == CP_KEY_RIGHT ? 2 : 0;
        gaze_y = s_gaze_key == CP_KEY_UP ? -1 : s_gaze_key == CP_KEY_DOWN ? 1 : 0;
    }
    if ((step == s_star_step && bob == s_2d_bob && blink == s_2d_blink && gaze_x == s_gaze_x &&
         gaze_y == s_gaze_y) ||
        !mu_lock(0)) {
        return;
    }
    s_2d_bob = bob;
    bool star_changed = s_star_step != step;
    s_star_step = step;
    s_2d_blink = blink;
    s_gaze_x = gaze_x;
    s_gaze_y = gaze_y;
    if (on_external) {
        s_ext_dirty = true;
    } else {
        int left = star_changed && home ? 162 : 174;
        mu_area_t avatar = mu_rect(left, 29, CP_UI_WIDTH - left, CP_UI_HEIGHT - 29);
        mu_obj_invalidate_area(&avatar);
    }
    mu_unlock();
}

void cp_ui_poll_avatar(uint64_t now_ms, bool animate) {
    if (s_world.screen != CP_SCREEN_SIGNAGE) {
        poll_2d_avatar(now_ms, animate);
        return;
    }
    bool turn = s_stage_turn_pending;
    if (!s_screen || (!animate && s_stage && !turn) || (!turn && now_ms < s_next_stage_frame) ||
        s_ext_y || !mu_lock(0)) {
        return;
    }
    s_stage_turn_pending = false;
    if (cp_avatar_pose(&s_world) == CP_AVATAR_3D) {
        bool already_drawn = s_stage != NULL;
        build_stage(animate ? now_ms : 0);
        if (s_stage) {
            if (s_world.ext_lcd) {
                s_ext_dirty = true;
            } else if (already_drawn) {
                mu_area_t avatar = mu_rect(105, 15, CP_UI_WIDTH - 105, CP_UI_HEIGHT - 15);
                mu_obj_invalidate_area(&avatar);
            } else {
                mu_obj_invalidate(s_screen);
            }
        }
        s_next_stage_frame = now_ms + (s_world.ext_lcd ? 90 : 125);
    }
    mu_unlock();
}

void cp_ui_poll_scene(uint64_t now_ms, bool animate) {
    if (!s_screen || (s_ext_y && !s_bg_pending_qjs)) {
        return;
    }
    cp_bg_mode_t mode = cp_bg_mode(&s_world);
    unsigned target = mode == CP_BG_QUIET ? 255u : 0;
    if (!s_bg_pending_qjs && (!animate || mode == CP_BG_SIGNAGE) && s_bg_quiet == target) {
        s_bg_last_ms = now_ms;
        return;
    }
    if ((!s_bg_pending_qjs && animate && now_ms < s_bg_next_ms) || !mu_lock(0)) {
        return;
    }
    uint64_t elapsed = s_bg_last_ms ? now_ms - s_bg_last_ms : 0;
    unsigned step = elapsed > 400 ? 400u : (unsigned)elapsed;
    unsigned current = s_bg_quiet;
    if (!animate || mode == CP_BG_SIGNAGE) {
        current = target;
    } else {
        unsigned change = step * 255u / 360u;
        if (current < target) {
            current = current + change > target ? target : current + change;
        } else if (current > target) {
            current = change > current - target ? target : current - change;
        }
        // Keep the mock's 28% Quiet speed and preserve phase across screen changes.
        s_bg_phase_hundredths += (uint64_t)step * (100u - 72u * (s_bg_quiet + current) / 510u);
    }
    s_bg_quiet = (uint8_t)current;
    if (s_bg_pending_qjs) {
        s_bg_pending_qjs = false;
        cp_ui_ext_refresh();
    }
    s_bg_last_ms = now_ms;
#ifdef CONFIG_CLAWPUTER_QEMU
    s_bg_next_ms = now_ms + (s_world.ext_lcd ? 600u : 360u);
#else
    s_bg_next_ms = now_ms + (s_world.ext_lcd ? 65u : 125u);
#endif
    rebuild_scene();
    s_ext_dirty = true;
    mu_obj_invalidate(s_screen);
    mu_unlock();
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

void cp_ui_sync_hardware(const cp_ui_hardware_t *hardware) {
    if (s_screen && mu_lock(200)) {
        bool home_count_changed = s_world.screen == CP_SCREEN_HOME &&
                                  active_probe_count(&s_hardware) != active_probe_count(hardware);
        s_hardware = *hardware;
        if (s_world.screen == CP_SCREEN_HW || s_world.screen == CP_SCREEN_SIGNAGE ||
            home_count_changed) {
            s_ext_dirty = true;
            mu_obj_invalidate(s_screen);
        }
        mu_unlock();
    }
}

void cp_ui_sync_wifi(const cp_ui_wifi_t *wifi) {
    if (s_screen && mu_lock(200)) {
        bool preview_changed = s_wifi.radio_preview != wifi->radio_preview;
        s_wifi = *wifi;
        if (preview_changed) {
            /* A pass already below the radio card would finish with the previous choice. */
            cp_ui_ext_refresh();
        } else {
            s_ext_dirty = true;
        }
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}

void cp_ui_sync_endpoints(const cp_ui_endpoints_t *endpoints) {
    if (s_screen && mu_lock(200)) {
        s_endpoints = *endpoints;
        s_ext_dirty = true;
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}

void cp_ui_sync_books(const cp_ui_books_t *books) {
    if (s_screen && mu_lock(200)) {
        bool page_changed = books->reading != s_books.reading ||
                            (books->reading && books->page != s_books.page) ||
                            (books->notes && books->shelf) != (s_books.notes && s_books.shelf);
        s_books = *books;
        if (page_changed) {
            cp_ui_ext_refresh();
        } else {
            s_ext_dirty = true;
        }
        mu_obj_invalidate(s_screen);
        mu_unlock();
    }
}

void cp_ui_sync_music(const cp_ui_music_t *music) {
    if (s_screen && mu_lock(200)) {
        bool setting = s_music.editing_volume || music->editing_volume;
        bool volume_preview_changed = setting && (s_music.editing_volume != music->editing_volume ||
                                                  s_music.volume != music->volume);
        bool track_changed =
            s_music.selected != music->selected || strcmp(s_music.title, music->title) != 0;
        bool shelf_status_changed =
            s_books.shelf && s_books.music &&
            (s_music.status != music->status || s_music.volume != music->volume);
        s_ext_dirty |= setting || s_music.level != music->level ||
                       s_music.spectrum != music->spectrum || track_changed;
        s_music = *music;
        if (volume_preview_changed) {
            cp_ui_ext_refresh();
        }
        if (setting || track_changed || shelf_status_changed) {
            mu_obj_invalidate(s_screen);
        } else if (music_hud_visible()) {
            mu_area_t hud = music_hud_area();
            mu_obj_invalidate_area(&hud);
        }
        mu_unlock();
    }
}

void cp_ui_poll_clock(void) {
    time_t now = time(NULL);
    // A cold RTC starts at the Unix epoch until time is set.
    const int jst_offset_minutes = 9 * 60;
    int minute = now >= 1704067200 ? (int)((now / 60 + jst_offset_minutes) % (24 * 60)) : -1;
    if (minute == s_clock_minute || !s_screen || !mu_lock(200)) {
        return;
    }
    s_clock_minute = minute;
    rebuild_scene();
    s_ext_dirty = true;
    mu_obj_invalidate(s_screen);
    mu_unlock();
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
