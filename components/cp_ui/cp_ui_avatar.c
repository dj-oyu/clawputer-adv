#include "cp_ui_avatar.h"

#include "ayatsuri/ayatsuri_transform.h"

#include <math.h>
#include <string.h>

typedef struct {
    float x, y, z;
} point_t;

typedef struct {
    cp_avatar_frame_t *frame;
    const ayatsuri_transform *transform;
    int x, y;
    float scale;
} stage_t;

enum { RING_SIDES = 8 };
static const point_t circle[RING_SIDES] = {
    {1, 0, 0},  {.7071f, 0, .7071f},   {0, 0, 1},  {-.7071f, 0, .7071f},
    {-1, 0, 0}, {-.7071f, 0, -.7071f}, {0, 0, -1}, {.7071f, 0, -.7071f},
};

static point_t transform(const stage_t *stage, point_t p) {
    const float *m = stage->transform->m;
    return (point_t){m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3],
                     m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
                     m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}

static mu_color_t shade(uint32_t rgb, point_t normal, float length) {
    float diffuse = (normal.x * -.38f + normal.y * .62f + normal.z * .68f) / length;
    float light = .52f + .48f * fmaxf(diffuse, 0);
    unsigned red = (unsigned)(((rgb >> 16) & 255u) * light);
    unsigned green = (unsigned)(((rgb >> 8) & 255u) * light);
    unsigned blue = (unsigned)((rgb & 255u) * light);
    return MU_RGB((red << 16) | (green << 8) | blue);
}

static void face(const stage_t *stage, point_t a, point_t b, point_t c, uint32_t rgb, bool lit) {
    a = transform(stage, a);
    b = transform(stage, b);
    c = transform(stage, c);
    point_t ab = {b.x - a.x, b.y - a.y, b.z - a.z};
    point_t ac = {c.x - a.x, c.y - a.y, c.z - a.z};
    point_t n = {ab.y * ac.z - ab.z * ac.y, ab.z * ac.x - ab.x * ac.z, ab.x * ac.y - ab.y * ac.x};
    const float camera_z = 4.7f;
    float facing = n.z * (camera_z - a.z) - n.x * a.x - n.y * a.y;
    if (facing <= .0001f || stage->frame->count >= CP_AVATAR_FACE_CAPACITY) {
        return;
    }
    cp_avatar_face_t *out = &stage->frame->faces[stage->frame->count++];
    const point_t points[] = {a, b, c};
    for (unsigned i = 0; i < 3; i++) {
        float inverse_depth = camera_z / (camera_z - points[i].z);
        float perspective = stage->scale * inverse_depth;
        out->x[i] = (int16_t)lroundf(stage->x + points[i].x * perspective);
        out->y[i] = (int16_t)lroundf(stage->y - points[i].y * perspective);
        out->depth[i] = (uint16_t)lroundf(16000 * inverse_depth);
        mu_area_t *bounds = &stage->frame->bounds;
        if (out->x[i] < bounds->x1)
            bounds->x1 = out->x[i];
        if (out->x[i] > bounds->x2)
            bounds->x2 = out->x[i];
        if (out->y[i] < bounds->y1)
            bounds->y1 = out->y[i];
        if (out->y[i] > bounds->y2)
            bounds->y2 = out->y[i];
    }
    out->color = lit ? shade(rgb, n, sqrtf(n.x * n.x + n.y * n.y + n.z * n.z)) : MU_RGB(rgb);
}

static void quad(const stage_t *stage, point_t a, point_t b, point_t c, point_t d, uint32_t rgb,
                 bool lit) {
    face(stage, a, b, c, rgb, lit);
    face(stage, a, c, d, rgb, lit);
}

static void box(const stage_t *stage, point_t center, point_t extent, uint32_t rgb, bool lit) {
    static const uint8_t sides[][4] = {
        {0, 3, 2, 1}, {4, 5, 6, 7}, {0, 4, 7, 3}, {1, 2, 6, 5}, {0, 1, 5, 4}, {3, 7, 6, 2},
    };
    float left = center.x - extent.x, right = center.x + extent.x;
    float low = center.y - extent.y, high = center.y + extent.y;
    float back = center.z - extent.z, front = center.z + extent.z;
    const point_t p[] = {
        {left, low, back},  {right, low, back},  {right, high, back},  {left, high, back},
        {left, low, front}, {right, low, front}, {right, high, front}, {left, high, front},
    };
    for (unsigned i = 0; i < sizeof(sides) / sizeof(sides[0]); i++) {
        const uint8_t *v = sides[i];
        quad(stage, p[v[0]], p[v[1]], p[v[2]], p[v[3]], rgb, lit);
    }
}

