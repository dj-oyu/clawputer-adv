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
#define CP_QJS_MAX_NOTIFY_BYTES 96u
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
typedef bool (*cp_qjs_notify_fn)(const char *message, void *user);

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
/* Probe a fixed firmware-owned bus. Return 1 for ACK, 0 for NACK, or -1 for a bus error. */
typedef int (*cp_qjs_i2c_diagnostic_fn)(uint8_t addr, void *user);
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
    cp_qjs_sleep_ms_fn sleep_ms;   /* NULL -> ESP Timer / host sleep */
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
    cp_qjs_i2c_diagnostic_fn i2c_diagnostic;
    cp_qjs_i2c_tx_fn i2c_tx;
    cp_qjs_i2c_rx_fn i2c_rx;
    cp_qjs_i2c_txrx_fn i2c_txrx;
    cp_qjs_adc_read_mv_fn adc_read_mv;
    cp_qjs_battery_fn battery;
    cp_qjs_heap_fn heap_info;
    cp_qjs_notify_fn notify; /* optional sink for esp.notify(message) */
    void *user;
#ifdef CP_QJS_ARENA_EXPERIMENT
    uint8_t arena_kib;     /* 0 = upstream default, or 1, 2, 4 KiB */
    bool esp_usable_size;  /* include actual ESP allocation sizes in QuickJS accounting */
    bool segmented_pool;   /* ESP only, grow a bounded private pool on demand */
    bool guard_large_slot; /* Hold one 24 KiB span for a 16+ KiB direct allocation */
    bool preclaim_8k;      /* With an occupied guard, reserve eligible 8 KiB buffer data early */
#endif
} cp_qjs_opts_t;

typedef struct {
    bool ok;
    bool rejected_by_core; /* true if CP_EV_QJS_START was denied (busy/DRAM) */
    bool timed_out;
    int failed_cell; /* -1 if ok or rejected before eval; else 0-based index */
    uint32_t elapsed_ms;
    size_t mem_used_bytes;
    size_t backing_peak_bytes;     /* Peak live bytes in the VM's backing allocator */
    size_t backing_retained_bytes; /* Live bytes after VM teardown */
#ifdef CP_QJS_ARENA_EXPERIMENT
    size_t pool_requested_bytes;   /* Budget for private spans, zero for controls */
    size_t pool_reserved_bytes;    /* Peak actual outer heap payload, including partial admission */
    size_t pool_arena_peak_bytes;  /* Live arena payload high-water mark */
    size_t pool_direct_peak_bytes; /* Live non-arena payload high-water mark */
    unsigned pool_segments;        /* Peak number of simultaneously held spans */
    unsigned pool_failures;        /* Failed pool initialization or allocation requests */
    size_t pool_charged_peak_bytes; /* Peak outer payload + outer TLSF block headers */
    size_t pool_largest_span_bytes; /* Largest actual outer payload */
    size_t pool_retained_bytes;     /* Outer payload still held after JS_FreeRuntime */
    unsigned pool_span_allocations; /* Successful outer allocations, including reuse of freed RAM */
    unsigned pool_budget_rejects;   /* Rejected by the physical budget */
    unsigned pool_heap_failures;    /* Rejected by the system heap */
    unsigned pool_guard_hits;
    unsigned pool_claim_attempts;
    unsigned pool_claim_hits;   /* Handed to QuickJS, not necessarily a successful constructor */
    unsigned pool_claim_unused; /* Released before handoff */
    unsigned pool_claim_budget_misses;
    unsigned pool_claim_heap_misses;
#endif
    char value[CP_QJS_MAX_VALUE_LEN];
    char error[CP_QJS_MAX_ERROR_LEN];
    char stdout_buf[CP_QJS_MAX_STDOUT_LEN];
} cp_qjs_result_t;

typedef struct cp_qjs_session cp_qjs_session_t;
bool cp_qjs_session_eval(cp_qjs_session_t **session, cp_world_t *world, const char *code, int index,
                         const cp_qjs_opts_t *opts, cp_qjs_result_t *out);
void cp_qjs_session_names(cp_qjs_session_t *session, size_t skip, char *names, size_t capacity);
void cp_qjs_session_close(cp_qjs_session_t **session);
bool cp_qjs_is_api(const char *text, size_t len);

typedef struct cp_qjs_watch cp_qjs_watch_t;

/* Cardputer ADV internal bus pin classification (LCD/SD/KB/I2S). */
bool cp_qjs_is_internal_pin(int pin);
void cp_qjs_reserve_ext_lcd_pins(bool reserved);

/* Populate NULL HAL hooks with platform defaults (ESP-IDF drivers on hardware, stateful sim on QEMU/host). */
void cp_qjs_default_hw_opts(cp_qjs_opts_t *opts);

/* Oneshot single-snippet evaluation (0 KB resident DRAM after return). */
bool cp_qjs_eval(cp_world_t *world, cp_qjs_owner_t owner, const char *code,
                 const cp_qjs_opts_t *opts, cp_qjs_result_t *out);

/* Top-down replay evaluation of cells[0..count-1] in one ephemeral VM. */
bool cp_qjs_eval_cells(cp_world_t *world, cp_qjs_owner_t owner, const char *const *cells,
                       size_t count, const cp_qjs_opts_t *opts, cp_qjs_result_t *out);

/* Single cooperative probe on the world owner's task. The world and result must
 * outlive it. A finished poll or explicit stop closes the VM and clears *watch. */
cp_qjs_watch_t *cp_qjs_watch_start(cp_world_t *world, const char *code, const cp_qjs_opts_t *opts,
                                   cp_qjs_result_t *out);
/* Time until the next poll in milliseconds. Zero means immediately if still active. */
uint32_t cp_qjs_watch_poll(cp_qjs_watch_t **watch);
void cp_qjs_watch_stop(cp_qjs_watch_t **watch);

#ifdef __cplusplus
}
#endif
