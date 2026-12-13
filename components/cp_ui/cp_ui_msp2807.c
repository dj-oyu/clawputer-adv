#include "cp_ui.h"

#include "cp_storage.h"
#include "driver/gpio.h"
#include "driver/spi_common.h"
#include "esp_check.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_rom_gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_sig_map.h"

static const char *const TAG = "msp2807";
enum {
    LCD_READ_POWER_MODE = 0x0a,
    LCD_SLEEP_OUT = 0x11,
    LCD_DISPLAY_OFF = 0x28,
    LCD_DISPLAY_ON = 0x29,
    LCD_COLUMNS = 0x2a,
    LCD_ROWS = 0x2b,
    LCD_WRITE = 0x2c,
    LCD_MADCTL = 0x36,
    LCD_PIXEL_FORMAT = 0x3a,
    LCD_READ_ID4 = 0xd3,
};

static esp_lcd_panel_io_handle_t io;
static bool owns_spi;
static bool claimed;
static bool transfer_failed;
static bool display_on;

static void reset_gpio(gpio_num_t pin) {
    gpio_reset_pin(pin);
    esp_rom_gpio_connect_out_signal(pin, SIG_GPIO_OUT_IDX, false, false);
}

static esp_err_t set_address(int cmd, int first, int last) {
    const uint8_t data[] = {(uint8_t)(first >> 8), (uint8_t)first, (uint8_t)(last >> 8),
                            (uint8_t)last};
    return esp_lcd_panel_io_tx_param(io, cmd, data, sizeof(data));
}

static void send_band(int x, int y, int width, int height, const uint16_t *pixels, void *user) {
    (void)user;
    if (transfer_failed) {
        return;
    }
    esp_err_t err = set_address(LCD_COLUMNS, x, x + width - 1);
    if (err == ESP_OK) {
        err = set_address(LCD_ROWS, y, y + height - 1);
    }
    if (err == ESP_OK) {
        err = esp_lcd_panel_io_tx_color(io, LCD_WRITE, pixels, width * height * sizeof(*pixels));
    }
    if (err == ESP_OK) {
        // Drain the SPI transaction before the renderer reuses the single DMA band.
        err = esp_lcd_panel_io_tx_param(io, -1, NULL, 0);
    }
    if (err == ESP_OK && !display_on && y + height == CP_UI_EXT_HEIGHT) {
        err = esp_lcd_panel_io_tx_param(io, LCD_DISPLAY_ON, NULL, 0);
        display_on = err == ESP_OK;
    }
    transfer_failed = err != ESP_OK;
}

static esp_err_t probe_panel_id(bool report) {
    uint8_t id[4] __attribute__((aligned(4))) = {0};
    esp_err_t err = esp_lcd_panel_io_rx_param(io, LCD_READ_ID4, id, sizeof(id));
    if (err == ESP_OK && (id[2] != 0x93 || id[3] != 0x41)) {
        if (report) {
            ESP_LOGW(TAG, "Unexpected ILI9341 ID response: %02x %02x %02x %02x", id[0], id[1],
                     id[2], id[3]);
        }
        return ESP_ERR_NOT_FOUND;
    }
    return err;
}

static void diagnose_panel_input(void) {
    gpio_io_config_t saved;
    if (gpio_get_io_config(GPIO_NUM_39, &saved) != ESP_OK) {
        ESP_LOGW(TAG, "Cannot inspect SPI2 MISO pull configuration");
        return;
    }
    const gpio_pull_mode_t pulls[] = {GPIO_PULLUP_ONLY, GPIO_PULLDOWN_ONLY};
    const char *const labels[] = {"up", "down"};
    for (size_t i = 0; i < sizeof(pulls) / sizeof(pulls[0]); i++) {
        esp_err_t err = gpio_set_pull_mode(GPIO_NUM_39, pulls[i]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "MISO pull-%s setup: %s", labels[i], esp_err_to_name(err));
            break;
        }
        esp_rom_delay_us(20);
        int idle = gpio_get_level(GPIO_NUM_39);
        uint8_t id[4] __attribute__((aligned(4))) = {0};
        err = esp_lcd_panel_io_rx_param(io, LCD_READ_ID4, id, sizeof(id));
        ESP_LOGW(TAG, "500 kHz MISO pull-%s: idle=%d D3=%02x %02x %02x %02x (%s)", labels[i], idle,
                 id[0], id[1], id[2], id[3], esp_err_to_name(err));
    }
    esp_err_t up = saved.pu ? gpio_pullup_en(GPIO_NUM_39) : gpio_pullup_dis(GPIO_NUM_39);
    esp_err_t down = saved.pd ? gpio_pulldown_en(GPIO_NUM_39) : gpio_pulldown_dis(GPIO_NUM_39);
    if (up != ESP_OK || down != ESP_OK) {
        ESP_LOGW(TAG, "Could not restore MISO pulls: %s / %s", esp_err_to_name(up),
                 esp_err_to_name(down));
    }
}

