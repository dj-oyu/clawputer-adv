#include "cp_qjs.h"

#include "quickjs.h"

#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#include <time.h>
#endif

#define CP_QJS_MAX_TIMERS 16u

typedef struct {
    bool active;
    bool is_interval;
    uint32_t id;
    uint32_t interval_ms;
    uint64_t due_ms;
    JSValue callback;
} cp_qjs_timer_t;

typedef struct {
    cp_world_t *world;
    cp_qjs_opts_t opts;
    cp_qjs_result_t *out;
    uint64_t start_ms;
    uint64_t deadline_ms;
    bool timed_out;
    bool cancelled;
    uint32_t next_timer_id;
    cp_qjs_timer_t timers[CP_QJS_MAX_TIMERS];
} cp_qjs_exec_ctx_t;

static uint64_t default_now_ms(void *user) {
    (void)user;
#ifdef ESP_PLATFORM
    return (uint64_t)(esp_timer_get_time() / 1000LL);
#else
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) == TIME_UTC) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    return (uint64_t)((clock() * 1000ULL) / (uint64_t)CLOCKS_PER_SEC);
#endif
}

static uint64_t exec_now_ms(const cp_qjs_exec_ctx_t *ec) {
    return ec->opts.now_ms ? ec->opts.now_ms(ec->opts.user) : default_now_ms(NULL);
}

static void exec_sleep_ms(const cp_qjs_exec_ctx_t *ec, uint32_t ms) {
    if (ms == 0u) {
        return;
    }
    if (ec->opts.sleep_ms) {
        ec->opts.sleep_ms(ms, ec->opts.user);
        return;
    }
#ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(ms));
#else
    uint64_t until = default_now_ms(NULL) + (uint64_t)ms;
    while (default_now_ms(NULL) < until) {
    }
#endif
}

static void free_all_timers(JSContext *ctx, cp_qjs_exec_ctx_t *ec) {
    for (size_t i = 0; i < CP_QJS_MAX_TIMERS; i++) {
        if (ec->timers[i].active) {
            JS_FreeValue(ctx, ec->timers[i].callback);
            ec->timers[i].callback = JS_UNDEFINED;
            ec->timers[i].active = false;
        }
    }
}

bool cp_qjs_is_internal_pin(int pin) {
    switch (pin) {
    /* Cardputer ADV LCD SPI (ST7789V2) */
    case 33:
    case 34:
    case 35:
    case 36:
    case 37:
    case 38:
    /* SD card SPI */
    case 12:
    case 14:
    case 39:
    case 40:
    /* Keyboard matrix / I2C expander */
    case 8:
    case 9:
    case 11:
    case 13:
    case 15:
    /* I2S audio / speaker amp */
    case 41:
    case 42:
    case 43:
    case 46:
        return true;
    default:
        return false;
    }
}

static const char *screen_str(cp_screen_t s) {
    switch (s) {
    case CP_SCREEN_HOME:
        return "home";
    case CP_SCREEN_AGENT:
        return "agent";
    case CP_SCREEN_NOTE:
        return "note";
    case CP_SCREEN_EPUB:
        return "epub";
    case CP_SCREEN_HW:
        return "hw";
    case CP_SCREEN_SIGNAGE:
        return "stage3d";
    default:
        return "home";
    }
}

static const char *guard_str(cp_guard_policy_t g) {
    switch (g) {
    case CP_GUARD_EXT_ONLY:
        return "EXT_ONLY";
    case CP_GUARD_READ_ONLY:
        return "READ_ONLY";
    case CP_GUARD_LOCKED:
        return "LOCKED";
    default:
        return "EXT_ONLY";
    }
}

static void append_stdout(cp_qjs_result_t *out, const char *s) {
    size_t cur = strlen(out->stdout_buf);
    size_t rem = sizeof(out->stdout_buf) - 1u - cur;
    if (rem == 0u || !s) {
        return;
    }
    size_t n = strlen(s);
    if (n > rem) {
        n = rem;
    }
    memcpy(out->stdout_buf + cur, s, n);
    out->stdout_buf[cur + n] = '\0';
}

static int interrupt_handler(JSContext *ctx, void *opaque) {
    (void)ctx;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)opaque;
    if (ec->opts.is_cancelled && ec->opts.is_cancelled(ec->opts.user)) {
        ec->cancelled = true;
        return 1;
    }
    if (exec_now_ms(ec) >= ec->deadline_ms) {
        ec->timed_out = true;
        return 1;
    }
    return 0;
}

