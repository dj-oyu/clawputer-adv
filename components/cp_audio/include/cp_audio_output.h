#pragma once

#include "esp_err.h"

#include <stddef.h>
#include <stdint.h>

/* Add the codec to the shared bus before starting the playback task. */
esp_err_t cp_audio_output_prepare(void);
esp_err_t cp_audio_output_write(const int16_t *stereo, size_t frames, uint32_t rate);
void cp_audio_output_stop(void);