bool cp_ui_msp2807_detected(void) {
    return io && !transfer_failed && probe_panel_id(false) == ESP_OK;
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
    if (io) {
        if (display_on && !transfer_failed) {
            esp_lcd_panel_io_tx_param(io, LCD_DISPLAY_OFF, NULL, 0);
        }
        esp_lcd_panel_io_del(io);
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
    }
    if (owns_spi) {
        cp_storage_release_lcd_spi();
        owns_spi = false;
    }
    transfer_failed = false;
    display_on = false;
}

esp_err_t cp_ui_msp2807_open(void) {
    if (io) {
        return ESP_OK;
    }
    esp_lcd_panel_io_spi_config_t config = {
        .cs_gpio_num = CP_EXT_LCD_CS_GPIO,
        .dc_gpio_num = CP_EXT_LCD_DC_GPIO,
        .spi_mode = 0,
        .pclk_hz = 5000000,
        .trans_queue_depth = 1,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    const gpio_config_t reset = {
        .pin_bit_mask = UINT64_C(1) << CP_EXT_LCD_RESET_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t ret;
    ESP_GOTO_ON_ERROR(hold_cs_high(), fail, TAG, "deselect LCD");
    ESP_GOTO_ON_ERROR(cp_storage_acquire_lcd_spi(), fail, TAG, "prepare shared SPI2");
    owns_spi = true;
    reset_gpio(CP_EXT_LCD_RESET_GPIO);
    reset_gpio(CP_EXT_LCD_DC_GPIO);
    ESP_GOTO_ON_ERROR(gpio_set_level(CP_EXT_LCD_RESET_GPIO, 0), fail, TAG, "reset LCD");
    ESP_GOTO_ON_ERROR(gpio_config(&reset), fail, TAG, "reset GPIO");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(CP_EXT_LCD_RESET_GPIO, 1), fail, TAG, "release LCD reset");
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &config, &io), fail, TAG, "attach LCD");
    ret = probe_panel_id(true);
    if (ret == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "ID unrecognized at 5 MHz; checking at 500 kHz");
        ESP_GOTO_ON_ERROR(esp_lcd_panel_io_del(io), fail, TAG, "detach 5 MHz LCD I/O");
        io = NULL;
        config.pclk_hz = 500000;
        ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &config, &io), fail, TAG,
                          "attach 500 kHz LCD I/O");
        ret = probe_panel_id(true);
        if (ret == ESP_ERR_NOT_FOUND) {
            uint8_t power_mode[4] __attribute__((aligned(4))) = {0};
            esp_err_t power_err = esp_lcd_panel_io_rx_param(io, LCD_READ_POWER_MODE, power_mode, 1);
            ESP_LOGW(TAG, "500 kHz ILI9341 power mode: %02x (%s)", power_mode[0],
                     esp_err_to_name(power_err));
            diagnose_panel_input();
        }
    }
    ESP_GOTO_ON_ERROR(ret, fail, TAG, "read ILI9341 ID");
    claimed = true;
    const uint8_t format = 0x55;      // RGB565 on the MCU and RGB interfaces.
    const uint8_t orientation = 0x68; // Exchange axes, mirror X, BGR panel.
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_PIXEL_FORMAT, &format, 1), fail, TAG,
                      "RGB565 mode");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_MADCTL, &orientation, 1), fail, TAG,
                      "landscape orientation");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_SLEEP_OUT, NULL, 0), fail, TAG,
                      "leave sleep");
    vTaskDelay(pdMS_TO_TICKS(120));
    cp_ui_ext_attach(send_band, NULL, true);
    ESP_LOGI(TAG, "ILI9341 detected on SPI2 at %d Hz", config.pclk_hz);
    return ESP_OK;

fail:
    cp_ui_msp2807_close();
    return ret;
}