static bool check_and_record_pin(cp_qjs_exec_ctx_t *ec, cp_pin_kind_t kind, cp_pin_op_t op) {
    bool allowed = cp_pin_allowed(ec->world->guard, kind, op);
    cp_event_t ev = {CP_EV_ATTEMPT_PIN, (int)kind, (int)op};
    cp_apply(ec->world, ev);
    return allowed;
}

static JSValue make_int_array(JSContext *ctx, const int *vals, size_t n) {
    JSValue arr = JS_NewArray(ctx);
    for (size_t i = 0; i < n; i++) {
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_NewInt32(ctx, vals[i]));
    }
    return arr;
}

/* ---------- print / console ---------- */

static JSValue js_print(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    for (int i = 0; i < argc; i++) {
        if (i > 0) {
            append_stdout(ec->out, " ");
        }
        const char *str = JS_ToCString(ctx, argv[i]);
        if (str) {
            append_stdout(ec->out, str);
            JS_FreeCString(ctx, str);
        }
    }
    append_stdout(ec->out, "\n");
    return JS_UNDEFINED;
}

/* ---------- sys.* (device telemetry & pinout) ---------- */

static JSValue js_sys_info(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    size_t free_b = 0u;
    size_t largest_b = 0u;
    if (ec->opts.heap_info) {
        ec->opts.heap_info(&free_b, &largest_b, ec->opts.user);
    }
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "board", JS_NewString(ctx, "cardputer-adv"));
    JS_SetPropertyStr(ctx, obj, "chip", JS_NewString(ctx, "esp32s3"));
    JS_SetPropertyStr(ctx, obj, "psram", JS_NewBool(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "heapFree", JS_NewInt64(ctx, (int64_t)free_b));
    JS_SetPropertyStr(ctx, obj, "heapLargest", JS_NewInt64(ctx, (int64_t)largest_b));
    JS_SetPropertyStr(ctx, obj, "uptimeMs", JS_NewInt64(ctx, (int64_t)exec_now_ms(ec)));
    JS_SetPropertyStr(ctx, obj, "screen", JS_NewString(ctx, screen_str(ec->world->screen)));
    JS_SetPropertyStr(ctx, obj, "extLcd", JS_NewBool(ctx, ec->world->ext_lcd ? 1 : 0));
    JS_SetPropertyStr(ctx, obj, "wifiOn", JS_NewBool(ctx, ec->world->wifi_on ? 1 : 0));
    JS_SetPropertyStr(ctx, obj, "guard", JS_NewString(ctx, guard_str(ec->world->guard)));
    JS_SetPropertyStr(ctx, obj, "dramModelKb", JS_NewInt32(ctx, cp_dram_used_kb(ec->world)));
    JS_SetPropertyStr(ctx, obj, "dramLimitKb", JS_NewInt32(ctx, CP_DRAM_LIMIT_KB));
    return obj;
}

static JSValue js_sys_pins(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    static const int EXT_PINS[] = {1, 2, 3, 4, 5, 6, 7, 10};
    static const int LCD_PINS[] = {33, 34, 35, 36, 37, 38};
    static const int SD_PINS[] = {12, 14, 39, 40};
    static const int KB_PINS[] = {8, 9, 11, 13, 15};
    static const int I2S_PINS[] = {41, 42, 43, 46};

    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "ext",
                      make_int_array(ctx, EXT_PINS, sizeof(EXT_PINS) / sizeof(int)));

    JSValue res = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, res, "lcd",
                      make_int_array(ctx, LCD_PINS, sizeof(LCD_PINS) / sizeof(int)));
    JS_SetPropertyStr(ctx, res, "sd", make_int_array(ctx, SD_PINS, sizeof(SD_PINS) / sizeof(int)));
    JS_SetPropertyStr(ctx, res, "kb", make_int_array(ctx, KB_PINS, sizeof(KB_PINS) / sizeof(int)));
    JS_SetPropertyStr(ctx, res, "i2s",
                      make_int_array(ctx, I2S_PINS, sizeof(I2S_PINS) / sizeof(int)));
    JS_SetPropertyStr(ctx, obj, "reserved", res);
    return obj;
}

