#pragma once

#include "cp_core.h"
#include "mu.h"

enum { CP_SCENE_WAVE_SAMPLES = 41 };

typedef struct {
    int width;
    int height;
    cp_bg_scene_t scene;
    bool signage;
    uint8_t quiet;
    uint64_t phase_ms;
    unsigned level;
    int clock_minute;
    int16_t wave[3][CP_SCENE_WAVE_SAMPLES];
} cp_ui_scene_frame_t;

void cp_ui_scene_build(cp_ui_scene_frame_t *frame, int width, int height, cp_bg_scene_t scene,
                       cp_bg_mode_t mode, uint8_t quiet, uint64_t phase_ms, unsigned level,
                       int clock_minute);
void cp_ui_scene_draw(const cp_ui_scene_frame_t *frame, const mu_dc_t *dc);
