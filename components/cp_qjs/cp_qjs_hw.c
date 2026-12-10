#include "cp_qjs.h"

#include <string.h>

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#endif

/* Stateful virtual register bank used on host tests and QEMU (and for I2C/ADC fallback). */
static uint8_t s_sim_level[49];
static uint8_t s_sim_i2c_regs[256];
static bool s_sim_inited = false;

static void ensure_sim_init(void) {
    if (s_sim_inited) {
        return;
    }
    memset(s_sim_level, 0, sizeof(s_sim_level));
    memset(s_sim_i2c_regs, 0, sizeof(s_sim_i2c_regs));
    /* BME280 chip ID register 0xD0 -> 0x60 */
    s_sim_i2c_regs[0xD0] = 0x60u;
    s_sim_inited = true;
}

static bool hw_gpio_mode(int pin, cp_gpio_mode_t mode, void *user) {
    (void)user;
    if (pin < 0 || pin > 48) {
        return false;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    gpio_config_t cfg = {0};
    cfg.pin_bit_mask = (1ULL << pin);
    cfg.intr_type = GPIO_INTR_DISABLE;
    if (mode == CP_GPIO_MODE_OUT) {
        cfg.mode = GPIO_MODE_INPUT_OUTPUT;
    } else {
        cfg.mode = GPIO_MODE_INPUT;
        cfg.pull_up_en =
            (mode == CP_GPIO_MODE_IN_PULLUP) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
        cfg.pull_down_en =
            (mode == CP_GPIO_MODE_IN_PULLDOWN) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE;
    }
    return gpio_config(&cfg) == ESP_OK;
#else
    (void)mode;
    ensure_sim_init();
    return true;
#endif
}

static int hw_gpio_read(int pin, void *user) {
    (void)user;
    if (pin < 0 || pin > 48) {
        return 0;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    return gpio_get_level((gpio_num_t)pin) ? 1 : 0;
#else
    ensure_sim_init();
    return s_sim_level[pin] ? 1 : 0;
#endif
}

static void hw_gpio_write(int pin, int value, void *user) {
    (void)user;
    if (pin < 0 || pin > 48) {
        return;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    gpio_set_level((gpio_num_t)pin, value ? 1 : 0);
#else
    ensure_sim_init();
    s_sim_level[pin] = value ? 1u : 0u;
#endif
}

static int hw_gpio_analog_read(int pin, void *user) {
    (void)user;
    if (pin < 0 || pin > 48) {
        return 0;
    }
    ensure_sim_init();
    /* Simulated millivolts (e.g. 1650mV base + pin offset) until ADC oneshot calibration is attached */
    return 1650 + (pin % 10) * 45;
}

static bool hw_gpio_pwm(int pin, uint32_t freq_hz, uint8_t duty_pct, void *user) {
    (void)user;
    if (pin < 0 || pin > 48 || freq_hz == 0u || freq_hz > 40000u || duty_pct > 100u) {
        return false;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    ledc_timer_config_t tcfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = freq_hz,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    if (ledc_timer_config(&tcfg) != ESP_OK) {
        return false;
    }
    uint32_t duty = ((uint32_t)duty_pct * 1023u) / 100u;
    ledc_channel_config_t ccfg = {
        .gpio_num = pin,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = duty,
        .hpoint = 0,
    };
    return ledc_channel_config(&ccfg) == ESP_OK;
#else
    ensure_sim_init();
    s_sim_level[pin] = (duty_pct > 0u) ? 1u : 0u;
    return true;
#endif
}

static size_t hw_i2c_scan(int bus, uint8_t *out_addrs, size_t max_addrs, void *user) {
    (void)bus;
    (void)user;
    ensure_sim_init();
    static const uint8_t SIM_DEVS[] = {0x3Cu, 0x76u};
    size_t n = sizeof(SIM_DEVS) / sizeof(SIM_DEVS[0]);
    if (n > max_addrs) {
        n = max_addrs;
    }
    memcpy(out_addrs, SIM_DEVS, n);
    return n;
}

static int hw_i2c_read(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len, void *user) {
    (void)addr;
    (void)user;
    ensure_sim_init();
    for (size_t i = 0; i < len; i++) {
        buf[i] = s_sim_i2c_regs[(uint8_t)(reg + (uint8_t)i)];
    }
    return (int)len;
}

static bool hw_i2c_write(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len, void *user) {
    (void)addr;
    (void)user;
    ensure_sim_init();
    for (size_t i = 0; i < len; i++) {
        s_sim_i2c_regs[(uint8_t)(reg + (uint8_t)i)] = buf[i];
    }
    return true;
}

static void hw_battery(cp_battery_info_t *out, void *user) {
    (void)user;
    out->mv = 4080;
    out->pct = 86;
    out->charging = false;
}

static void hw_heap_info(size_t *out_free, size_t *out_largest, void *user) {
    (void)user;
#ifdef ESP_PLATFORM
    *out_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    *out_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    *out_free = 280u * 1024u;
    *out_largest = 240u * 1024u;
#endif
}

void cp_qjs_default_hw_opts(cp_qjs_opts_t *opts) {
    if (!opts) {
        return;
    }
    if (!opts->gpio_mode) {
        opts->gpio_mode = hw_gpio_mode;
    }
    if (!opts->gpio_read) {
        opts->gpio_read = hw_gpio_read;
    }
    if (!opts->gpio_write) {
        opts->gpio_write = hw_gpio_write;
    }
    if (!opts->gpio_analog_read) {
        opts->gpio_analog_read = hw_gpio_analog_read;
    }
    if (!opts->gpio_pwm) {
        opts->gpio_pwm = hw_gpio_pwm;
    }
    if (!opts->i2c_scan) {
        opts->i2c_scan = hw_i2c_scan;
    }
    if (!opts->i2c_read) {
        opts->i2c_read = hw_i2c_read;
    }
    if (!opts->i2c_write) {
        opts->i2c_write = hw_i2c_write;
    }
    if (!opts->battery) {
        opts->battery = hw_battery;
    }
    if (!opts->heap_info) {
        opts->heap_info = hw_heap_info;
    }
}