static JSValue js_sys_battery(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    cp_battery_info_t b = {0, 0, false};
    if (ec->opts.battery) {
        ec->opts.battery(&b, ec->opts.user);
    }
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "mv", JS_NewInt32(ctx, b.mv));
    JS_SetPropertyStr(ctx, obj, "pct", JS_NewInt32(ctx, b.pct));
    JS_SetPropertyStr(ctx, obj, "charging", JS_NewBool(ctx, b.charging ? 1 : 0));
    return obj;
}

/* ---------- gpio.* (guarded by cp_core) ---------- */

static JSValue js_gpio_is_reserved(JSContext *ctx, JSValueConst this_val, int argc,
                                   JSValueConst *argv) {
    (void)this_val;
    int32_t pin = -1;
    if (argc < 1 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    return JS_NewBool(ctx, cp_qjs_is_internal_pin((int)pin) ? 1 : 0);
}

static JSValue js_gpio_mode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    if (argc < 2 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    const char *mstr = JS_ToCString(ctx, argv[1]);
    if (!mstr) {
        return JS_ThrowTypeError(ctx, "mode must be a string");
    }
    cp_gpio_mode_t mode = CP_GPIO_MODE_IN;
    bool valid = true;
    if (strcmp(mstr, "in") == 0) {
        mode = CP_GPIO_MODE_IN;
    } else if (strcmp(mstr, "out") == 0) {
        mode = CP_GPIO_MODE_OUT;
    } else if (strcmp(mstr, "in_pullup") == 0) {
        mode = CP_GPIO_MODE_IN_PULLUP;
    } else if (strcmp(mstr, "in_pulldown") == 0) {
        mode = CP_GPIO_MODE_IN_PULLDOWN;
    } else {
        valid = false;
    }
    JS_FreeCString(ctx, mstr);
    if (!valid) {
        return JS_ThrowRangeError(ctx, "mode must be in|out|in_pullup|in_pulldown");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d mode blocked by guard", (int)pin);
    }
    bool ok = ec->opts.gpio_mode ? ec->opts.gpio_mode((int)pin, mode, ec->opts.user) : true;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static JSValue js_gpio_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    if (argc < 1 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d read blocked by guard", (int)pin);
    }
    int val = ec->opts.gpio_read ? ec->opts.gpio_read((int)pin, ec->opts.user) : 0;
    return JS_NewInt32(ctx, val);
}

static JSValue js_gpio_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    int32_t val = 0;
    if (argc < 2 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || JS_ToInt32(ctx, &val, argv[1]) != 0 ||
        pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin or value");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d write blocked by guard", (int)pin);
    }
    if (ec->opts.gpio_write) {
        ec->opts.gpio_write((int)pin, val ? 1 : 0, ec->opts.user);
    }
    return JS_NewBool(ctx, 1);
}

static JSValue js_gpio_toggle(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    if (argc < 1 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d toggle blocked by guard", (int)pin);
    }
    int cur = ec->opts.gpio_read ? ec->opts.gpio_read((int)pin, ec->opts.user) : 0;
    int nxt = cur ? 0 : 1;
    if (ec->opts.gpio_write) {
        ec->opts.gpio_write((int)pin, nxt, ec->opts.user);
    }
    return JS_NewInt32(ctx, nxt);
}

static JSValue js_gpio_analog_read(JSContext *ctx, JSValueConst this_val, int argc,
                                   JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    if (argc < 1 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d analogRead blocked by guard", (int)pin);
    }
    int mv = ec->opts.gpio_analog_read ? ec->opts.gpio_analog_read((int)pin, ec->opts.user) : 0;
    return JS_NewInt32(ctx, mv);
}

