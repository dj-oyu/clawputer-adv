#include "cp_music.h"

#include "cp_audio.h"
#include "cp_audio_output.h"
#include "cp_books.h"
#include "cp_storage.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "minimp3.h"
#include "sdkconfig.h"
#include "utf8.h"

#include <dirent.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

enum { MUSIC_PATH_CAP = 512, INPUT_BYTES = 4096, PREROLL_FRAMES = 4, AUDIO_STACK_BYTES = 6144 };
enum { SPECTRUM_FRAMES = 1024, SPECTRUM_INTERVAL_US = 80000, PERF_INTERVAL_US = 3000000 };

typedef struct {
    long resume_offset;
    long history[PREROLL_FRAMES];
    unsigned history_used;
    uint64_t position_us;
} music_cursor_t;

#ifndef CONFIG_CLAWPUTER_QEMU
typedef struct {
    uint64_t window_start_us;
    uint64_t last_write_end_us;
    unsigned blocks;
    unsigned gaps_over_dma;
    unsigned max_read_us;
    unsigned max_decode_us;
    unsigned max_gap_us;
    unsigned max_write_us;
    unsigned max_meter_us;
    uint32_t rate;
} music_perf_t;
#endif

typedef struct {
    FILE *file;
    cp_audio_t decoder;
    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    uint8_t input[INPUT_BYTES];
    size_t used;
    long offset;
    long file_size;
    bool eof;
    bool worker_started;
    music_cursor_t cursor;
    uint64_t next_frame_us;
    uint64_t drain_until_us;
    uint64_t next_spectrum_us;
    uint32_t spectrum_rate;
    float spectrum_factor[CP_MUSIC_BANDS];
#ifndef CONFIG_CLAWPUTER_QEMU
    music_perf_t perf;
#endif
    atomic_uint pending_cues;
    unsigned cue, cue_frame;
    atomic_bool stopping;
    atomic_uint position_ms;
    atomic_uint level;
    atomic_uint spectrum;
    atomic_uint progress;
    _Atomic(const char *) result;
} music_stream_t;

static music_stream_t *stream;
static char track[MUSIC_PATH_CAP];
static music_cursor_t saved;
static unsigned paused_progress;
static StaticSemaphore_t done_storage;
static SemaphoreHandle_t done;
static atomic_uint playback_volume = 60;
static uint64_t last_update_us;
static cp_ui_music_t view = {.volume = 60};
static uint8_t volume_before;

static void playback_task(void *arg);

/* Triangle wave with a short envelope. Mix on the worker when it owns I2S. */
static int cue_sample(unsigned cue, unsigned frame, unsigned rate) {
    unsigned length = rate / 25;
    unsigned step = frame / length;
    if (step >= (cue == CP_CUE_START ? 1u : 2u))
        return 0;
    unsigned hz = cue == CP_CUE_START     ? 660
                  : cue == CP_CUE_SUCCESS ? (step ? 1320 : 880)
                                          : (step ? 220 : 330);
    unsigned i = frame % length;
    int phase = (int)((i * hz % rate) * 4096 / rate);
    int envelope = (int)(i < length - i ? i : length - i);
    int ramp = (int)length / 6;
    return (abs(phase - 2048) - 1024) * 5 * (envelope < ramp ? envelope : ramp) / ramp;
}

void cp_music_note_cue(cp_note_cue_t cue) {
#ifndef CONFIG_CLAWPUTER_QEMU
    if (!view.volume)
        return;
    if (stream) {
        atomic_fetch_or(&stream->pending_cues, 1u << cue);
        return;
    }
    if (cp_audio_output_prepare() != ESP_OK)
        return;
    enum { RATE = 32000, BLOCK = 128 };
    int16_t pcm[BLOCK * 2];
    unsigned frames = (cue == CP_CUE_START ? RATE / 25 : 2 * RATE / 25);
    for (unsigned base = 0; base < frames + CP_AUDIO_OUTPUT_DMA_FRAMES; base += BLOCK) {
        for (unsigned i = 0; i < BLOCK; i++)
            pcm[2 * i] = pcm[2 * i + 1] =
                (int16_t)(cue_sample(cue, base + i, RATE) * view.volume / 100);
        if (cp_audio_output_write(pcm, BLOCK, RATE) != ESP_OK)
            break;
    }
    cp_audio_output_stop();
#else
    (void)cue;
#endif
}