static point_t radial(point_t center, float radius, unsigned index) {
    point_t p = circle[index];
    return (point_t){center.x + p.x * radius, center.y, center.z + p.z * radius};
}

static void tapered(const stage_t *stage, point_t base, point_t top, float bottom_radius,
                    float top_radius, uint32_t rgb) {
    for (unsigned i = 0; i < RING_SIDES; i++) {
        unsigned next = (i + 1) % RING_SIDES;
        point_t a = radial(base, bottom_radius, i), b = radial(base, bottom_radius, next);
        point_t c = radial(top, top_radius, i), d = radial(top, top_radius, next);
        quad(stage, a, c, d, b, rgb, true);
        face(stage, top, d, c, rgb, true);
        face(stage, base, a, b, rgb, true);
    }
}

static void oval(const stage_t *stage, point_t p, point_t radii, uint32_t rgb) {
    point_t middle[] = {{p.x + radii.x, p.y, p.z},
                        {p.x, p.y + radii.y, p.z},
                        {p.x - radii.x, p.y, p.z},
                        {p.x, p.y - radii.y, p.z}};
    point_t front = {p.x, p.y, p.z + radii.z}, back = {p.x, p.y, p.z - radii.z};
    for (unsigned i = 0; i < 4; i++) {
        unsigned next = (i + 1) % 4;
        face(stage, front, middle[i], middle[next], rgb, false);
        face(stage, back, middle[next], middle[i], rgb, false);
    }
}

static float cycle(uint64_t ms, unsigned period_ms) {
    return 6.2831853f * (float)(ms % period_ms) / (float)period_ms;
}

static void headphone_band(const stage_t *stage) {
    for (unsigned i = 0; i < RING_SIDES; i++) {
        float a = 3.14159265f * i / RING_SIDES;
        float b = 3.14159265f * (i + 1) / RING_SIDES;
        float ax = cosf(a), ay = sinf(a), bx = cosf(b), by = sinf(b);
        quad(stage, (point_t){.71f * ax, .08f + .65f * ay, .09f},
             (point_t){.79f * ax, .08f + .73f * ay, .09f},
             (point_t){.79f * bx, .08f + .73f * by, .09f},
             (point_t){.71f * bx, .08f + .65f * by, .09f}, 0xff7eb6, false);
    }
}

void cp_avatar_build(cp_avatar_frame_t *frame, int x, int y, float scale, uint64_t now_ms,
                     float yaw, bool playing, unsigned level, uint32_t eyes) {
    float bounce = sinf(cycle(now_ms, playing ? 838u : 2856u));
    ayatsuri_pose root = {
        .position = {0, .045f * bounce + (playing ? (float)level * .0008f : 0), 0},
        .rotation = {.13f, yaw + .38f + (playing ? .25f : .19f) * sinf(cycle(now_ms, 6614u)), 0},
        .scale = {1, 1, 1},
    };
    ayatsuri_pose head = {
        .position = {0, .22f, 0},
        .rotation = {0, 0, .04f * bounce},
        .scale = {1, 1, 1},
    };
    ayatsuri_transform root_matrix;
    ayatsuri_transform head_matrix;
    frame->count = 0;
    frame->bounds = (mu_area_t){INT16_MAX, INT16_MAX, INT16_MIN, INT16_MIN};
    if (ayatsuri_transform_evaluate(&root, NULL, &root_matrix) != AYATSURI_OK ||
        ayatsuri_transform_evaluate(&head, &root_matrix, &head_matrix) != AYATSURI_OK) {
        return;
    }
    stage_t stage = {frame, &root_matrix, x, y, scale};
    const point_t floor = {0, -1.12f, 0};
    for (unsigned i = 0; i < RING_SIDES; i++) {
        unsigned next = (i + 1) % RING_SIDES;
        quad(&stage, radial(floor, 1.12f, i), radial(floor, .88f, i), radial(floor, .88f, next),
             radial(floor, 1.12f, next), 0x375971, false);
    }
    tapered(&stage, (point_t){0, -1.03f, 0}, (point_t){0, -.35f, 0}, .56f, .45f, 0xedf2ff);
    box(&stage, (point_t){0, -.63f, .48f}, (point_t){.21f, .11f, .06f}, 0x38bdf8, true);
    stage.transform = &head_matrix;
    box(&stage, (point_t){0, 0, 0}, (point_t){.68f, .51f, .47f}, 0xedf2ff, true);
    box(&stage, (point_t){0, .02f, .47f}, (point_t){.56f, .36f, .055f}, 0x182032, true);
    float eye_height = now_ms % 4600u > 4400u ? .025f : .105f;
    for (int side = -1; side <= 1; side += 2) {
        oval(&stage, (point_t){side * .27f, .10f, .53f}, (point_t){.10f, eye_height, .04f}, eyes);
        oval(&stage, (point_t){side * .39f, -.11f, .53f}, (point_t){.086f, .044f, .032f}, 0xff7eb6);
        tapered(&stage, (point_t){side * .46f, .46f, 0}, (point_t){side * .52f, .89f, 0}, .13f, 0,
                0x38bdf8);
        if (playing) {
            oval(&stage, (point_t){side * .71f, .04f, .05f}, (point_t){.13f, .23f, .23f}, 0xff5c97);
        }
    }
    if (playing) {
        headphone_band(&stage);
    }
}