static JSValue js_gpio_pwm(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    int32_t freq = 0;
    int32_t duty = 0;
    if (argc < 3 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || JS_ToInt32(ctx, &freq, argv[1]) != 0 ||
        JS_ToInt32(ctx, &duty, argv[2]) != 0 || pin < 0 || pin > 48 || freq < 1 || freq > 40000 ||
        duty < 0 || duty > 100) {
        return JS_ThrowRangeError(ctx, "invalid pwm(pin, freqHz[1..40000], dutyPct[0..100])");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d pwm blocked by guard", (int)pin);
    }
    bool ok = ec->opts.gpio_pwm
                  ? ec->opts.gpio_pwm((int)pin, (uint32_t)freq, (uint8_t)duty, ec->opts.user)
                  : false;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static JSValue js_gpio_pwm_us(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    int32_t freq = 0;
    int32_t pulse_us = 0;
    if (argc < 3 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || JS_ToInt32(ctx, &freq, argv[1]) != 0 ||
        JS_ToInt32(ctx, &pulse_us, argv[2]) != 0 || pin < 0 || pin > 48 || freq < 1 ||
        freq > 40000 || pulse_us < 0) {
        return JS_ThrowRangeError(ctx, "invalid pwmUs(pin, freqHz[1..40000], pulseUs)");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d pwmUs blocked by guard", (int)pin);
    }
    bool ok = ec->opts.gpio_pwm_us ? ec->opts.gpio_pwm_us((int)pin, (uint32_t)freq,
                                                          (uint32_t)pulse_us, ec->opts.user)
                                   : false;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static JSValue js_gpio_pulse_in(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    int32_t level = 1;
    int32_t timeout_us = 30000;
    if (argc < 1 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    if (argc >= 2 && JS_ToInt32(ctx, &level, argv[1]) != 0) {
        return JS_ThrowRangeError(ctx, "invalid pulse level");
    }
    if (argc >= 3 &&
        (JS_ToInt32(ctx, &timeout_us, argv[2]) != 0 || timeout_us < 1 || timeout_us > 1000000)) {
        return JS_ThrowRangeError(ctx, "invalid timeoutUs[1..1000000]");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d pulseIn blocked by guard", (int)pin);
    }
    int32_t us =
        ec->opts.gpio_pulse_in
            ? ec->opts.gpio_pulse_in((int)pin, level ? 1 : 0, (uint32_t)timeout_us, ec->opts.user)
            : 0;
    return JS_NewInt32(ctx, us);
}

/* ---------- Timers & Promise sleep(ms) ---------- */

static JSValue register_timer(JSContext *ctx, JSValueConst fn, int32_t delay_ms, bool is_interval) {
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    if (!JS_IsFunction(ctx, fn)) {
        return JS_ThrowTypeError(ctx, "timer callback must be a function");
    }
    if (delay_ms < 0) {
        delay_ms = 0;
    }
    for (size_t i = 0; i < CP_QJS_MAX_TIMERS; i++) {
        if (!ec->timers[i].active) {
            uint32_t id = ++ec->next_timer_id;
            ec->timers[i].active = true;
            ec->timers[i].is_interval = is_interval;
            ec->timers[i].id = id;
            ec->timers[i].interval_ms = (uint32_t)(delay_ms > 0 ? delay_ms : 1);
            ec->timers[i].due_ms = exec_now_ms(ec) + (uint64_t)delay_ms;
            ec->timers[i].callback = JS_DupValue(ctx, fn);
            return JS_NewUint32(ctx, id);
        }
    }
    return JS_ThrowRangeError(ctx, "too many active timers");
}

static JSValue js_set_timeout(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int32_t ms = 0;
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "setTimeout requires callback");
    }
    if (argc >= 2) {
        JS_ToInt32(ctx, &ms, argv[1]);
    }
    return register_timer(ctx, argv[0], ms, false);
}

static JSValue js_set_interval(JSContext *ctx, JSValueConst this_val, int argc,
                               JSValueConst *argv) {
    (void)this_val;
    int32_t ms = 10;
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "setInterval requires callback");
    }
    if (argc >= 2) {
        JS_ToInt32(ctx, &ms, argv[1]);
    }
    return register_timer(ctx, argv[0], ms, true);
}

static JSValue js_clear_timer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    uint32_t id = 0u;
    if (argc < 1 || JS_ToUint32(ctx, &id, argv[0]) != 0) {
        return JS_UNDEFINED;
    }
    for (size_t i = 0; i < CP_QJS_MAX_TIMERS; i++) {
        if (ec->timers[i].active && ec->timers[i].id == id) {
            JS_FreeValue(ctx, ec->timers[i].callback);
            ec->timers[i].callback = JS_UNDEFINED;
            ec->timers[i].active = false;
            break;
        }
    }
    return JS_UNDEFINED;
}

static JSValue js_sleep(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int32_t ms = 0;
    if (argc >= 1 && JS_ToInt32(ctx, &ms, argv[0]) != 0) {
        return JS_ThrowRangeError(ctx, "invalid sleep ms");
    }
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        return promise;
    }
    JSValue tid = register_timer(ctx, funcs[0], ms, false);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    if (JS_IsException(tid)) {
        JS_FreeValue(ctx, promise);
        return tid;
    }
    JS_FreeValue(ctx, tid);
    return promise;
}

/* ---------- i2c.* (Grove / external bus, guarded by cp_core) ---------- */

