#include "cp_ui_scene.h"

#include <math.h>

typedef struct {
    float x, y;
} point_t;

static float angle(uint64_t time, unsigned period_ms) {
    return 6.2831853f * (float)(time % period_ms) / (float)period_ms;
}

static float quiet_fraction(const cp_ui_scene_frame_t *frame) { return frame->quiet / 255.0f; }

static float energy(const cp_ui_scene_frame_t *frame) {
    return 1 + frame->level / 100.0f * (1.6f - 1.15f * quiet_fraction(frame));
}

static uint8_t opacity(const cp_ui_scene_frame_t *frame, unsigned normal) {
    return (uint8_t)(normal * (1 - .55f * quiet_fraction(frame)));
}

void cp_ui_scene_build(cp_ui_scene_frame_t *frame, int width, int height, cp_bg_scene_t scene,
                       cp_bg_mode_t mode, uint8_t quiet, uint64_t phase_ms, unsigned level,
                       int clock_minute) {
    frame->width = width;
    frame->height = height;
    frame->scene = scene;
    frame->signage = mode == CP_BG_SIGNAGE;
    frame->quiet = quiet;
    frame->phase_ms = phase_ms;
    frame->level = level;
    frame->clock_minute = clock_minute;
    if (scene != CP_SCENE_WAVE || frame->signage) {
        return;
    }

    const bool large = height > 135;
    const unsigned period[] = {5712, 4333, 3491};
    float power = energy(frame);
    float quiet_amt = quiet_fraction(frame);
    float secondary = angle(phase_ms, 8976);
    for (unsigned layer = 0; layer < 3; layer++) {
        float y = (large ? 128 + layer * 22 : 66 + layer * 14) + quiet_amt * (large ? 22 : 14);
        float amp = (large ? 14 + layer * 6 : 8 + layer * 4) * power * (1 - .35f * quiet_amt);
        float primary = angle(phase_ms, period[layer]) + layer * 1.4f;
        for (unsigned i = 0; i < CP_SCENE_WAVE_SAMPLES; i++) {
            float x = (float)(i * (unsigned)width) / (CP_SCENE_WAVE_SAMPLES - 1);
            float ripple = cosf(x * (large ? .009f : .011f) - secondary) * (large ? 6 : 4);
            frame->wave[layer][i] = (int16_t)lroundf(
                y + sinf(x * (large ? .018f : .022f) + primary) * amp + ripple * power);
        }
    }
}

static void fill(const mu_dc_t *dc, int x, int y, int width, int height, uint32_t rgb,
                 uint8_t alpha) {
    if (width > 0 && height > 0) {
        mu_area_t area = mu_rect(x, y, width, height);
        mu_fill_opa(dc, &area, MU_RGB(rgb), alpha);
    }
}

static void sky(const cp_ui_scene_frame_t *frame, const mu_dc_t *dc) {
    static const uint32_t colors[][3] = {
        {0x060916, 0x0E1834, 0x182B52}, // Night
        {0x151B38, 0x423D73, 0xC77C8D}, // Dawn
        {0x0E2A5C, 0x1E5B9C, 0x58B3D8}, // Day
        {0x1A1333, 0x732C5C, 0xE87654}, // Dusk
    };
    int minute = frame->clock_minute < 0 ? 17 * 60 + 36 : frame->clock_minute;
    unsigned index = minute < 270 || minute >= 1170 ? 0 : minute < 360 ? 1 : minute < 960 ? 2 : 3;
    const uint32_t *p = colors[index];
    int middle = frame->height * 55 / 100;
    mu_area_t top = mu_rect(0, 0, frame->width, middle + 1);
    mu_area_t bottom = mu_rect(0, middle, frame->width, frame->height - middle);
    mu_fill_vgrad(dc, &top, p[0], p[1]);
    mu_fill_vgrad(dc, &bottom, p[1], p[2]);
}

