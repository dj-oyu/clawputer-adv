#pragma once

#include <stdint.h>

/* These read-only assets live in the app image and are directly flash-mapped. */
extern const uint8_t cp_skk_data[];
extern const uint32_t cp_skk_size;
extern const uint8_t cp_font_data[];
extern const uint32_t cp_font_size;