static JSValue js_i2c_scan(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t bus = 0;
    if (argc >= 1 && JS_ToInt32(ctx, &bus, argv[0]) != 0) {
        return JS_ThrowRangeError(ctx, "invalid I2C bus");
    }
    if (!check_and_record_pin(ec, CP_PIN_EXT, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.scan blocked by guard");
    }
    uint8_t addrs[16];
    size_t n =
        ec->opts.i2c_scan ? ec->opts.i2c_scan((int)bus, addrs, sizeof(addrs), ec->opts.user) : 0u;
    JSValue arr = JS_NewArray(ctx);
    for (size_t i = 0; i < n; i++) {
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_NewInt32(ctx, (int)addrs[i]));
    }
    return arr;
}

static JSValue js_i2c_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t addr = 0;
    int32_t reg = 0;
    int32_t len = 0;
    if (argc < 3 || JS_ToInt32(ctx, &addr, argv[0]) != 0 || JS_ToInt32(ctx, &reg, argv[1]) != 0 ||
        JS_ToInt32(ctx, &len, argv[2]) != 0 || addr < 0x08 || addr > 0x77 || reg < 0 ||
        reg > 0xFF || len < 1 || (size_t)len > CP_QJS_I2C_MAX_XFER) {
        return JS_ThrowRangeError(ctx, "invalid i2c.read(addr, reg, len[1..64])");
    }
    if (!check_and_record_pin(ec, CP_PIN_EXT, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.read blocked by guard");
    }
    uint8_t buf[CP_QJS_I2C_MAX_XFER];
    memset(buf, 0, sizeof(buf));
    int got = ec->opts.i2c_read
                  ? ec->opts.i2c_read((uint8_t)addr, (uint8_t)reg, buf, (size_t)len, ec->opts.user)
                  : -1;
    if (got < 0) {
        return JS_ThrowInternalError(ctx, "i2c.read I/O error");
    }
    return JS_NewUint8ArrayCopy(ctx, buf, (size_t)got);
}

