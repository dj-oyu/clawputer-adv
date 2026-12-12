#include "cp_audio.h"

#include "minimp3.h"
#include "opus.h"

#include <stdlib.h>
#include <string.h>

void cp_audio_init(cp_audio_t *a) {
    if (!a) {
        return;
    }
    memset(a, 0, sizeof(*a));
    a->sample_rate = 48000u;
    a->channels = 2;
}

static void free_decoders(cp_audio_t *a) {
    if (a->mp3_dec) {
        free(a->mp3_dec);
        a->mp3_dec = NULL;
    }
    free(a->mp3_workspace);
    a->mp3_workspace = NULL;
    if (a->opus_dec) {
        opus_decoder_destroy((OpusDecoder *)a->opus_dec);
        a->opus_dec = NULL;
    }
    a->active = false;
}

void cp_audio_deinit(cp_audio_t *a) {
    if (!a) {
        return;
    }
    free_decoders(a);
    a->codec = CP_CODEC_NONE;
    a->position_ms = 0u;
}

bool cp_audio_sync_world(cp_audio_t *a, const cp_world_t *w, cp_audio_codec_t codec) {
    if (!a || !w) {
        return false;
    }
    if (w->music == CP_MUSIC_STOPPED) {
        free_decoders(a);
        a->position_ms = 0u;
        return true;
    }
    if (w->music == CP_MUSIC_YIELDED) {
        /* Graceful yield: release decoder heap while preserving position_ms */
        free_decoders(a);
        return true;
    }
    /* CP_MUSIC_PLAYING */
    if (a->active && a->codec == codec) {
        return true;
    }
    free_decoders(a);
    a->codec = codec;
    if (codec == CP_CODEC_MP3) {
        a->mp3_dec = calloc(1, sizeof(mp3dec_t));
        a->mp3_workspace = malloc(mp3dec_workspace_size());
        if (!a->mp3_dec || !a->mp3_workspace) {
            free_decoders(a);
            return false;
        }
        mp3dec_init(a->mp3_dec);
        a->active = true;
        return true;
    }
    if (codec == CP_CODEC_OPUS) {
        int err = 0;
        OpusDecoder *dec = opus_decoder_create((opus_int32)a->sample_rate, a->channels, &err);
        if (!dec || err != OPUS_OK) {
            return false;
        }
        a->opus_dec = dec;
        a->active = true;
        return true;
    }
    return false;
}

int cp_audio_decode_mp3(cp_audio_t *a, const uint8_t *data, int len, int16_t *pcm_out,
                        int *out_consumed) {
    if (!a || !a->mp3_dec || !a->mp3_workspace || !data || len <= 0 || !pcm_out) {
        return 0;
    }
    mp3dec_frame_info_t info;
    memset(&info, 0, sizeof(info));
    int samples =
        mp3dec_decode_frame_workspace(a->mp3_dec, data, len, pcm_out, &info, a->mp3_workspace);
    if (out_consumed) {
        *out_consumed = info.frame_bytes;
    }
    if (samples > 0 && info.hz > 0) {
        a->sample_rate = (uint32_t)info.hz;
        a->channels = info.channels;
        a->position_ms += (uint32_t)(((uint64_t)samples * 1000ULL) / (uint64_t)info.hz);
    }
    return samples;
}

int cp_audio_decode_opus(cp_audio_t *a, const uint8_t *data, int len, int16_t *pcm_out,
                         int frame_size) {
    if (!a || !a->opus_dec || !pcm_out || frame_size <= 0) {
        return 0;
    }
    int samples =
        opus_decode((OpusDecoder *)a->opus_dec, data, (opus_int32)len, pcm_out, frame_size, 0);
    if (samples > 0 && a->sample_rate > 0u) {
        a->position_ms += (uint32_t)(((uint64_t)samples * 1000ULL) / (uint64_t)a->sample_rate);
    }
    return samples;
}
