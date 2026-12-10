#pragma once

#include "cp_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if UINTPTR_MAX > 0xffffffffu
/* 64-bit host builds use 2x pointer/JSValue size vs 32-bit ESP32-S3 */
#define CP_QJS_DEFAULT_MEM_LIMIT_BYTES (256u * 1024u)
#else
#define CP_QJS_DEFAULT_MEM_LIMIT_BYTES (80u * 1024u)
#endif
#define CP_QJS_DEFAULT_STACK_LIMIT_BYTES (16u * 1024u)
#define CP_QJS_DEFAULT_TIMEOUT_MS 2000u
#define CP_QJS_MAX_VALUE_LEN 256u
#define CP_QJS_MAX_ERROR_LEN 256u
#define CP_QJS_MAX_STDOUT_LEN 512u
#define CP_QJS_I2C_MAX_XFER 64u
#define CP_QJS_LEDC_MAX_TIMERS 4u
#define CP_QJS_LEDC_MAX_CHANNELS 8u

typedef enum {
    CP_GPIO_MODE_DISABLE = 0,
    CP_GPIO_MODE_IN,
    CP_GPIO_MODE_OUT,
    CP_GPIO_MODE_IN_OUT,
} cp_gpio_mode_t;

typedef struct {
    int pin;
    cp_gpio_mode_t mode;
    bool pull_up;
    bool pull_down;
} cp_gpio_cfg_t;

typedef struct {
    int id; /* 0..3 */
    uint32_t freq_hz;
    uint8_t duty_bits; /* 1..14 */
} cp_ledc_timer_cfg_t;

typedef struct {
    int id;    /* 0..7 */
    int timer; /* 0..3 */
    int pin;
    uint32_t duty;
} cp_ledc_ch_cfg_t;

typedef struct {
    int port; /* 0..1 */
    int sda_pin;
    int scl_pin;
    uint32_t clk_hz;
} cp_i2c_bus_cfg_t;

typedef struct {
    int mv;
    int pct;
    bool charging;
} cp_battery_info_t;

typedef uint64_t (*cp_qjs_now_ms_fn)(void *user);
typedef void (*cp_qjs_sleep_ms_fn)(uint32_t ms, void *user);
typedef bool (*cp_qjs_cancel_fn)(void *user);

/* ESP-IDF aligned HAL hooks */
typedef bool (*cp_qjs_gpio_config_fn)(const cp_gpio_cfg_t *cfg, void *user);
typedef int (*cp_qjs_gpio_get_fn)(int pin, void *user);
typedef void (*cp_qjs_gpio_set_fn)(int pin, int level, void *user);

typedef bool (*cp_qjs_ledc_timer_fn)(const cp_ledc_timer_cfg_t *cfg, void *user);
typedef bool (*cp_qjs_ledc_channel_fn)(const cp_ledc_ch_cfg_t *cfg, void *user);
typedef bool (*cp_qjs_ledc_set_duty_fn)(int ch_id, uint32_t duty, void *user);
typedef uint32_t (*cp_qjs_ledc_get_duty_fn)(int ch_id, void *user);
typedef bool (*cp_qjs_ledc_stop_fn)(int ch_id, int idle_level, void *user);

typedef bool (*cp_qjs_i2c_bus_init_fn)(const cp_i2c_bus_cfg_t *cfg, void *user);
typedef bool (*cp_qjs_i2c_probe_fn)(int port, uint8_t addr, void *user);
typedef bool (*cp_qjs_i2c_tx_fn)(int port, uint8_t addr, const uint8_t *tx, size_t tx_len,
                                 void *user);
typedef int (*cp_qjs_i2c_rx_fn)(int port, uint8_t addr, uint8_t *rx, size_t rx_len, void *user);
typedef int (*cp_qjs_i2c_txrx_fn)(int port, uint8_t addr, const uint8_t *tx, size_t tx_len,
                                  uint8_t *rx, size_t rx_len, void *user);

typedef int (*cp_qjs_adc_read_mv_fn)(int pin, int atten_db, void *user);
typedef void (*cp_qjs_battery_fn)(cp_battery_info_t *out, void *user);
typedef void (*cp_qjs_heap_fn)(size_t *out_free, size_t *out_largest, void *user);

typedef struct {
    size_t mem_limit_bytes;        /* 0 -> CP_QJS_DEFAULT_MEM_LIMIT_BYTES */
    size_t stack_limit_bytes;      /* 0 -> CP_QJS_DEFAULT_STACK_LIMIT_BYTES */
    uint32_t timeout_ms;           /* 0 -> CP_QJS_DEFAULT_TIMEOUT_MS */
    cp_qjs_now_ms_fn now_ms;       /* NULL -> built-in monotonic clock */
    cp_qjs_sleep_ms_fn sleep_ms;   /* NULL -> FreeRTOS vTaskDelay / host sleep */
    cp_qjs_cancel_fn is_cancelled; /* optional external cancel (e.g. Esc key) */
    cp_qjs_gpio_config_fn gpio_config;
    cp_qjs_gpio_get_fn gpio_get;
    cp_qjs_gpio_set_fn gpio_set;
    cp_qjs_ledc_timer_fn ledc_timer;
    cp_qjs_ledc_channel_fn ledc_channel;
    cp_qjs_ledc_set_duty_fn ledc_set_duty;
    cp_qjs_ledc_get_duty_fn ledc_get_duty;
    cp_qjs_ledc_stop_fn ledc_stop;
    cp_qjs_i2c_bus_init_fn i2c_bus_init;
    cp_qjs_i2c_probe_fn i2c_probe;
    cp_qjs_i2c_tx_fn i2c_tx;
    cp_qjs_i2c_rx_fn i2c_rx;
    cp_qjs_i2c_txrx_fn i2c_txrx;
    cp_qjs_adc_read_mv_fn adc_read_mv;
    cp_qjs_battery_fn battery;
    cp_qjs_heap_fn heap_info;
    void *user;
} cp_qjs_opts_t;

typedef struct {
    bool ok;
    bool rejected_by_core; /* true if CP_EV_QJS_START was denied (busy/DRAM) */
    bool timed_out;
    int failed_cell; /* -1 if ok or rejected before eval; else 0-based index */
    uint32_t elapsed_ms;
    size_t mem_used_bytes;
    char value[CP_QJS_MAX_VALUE_LEN];
    char error[CP_QJS_MAX_ERROR_LEN];
    char stdout_buf[CP_QJS_MAX_STDOUT_LEN];
} cp_qjs_result_t;

/* Cardputer ADV internal bus pin classification (LCD/SD/KB/I2S). */
bool cp_qjs_is_internal_pin(int pin);

/* Populate NULL HAL hooks with platform defaults (ESP-IDF drivers on hardware, stateful sim on QEMU/host). */
void cp_qjs_default_hw_opts(cp_qjs_opts_t *opts);

/* Oneshot single-snippet evaluation (0 KB resident DRAM after return). */
bool cp_qjs_eval(cp_world_t *world, cp_qjs_owner_t owner, const char *code,
                 const cp_qjs_opts_t *opts, cp_qjs_result_t *out);

/* Top-down replay evaluation of cells[0..count-1] in one ephemeral VM. */
bool cp_qjs_eval_cells(cp_world_t *world, cp_qjs_owner_t owner, const char *const *cells,
                       size_t count, const cp_qjs_opts_t *opts, cp_qjs_result_t *out);

#ifdef __cplusplus
}
#endif
