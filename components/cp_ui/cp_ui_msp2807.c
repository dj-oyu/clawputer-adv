#include "cp_ui.h"

#include <string.h>

#include "cp_storage.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_sig_map.h"

static const char *const TAG = "msp2807";
enum {
    LCD_SOFTWARE_RESET = 0x01,
    LCD_READ_POWER_MODE = 0x0a,
    LCD_READ_PIXEL_FORMAT = 0x0c,
    LCD_SLEEP_OUT = 0x11,
    LCD_DISPLAY_OFF = 0x28,
    LCD_DISPLAY_ON = 0x29,
    LCD_COLUMNS = 0x2a,
    LCD_ROWS = 0x2b,
    LCD_WRITE = 0x2c,
    LCD_MADCTL = 0x36,
    LCD_PIXEL_FORMAT = 0x3a,
    LCD_READ_ID4 = 0xd3,
    LCD_READ_HZ = 5000000,
    LCD_SLOW_READ_HZ = 500000,
    LCD_WRITE_HZ = 40000000,
};

static spi_device_handle_t io;
static unsigned read_hz;
static unsigned write_hz;
static cp_ui_msp2807_stats_t stats;
static bool owns_spi;
static bool claimed;
static bool transfer_failed;
static bool backlight_on;
static bool backlight_configured;

static void reset_gpio(gpio_num_t pin) {
    gpio_reset_pin(pin);
    esp_rom_gpio_connect_out_signal(pin, SIG_GPIO_OUT_IDX, false, false);
}

static esp_err_t transfer(spi_transaction_t *transaction, unsigned hz) {
    transaction->override_freq_hz = hz;
    return spi_device_polling_transmit(io, transaction);
}

// The caller holds SPI2 so SD cannot drive the bus while the LCD is selected.
static esp_err_t panel_command(uint8_t cmd, const void *data, size_t size, uint8_t *rx,
                               unsigned hz) {
    spi_transaction_t command = {
        .length = 8,
        .flags = SPI_TRANS_USE_TXDATA,
        .tx_data = {cmd},
    };
    gpio_set_level(CP_EXT_LCD_DC_GPIO, 0);
    gpio_set_level(CP_EXT_LCD_CS_GPIO, 0);
    esp_err_t err = transfer(&command, read_hz);
    if (err == ESP_OK && size) {
        gpio_set_level(CP_EXT_LCD_DC_GPIO, 1);
        spi_transaction_t payload = {.length = size * 8, .tx_buffer = data};
        if (rx) {
            // Clock four bytes in full duplex, as on the working kobako reader.
            payload.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        }
        payload.override_freq_hz = hz;
        err = cmd == LCD_WRITE ? spi_device_transmit(io, &payload)
                               : spi_device_polling_transmit(io, &payload);
        if (err == ESP_OK && rx) {
            memcpy(rx, payload.rx_data, size);
        }
    }
    gpio_set_level(CP_EXT_LCD_CS_GPIO, 1);
    return err;
}

static esp_err_t set_address(int cmd, int first, int last) {
    const uint8_t data[] = {(uint8_t)(first >> 8), (uint8_t)first, (uint8_t)(last >> 8),
                            (uint8_t)last};
    return panel_command(cmd, data, sizeof(data), NULL, read_hz);
}

static void send_band(int x, int y, int width, int height, const uint16_t *pixels, void *user) {
    (void)user;
    if (transfer_failed) {
        return;
    }
    const int64_t started = esp_timer_get_time();
    esp_err_t err = spi_device_acquire_bus(io, portMAX_DELAY);
    if (err == ESP_OK) {
        err = set_address(LCD_COLUMNS, x, x + width - 1);
        if (err == ESP_OK) {
            err = set_address(LCD_ROWS, y, y + height - 1);
        }
        if (err == ESP_OK) {
            err =
                panel_command(LCD_WRITE, pixels, width * height * sizeof(*pixels), NULL, write_hz);
        }
        spi_device_release_bus(io);
    }
    if (err == ESP_OK) {
        if (stats.bands == 0) {
            int actual_khz;
            if (spi_device_get_actual_freq(io, &actual_khz) == ESP_OK) {
                stats.write_hz = (unsigned)actual_khz * 1000u;
            }
        }
        stats.bands++;
        stats.spi_us += esp_timer_get_time() - started;
        if (y + height == CP_UI_EXT_HEIGHT) {
            stats.frames++;
            if (!backlight_on) {
                err = gpio_set_level(CP_EXT_LCD_BL_GPIO, 1);
                backlight_on = err == ESP_OK;
            }
        }
    }
    transfer_failed = err != ESP_OK;
}