static void publish(const char *status) {
    atomic_store(&playback_volume, view.volume);
    view.position_ms = cp_music_position_ms();
    view.progress = (uint8_t)(stream ? atomic_load(&stream->progress) : paused_progress);
    view.level = stream ? (uint8_t)atomic_load(&stream->level) : 0;
    view.spectrum = stream ? atomic_load(&stream->spectrum) : 0;
    view.status = status;
    cp_ui_sync_music(&view);
}

static void release_stream(void) {
    if (stream) {
        if (stream->worker_started) {
            atomic_store(&stream->stopping, true);
            xSemaphoreTake(done, portMAX_DELAY);
            saved = stream->cursor;
            paused_progress = atomic_load(&stream->progress);
        }
        cp_audio_output_stop();
        if (stream->file) {
            fclose(stream->file);
        }
        cp_audio_deinit(&stream->decoder);
        free(stream);
        stream = NULL;
        cp_storage_unmount_sd();
    }
}

static void rewind_track(void) {
    saved = (music_cursor_t){0};
    paused_progress = 0;
}

bool cp_music_selected(void) { return view.selected; }

const cp_ui_music_t *cp_music_state(void) { return &view; }

uint32_t cp_music_position_ms(void) {
    return stream ? atomic_load(&stream->position_ms) : (uint32_t)(saved.position_us / 1000);
}

void cp_music_reset(uint8_t volume) {
    release_stream();
    rewind_track();
    track[0] = '\0';
    view = (cp_ui_music_t){.volume = volume};
    publish(NULL);
}

bool cp_music_extension(const char *name) {
    const char *ext = strrchr(name, '.');
    return ext && strcasecmp(ext, ".mp3") == 0;
}

static bool open_stream(const cp_world_t *world) {
    if (cp_storage_mount_sd() != ESP_OK) {
        return false;
    }
    stream = calloc(1, sizeof(*stream));
    if (!stream) {
        cp_storage_unmount_sd();
        return false;
    }
    stream->file = fopen(track, "rb");
    long offset = saved.history_used ? saved.history[0] : 0;
    if (!stream->file || fseek(stream->file, 0, SEEK_END) != 0 ||
        (stream->file_size = ftell(stream->file)) <= 0 ||
        fseek(stream->file, offset, SEEK_SET) != 0) {
        release_stream();
        return false;
    }
    if (!offset) {
        uint8_t tag[10];
        if (fread(tag, 1, sizeof(tag), stream->file) == sizeof(tag) && memcmp(tag, "ID3", 3) == 0 &&
            ((tag[6] | tag[7] | tag[8] | tag[9]) & 0x80) == 0) {
            // ID3v2 length uses four 7-bit bytes and excludes the header/footer.
            offset =
                10L + ((long)tag[6] << 21) + ((long)tag[7] << 14) + ((long)tag[8] << 7) + tag[9];
            if (tag[3] == 4 && (tag[5] & 0x10)) {
                offset += 10;
            }
        }
        if (fseek(stream->file, offset, SEEK_SET) != 0) {
            release_stream();
            return false;
        }
    }
    stream->offset = offset;
    cp_audio_init(&stream->decoder);
    if (!cp_audio_sync_world(&stream->decoder, world, CP_CODEC_MP3) ||
        cp_audio_output_prepare() != ESP_OK) {
        release_stream();
        return false;
    }
    if (!done) {
        done = xSemaphoreCreateBinaryStatic(&done_storage);
    }
    stream->cursor = saved;
    atomic_init(&stream->pending_cues, 0);
    atomic_init(&stream->stopping, false);
    atomic_init(&stream->position_ms, (unsigned)(saved.position_us / 1000));
    atomic_init(&stream->progress, paused_progress);
    atomic_init(&stream->level, 0);
    atomic_init(&stream->spectrum, 0);
    atomic_init(&stream->result, NULL);
    last_update_us = 0;
    if (xTaskCreate(playback_task, "mp3", AUDIO_STACK_BYTES, stream, tskIDLE_PRIORITY + 4, NULL) !=
        pdPASS) {
        release_stream();
        return false;
    }
    stream->worker_started = true;
    return true;
}

void cp_music_sync(cp_world_t *world) {
    if (!view.selected) {
        return;
    }
    if (world->music != CP_MUSIC_PLAYING) {
        if (stream) {
            release_stream();
            publish(world->music == CP_MUSIC_YIELDED ? "WAITING FOR MEMORY" : NULL);
        }
    } else if (!stream) {
        if (open_stream(world)) {
            publish(NULL);
        } else {
            cp_apply(world, (cp_event_t){CP_EV_MUSIC_STOP, 0, 0});
            publish("CANNOT OPEN TRACK");
            cp_ui_notify(CP_NOTIFY_ERR, "CANNOT OPEN TRACK");
        }
    }
}

