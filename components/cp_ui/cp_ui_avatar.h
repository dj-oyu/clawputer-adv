#pragma once

#include "mu.h"

#include <stdbool.h>
#include <stdint.h>

enum { CP_AVATAR_FACE_CAPACITY = 160, CP_AVATAR_MAX_WIDTH = 320 };

typedef struct {
    int16_t x[3];
    int16_t y[3];
    uint16_t depth[3];
    mu_color_t color;
} cp_avatar_face_t;

typedef struct {
    cp_avatar_face_t faces[CP_AVATAR_FACE_CAPACITY];
    mu_area_t bounds;
    uint16_t row_depth[CP_AVATAR_MAX_WIDTH];
    mu_color_t row_color[CP_AVATAR_MAX_WIDTH];
    unsigned count;
} cp_avatar_frame_t;

void cp_avatar_build(cp_avatar_frame_t *frame, int x, int y, float scale, uint64_t now_ms,
                     float yaw, bool playing, unsigned level, uint32_t eyes);
void cp_avatar_draw(cp_avatar_frame_t *frame, const mu_dc_t *dc);
