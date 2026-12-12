#include "cp_ui.h"

#include "driver/gpio.h"
#include "driver/mcpwm_prelude.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_st7789.h"

static const char *const TAG = "cardputer_lcd";
static const gpio_num_t backlight = GPIO_NUM_38;
enum { BACKLIGHT_PERIOD = 200 };
static mcpwm_cmpr_handle_t backlight_compare;
static mcpwm_gen_handle_t backlight_output;

static esp_err_t init_backlight_pwm(unsigned brightness) {
    // Use MCPWM so QuickJS LEDC timers keep their own clock and channels.
    const mcpwm_timer_config_t timer_config = {
        .group_id = 0,
        .clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT,
        .resolution_hz = 1000000,
        .period_ticks = BACKLIGHT_PERIOD,
        .count_mode = MCPWM_TIMER_COUNT_MODE_UP,
    };
    const mcpwm_operator_config_t op_config = {.group_id = 0};
    const mcpwm_comparator_config_t compare_config = {.flags.update_cmp_on_tez = true};
    const mcpwm_generator_config_t gen_config = {.gen_gpio_num = backlight};
    mcpwm_timer_handle_t timer = NULL;
    mcpwm_oper_handle_t op = NULL;
    mcpwm_cmpr_handle_t compare = NULL;
    mcpwm_gen_handle_t output = NULL;
    esp_err_t ret;

    ESP_GOTO_ON_ERROR(mcpwm_new_timer(&timer_config, &timer), fail, TAG, "backlight timer");
    ESP_GOTO_ON_ERROR(mcpwm_new_operator(&op_config, &op), fail, TAG, "backlight operator");
    ESP_GOTO_ON_ERROR(mcpwm_operator_connect_timer(op, timer), fail, TAG,
                      "connect backlight timer");
    ESP_GOTO_ON_ERROR(mcpwm_new_comparator(op, &compare_config, &compare), fail, TAG,
                      "backlight comparator");
    ESP_GOTO_ON_ERROR(mcpwm_new_generator(op, &gen_config, &output), fail, TAG, "backlight output");
    ESP_GOTO_ON_ERROR(
        mcpwm_generator_set_action_on_timer_event(
            output, MCPWM_GEN_TIMER_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, MCPWM_TIMER_EVENT_EMPTY,
                                                 MCPWM_GEN_ACTION_HIGH)),
        fail, TAG, "backlight rising edge");
    ESP_GOTO_ON_ERROR(mcpwm_generator_set_action_on_compare_event(
                          output, MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, compare,
                                                                 MCPWM_GEN_ACTION_LOW)),
                      fail, TAG, "backlight falling edge");
    ESP_GOTO_ON_ERROR(
        mcpwm_comparator_set_compare_value(compare, brightness * BACKLIGHT_PERIOD / 100u), fail,
        TAG, "initial backlight duty");
    int force = brightness == 100 ? 1 : -1;
    ESP_GOTO_ON_ERROR(mcpwm_generator_set_force_level(output, force, true), fail, TAG,
                      "backlight initial level");
    ESP_GOTO_ON_ERROR(mcpwm_timer_enable(timer), fail, TAG, "enable backlight timer");
    ret = mcpwm_timer_start_stop(timer, MCPWM_TIMER_START_NO_STOP);
    if (ret != ESP_OK) {
        mcpwm_timer_disable(timer);
        goto fail;
    }
    backlight_compare = compare;
    backlight_output = output;
    return ESP_OK;

fail:
    if (output) {
        mcpwm_del_generator(output);
    }
    if (compare) {
        mcpwm_del_comparator(compare);
    }
    if (op) {
        mcpwm_del_operator(op);
    }
    if (timer) {
        mcpwm_del_timer(timer);
    }
    return ret;
}

esp_err_t cp_ui_set_backlight(unsigned percent) {
    if (percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!backlight_output) {
        return percent == 100 ? gpio_set_level(backlight, 1) : ESP_ERR_INVALID_STATE;
    }
    if (percent == 0 || percent == 100) {
        return mcpwm_generator_set_force_level(backlight_output, percent == 100, true);
    }
    ESP_RETURN_ON_ERROR(
        mcpwm_comparator_set_compare_value(backlight_compare, percent * BACKLIGHT_PERIOD / 100u),
        TAG, "backlight duty");
    return mcpwm_generator_set_force_level(backlight_output, -1, true);
}

esp_err_t cp_ui_start_cardputer(const cp_world_t *initial_world, const cp_note_t *initial_note,
                                unsigned brightness) {
    const spi_host_device_t host = SPI3_HOST;
    const gpio_config_t bl = {
        .pin_bit_mask = UINT64_C(1) << backlight,
        .mode = GPIO_MODE_OUTPUT,
    };
    const spi_bus_config_t bus = {
        .mosi_io_num = GPIO_NUM_35,
        .miso_io_num = -1,
        .sclk_io_num = GPIO_NUM_36,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = CP_UI_WIDTH * CP_UI_LCD_STRIP_ROWS * sizeof(uint16_t),
    };
    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = GPIO_NUM_37,
        .dc_gpio_num = GPIO_NUM_34,
        .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 2,
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = GPIO_NUM_33,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
        .bits_per_pixel = 16,
    };
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    esp_err_t ret;

    ESP_RETURN_ON_ERROR(gpio_set_level(backlight, 0), TAG, "backlight level");
    ESP_RETURN_ON_ERROR(gpio_config(&bl), TAG, "backlight GPIO");
    ESP_RETURN_ON_ERROR(spi_bus_initialize(host, &bus, SPI_DMA_CH_AUTO), TAG, "LCD SPI bus");
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_spi(host, &io_config, &io), fail, TAG, "LCD SPI IO");
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_st7789(io, &panel_config, &panel), fail, TAG, "new ST7789");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(panel), fail, TAG, "panel reset");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail, TAG, "panel init");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_invert_color(panel, true), fail, TAG, "IPS inversion");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_swap_xy(panel, true), fail, TAG, "panel axis swap");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_mirror(panel, true, false), fail, TAG, "panel orientation");
    // Landscape rotation 1 maps the 135 x 240 window to column 40, row 53.
    ESP_GOTO_ON_ERROR(esp_lcd_panel_set_gap(panel, 40, 53), fail, TAG, "panel window offset");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), fail, TAG, "panel on");
    ESP_GOTO_ON_ERROR(cp_ui_init(panel, io, true, initial_world, initial_note), fail, TAG,
                      "UI task");
    if (init_backlight_pwm(brightness) != ESP_OK) {
        ESP_LOGW(TAG, "Backlight PWM unavailable, using fixed brightness");
        gpio_reset_pin(backlight);
        ESP_RETURN_ON_ERROR(gpio_config(&bl), TAG, "fallback backlight GPIO");
        ESP_RETURN_ON_ERROR(cp_ui_set_backlight(100), TAG, "backlight on");
    }
    ESP_LOGI(TAG, "ST7789 ready: %dx%d, backlight on", CP_UI_WIDTH, CP_UI_HEIGHT);
    return ESP_OK;

fail:
    if (panel) {
        esp_lcd_panel_del(panel);
    }
    if (io) {
        esp_lcd_panel_io_del(io);
    }
    spi_bus_free(host);
    return ret;
}