void cp_music_prepare_qjs(const cp_world_t *world, cp_qjs_owner_t owner) {
    if (!stream || world->music != CP_MUSIC_PLAYING) {
        return;
    }
    cp_world_t next = *world;
    if (!cp_apply(&next, (cp_event_t){CP_EV_QJS_START, owner, 0})) {
        return;
    }
    bool needs_heap = false;
#ifndef CONFIG_CLAWPUTER_QEMU
    // Stock notebook initialization peaks near 96 KiB of physical heap on the ADV.
    // Keep a few KiB for allocator metadata and concurrent system allocations.
    const size_t note_startup_headroom = 100 * 1024;
    needs_heap =
        owner == CP_QJS_NOTE &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < note_startup_headroom;
#endif
    if (next.music == CP_MUSIC_YIELDED || needs_heap) {
        release_stream();
        publish("WAITING FOR MEMORY");
    }
}

bool cp_music_select(cp_world_t *world, const char *path, bool play) {
    if (strlen(path) >= sizeof(track) || !cp_music_extension(path)) {
        return false;
    }
    cp_world_t next = *world;
    // Stepping through tracks while the decoder is yielded keeps playback pending.
    bool keep_yielded = !play && next.music == CP_MUSIC_YIELDED;
    if (next.music != CP_MUSIC_STOPPED && !keep_yielded) {
        cp_apply(&next, (cp_event_t){CP_EV_MUSIC_STOP, 0, 0});
    }
    if (play && !cp_apply(&next, (cp_event_t){CP_EV_MUSIC_PLAY, 0, 0})) {
        publish("PLAYBACK MEMORY BUSY");
        cp_ui_notify(CP_NOTIFY_WARN, "PLAYBACK MEMORY BUSY");
        return false;
    }
    release_stream();
    rewind_track();
    memcpy(track, path, strlen(path) + 1);
    const char *name = strrchr(track, '/');
    name = name ? name + 1 : track;
    size_t size = strlen(name) - 4; // Extension checked above.
    if (size >= sizeof(view.title)) {
        size = sizeof(view.title) - 1;
        while (size && utf8_is_cont(name[size])) {
            size--;
        }
    }
    memcpy(view.title, name, size);
    view.title[size] = '\0';
    view.selected = true;
    *world = next;
    publish(NULL);
    cp_music_sync(world);
    bool ok = !play || world->music == CP_MUSIC_PLAYING;
    if (ok) {
        cp_ui_notify(CP_NOTIFY_INFO, view.title);
    }
    return ok;
}

static bool step_track(cp_world_t *world, bool forward, bool automatic) {
    if (!view.selected || cp_storage_mount_sd() != ESP_OK) {
        return false;
    }
    char folder[MUSIC_PATH_CAP];
    const char *leaf = strrchr(track, '/');
    if (!leaf) {
        cp_storage_unmount_sd();
        return false;
    }
    size_t length = (size_t)(leaf++ - track);
    memcpy(folder, track, length);
    folder[length] = '\0';
    DIR *dir = opendir(folder);
    if (!dir) {
        cp_storage_unmount_sd();
        return false;
    }
    char first[MUSIC_PATH_CAP] = {0};
    char last[MUSIC_PATH_CAP] = {0};
    char choice[MUSIC_PATH_CAP] = {0};
    bool found = false;
    for (struct dirent *entry; (entry = readdir(dir));) {
        if (entry->d_name[0] == '.' || strpbrk(entry->d_name, "/\\") ||
            !cp_music_extension(entry->d_name)) {
            continue;
        }
        int size = snprintf(choice, sizeof(choice), "%s/%s", folder, entry->d_name);
        if (size < 0 || (size_t)size >= sizeof(choice)) {
            continue;
        }
        struct stat statbuf;
        if (entry->d_type != DT_REG && (entry->d_type != DT_UNKNOWN ||
                                        stat(choice, &statbuf) != 0 || !S_ISREG(statbuf.st_mode))) {
            continue;
        }
        if (!first[0]) {
            memcpy(first, choice, (size_t)size + 1);
        }
        if (forward && found) {
            goto selected;
        }
        if (strcmp(entry->d_name, leaf) == 0) {
            found = true;
            if (!forward && last[0]) {
                memcpy(choice, last, strlen(last) + 1);
                goto selected;
            }
        }
        memcpy(last, choice, (size_t)size + 1);
    }
    // Skip wraps on natural EOF. A single track or the last song ends the album.
    const char *wrap = automatic ? "" : forward ? first : last;
    memcpy(choice, wrap, strlen(wrap) + 1);
selected:
    closedir(dir);
    bool ok = choice[0] != '\0';
    if (ok && strcmp(choice, track) != 0) {
        memcpy(folder, track, strlen(track) + 1);
        ok = cp_music_select(world, choice, world->music == CP_MUSIC_PLAYING);
        if (ok) {
            cp_media_follow_track(folder, choice);
        }
    }
    cp_storage_unmount_sd();
    return ok;
}

