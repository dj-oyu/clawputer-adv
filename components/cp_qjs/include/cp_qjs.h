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

typedef enum {
    CP_GPIO_MODE_IN = 0,
    CP_GPIO_MODE_OUT,
    CP_GPIO_MODE_IN_PULLUP,
    CP_GPIO_MODE_IN_PULLDOWN,
} cp_gpio_mode_t;

typedef struct {
    int mv;
    int pct;
    bool charging;
} cp_battery_info_t;

typedef uint64_t (*cp_qjs_now_ms_fn)(void *user);
typedef void (*cp_qjs_sleep_ms_fn)(uint32_t ms, void *user);
typedef bool (*cp_qjs_cancel_fn)(void *user);
typedef bool (*cp_qjs_gpio_mode_fn)(int pin, cp_gpio_mode_t mode, void *user);
typedef int (*cp_qjs_gpio_read_fn)(int pin, void *user);
typedef void (*cp_qjs_gpio_write_fn)(int pin, int value, void *user);
typedef int (*cp_qjs_gpio_analog_read_fn)(int pin, void *user);
typedef bool (*cp_qjs_gpio_pwm_fn)(int pin, uint32_t freq_hz, uint8_t duty_pct, void *user);
typedef bool (*cp_qjs_gpio_pwm_us_fn)(int pin, uint32_t freq_hz, uint32_t pulse_us, void *user);
typedef int32_t (*cp_qjs_gpio_pulse_in_fn)(int pin, int level, uint32_t timeout_us, void *user);
typedef size_t (*cp_qjs_i2c_scan_fn)(int bus, uint8_t *out_addrs, size_t max_addrs, void *user);
typedef int (*cp_qjs_i2c_read_fn)(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len, void *user);
typedef bool (*cp_qjs_i2c_write_fn)(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len,
                                    void *user);
typedef void (*cp_qjs_battery_fn)(cp_battery_info_t *out, void *user);
typedef void (*cp_qjs_heap_fn)(size_t *out_free, size_t *out_largest, void *user);

typedef struct {
    size_t mem_limit_bytes;        /* 0 -> CP_QJS_DEFAULT_MEM_LIMIT_BYTES */
    size_t stack_limit_bytes;      /* 0 -> CP_QJS_DEFAULT_STACK_LIMIT_BYTES */
    uint32_t timeout_ms;           /* 0 -> CP_QJS_DEFAULT_TIMEOUT_MS */
    cp_qjs_now_ms_fn now_ms;       /* NULL -> built-in monotonic clock */
    cp_qjs_sleep_ms_fn sleep_ms;   /* NULL -> FreeRTOS vTaskDelay / host sleep */
    cp_qjs_cancel_fn is_cancelled; /* optional external cancel (e.g. Esc key) */
    cp_qjs_gpio_mode_fn gpio_mode;
    cp_qjs_gpio_read_fn gpio_read;
    cp_qjs_gpio_write_fn gpio_write;
    cp_qjs_gpio_analog_read_fn gpio_analog_read;
    cp_qjs_gpio_pwm_fn gpio_pwm;
    cp_qjs_gpio_pwm_us_fn gpio_pwm_us;
    cp_qjs_gpio_pulse_in_fn gpio_pulse_in;
    cp_qjs_i2c_scan_fn i2c_scan;
    cp_qjs_i2c_read_fn i2c_read;
    cp_qjs_i2c_write_fn i2c_write;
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

/* Default platform hardware hooks (ESP32-S3 GPIO/LEDC on hardware, stateful sim on QEMU/host). */
void cp_qjs_default_hw_opts(cp_qjs_opts_t *opts);

/* Oneshot single-snippet evaluation (0 KB resident DRAM after return). */
bool cp_qjs_eval(cp_world_t *world, cp_qjs_owner_t owner, const char *code,
                 const cp_qjs_opts_t *opts, cp_qjs_result_t *out);

/* Top-down replay evaluation of cells[0..count-1] in one ephemeral VM.
 * Shares lexical/global bindings across cells and frees VM immediately on return. */
bool cp_qjs_eval_cells(cp_world_t *world, cp_qjs_owner_t owner, const char *const *cells,
                       size_t count, const cp_qjs_opts_t *opts, cp_qjs_result_t *out);

#ifdef __cplusplus
}
#endif
