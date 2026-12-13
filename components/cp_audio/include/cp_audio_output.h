#pragma once

#include "esp_err.h"

#include <stddef.h>
#include <stdint.h>

/* Stereo frames the I2S DMA ring can hold. */
enum {
    CP_AUDIO_OUTPUT_DMA_DESCRIPTORS = 6,
    CP_AUDIO_OUTPUT_DMA_FRAMES_PER_DESCRIPTOR = 256,
    CP_AUDIO_OUTPUT_DMA_FRAMES =
        CP_AUDIO_OUTPUT_DMA_DESCRIPTORS * CP_AUDIO_OUTPUT_DMA_FRAMES_PER_DESCRIPTOR,
};

/* Add the codec to the shared bus before starting the playback task. */
esp_err_t cp_audio_output_prepare(void);
esp_err_t cp_audio_output_write(const int16_t *stereo, size_t frames, uint32_t rate);
void cp_audio_output_stop(void);
