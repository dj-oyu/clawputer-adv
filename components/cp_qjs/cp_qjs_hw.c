#include "cp_qjs.h"

#include <string.h>

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#endif

/* Stateful virtual register bank for host tests & QEMU (and I2C/ADC fallback). */
static uint8_t s_sim_gpio[49];
static uint32_t s_sim_ledc_duty[CP_QJS_LEDC_MAX_CHANNELS];
static uint8_t s_sim_i2c_regs[256];
static uint8_t s_sim_i2c_last_reg = 0u;
static bool s_sim_inited = false;

static void ensure_sim_init(void) {
    if (s_sim_inited) {
        return;
    }
    memset(s_sim_gpio, 0, sizeof(s_sim_gpio));
    memset(s_sim_ledc_duty, 0, sizeof(s_sim_ledc_duty));
    memset(s_sim_i2c_regs, 0, sizeof(s_sim_i2c_regs));
    /* BME280 chip ID register 0xD0 -> 0x60 */
    s_sim_i2c_regs[0xD0] = 0x60u;
    s_sim_inited = true;
}

static bool hw_gpio_config(const cp_gpio_cfg_t *cfg, void *user) {
    (void)user;
    if (!cfg || cfg->pin < 0 || cfg->pin > 48) {
        return false;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    gpio_config_t ic = {0};
    ic.pin_bit_mask = (1ULL << cfg->pin);
    ic.intr_type = GPIO_INTR_DISABLE;
    switch (cfg->mode) {
    case CP_GPIO_MODE_DISABLE:
        ic.mode = GPIO_MODE_DISABLE;
        break;
    case CP_GPIO_MODE_IN:
        ic.mode = GPIO_MODE_INPUT;
        break;
    case CP_GPIO_MODE_OUT:
        ic.mode = GPIO_MODE_OUTPUT;
        break;
    case CP_GPIO_MODE_IN_OUT:
        ic.mode = GPIO_MODE_INPUT_OUTPUT;
        break;
    }
    ic.pull_up_en = cfg->pull_up ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    ic.pull_down_en = cfg->pull_down ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE;
    return gpio_config(&ic) == ESP_OK;
#else
    ensure_sim_init();
    if (cfg->pull_up && cfg->mode == CP_GPIO_MODE_IN) {
        s_sim_gpio[cfg->pin] = 1u;
    } else if (cfg->pull_down && cfg->mode == CP_GPIO_MODE_IN) {
        s_sim_gpio[cfg->pin] = 0u;
    }
    return true;
#endif
}

static int hw_gpio_get(int pin, void *user) {
    (void)user;
    if (pin < 0 || pin > 48) {
        return 0;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    return gpio_get_level((gpio_num_t)pin) ? 1 : 0;
#else
    ensure_sim_init();
    return s_sim_gpio[pin] ? 1 : 0;
#endif
}

static void hw_gpio_set(int pin, int level, void *user) {
    (void)user;
    if (pin < 0 || pin > 48) {
        return;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    gpio_set_level((gpio_num_t)pin, level ? 1 : 0);
#else
    ensure_sim_init();
    s_sim_gpio[pin] = level ? 1u : 0u;
#endif
}

static bool hw_ledc_timer(const cp_ledc_timer_cfg_t *cfg, void *user) {
    (void)user;
    if (!cfg || cfg->id < 0 || cfg->id >= (int)CP_QJS_LEDC_MAX_TIMERS || cfg->freq_hz == 0u ||
        cfg->freq_hz > 40000u || cfg->duty_bits < 1u || cfg->duty_bits > 14u) {
        return false;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    ledc_timer_config_t tc = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = (ledc_timer_bit_t)cfg->duty_bits,
        .timer_num = (ledc_timer_t)cfg->id,
        .freq_hz = cfg->freq_hz,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    return ledc_timer_config(&tc) == ESP_OK;
#else
    ensure_sim_init();
    return true;
#endif
}

static bool hw_ledc_channel(const cp_ledc_ch_cfg_t *cfg, void *user) {
    (void)user;
    if (!cfg || cfg->id < 0 || cfg->id >= (int)CP_QJS_LEDC_MAX_CHANNELS || cfg->timer < 0 ||
        cfg->timer >= (int)CP_QJS_LEDC_MAX_TIMERS || cfg->pin < 0 || cfg->pin > 48) {
        return false;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    ledc_channel_config_t cc = {
        .gpio_num = cfg->pin,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = (ledc_channel_t)cfg->id,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = (ledc_timer_t)cfg->timer,
        .duty = cfg->duty,
        .hpoint = 0,
    };
    return ledc_channel_config(&cc) == ESP_OK;
#else
    ensure_sim_init();
    s_sim_ledc_duty[cfg->id] = cfg->duty;
    s_sim_gpio[cfg->pin] = (cfg->duty > 0u) ? 1u : 0u;
    return true;
#endif
}

static bool hw_ledc_set_duty(int ch_id, uint32_t duty, void *user) {
    (void)user;
    if (ch_id < 0 || ch_id >= (int)CP_QJS_LEDC_MAX_CHANNELS) {
        return false;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    if (ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)ch_id, duty) != ESP_OK) {
        return false;
    }
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)ch_id) == ESP_OK;
#else
    ensure_sim_init();
    s_sim_ledc_duty[ch_id] = duty;
    return true;
#endif
}

static uint32_t hw_ledc_get_duty(int ch_id, void *user) {
    (void)user;
    if (ch_id < 0 || ch_id >= (int)CP_QJS_LEDC_MAX_CHANNELS) {
        return 0u;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    return ledc_get_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)ch_id);
#else
    ensure_sim_init();
    return s_sim_ledc_duty[ch_id];
#endif
}

static bool hw_ledc_stop(int ch_id, int idle_level, void *user) {
    (void)user;
    if (ch_id < 0 || ch_id >= (int)CP_QJS_LEDC_MAX_CHANNELS) {
        return false;
    }
#if defined(ESP_PLATFORM) && !defined(CONFIG_CLAWPUTER_QEMU)
    return ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)ch_id, idle_level ? 1u : 0u) == ESP_OK;
