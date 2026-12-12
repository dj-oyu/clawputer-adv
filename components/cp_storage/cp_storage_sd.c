#include "cp_storage.h"
#include "sdkconfig.h"

#ifndef CONFIG_CLAWPUTER_QEMU
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_idf_version.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

static sdmmc_card_t *card;
static unsigned users;
static unsigned spi_users;

static esp_err_t deselect_sd(void) {
    const gpio_config_t sd_cs = {
        .pin_bit_mask = UINT64_C(1) << GPIO_NUM_12,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    // Keep an unmounted SD card deselected while the LCD uses SPI2.
    esp_err_t err = gpio_set_level(GPIO_NUM_12, 1);
    return err == ESP_OK ? gpio_config(&sd_cs) : err;
}

static esp_err_t acquire_spi(void) {
    if (spi_users) {
        spi_users++;
        return ESP_OK;
    }

    const spi_bus_config_t bus = {
        .mosi_io_num = GPIO_NUM_14,
        .miso_io_num = GPIO_NUM_39,
        .sclk_io_num = GPIO_NUM_40,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 320 * 16 * sizeof(uint16_t),
    };
    esp_err_t err = deselect_sd();
    if (err == ESP_OK) {
        err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    }
    if (err == ESP_OK) {
        spi_users = 1;
    }
    return err;
}

static void release_spi(void) {
    if (spi_users && --spi_users == 0) {
        spi_bus_free(SPI2_HOST);
    }
}

static sdmmc_host_t sd_host(void) {
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 5000;
    return host;
}

static sdspi_device_config_t sd_slot(void) {
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = SPI2_HOST;
    slot.gpio_cs = GPIO_NUM_12;
    return slot;
}

esp_err_t cp_storage_acquire_lcd_spi(void) {
    esp_err_t err = acquire_spi();
    if (err != ESP_OK || card) {
        return err;
    }
    // LCD CS must already be idle. Put an inserted card in SPI mode even
    // when it has no FAT filesystem yet.
    sdmmc_host_t host = sd_host();
    const sdspi_device_config_t slot = sd_slot();
    sdmmc_card_t probe = {0};
    err = sdspi_host_init();
    if (err == ESP_OK) {
        err = sdspi_host_init_device(&slot, &host.slot);
    }
    if (err == ESP_OK) {
        err = sdmmc_card_init(&host, &probe);
        if (err == ESP_ERR_TIMEOUT) {
            // The slot has no card-detect switch. An empty slot gives no CMD0 reply.
            err = ESP_OK;
        }
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 1, 1)
        else if (err == ESP_OK) {
            sdmmc_card_deinit(&probe);
        }
#endif
        esp_err_t remove_err = sdspi_host_remove_device(host.slot);
        if (err == ESP_OK) {
            err = remove_err;
        }
    }
    if (err == ESP_OK) {
        err = deselect_sd();
    }
    if (err != ESP_OK) {
        release_spi();
    }
    return err;
}

void cp_storage_release_lcd_spi(void) { release_spi(); }
#endif

esp_err_t cp_storage_mount_sd(void) {
#ifdef CONFIG_CLAWPUTER_QEMU
    return cp_storage_ready() ? ESP_OK : ESP_ERR_INVALID_STATE;
#else
    if (card) {
        users++;
        return ESP_OK;
    }
    esp_err_t err = acquire_spi();
    if (err != ESP_OK) {
        return err;
    }
    const sdmmc_host_t host = sd_host();
    const sdspi_device_config_t slot = sd_slot();
    const esp_vfs_fat_mount_config_t mount = {.format_if_mount_failed = false, .max_files = 2};
    err = esp_vfs_fat_sdspi_mount(CP_STORAGE_SD_PATH, &host, &slot, &mount, &card);
    if (err != ESP_OK) {
        card = NULL;
        deselect_sd();
        release_spi();
    } else {
        users = 1;
    }
    return err;
#endif
}

void cp_storage_unmount_sd(void) {
#ifndef CONFIG_CLAWPUTER_QEMU
    if (users) {
        users--;
    }
    if (users == 0 && card && esp_vfs_fat_sdcard_unmount(CP_STORAGE_SD_PATH, card) == ESP_OK) {
        card = NULL;
        deselect_sd();
        release_spi();
    }
#endif
}
