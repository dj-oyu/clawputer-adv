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
};

static esp_lcd_panel_io_handle_t io;
static bool owns_spi;
static bool claimed;
static bool transfer_failed;
static bool backlight_on;
static bool backlight_configured;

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
    if (err == ESP_OK && !backlight_on && y + height == CP_UI_EXT_HEIGHT) {
        err = gpio_set_level(CP_EXT_LCD_BL_GPIO, 1);
        backlight_on = err == ESP_OK;
    }
    transfer_failed = err != ESP_OK;
}

static esp_err_t read_panel_status(bool report) {
    uint8_t mode[4] __attribute__((aligned(4))) = {0};
    uint8_t format[4] __attribute__((aligned(4))) = {0};
    esp_err_t err = esp_lcd_panel_io_rx_param(io, LCD_READ_POWER_MODE, mode, sizeof(mode));
    if (err == ESP_OK) {
        err = esp_lcd_panel_io_rx_param(io, LCD_READ_PIXEL_FORMAT, format, sizeof(format));
    }
    if (report) {
        uint8_t id[4] __attribute__((aligned(4))) = {0};
        esp_err_t id_err = esp_lcd_panel_io_rx_param(io, LCD_READ_ID4, id, sizeof(id));
        ESP_LOGI(TAG, "Panel status 0A=%02x 0C=%02x (%s), D3=%02x %02x %02x %02x (%s)", mode[0],
                 format[0], esp_err_to_name(err), id[0], id[1], id[2], id[3],
                 esp_err_to_name(id_err));
    }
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
        if (claimed && !transfer_failed) {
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
        esp_err_t err = esp_lcd_panel_io_tx_param(io, init[i].cmd, data, init[i].length);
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
    ESP_GOTO_ON_ERROR(gpio_set_level(CP_EXT_LCD_RESET_GPIO, 0), fail, TAG, "reset LCD");
    ESP_GOTO_ON_ERROR(gpio_config(&reset), fail, TAG, "reset GPIO");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_GOTO_ON_ERROR(gpio_set_level(CP_EXT_LCD_RESET_GPIO, 1), fail, TAG, "release LCD reset");
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &config, &io), fail, TAG, "attach LCD");
    ESP_GOTO_ON_ERROR(init_panel(), fail, TAG, "initialize panel");
    ret = read_panel_status(true);
    if (ret == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "Panel status unrecognized at 5 MHz; checking at 500 kHz");
        ESP_GOTO_ON_ERROR(esp_lcd_panel_io_del(io), fail, TAG, "detach 5 MHz LCD I/O");
        io = NULL;
        config.pclk_hz = 500000;
        ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &config, &io), fail, TAG,
                          "attach 500 kHz LCD I/O");
        ret = read_panel_status(true);
    }
    ESP_GOTO_ON_ERROR(ret, fail, TAG, "read LCD status");
    claimed = true;
    cp_ui_ext_attach(send_band, NULL, true);
    ESP_LOGI(TAG, "MSP2807 ready on SPI2 at %d Hz", config.pclk_hz);
    return ESP_OK;

fail:
    cp_ui_msp2807_close();
    return ret;
}