#else
    (void)idle_level;
    ensure_sim_init();
    s_sim_ledc_duty[ch_id] = 0u;
    return true;
#endif
}

static bool hw_i2c_bus_init(const cp_i2c_bus_cfg_t *cfg, void *user) {
    (void)user;
    if (!cfg || cfg->port < 0 || cfg->port > 1 || cfg->sda_pin < 0 || cfg->sda_pin > 48 ||
        cfg->scl_pin < 0 || cfg->scl_pin > 48) {
        return false;
    }
    ensure_sim_init();
    return true;
}

static bool hw_i2c_probe(int port, uint8_t addr, void *user) {
    (void)port;
    (void)user;
    ensure_sim_init();
    return (addr == 0x3Cu || addr == 0x76u);
}

static bool hw_i2c_tx(int port, uint8_t addr, const uint8_t *tx, size_t tx_len, void *user) {
    (void)port;
    (void)addr;
    (void)user;
    ensure_sim_init();
    if (!tx || tx_len == 0u) {
        return false;
    }
    s_sim_i2c_last_reg = tx[0];
    for (size_t i = 1u; i < tx_len; i++) {
        s_sim_i2c_regs[(uint8_t)(tx[0] + (uint8_t)(i - 1u))] = tx[i];
    }
    return true;
}

static int hw_i2c_rx(int port, uint8_t addr, uint8_t *rx, size_t rx_len, void *user) {
    (void)port;
    (void)addr;
    (void)user;
    ensure_sim_init();
    if (!rx || rx_len == 0u) {
        return 0;
    }
    for (size_t i = 0u; i < rx_len; i++) {
        rx[i] = s_sim_i2c_regs[(uint8_t)(s_sim_i2c_last_reg + (uint8_t)i)];
    }
    return (int)rx_len;
}

static int hw_i2c_txrx(int port, uint8_t addr, const uint8_t *tx, size_t tx_len, uint8_t *rx,
                       size_t rx_len, void *user) {
    if (tx_len > 0u && !hw_i2c_tx(port, addr, tx, tx_len, user)) {
        return -1;
    }
    return hw_i2c_rx(port, addr, rx, rx_len, user);
}

static int hw_adc_read_mv(int pin, int atten_db, void *user) {
    (void)atten_db;
    (void)user;
    if (pin < 0 || pin > 48) {
        return 0;
    }
    ensure_sim_init();
    return 1650 + (pin % 10) * 45;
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
    if (!opts->gpio_config) {
        opts->gpio_config = hw_gpio_config;
    }
    if (!opts->gpio_get) {
        opts->gpio_get = hw_gpio_get;
    }
    if (!opts->gpio_set) {
        opts->gpio_set = hw_gpio_set;
    }
    if (!opts->ledc_timer) {
        opts->ledc_timer = hw_ledc_timer;
    }
    if (!opts->ledc_channel) {
        opts->ledc_channel = hw_ledc_channel;
    }
    if (!opts->ledc_set_duty) {
        opts->ledc_set_duty = hw_ledc_set_duty;
    }
    if (!opts->ledc_get_duty) {
        opts->ledc_get_duty = hw_ledc_get_duty;
    }
    if (!opts->ledc_stop) {
        opts->ledc_stop = hw_ledc_stop;
    }
    if (!opts->i2c_bus_init) {
        opts->i2c_bus_init = hw_i2c_bus_init;
    }
    if (!opts->i2c_probe) {
        opts->i2c_probe = hw_i2c_probe;
    }
    if (!opts->i2c_tx) {
        opts->i2c_tx = hw_i2c_tx;
    }
    if (!opts->i2c_rx) {
        opts->i2c_rx = hw_i2c_rx;
    }
    if (!opts->i2c_txrx) {
        opts->i2c_txrx = hw_i2c_txrx;
    }
    if (!opts->adc_read_mv) {
        opts->adc_read_mv = hw_adc_read_mv;
    }
    if (!opts->battery) {
        opts->battery = hw_battery;
    }
    if (!opts->heap_info) {
        opts->heap_info = hw_heap_info;
    }
}
