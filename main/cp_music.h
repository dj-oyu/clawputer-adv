#pragma once

#include "cp_ui.h"

typedef enum { CP_CUE_START = 1, CP_CUE_SUCCESS, CP_CUE_ERROR } cp_note_cue_t;
void cp_music_note_cue(cp_note_cue_t cue);
bool cp_music_selected(void);
const cp_ui_music_t *cp_music_state(void);
uint32_t cp_music_position_ms(void);
void cp_music_reset(uint8_t volume);
void cp_music_sync(cp_world_t *world);
void cp_music_prepare_qjs(const cp_world_t *world, cp_qjs_owner_t owner);
bool cp_music_select(cp_world_t *world, const char *path, bool play);
bool cp_music_key(cp_world_t *world, cp_key_t key);
bool cp_music_service(cp_world_t *world);
bool cp_music_extension(const char *name);
bool cp_music_volume_begin(cp_world_t *world);
void cp_music_set_volume(uint8_t volume);
void cp_music_volume_end(bool commit);