bool cp_music_key(cp_world_t *world, cp_key_t key) {
    if (key == CP_KEY_UP || key == CP_KEY_DOWN) {
        int volume = view.volume + (key == CP_KEY_UP ? 10 : -10);
        cp_music_set_volume((uint8_t)(volume < 0 ? 0 : volume > 100 ? 100 : volume));
        return true;
    }
    return (key == CP_KEY_LEFT || key == CP_KEY_RIGHT) &&
           step_track(world, key == CP_KEY_RIGHT, false);
}

bool cp_music_volume_begin(cp_world_t *world) {
    if (!cp_apply(world, (cp_event_t){CP_EV_BEGIN_SETTING_EDIT, CP_EDIT_PICKING, 0})) {
        return false;
    }
    cp_apply(world, (cp_event_t){CP_EV_PREVIEW_SETTING, view.volume, 0});
    volume_before = view.volume;
    view.editing_volume = true;
    publish(view.status);
    return true;
}

void cp_music_volume_end(bool commit) {
    if (view.editing_volume) {
        if (!commit) {
            view.volume = volume_before;
        } else {
            char message[20];
            snprintf(message, sizeof(message), "AUDIO VOL: %u%%", (unsigned)view.volume);
            cp_ui_notify(CP_NOTIFY_OK, message);
        }
        view.editing_volume = false;
        publish(view.status);
    }
}

void cp_music_set_volume(uint8_t volume) {
    view.volume = volume;
    publish(view.status);
}

static bool stop(cp_world_t *world, const char *status) {
    release_stream();
    rewind_track();
    cp_apply(world, (cp_event_t){CP_EV_MUSIC_STOP, 0, 0});
    publish(status);
    return true;
}

static unsigned dma_buffer_us(uint32_t rate) {
    return (unsigned)(UINT64_C(1000000) * CP_AUDIO_OUTPUT_DMA_FRAMES / rate);
}

static const char *finish_track(music_stream_t *playing, uint64_t now) {
    if (!playing->cursor.position_us) {
        return "INVALID MP3";
    }
    playing->drain_until_us = now + dma_buffer_us(playing->decoder.sample_rate) + 2000;
    return NULL;
}

static void remember_frame(music_cursor_t *cursor, long start) {
    if (cursor->history_used == PREROLL_FRAMES) {
        memmove(cursor->history, cursor->history + 1,
                (PREROLL_FRAMES - 1) * sizeof(cursor->history[0]));
        cursor->history_used--;
    }
    cursor->history[cursor->history_used++] = start;
}

static void sample_spectrum(music_stream_t *playing, int frames, uint32_t rate, uint64_t now) {
    static const uint16_t frequencies[CP_MUSIC_BANDS] = {125,  250,  500,  750,  1000,
                                                         1500, 2000, 3000, 4000, 6000};
    if (now < playing->next_spectrum_us || frames < 4) {
        return;
    }
    playing->next_spectrum_us = now + SPECTRUM_INTERVAL_US;
    if (playing->spectrum_rate != rate) {
        for (unsigned band = 0; band < CP_MUSIC_BANDS; band++) {
            playing->spectrum_factor[band] = 2.0f * cosf(6.283185307f * frequencies[band] / rate);
        }
        playing->spectrum_rate = rate;
    }

    // A triangular window limits bleed between bands without storing another PCM buffer.
    int span = frames < SPECTRUM_FRAMES ? frames - 1 : SPECTRUM_FRAMES - 1;
    float normalizer = 2.0f / (32768.0f * (float)(span * span / 4));
    uint32_t spectrum = 0;
    for (unsigned band = 0; band < CP_MUSIC_BANDS; band++) {
        if (2u * frequencies[band] >= rate) {
            break;
        }
        float factor = playing->spectrum_factor[band];
        float left = 0;
        float right = 0;
        float older_left = 0;
        float older_right = 0;
        // Goertzel recurrence at the center frequency of each displayed band.
        for (int i = 0; i <= span; i++) {
            float weight = (float)(i <= span / 2 ? i : span - i);
            float next_left = playing->pcm[2 * i] * weight + factor * left - older_left;
            float next_right = playing->pcm[2 * i + 1] * weight + factor * right - older_right;
            older_left = left;
            older_right = right;
            left = next_left;
            right = next_right;
        }
        float left_power = left * left + older_left * older_left - factor * left * older_left;
        float right_power =
            right * right + older_right * older_right - factor * right * older_right;
        // The stronger channel keeps an out-of-phase stereo signal visible.
        float amplitude = sqrtf(fmaxf(0, fmaxf(left_power, right_power))) * normalizer;
        unsigned height = (unsigned)(sqrtf(amplitude) * 10.0f + 0.5f);
        if (height > CP_MUSIC_BAND_MAX) {
            height = CP_MUSIC_BAND_MAX;
        }
        spectrum |= (uint32_t)height << (band * CP_MUSIC_BAND_BITS);
    }
    atomic_store(&playing->spectrum, spectrum);
}