static JSValue js_i2c_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t addr = 0;
    int32_t reg = 0;
    if (argc < 3 || JS_ToInt32(ctx, &addr, argv[0]) != 0 || JS_ToInt32(ctx, &reg, argv[1]) != 0 ||
        addr < 0x08 || addr > 0x77 || reg < 0 || reg > 0xFF) {
        return JS_ThrowRangeError(ctx, "invalid i2c.write(addr, reg, bytes)");
    }
    uint8_t buf[CP_QJS_I2C_MAX_XFER];
    size_t len = 0u;
    if (JS_IsNumber(argv[2])) {
        int32_t b = 0;
        if (JS_ToInt32(ctx, &b, argv[2]) != 0) {
            return JS_ThrowRangeError(ctx, "invalid byte");
        }
        buf[0] = (uint8_t)(b & 0xFF);
        len = 1u;
    } else if (JS_IsArray(argv[2])) {
        JSValue lv = JS_GetPropertyStr(ctx, argv[2], "length");
        int32_t alen = 0;
        JS_ToInt32(ctx, &alen, lv);
        JS_FreeValue(ctx, lv);
        if (alen < 1 || (size_t)alen > CP_QJS_I2C_MAX_XFER) {
            return JS_ThrowRangeError(ctx, "i2c.write byte array length must be 1..64");
        }
        for (int32_t i = 0; i < alen; i++) {
            JSValue el = JS_GetPropertyUint32(ctx, argv[2], (uint32_t)i);
            int32_t b = 0;
            JS_ToInt32(ctx, &b, el);
            JS_FreeValue(ctx, el);
            buf[i] = (uint8_t)(b & 0xFF);
        }
        len = (size_t)alen;
    } else {
        return JS_ThrowTypeError(ctx, "i2c.write expects byte or byte array");
    }

    if (!check_and_record_pin(ec, CP_PIN_EXT, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.write blocked by guard");
    }
    bool ok = ec->opts.i2c_write
                  ? ec->opts.i2c_write((uint8_t)addr, (uint8_t)reg, buf, len, ec->opts.user)
                  : false;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static void install_sandbox_globals(JSContext *ctx) {
    JSValue global = JS_GetGlobalObject(ctx);

    JS_SetPropertyStr(ctx, global, "print", JS_NewCFunction(ctx, js_print, "print", 1));
    JS_SetPropertyStr(ctx, global, "setTimeout",
                      JS_NewCFunction(ctx, js_set_timeout, "setTimeout", 2));
    JS_SetPropertyStr(ctx, global, "setInterval",
                      JS_NewCFunction(ctx, js_set_interval, "setInterval", 2));
    JS_SetPropertyStr(ctx, global, "clearTimeout",
                      JS_NewCFunction(ctx, js_clear_timer, "clearTimeout", 1));
    JS_SetPropertyStr(ctx, global, "clearInterval",
                      JS_NewCFunction(ctx, js_clear_timer, "clearInterval", 1));
    JS_SetPropertyStr(ctx, global, "sleep", JS_NewCFunction(ctx, js_sleep, "sleep", 1));

    JSValue console_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console_obj, "log", JS_NewCFunction(ctx, js_print, "log", 1));
    JS_SetPropertyStr(ctx, global, "console", console_obj);

    JSValue sys_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, sys_obj, "info", JS_NewCFunction(ctx, js_sys_info, "info", 0));
    JS_SetPropertyStr(ctx, sys_obj, "pins", JS_NewCFunction(ctx, js_sys_pins, "pins", 0));
    JS_SetPropertyStr(ctx, sys_obj, "battery", JS_NewCFunction(ctx, js_sys_battery, "battery", 0));
    JS_SetPropertyStr(ctx, global, "sys", sys_obj);

    JSValue gpio_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, gpio_obj, "mode", JS_NewCFunction(ctx, js_gpio_mode, "mode", 2));
    JS_SetPropertyStr(ctx, gpio_obj, "read", JS_NewCFunction(ctx, js_gpio_read, "read", 1));
    JS_SetPropertyStr(ctx, gpio_obj, "write", JS_NewCFunction(ctx, js_gpio_write, "write", 2));
    JS_SetPropertyStr(ctx, gpio_obj, "toggle", JS_NewCFunction(ctx, js_gpio_toggle, "toggle", 1));
    JS_SetPropertyStr(ctx, gpio_obj, "analogRead",
                      JS_NewCFunction(ctx, js_gpio_analog_read, "analogRead", 1));
    JS_SetPropertyStr(ctx, gpio_obj, "pwm", JS_NewCFunction(ctx, js_gpio_pwm, "pwm", 3));
    JS_SetPropertyStr(ctx, gpio_obj, "pwmUs", JS_NewCFunction(ctx, js_gpio_pwm_us, "pwmUs", 3));
    JS_SetPropertyStr(ctx, gpio_obj, "pulseIn",
                      JS_NewCFunction(ctx, js_gpio_pulse_in, "pulseIn", 3));
    JS_SetPropertyStr(ctx, gpio_obj, "isReserved",
                      JS_NewCFunction(ctx, js_gpio_is_reserved, "isReserved", 1));
    JS_SetPropertyStr(ctx, global, "gpio", gpio_obj);

    JSValue i2c_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, i2c_obj, "scan", JS_NewCFunction(ctx, js_i2c_scan, "scan", 1));
    JS_SetPropertyStr(ctx, i2c_obj, "read", JS_NewCFunction(ctx, js_i2c_read, "read", 3));
    JS_SetPropertyStr(ctx, i2c_obj, "write", JS_NewCFunction(ctx, js_i2c_write, "write", 3));
    JS_SetPropertyStr(ctx, global, "i2c", i2c_obj);

    JS_FreeValue(ctx, global);
}

static void copy_js_value_str(JSContext *ctx, JSValueConst val, char *dst, size_t dst_size) {
    if (dst_size == 0u) {
        return;
    }
    dst[0] = '\0';
    if (JS_IsUndefined(val)) {
        snprintf(dst, dst_size, "undefined");
        return;
    }
    if (JS_IsNull(val)) {
        snprintf(dst, dst_size, "null");
        return;
    }
    const char *s = JS_ToCString(ctx, val);
    if (s) {
        snprintf(dst, dst_size, "%s", s);
        JS_FreeCString(ctx, s);
    }
}

