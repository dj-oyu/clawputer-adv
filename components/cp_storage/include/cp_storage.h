#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CP_STORAGE_BASE_PATH "/lfs"
#define CP_STORAGE_NOTES_DIR "/lfs/notes"
#define CP_STORAGE_SD_PATH "/sd"

esp_err_t cp_storage_mount_sd(void);
void cp_storage_unmount_sd(void);

/* Native SPI2 lease for the LCD. Hold it until the LCD device has been removed. */
esp_err_t cp_storage_acquire_lcd_spi(void);
void cp_storage_release_lcd_spi(void);

/* Mount LittleFS on the "storage" partition (auto-formats on first boot). */
esp_err_t cp_storage_init(void);

bool cp_storage_ready(void);

esp_err_t cp_storage_info(size_t *total_bytes, size_t *used_bytes);

/* Build a sanitized path "/lfs/notes/<name>.cpnote" (defaults to "default"). */
bool cp_storage_note_path(const char *name, char *out_path, size_t out_size);

#ifdef __cplusplus
}
#endif