static void edge_point(float x, float depth, float *left, float *left_depth, float *right,
                       float *right_depth) {
    if (x < *left || (x == *left && depth > *left_depth)) {
        *left = x;
        *left_depth = depth;
    }
    if (x > *right || (x == *right && depth > *right_depth)) {
        *right = x;
        *right_depth = depth;
    }
}

static void face_row(const cp_avatar_face_t *face, const mu_area_t *clip, int y, uint16_t *depths,
                     mu_color_t *colors) {
    float left = FLT_MAX, right = -FLT_MAX, left_depth = 0, right_depth = 0;
    for (unsigned p = 0; p < 3; p++) {
        unsigned q = (p + 1) % 3;
        int a = face->y[p], b = face->y[q];
        if ((y < a && y < b) || (y > a && y > b)) {
            continue;
        }
        if (a == b) {
            edge_point(face->x[p], face->depth[p], &left, &left_depth, &right, &right_depth);
            edge_point(face->x[q], face->depth[q], &left, &left_depth, &right, &right_depth);
        } else {
            float t = (float)(y - a) / (float)(b - a);
            float x = face->x[p] + (face->x[q] - face->x[p]) * t;
            float depth = face->depth[p] + (face->depth[q] - face->depth[p]) * t;
            edge_point(x, depth, &left, &left_depth, &right, &right_depth);
        }
    }
    if (left > right) {
        return;
    }
    int first = (int)ceilf(left - .01f), last = (int)floorf(right + .01f);
    if (first < clip->x1)
        first = clip->x1;
    if (last > clip->x2)
        last = clip->x2;
    float step = right > left ? (right_depth - left_depth) / (right - left) : 0;
    float depth = left_depth + (first - left) * step;
    for (int x = first; x <= last; x++, depth += step) {
        unsigned index = (unsigned)(x - clip->x1);
        uint16_t value = (uint16_t)depth;
        if (value > depths[index]) {
            depths[index] = value;
            colors[index] = face->color;
        }
    }
}

void cp_avatar_draw(cp_avatar_frame_t *frame, const mu_dc_t *dc) {
    mu_area_t clip;
    if (!frame->count || !mu_intersect(&clip, &frame->bounds, &dc->clip) ||
        mu_w(&clip) > CP_AVATAR_MAX_WIDTH) {
        return;
    }
    unsigned width = (unsigned)mu_w(&clip);
    for (int y = clip.y1; y <= clip.y2; y++) {
        // Reuse one scanline of depth storage across both the mu GRAM strips and EXT bands.
        memset(frame->row_depth, 0, width * sizeof(frame->row_depth[0]));
        for (unsigned i = 0; i < frame->count; i++) {
            face_row(&frame->faces[i], &clip, y, frame->row_depth, frame->row_color);
        }
        for (unsigned first = 0; first < width;) {
            if (!frame->row_depth[first]) {
                first++;
                continue;
            }
            mu_color_t color = frame->row_color[first];
            unsigned end = first + 1;
            while (end < width && frame->row_depth[end] && frame->row_color[end] == color) {
                end++;
            }
            mu_hline(dc, clip.x1 + (int)first, clip.x1 + (int)end - 1, y, color);
            first = end;
        }
    }
}
