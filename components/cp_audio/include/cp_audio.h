#pragma once

#include "cp_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CP_CODEC_NONE = 0,
    CP_CODEC_MP3,
    CP_CODEC_OPUS,
} cp_audio_codec_t;

typedef struct {
    cp_audio_codec_t codec;
    bool active;
    uint32_t sample_rate;
    int channels;
    uint32_t position_ms;
    void *mp3_dec;
    void *mp3_workspace;
    void *opus_dec;
} cp_audio_t;

void cp_audio_init(cp_audio_t *a);
void cp_audio_deinit(cp_audio_t *a);

/* Synchronize decoder heap allocation with cp_core music state:
 * - CP_MUSIC_PLAYING -> allocate selected decoder lazily
 * - CP_MUSIC_YIELDED -> free decoder heap immediately, preserve position_ms
 * - CP_MUSIC_STOPPED -> free decoder heap and reset position_ms */
bool cp_audio_sync_world(cp_audio_t *a, const cp_world_t *w, cp_audio_codec_t codec);

/* Decode one MP3 frame into pcm_out (at least MINIMP3_MAX_SAMPLES_PER_FRAME). */
int cp_audio_decode_mp3(cp_audio_t *a, const uint8_t *data, int len, int16_t *pcm_out,
                        int *out_consumed);

/* Decode one Opus packet (48kHz stereo/mono) into pcm_out. */
int cp_audio_decode_opus(cp_audio_t *a, const uint8_t *data, int len, int16_t *pcm_out,
                         int frame_size);

#ifdef __cplusplus
}
#endif
