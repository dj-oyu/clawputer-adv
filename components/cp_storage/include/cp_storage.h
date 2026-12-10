#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CP_STORAGE_BASE_PATH "/lfs"
#define CP_STORAGE_NOTES_DIR "/lfs/notes"

/* Mount LittleFS on the "storage" partition (auto-formats on first boot). */
esp_err_t cp_storage_init(void);

bool cp_storage_ready(void);

esp_err_t cp_storage_info(size_t *total_bytes, size_t *used_bytes);

/* Build a sanitized path "/lfs/notes/<name>.cpnote" (defaults to "default"). */
bool cp_storage_note_path(const char *name, char *out_path, size_t out_size);

#ifdef __cplusplus
}
#endif