static void draw_wave(const cp_ui_scene_frame_t *frame, const mu_dc_t *dc) {
    const uint32_t ribbons[] = {0x5CE1E6, 0xFF7EB6, 0xFFFFFF};
    const unsigned fills[] = {36, 28, 20};
    const unsigned strokes[] = {107, 46, 46};
    int samples = CP_SCENE_WAVE_SAMPLES - 1;
    int first = dc->clip.x1 < 0 ? 0 : dc->clip.x1;
    int last = dc->clip.x2 >= frame->width ? frame->width - 1 : dc->clip.x2;
    for (unsigned layer = 0; layer < 3; layer++) {
        uint8_t alpha = opacity(frame, fills[layer]), stroke = opacity(frame, strokes[layer]);
        int run_x = first;
        int run_y = dc->clip.y2 + 1;
        for (int x = first; x <= last + 1; x++) {
            int y = dc->clip.y2 + 1;
            if (x <= last) {
                int sample = x * samples / frame->width;
                int remain = x * samples % frame->width;
                int a = frame->wave[layer][sample], b = frame->wave[layer][sample + 1];
                y = a + (b - a) * remain / frame->width;
                if (y < dc->clip.y1) {
                    y = dc->clip.y1 - 1;
                } else if (y > dc->clip.y2) {
                    y = dc->clip.y2 + 1;
                }
            }
            if (y != run_y) {
                // Equal clipped columns can share one fill without changing the blend order.
                if (run_y <= dc->clip.y2) {
                    fill(dc, run_x, run_y, x - run_x, frame->height - run_y, ribbons[layer], alpha);
                    if (run_y >= dc->clip.y1) {
                        fill(dc, run_x, run_y, x - run_x, 1, layer == 0 ? 0x82F0FF : 0xFFFFFF,
                             stroke);
                    }
                }
                run_x = x;
                run_y = y;
            }
        }
    }
}

static void draw_ocean(const cp_ui_scene_frame_t *frame, const mu_dc_t *dc) {
    bool large = frame->height > 135;
    int rows = large ? 115 : 62;
    int stars = large ? 42 : 28;
    float twinkle = angle(frame->phase_ms, 4189);
    for (int i = 0; i < stars; i++) {
        int y = ((large ? i * 37 + 9 : i * 29 + 7) % rows);
        if (y >= dc->clip.y1 && y <= dc->clip.y2) {
            int x = ((large ? i * 61 + 13 : i * 53 + 17) % frame->width);
            unsigned alpha = (unsigned)(70 + 133 * fabsf(sinf(twinkle + i)));
            fill(dc, x, y, 1, 1, 0xFFFFF0, opacity(frame, alpha));
        }
    }
    int horizon = large ? 128 : 74;
    fill(dc, 0, horizon, frame->width, frame->height - horizon, 0x08122A, 140);
    int spacing = large ? 4 : 3;
    int skip = dc->clip.y1 - horizon;
    int first = skip > 0 ? horizon + (skip + spacing - 1) / spacing * spacing : horizon;
    float drift = angle(frame->phase_ms, 2856);
    float power = energy(frame);
    for (int y = first; y < frame->height && y <= dc->clip.y2; y += spacing) {
        int span = (int)((y - horizon) * (large ? 1.1f : .9f) + (large ? 14 : 8) * power);
        int x = (int)(frame->width * (large ? .45f : .38f) - span * .5f +
                      sinf(drift + y * (large ? .3f : .4f)) * (large ? 8 : 5));
        fill(dc, x, y, span, 1, 0xFFDCB4, opacity(frame, 46));
    }
}

static void polygon(const mu_dc_t *dc, const point_t *points, unsigned count, uint32_t rgb,
                    uint8_t alpha, uint8_t border) {
    float min_y = points[0].y, max_y = points[0].y;
    for (unsigned i = 1; i < count; i++) {
        min_y = fminf(min_y, points[i].y);
        max_y = fmaxf(max_y, points[i].y);
    }
    int first = (int)ceilf(min_y), last = (int)floorf(max_y);
    if (first < dc->clip.y1)
        first = dc->clip.y1;
    if (last > dc->clip.y2)
        last = dc->clip.y2;
    for (int y = first; y <= last; y++) {
        float left = INFINITY, right = -INFINITY;
        for (unsigned i = 0; i < count; i++) {
            point_t a = points[i], b = points[(i + 1) % count];
            if ((y < a.y && y < b.y) || (y > a.y && y > b.y)) {
                continue;
            }
            if (a.y == b.y) {
                left = fminf(left, fminf(a.x, b.x));
                right = fmaxf(right, fmaxf(a.x, b.x));
            } else {
                float x = a.x + (y - a.y) * (b.x - a.x) / (b.y - a.y);
                left = fminf(left, x);
                right = fmaxf(right, x);
            }
        }
        if (left <= right) {
            int x1 = (int)lroundf(left), x2 = (int)lroundf(right);
            fill(dc, x1, y, x2 - x1 + 1, 1, rgb, alpha);
            if (border) {
                fill(dc, x1, y, 1, 1, 0xFFEBB4, border);
                if (x2 != x1)
                    fill(dc, x2, y, 1, 1, 0xFFEBB4, border);
            }
        }
    }
}

