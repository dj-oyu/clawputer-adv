#include "cp_storage.h"

#include "esp_littlefs.h"
#include "esp_log.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static const char *TAG = "cp_storage";
static bool s_ready = false;

esp_err_t cp_storage_init(void) {
    if (s_ready) {
        return ESP_OK;
    }
    esp_vfs_littlefs_conf_t conf = {
        .base_path = CP_STORAGE_BASE_PATH,
        .partition_label = "storage",
        .format_if_mount_failed = true,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LittleFS mount failed: %s", esp_err_to_name(err));
        return err;
    }
    if (mkdir(CP_STORAGE_NOTES_DIR, 0755) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir %s failed (errno=%d)", CP_STORAGE_NOTES_DIR, errno);
    }
    s_ready = true;
    size_t total = 0u;
    size_t used = 0u;
    if (esp_littlefs_info("storage", &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "LittleFS mounted at %s (%u / %u bytes used)", CP_STORAGE_BASE_PATH,
                 (unsigned)used, (unsigned)total);
    }
    return ESP_OK;
}

bool cp_storage_ready(void) { return s_ready; }

esp_err_t cp_storage_info(size_t *total_bytes, size_t *used_bytes) {
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t total = 0u;
    size_t used = 0u;
    esp_err_t err = esp_littlefs_info("storage", &total, &used);
    if (err == ESP_OK) {
        if (total_bytes) {
            *total_bytes = total;
        }
        if (used_bytes) {
            *used_bytes = used;
        }
    }
    return err;
}

bool cp_storage_note_path(const char *name, char *out_path, size_t out_size) {
    if (!out_path || out_size < 32u) {
        return false;
    }
    char clean[32];
    size_t j = 0u;
    if (name && name[0] != '\0') {
        for (size_t i = 0u; name[i] != '\0' && j + 1u < sizeof(clean); i++) {
            unsigned char c = (unsigned char)name[i];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '_' || c == '-') {
                clean[j++] = (char)c;
            }
        }
    }
    if (j == 0u) {
        snprintf(clean, sizeof(clean), "default");
    } else {
        clean[j] = '\0';
    }
    int n = snprintf(out_path, out_size, "%s/%s.cpnote", CP_STORAGE_NOTES_DIR, clean);
    return n > 0 && (size_t)n < out_size;
}