#ifndef CONFIG_CLAWPUTER_QEMU
static void record_max(unsigned *max_us, uint64_t elapsed_us) {
    if (elapsed_us > *max_us) {
        *max_us = (unsigned)elapsed_us;
    }
}

static void report_playback_perf(music_perf_t *perf, uint32_t rate, uint64_t read_us,
                                 uint64_t decode_us, uint64_t write_start_us, uint64_t write_end_us,
                                 uint64_t meter_end_us) {
    if (!perf->window_start_us || perf->rate != rate) {
        *perf = (music_perf_t){.window_start_us = write_start_us, .rate = rate};
    }
    const unsigned capacity_us = dma_buffer_us(rate);
    if (perf->last_write_end_us) {
        const uint64_t gap_us = write_start_us - perf->last_write_end_us;
        perf->gaps_over_dma += gap_us > capacity_us;
        record_max(&perf->max_gap_us, gap_us);
    }
    perf->last_write_end_us = write_end_us;
    perf->blocks++;
    record_max(&perf->max_read_us, read_us);
    record_max(&perf->max_decode_us, decode_us);
    record_max(&perf->max_write_us, write_end_us - write_start_us);
    record_max(&perf->max_meter_us, meter_end_us - write_end_us);
    if (meter_end_us - perf->window_start_us >= PERF_INTERVAL_US) {
        ESP_LOGI("music",
                 "PCM rate=%u blocks=%u dma_us=%u gaps_over_dma=%u "
                 "max_us(read/decode/gap/write/meter)=%u/%u/%u/%u/%u",
                 (unsigned)rate, perf->blocks, capacity_us, perf->gaps_over_dma, perf->max_read_us,
                 perf->max_decode_us, perf->max_gap_us, perf->max_write_us, perf->max_meter_us);
        *perf = (music_perf_t){
            .window_start_us = meter_end_us, .last_write_end_us = write_end_us, .rate = rate};
    }
}
#endif