static void draw_solar(const cp_ui_scene_frame_t *frame, const mu_dc_t *dc) {
    bool large = frame->height > 135;
    int stars = large ? 50 : 36;
    for (int i = 0; i < stars; i++) {
        int y = i * (large ? 43 : 37) % frame->height;
        if (y >= dc->clip.y1 && y <= dc->clip.y2) {
            unsigned speed = (large ? 10u : 8u) + (unsigned)(i % 5) * 4u;
            int travel = (int)((frame->phase_ms * speed / 1000) % frame->width);
            int x = (i * (large ? 73 : 71) - travel + frame->width) % frame->width;
            fill(dc, x, y, 1, 1, 0xDCF0FF, opacity(frame, 153));
        }
    }
    float cx = large ? 108 : 78;
    float cy = (large ? 122 : 68) + sinf(angle(frame->phase_ms, 4488)) * (large ? 6 : 4);
    float tall = (large ? 44 : 26) * .85f * energy(frame);
    float wide = large ? 40 : 24;
    float tilt = sinf(angle(frame->phase_ms, 10472)) * .15f;
    float sn = sinf(tilt), cs = cosf(tilt);
    const point_t sail[4] = {{cx + sn * tall, cy - cs * tall},
                             {cx + cs * wide, cy + sn * wide},
                             {cx - sn * tall, cy + cs * tall},
                             {cx - cs * wide, cy - sn * wide}};
    polygon(dc, sail, 4, 0xFFD682, opacity(frame, 61), opacity(frame, 179));
}

static void draw_flower(const cp_ui_scene_frame_t *frame, const mu_dc_t *dc) {
    bool large = frame->height > 135;
    int count = frame->quiet >= 128 ? (large ? 12 : 8) : (large ? 24 : 16);
    int xpad = large ? 12 : 10, ypad = large ? 10 : 8;
    float wide = (large ? 6.5f : 4.5f) * .85f * energy(frame);
    float narrow = large ? 3 : 2.2f;
    float spin = angle(frame->phase_ms, 6283), sway = angle(frame->phase_ms, 4488);
    int drift_y = (int)((frame->phase_ms * (large ? 6u : 5u) / 1000) % (frame->height + 2 * ypad));
    for (int i = 0; i < count; i++) {
        int y = ((i * (large ? 29 : 23) + drift_y + frame->height + 2 * ypad +
                  (int)lroundf(sinf(sway + i) * (large ? 18 : 14))) %
                 (frame->height + 2 * ypad)) -
                ypad;
        if (y + wide + 1 < dc->clip.y1 || y - wide - 1 > dc->clip.y2) {
            continue;
        }
        unsigned speed = (large ? 14u : 12u) + (unsigned)(i % 4) * 4u;
        int travel = (int)((frame->phase_ms * speed / 1000) % (frame->width + 2 * xpad));
        int x = (i * (large ? 41 : 37) + travel) % (frame->width + 2 * xpad) - xpad;
        float dx = cosf(spin + i), dy = sinf(spin + i);
        const point_t petal[] = {
            {x - dx * wide, y - dy * wide},
            {x - dx * wide / 2 + dy * narrow, y - dy * wide / 2 - dx * narrow},
            {x + dx * wide / 2 + dy * narrow, y + dy * wide / 2 - dx * narrow},
            {x + dx * wide, y + dy * wide},
            {x + dx * wide / 2 - dy * narrow, y + dy * wide / 2 + dx * narrow},
            {x - dx * wide / 2 - dy * narrow, y - dy * wide / 2 + dx * narrow},
        };
        polygon(dc, petal, 6, i % 2 ? 0xFFDCEB : 0xFFA5CD, opacity(frame, i % 2 ? 82 : 107), 0);
    }
}

void cp_ui_scene_draw(const cp_ui_scene_frame_t *frame, const mu_dc_t *dc) {
    sky(frame, dc);
    if (!frame->signage) {
        switch (frame->scene) {
        case CP_SCENE_WAVE:
            draw_wave(frame, dc);
            break;
        case CP_SCENE_OCEAN:
            draw_ocean(frame, dc);
            break;
        case CP_SCENE_SOLAR:
            draw_solar(frame, dc);
            break;
        case CP_SCENE_FLOWER:
            draw_flower(frame, dc);
            break;
        }
    }
    unsigned dim = frame->signage ? 96 : frame->quiet * 174u / 255u;
    if (dim) {
        fill(dc, 0, 0, frame->width, frame->height, 0x080A12, (uint8_t)dim);
    }
}