bool cp_qjs_eval_cells(cp_world_t *world, cp_qjs_owner_t owner, const char *const *cells,
                       size_t count, const cp_qjs_opts_t *opts, cp_qjs_result_t *out) {
    if (!world || !out || (!cells && count > 0u)) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->failed_cell = -1;

    cp_qjs_exec_ctx_t ec;
    memset(&ec, 0, sizeof(ec));
    ec.world = world;
    ec.out = out;
    if (opts) {
        ec.opts = *opts;
    }
    cp_qjs_default_hw_opts(&ec.opts);
    if (ec.opts.mem_limit_bytes == 0u) {
        ec.opts.mem_limit_bytes = CP_QJS_DEFAULT_MEM_LIMIT_BYTES;
    }
    if (ec.opts.stack_limit_bytes == 0u) {
        ec.opts.stack_limit_bytes = CP_QJS_DEFAULT_STACK_LIMIT_BYTES;
    }
    if (ec.opts.timeout_ms == 0u) {
        ec.opts.timeout_ms = CP_QJS_DEFAULT_TIMEOUT_MS;
    }

    cp_event_t start_ev = {CP_EV_QJS_START, (int)owner, 0};
    if (!cp_apply(world, start_ev)) {
        out->rejected_by_core = true;
        snprintf(out->error, sizeof(out->error), "QJS denied by cp_core (busy or DRAM limit)");
        return false;
    }

    ec.start_ms = exec_now_ms(&ec);
    ec.deadline_ms = ec.start_ms + (uint64_t)ec.opts.timeout_ms;

    JSRuntime *rt = JS_NewRuntime();
    if (!rt) {
        snprintf(out->error, sizeof(out->error), "JS_NewRuntime failed");
        cp_event_t fin = {CP_EV_QJS_FINISH, 1, 0};
        cp_apply(world, fin);
        return false;
    }

    JS_SetMemoryLimit(rt, ec.opts.mem_limit_bytes);
    JS_SetMaxStackSize(rt, ec.opts.stack_limit_bytes);
    JS_SetInterruptHandler(rt, interrupt_handler, &ec);

    JSContext *ctx = JS_NewContextRaw(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        snprintf(out->error, sizeof(out->error), "JS_NewContextRaw failed");
        cp_event_t fin = {CP_EV_QJS_FINISH, 1, 0};
        cp_apply(world, fin);
        return false;
    }
    if (JS_AddIntrinsicBaseObjects(ctx) < 0 || JS_AddIntrinsicEval(ctx) < 0 ||
        JS_AddIntrinsicRegExp(ctx) < 0 || JS_AddIntrinsicJSON(ctx) < 0 ||
        JS_AddIntrinsicMapSet(ctx) < 0 || JS_AddIntrinsicTypedArrays(ctx) < 0 ||
        JS_AddIntrinsicPromise(ctx) < 0) {
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
        snprintf(out->error, sizeof(out->error), "JS_AddIntrinsic failed (OOM)");
        cp_event_t fin = {CP_EV_QJS_FINISH, 1, 0};
        cp_apply(world, fin);
        return false;
    }

    JS_SetContextOpaque(ctx, &ec);
    install_sandbox_globals(ctx);

    bool all_ok = true;
    for (size_t i = 0; i < count; i++) {
        const char *code = cells[i] ? cells[i] : "";
        char filename[24];
        snprintf(filename, sizeof(filename), "<cell:%zu>", i);

        JSValue val = JS_Eval(ctx, code, strlen(code), filename, JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(val)) {
            all_ok = false;
            out->failed_cell = (int)i;
            JSValue exc = JS_GetException(ctx);
            if (ec.timed_out) {
                out->timed_out = true;
                snprintf(out->error, sizeof(out->error), "TimeoutError: execution exceeded %ums",
                         (unsigned)ec.opts.timeout_ms);
            } else if (ec.cancelled) {
                snprintf(out->error, sizeof(out->error), "CancelledError: interrupted by user");
            } else {
                copy_js_value_str(ctx, exc, out->error, sizeof(out->error));
            }
            JS_FreeValue(ctx, exc);
            JS_FreeValue(ctx, val);
            break;
        }

        /* Pump Promise microtasks + due timers until settled (or timeout/cancel). */
        bool is_prom = (JS_PromiseState(ctx, val) != JS_PROMISE_NOT_A_PROMISE);
        while (true) {
            JSContext *jctx = NULL;
            int jrc = 0;
            while ((jrc = JS_ExecutePendingJob(rt, &jctx)) > 0) {
            }
            if (jrc < 0) {
                all_ok = false;
                out->failed_cell = (int)i;
                JSValue exc = JS_GetException(jctx ? jctx : ctx);
                copy_js_value_str(ctx, exc, out->error, sizeof(out->error));
                JS_FreeValue(ctx, exc);
                break;
            }
            if (is_prom && JS_PromiseState(ctx, val) != JS_PROMISE_PENDING) {
                break;
            }
            uint64_t now = exec_now_ms(&ec);
            if (ec.opts.is_cancelled && ec.opts.is_cancelled(ec.opts.user)) {
                ec.cancelled = true;
                all_ok = false;
                out->failed_cell = (int)i;
                snprintf(out->error, sizeof(out->error), "CancelledError: interrupted by user");
                break;
            }
            if (now >= ec.deadline_ms) {
                ec.timed_out = true;
                all_ok = false;
                out->failed_cell = (int)i;
                snprintf(out->error, sizeof(out->error), "TimeoutError: execution exceeded %ums",
                         (unsigned)ec.opts.timeout_ms);
                break;
            }
            uint64_t next_due = UINT64_MAX;
            bool fired_any = false;
            for (size_t t = 0; t < CP_QJS_MAX_TIMERS; t++) {
                if (!ec.timers[t].active) {
                    continue;
                }
                if (ec.timers[t].due_ms <= now) {
                    JSValue cb = JS_DupValue(ctx, ec.timers[t].callback);
                    if (ec.timers[t].is_interval) {
                        ec.timers[t].due_ms = now + (uint64_t)ec.timers[t].interval_ms;
                    } else {
                        JS_FreeValue(ctx, ec.timers[t].callback);
                        ec.timers[t].callback = JS_UNDEFINED;
                        ec.timers[t].active = false;
                    }
                    JSValue cres = JS_Call(ctx, cb, JS_UNDEFINED, 0, NULL);
                    JS_FreeValue(ctx, cb);
                    fired_any = true;
                    if (JS_IsException(cres)) {
                        all_ok = false;
                        out->failed_cell = (int)i;
                        JSValue exc = JS_GetException(ctx);
                        copy_js_value_str(ctx, exc, out->error, sizeof(out->error));
                        JS_FreeValue(ctx, exc);
                        JS_FreeValue(ctx, cres);
                        break;
                    }
                    JS_FreeValue(ctx, cres);
                } else if (ec.timers[t].due_ms < next_due) {
                    next_due = ec.timers[t].due_ms;
                }
            }
            if (!all_ok) {
                break;
            }
            if (fired_any) {
                continue;
            }
            if (next_due == UINT64_MAX) {
                break;
            }
            uint64_t wait_ms = next_due - now;
            if (now + wait_ms > ec.deadline_ms) {
                wait_ms = ec.deadline_ms - now;
            }
            if (wait_ms > 20u) {
                wait_ms = 20u;
            }
            exec_sleep_ms(&ec, (uint32_t)wait_ms);
        }

        if (!all_ok) {
            JS_FreeValue(ctx, val);
            break;
        }

        if (is_prom) {
            JSPromiseStateEnum pst = JS_PromiseState(ctx, val);
            if (pst == JS_PROMISE_REJECTED) {
                all_ok = false;
                out->failed_cell = (int)i;
                JSValue reason = JS_PromiseResult(ctx, val);
                copy_js_value_str(ctx, reason, out->error, sizeof(out->error));
                JS_FreeValue(ctx, reason);
                JS_FreeValue(ctx, val);
                break;
            }
            if (pst == JS_PROMISE_FULFILLED && i + 1u == count) {
                JSValue res_val = JS_PromiseResult(ctx, val);
                copy_js_value_str(ctx, res_val, out->value, sizeof(out->value));
                JS_FreeValue(ctx, res_val);
            }
        } else if (i + 1u == count) {
            copy_js_value_str(ctx, val, out->value, sizeof(out->value));
        }
        JS_FreeValue(ctx, val);
    }

    free_all_timers(ctx, &ec);

    JSMemoryUsage usage;
    JS_ComputeMemoryUsage(rt, &usage);
    out->mem_used_bytes = (size_t)usage.malloc_size;

    uint64_t end_ms = exec_now_ms(&ec);
    out->elapsed_ms = (end_ms >= ec.start_ms) ? (uint32_t)(end_ms - ec.start_ms) : 0u;
    out->ok = all_ok;

    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);

    cp_event_t fin = {CP_EV_QJS_FINISH, all_ok ? 0 : 1, 0};
    cp_apply(world, fin);
    return all_ok;
}

bool cp_qjs_eval(cp_world_t *world, cp_qjs_owner_t owner, const char *code,
                 const cp_qjs_opts_t *opts, cp_qjs_result_t *out) {
    const char *cells[1] = {code ? code : ""};
    return cp_qjs_eval_cells(world, owner, cells, 1u, opts, out);
}