static const char *play_frame(music_stream_t *playing, uint64_t now) {
    if (now < playing->next_frame_us) {
        return NULL;
    }
    if (playing->drain_until_us) {
        return now >= playing->drain_until_us ? "TRACK FINISHED" : NULL;
    }
    if (!playing->eof) {
        size_t count =
            fread(playing->input + playing->used, 1, INPUT_BYTES - playing->used, playing->file);
        playing->used += count;
        if (ferror(playing->file)) {
            return "CANNOT READ TRACK";
        }
        playing->eof = feof(playing->file);
    }
    if (!playing->used) {
        return finish_track(playing, now);
    }
#ifndef CONFIG_CLAWPUTER_QEMU
    const uint64_t read_end_us = esp_timer_get_time();
#endif
    int read = 0;
    int frames = cp_audio_decode_mp3(&playing->decoder, playing->input, (int)playing->used,
                                     playing->pcm, &read);
#ifndef CONFIG_CLAWPUTER_QEMU
    const uint64_t decode_end_us = esp_timer_get_time();
#endif
    if (read <= 0 || (size_t)read > playing->used) {
        return finish_track(playing, now);
    }
    long start = playing->offset;
    playing->offset += read;
    playing->used -= (size_t)read;
    memmove(playing->input, playing->input + read, playing->used);
    if (frames <= 0 || playing->offset <= playing->cursor.resume_offset) {
        return NULL;
    }
    if (playing->decoder.channels == 1) {
        for (int i = frames; i-- > 0;) {
            playing->pcm[2 * i + 1] = playing->pcm[i];
            playing->pcm[2 * i] = playing->pcm[i];
        }
    }
    int peak = 0;
    int volume = (int)atomic_load(&playback_volume);
    for (int i = 0; i < frames * 2; i++) {
        int scaled = playing->pcm[i] * volume / 100;
        playing->pcm[i] = (int16_t)scaled;
        int magnitude = scaled < 0 ? -scaled : scaled;
        if (magnitude > peak) {
            peak = magnitude;
        }
    }
    uint32_t rate = playing->decoder.sample_rate;
    for (int i = 0; i < frames; i++) {
        if (!playing->cue) {
            unsigned pending = atomic_load(&playing->pending_cues);
            if (!pending)
                break;
            playing->cue = (unsigned)__builtin_ctz(pending);
            atomic_fetch_and(&playing->pending_cues, ~(1u << playing->cue));
            playing->cue_frame = 0;
        }
        int tone = cue_sample(playing->cue, playing->cue_frame++, rate) * volume / 100;
        for (int j = 2 * i; j <= 2 * i + 1; j++) {
            int sample = playing->pcm[j] + tone;
            playing->pcm[j] = (int16_t)(sample > 32767 ? 32767 : sample < -32768 ? -32768 : sample);
        }
        if (playing->cue_frame >= 2 * (rate / 25))
            playing->cue = 0;
    }
#ifndef CONFIG_CLAWPUTER_QEMU
    const uint64_t write_start_us = esp_timer_get_time();
#endif
    if (cp_audio_output_write(playing->pcm, (size_t)frames, rate) != ESP_OK) {
        return "AUDIO OUTPUT ERROR";
    }
#ifndef CONFIG_CLAWPUTER_QEMU
    const uint64_t write_end_us = esp_timer_get_time();
#endif
    if (peak) {
        sample_spectrum(playing, frames, rate, now);
    } else {
        atomic_store(&playing->spectrum, 0);
    }
#ifndef CONFIG_CLAWPUTER_QEMU
    report_playback_perf(&playing->perf, rate, read_end_us - now, decode_end_us - read_end_us,
                         write_start_us, write_end_us, esp_timer_get_time());
#endif
    music_cursor_t *cursor = &playing->cursor;
    remember_frame(cursor, start);
    cursor->resume_offset = playing->offset;
    uint64_t elapsed = (uint64_t)frames * 1000000 / rate;
    cursor->position_us += elapsed;
#ifdef CONFIG_CLAWPUTER_QEMU
    playing->next_frame_us = now + elapsed;
#endif
    unsigned progress = playing->offset >= playing->file_size
                            ? 100
                            : (unsigned)((uint64_t)playing->offset * 100 / playing->file_size);
    atomic_store(&playing->position_ms, (unsigned)(cursor->position_us / 1000));
    atomic_store(&playing->progress, progress);
    atomic_store(&playing->level, (unsigned)(peak * 100 / 32768));
    return NULL;
}

static void playback_task(void *arg) {
    music_stream_t *playing = arg;
    const char *result = NULL;
    while (!atomic_load(&playing->stopping)) {
        uint64_t now = (uint64_t)esp_timer_get_time();
#ifndef CONFIG_CLAWPUTER_QEMU
        uint64_t previous_position = playing->cursor.position_us;
#endif
        result = play_frame(playing, now);
        if (result) {
            break;
        }
#ifdef CONFIG_CLAWPUTER_QEMU
        vTaskDelay(1);
#else
        // The I2S write already waits for DMA space. Avoid a gap before the next feed.
        if (playing->cursor.position_us == previous_position) {
            vTaskDelay(1);
        }
#endif
    }
    atomic_store(&playing->result, result);
    // Ownership returns to the application after this signal.
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

bool cp_music_service(cp_world_t *world) {
    if (!stream) {
        return false;
    }
    const char *result = atomic_load(&stream->result);
    if (result) {
        if (strcmp(result, "TRACK FINISHED") == 0) {
            if (step_track(world, true, true) || !stream) {
                return true;
            }
        } else {
            cp_ui_notify(CP_NOTIFY_ERR, result);
        }
        return stop(world, result);
    }
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (now - last_update_us >= 200000) {
        publish(NULL);
        last_update_us = now;
    }
    return false;
}