cp_ui_msp2807_stats_t cp_ui_msp2807_stats(void) { return stats; }

static esp_err_t read_panel_status(bool report) {
    uint8_t mode[4] __attribute__((aligned(4))) = {0};
    uint8_t format[4] __attribute__((aligned(4))) = {0};
    esp_err_t err = spi_device_acquire_bus(io, portMAX_DELAY);
    if (err != ESP_OK) {
        return err;
    }
    err = panel_command(LCD_READ_POWER_MODE, NULL, sizeof(mode), mode, read_hz);
    if (err == ESP_OK) {
        err = panel_command(LCD_READ_PIXEL_FORMAT, NULL, sizeof(format), format, read_hz);
    }
    if (report) {
        uint8_t id[4] = {0};
        esp_err_t id_err = panel_command(LCD_READ_ID4, NULL, sizeof(id), id, read_hz);
        ESP_LOGI(TAG, "Panel status 0A=%02x 0C=%02x (%s), D3=%02x %02x %02x %02x (%s)", mode[0],
                 format[0], esp_err_to_name(err), id[0], id[1], id[2], id[3],
                 esp_err_to_name(id_err));
    }
    spi_device_release_bus(io);
    if (err != ESP_OK) {
        return err;
    }
    // Normal display on, out of sleep, with DBI set to 16-bit RGB565.
    return (mode[0] & 0x9c) == 0x9c && (format[0] & 0x07) == 0x05 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

bool cp_ui_msp2807_detected(void) {
    return io && !transfer_failed && read_panel_status(false) == ESP_OK;
}

bool cp_ui_msp2807_claimed(void) { return claimed; }

static esp_err_t hold_cs_high(void) {
    const gpio_config_t config = {
        .pin_bit_mask = UINT64_C(1) << CP_EXT_LCD_CS_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    reset_gpio(CP_EXT_LCD_CS_GPIO);
    ESP_RETURN_ON_ERROR(gpio_set_level(CP_EXT_LCD_CS_GPIO, 1), TAG, "CS level");
    return gpio_config(&config);
}

void cp_ui_msp2807_close(void) {
    if (backlight_configured) {
        gpio_set_level(CP_EXT_LCD_BL_GPIO, 0);
    }
    if (io) {
        if (claimed && !transfer_failed && spi_device_acquire_bus(io, portMAX_DELAY) == ESP_OK) {
            panel_command(LCD_DISPLAY_OFF, NULL, 0, NULL, read_hz);
            spi_device_release_bus(io);
        }
        spi_bus_remove_device(io);
        io = NULL;
    }
    cp_ui_ext_attach(NULL, NULL, false);
    if (claimed) {
        // A logically disabled panel is still wired to the SD bus.
        hold_cs_high();
    } else {
        reset_gpio(CP_EXT_LCD_CS_GPIO);
        reset_gpio(CP_EXT_LCD_DC_GPIO);
        reset_gpio(CP_EXT_LCD_RESET_GPIO);
        if (backlight_configured) {
            reset_gpio(CP_EXT_LCD_BL_GPIO);
            backlight_configured = false;
        }
    }
    if (owns_spi) {
        cp_storage_release_lcd_spi();
        owns_spi = false;
    }
    transfer_failed = false;
    backlight_on = false;
}

static esp_err_t init_panel(void) {
    // Use the MSP2807 power, VCOM and gamma sequence verified on kobako.
    static const struct {
        uint8_t cmd, length, delay_ms, data[15];
    } init[] = {
        {LCD_SOFTWARE_RESET, 0, 150, {0}},
        {0xcf, 3, 0, {0x00, 0xc1, 0x30}},
        {0xed, 4, 0, {0x64, 0x03, 0x12, 0x81}},
        {0xe8, 3, 0, {0x85, 0x00, 0x78}},
        {0xcb, 5, 0, {0x39, 0x2c, 0x00, 0x34, 0x02}},
        {0xf7, 1, 0, {0x20}},
        {0xea, 2, 0, {0x00, 0x00}},
        {0xc0, 1, 0, {0x23}},
        {0xc1, 1, 0, {0x10}},
        {0xc5, 2, 0, {0x3e, 0x28}},
        {0xc7, 1, 0, {0x86}},
        {LCD_MADCTL, 1, 0, {0xe8}},       // landscape, BGR, kobako orientation
        {LCD_PIXEL_FORMAT, 1, 0, {0x55}}, // RGB565
        {0xb1, 2, 0, {0x00, 0x18}},
        {0xb6, 3, 0, {0x08, 0x82, 0x27}},
        {0xf2, 1, 0, {0x00}},
        {0x26, 1, 0, {0x01}},
        {0xe0,
         15,
         0,
         {0x0f, 0x31, 0x2b, 0x0c, 0x0e, 0x08, 0x4e, 0xf1, 0x37, 0x07, 0x10, 0x03, 0x0e, 0x09,
          0x00}},
        {0xe1,
         15,
         0,
         {0x00, 0x0e, 0x14, 0x03, 0x11, 0x07, 0x31, 0xc1, 0x48, 0x08, 0x0f, 0x0c, 0x31, 0x36,
          0x0f}},
        {LCD_SLEEP_OUT, 0, 150, {0}},
        {LCD_DISPLAY_ON, 0, 30, {0}},
    };
    for (size_t i = 0; i < sizeof(init) / sizeof(init[0]); i++) {
        const void *data = init[i].length ? init[i].data : NULL;
        esp_err_t err = spi_device_acquire_bus(io, portMAX_DELAY);
        if (err != ESP_OK) {
            return err;
        }
        err = panel_command(init[i].cmd, data, init[i].length, NULL, read_hz);
        spi_device_release_bus(io);
        if (err != ESP_OK) {
            return err;
        }
        if (init[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(init[i].delay_ms));
        }
    }
    return ESP_OK;
}

esp_err_t cp_ui_msp2807_open(void) {
    if (io) {
        return ESP_OK;
    }
    const spi_device_interface_config_t config = {
        .spics_io_num = -1,
        .mode = 0,
        .clock_speed_hz = LCD_READ_HZ,
        .flags = SPI_DEVICE_NO_DUMMY,
        .queue_size = 1,
    };
    const gpio_config_t reset = {
        .pin_bit_mask = UINT64_C(1) << CP_EXT_LCD_RESET_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    const gpio_config_t backlight = {
        .pin_bit_mask = UINT64_C(1) << CP_EXT_LCD_BL_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t ret;
    reset_gpio(CP_EXT_LCD_BL_GPIO);
    ESP_GOTO_ON_ERROR(gpio_set_level(CP_EXT_LCD_BL_GPIO, 0), fail, TAG, "hold backlight off");
    ESP_GOTO_ON_ERROR(gpio_config(&backlight), fail, TAG, "backlight GPIO");
    backlight_configured = true;
    ESP_GOTO_ON_ERROR(hold_cs_high(), fail, TAG, "deselect LCD");
    ESP_GOTO_ON_ERROR(cp_storage_acquire_lcd_spi(), fail, TAG, "prepare shared SPI2");
    owns_spi = true;
    reset_gpio(CP_EXT_LCD_RESET_GPIO);
    reset_gpio(CP_EXT_LCD_DC_GPIO);
    ESP_GOTO_ON_ERROR(gpio_set_direction(CP_EXT_LCD_DC_GPIO, GPIO_MODE_OUTPUT), fail, TAG,
                      "D/C GPIO");
    ESP_GOTO_ON_ERROR(gpio_set_level(CP_EXT_LCD_RESET_GPIO, 0), fail, TAG, "reset LCD");
    ESP_GOTO_ON_ERROR(gpio_config(&reset), fail, TAG, "reset GPIO");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(CP_EXT_LCD_RESET_GPIO, 1), fail, TAG, "release LCD reset");
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP_GOTO_ON_ERROR(spi_bus_add_device(SPI2_HOST, &config, &io), fail, TAG, "attach LCD");
    read_hz = LCD_READ_HZ;
    write_hz = LCD_WRITE_HZ;
    ESP_GOTO_ON_ERROR(init_panel(), fail, TAG, "initialize panel");
    ret = read_panel_status(true);
    if (ret == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "Panel status unrecognized at 5 MHz; checking at 500 kHz");
        read_hz = LCD_SLOW_READ_HZ;
        write_hz = LCD_READ_HZ;
        ret = read_panel_status(true);
    }
    ESP_GOTO_ON_ERROR(ret, fail, TAG, "read LCD status");
    claimed = true;
    stats = (cp_ui_msp2807_stats_t){.write_hz = write_hz};
    cp_ui_ext_attach(send_band, NULL, true);
    ESP_LOGI(TAG, "MSP2807 ready on SPI2, register clock %u Hz, pixel clock %u Hz", read_hz,
             write_hz);
    return ESP_OK;

fail:
    cp_ui_msp2807_close();
    return ret;
}
