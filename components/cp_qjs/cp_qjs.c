#include "cp_qjs.h"

#include "quickjs.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include <stdatomic.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#else
#include <time.h>
#endif

#define CP_QJS_MAX_TIMERS 16u
#define CP_QJS_TIMER_MAX_ARGS 4u

typedef struct {
    bool active;
    bool is_interval;
    uint32_t id;
    uint32_t interval_ms;
    uint64_t due_ms;
    JSValue callback;
    int argc;
    JSValue argv[CP_QJS_TIMER_MAX_ARGS];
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
    int ledc_ch_pin[CP_QJS_LEDC_MAX_CHANNELS];
    int ledc_ch_timer[CP_QJS_LEDC_MAX_CHANNELS];
    uint8_t ledc_timer_bits[CP_QJS_LEDC_MAX_TIMERS];
    bool i2c_bus_ready[2];
#ifdef ESP_PLATFORM
    esp_timer_handle_t wake_timer;
    SemaphoreHandle_t wake_signal;
    atomic_bool wake_callback_done;
#endif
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

#ifdef ESP_PLATFORM
static void signal_timer_due(void *arg) {
    cp_qjs_exec_ctx_t *ec = arg;
    xSemaphoreGive(ec->wake_signal);
    atomic_store_explicit(&ec->wake_callback_done, true, memory_order_release);
}

static bool wait_with_esp_timer(cp_qjs_exec_ctx_t *ec, uint32_t ms) {
    if (!ec->wake_timer) {
        ec->wake_signal = xSemaphoreCreateBinary();
        if (!ec->wake_signal) {
            return false;
        }
        const esp_timer_create_args_t args = {
            .callback = signal_timer_due,
            .arg = ec,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "qjs_wake",
        };
        if (esp_timer_create(&args, &ec->wake_timer) != ESP_OK) {
            vSemaphoreDelete(ec->wake_signal);
            ec->wake_signal = NULL;
            return false;
        }
    }

    atomic_store_explicit(&ec->wake_callback_done, false, memory_order_relaxed);
    if (esp_timer_start_once(ec->wake_timer, (uint64_t)ms * 1000u) != ESP_OK) {
        return false;
    }
    xSemaphoreTake(ec->wake_signal, portMAX_DELAY);
    /* A waiter on the other core can wake before the callback finishes using ec. */
    while (!atomic_load_explicit(&ec->wake_callback_done, memory_order_acquire)) {
        vTaskDelay(1);
    }
    return true;
}
#endif

static void exec_sleep_ms(cp_qjs_exec_ctx_t *ec, uint32_t ms) {
    if (ms == 0u) {
        return;
    }
#ifdef ESP_PLATFORM
    /* Cancellation predicates are polled, so keep their existing check interval. */
    if (ec->opts.is_cancelled && ms > 20u) {
        ms = 20u;
    }
    if (!ec->opts.sleep_ms && !ec->opts.now_ms && wait_with_esp_timer(ec, ms)) {
        return;
    }
#endif
    if (ms > 20u) {
        ms = 20u;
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

static void free_timer_slot(JSContext *ctx, cp_qjs_timer_t *t) {
    if (!t->active) {
        return;
    }
    JS_FreeValue(ctx, t->callback);
    t->callback = JS_UNDEFINED;
    for (int a = 0; a < t->argc; a++) {
        JS_FreeValue(ctx, t->argv[a]);
        t->argv[a] = JS_UNDEFINED;
    }
    t->argc = 0;
    t->active = false;
}

static void free_all_timers(JSContext *ctx, cp_qjs_exec_ctx_t *ec) {
    for (size_t i = 0; i < CP_QJS_MAX_TIMERS; i++) {
        free_timer_slot(ctx, &ec->timers[i]);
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

static bool strict_to_int32(JSContext *ctx, JSValueConst val, int32_t *out) {
    if (!JS_IsNumber(val)) {
        return false;
    }
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, val) != 0) {
        return false;
    }
    if (!isfinite(d) || floor(d) != d || d < -2147483648.0 || d > 2147483647.0) {
        return false;
    }
    *out = (int32_t)d;
    return true;
}

static bool get_opt_strict_int(JSContext *ctx, JSValueConst obj, const char *prop, int def_val,
                               int *out, bool *present) {
    JSValue v = JS_GetPropertyStr(ctx, obj, prop);
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        *out = def_val;
        if (present) {
            *present = false;
        }
        return true;
    }
    int32_t iv = 0;
    bool ok = strict_to_int32(ctx, v, &iv);
    JS_FreeValue(ctx, v);
    if (present) {
        *present = true;
    }
    if (!ok) {
        return false;
    }
    *out = (int)iv;
    return true;
}

static int get_opt_int(JSContext *ctx, JSValueConst obj, const char *prop, int def_val) {
    int out = def_val;
    (void)get_opt_strict_int(ctx, obj, prop, def_val, &out, NULL);
    return out;
}

static bool get_opt_bool(JSContext *ctx, JSValueConst obj, const char *prop, bool def_val) {
    JSValue v = JS_GetPropertyStr(ctx, obj, prop);
    bool out = def_val;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        out = JS_ToBool(ctx, v) > 0;
    }
    JS_FreeValue(ctx, v);
    return out;
}

static int extract_bytes(JSContext *ctx, JSValueConst val, uint8_t *buf, size_t max_len) {
    if (JS_IsNumber(val)) {
        int32_t b = 0;
        if (JS_ToInt32(ctx, &b, val) != 0) {
            return -1;
        }
        buf[0] = (uint8_t)(b & 0xFF);
        return 1;
    }
    size_t tlen = 0u;
    uint8_t *raw = JS_GetUint8Array(ctx, &tlen, val);
    if (raw) {
        if (tlen == 0u || tlen > max_len) {
            return -1;
        }
        memcpy(buf, raw, tlen);
        return (int)tlen;
    }
    if (JS_IsArray(val)) {
        JSValue lv = JS_GetPropertyStr(ctx, val, "length");
        int32_t alen = 0;
        JS_ToInt32(ctx, &alen, lv);
        JS_FreeValue(ctx, lv);
        if (alen < 1 || (size_t)alen > max_len) {
            return -1;
        }
        for (int32_t i = 0; i < alen; i++) {
            JSValue el = JS_GetPropertyUint32(ctx, val, (uint32_t)i);
            int32_t b = 0;
            JS_ToInt32(ctx, &b, el);
            JS_FreeValue(ctx, el);
            buf[i] = (uint8_t)(b & 0xFF);
        }
        return (int)alen;
    }
    return -1;
}

/* ---------- print / console ---------- */

static JSValue js_print(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    for (int i = 0; i < argc; i++) {
        if (i > 0) {
            append_stdout(ec->out, " ");
        }
        if (JS_IsObject(argv[i]) && !JS_IsError(argv[i]) && !JS_IsFunction(ctx, argv[i])) {
            JSValue jstr = JS_JSONStringify(ctx, argv[i], JS_UNDEFINED, JS_UNDEFINED);
            if (JS_IsException(jstr)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
            } else if (JS_IsString(jstr)) {
                const char *s = JS_ToCString(ctx, jstr);
                if (s) {
                    append_stdout(ec->out, s);
                    JS_FreeCString(ctx, s);
                    JS_FreeValue(ctx, jstr);
                    continue;
                }
            }
            JS_FreeValue(ctx, jstr);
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

/* ---------- Timers & Promise sleep(ms) ---------- */

static bool parse_timer_delay_ms(JSContext *ctx, JSValueConst val, uint32_t *out_ms) {
    if (!JS_IsNumber(val)) {
        return false;
    }
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, val) != 0) {
        return false;
    }
    if (!isfinite(d) || d < 0.0 || d > 86400000.0) {
        return false;
    }
    *out_ms = (uint32_t)d;
    return true;
}

static JSValue register_timer(JSContext *ctx, JSValueConst fn, uint32_t delay_ms, bool is_interval,
                              int extra_argc, JSValueConst *extra_argv) {
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    if (!JS_IsFunction(ctx, fn)) {
        return JS_ThrowTypeError(ctx, "timer callback must be a function");
    }
    if (extra_argc < 0) {
        extra_argc = 0;
    }
    if (extra_argc > (int)CP_QJS_TIMER_MAX_ARGS) {
        extra_argc = (int)CP_QJS_TIMER_MAX_ARGS;
    }
    for (size_t i = 0; i < CP_QJS_MAX_TIMERS; i++) {
        if (!ec->timers[i].active) {
            uint32_t id = ++ec->next_timer_id;
            ec->timers[i].active = true;
            ec->timers[i].is_interval = is_interval;
            ec->timers[i].id = id;
            ec->timers[i].interval_ms = delay_ms > 0u ? delay_ms : 1u;
            ec->timers[i].due_ms = exec_now_ms(ec) + (uint64_t)delay_ms;
            ec->timers[i].callback = JS_DupValue(ctx, fn);
            ec->timers[i].argc = extra_argc;
            for (int a = 0; a < extra_argc; a++) {
                ec->timers[i].argv[a] = JS_DupValue(ctx, extra_argv[a]);
            }
            return JS_NewUint32(ctx, id);
        }
    }
    return JS_ThrowRangeError(ctx, "too many active timers");
}

static JSValue js_set_timeout(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    uint32_t ms = 0u;
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "setTimeout requires callback");
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!parse_timer_delay_ms(ctx, argv[1], &ms)) {
            return JS_ThrowRangeError(ctx, "invalid setTimeout delay (0..86400000ms)");
        }
    }
    int extra_argc = argc > 2 ? argc - 2 : 0;
    return register_timer(ctx, argv[0], ms, false, extra_argc, argc > 2 ? &argv[2] : NULL);
}

static JSValue js_set_interval(JSContext *ctx, JSValueConst this_val, int argc,
                               JSValueConst *argv) {
    (void)this_val;
    uint32_t ms = 10u;
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "setInterval requires callback");
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!parse_timer_delay_ms(ctx, argv[1], &ms)) {
            return JS_ThrowRangeError(ctx, "invalid setInterval delay (0..86400000ms)");
        }
    }
    int extra_argc = argc > 2 ? argc - 2 : 0;
    return register_timer(ctx, argv[0], ms, true, extra_argc, argc > 2 ? &argv[2] : NULL);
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
            free_timer_slot(ctx, &ec->timers[i]);
            break;
        }
    }
    return JS_UNDEFINED;
}

static JSValue js_sleep(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    uint32_t ms = 0u;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!parse_timer_delay_ms(ctx, argv[0], &ms)) {
            return JS_ThrowRangeError(ctx, "invalid sleep ms (0..86400000ms)");
        }
    }
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        return promise;
    }
    JSValue tid = register_timer(ctx, funcs[0], ms, false, 0, NULL);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    if (JS_IsException(tid)) {
        JS_FreeValue(ctx, promise);
        return tid;
    }
    JS_FreeValue(ctx, tid);
    return promise;
}

/* ---------- esp.* (esp_system / esp_heap_caps / esp_timer) ---------- */

static JSValue js_esp_info(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "board", JS_NewString(ctx, "cardputer-adv"));
    JS_SetPropertyStr(ctx, obj, "chip", JS_NewString(ctx, "esp32s3"));
    JS_SetPropertyStr(ctx, obj, "psram", JS_NewBool(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "screen", JS_NewString(ctx, screen_str(ec->world->screen)));
    JS_SetPropertyStr(ctx, obj, "extLcd", JS_NewBool(ctx, ec->world->ext_lcd ? 1 : 0));
    JS_SetPropertyStr(ctx, obj, "wifiOn", JS_NewBool(ctx, ec->world->wifi_on ? 1 : 0));
    JS_SetPropertyStr(ctx, obj, "guard", JS_NewString(ctx, guard_str(ec->world->guard)));
    JS_SetPropertyStr(ctx, obj, "dramModelKb", JS_NewInt32(ctx, cp_dram_used_kb(ec->world)));
    JS_SetPropertyStr(ctx, obj, "dramLimitKb", JS_NewInt32(ctx, CP_DRAM_LIMIT_KB));
    return obj;
}

static JSValue js_esp_heap(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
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
    JS_SetPropertyStr(ctx, obj, "free", JS_NewInt64(ctx, (int64_t)free_b));
    JS_SetPropertyStr(ctx, obj, "largest", JS_NewInt64(ctx, (int64_t)largest_b));
    return obj;
}

static JSValue js_esp_uptime_us(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
#ifdef ESP_PLATFORM
    if (!ec->opts.now_ms) {
        return JS_NewInt64(ctx, esp_timer_get_time());
    }
#endif
    return JS_NewInt64(ctx, (int64_t)(exec_now_ms(ec) * 1000ULL));
}

static JSValue js_esp_pins(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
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

static JSValue js_esp_battery(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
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

/* ---------- gpio.* (driver/gpio) ---------- */

static JSValue js_gpio_is_reserved(JSContext *ctx, JSValueConst this_val, int argc,
                                   JSValueConst *argv) {
    (void)this_val;
    int32_t pin = -1;
    if (argc < 1 || !strict_to_int32(ctx, argv[0], &pin)) {
        return JS_ThrowTypeError(ctx, "GPIO pin must be an integer");
    }
    if (pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    return JS_NewBool(ctx, cp_qjs_is_internal_pin((int)pin) ? 1 : 0);
}

static JSValue js_gpio_config(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    if (argc < 1 || !JS_IsObject(argv[0])) {
        return JS_ThrowTypeError(ctx, "gpio.config({ pin, mode, pullUp, pullDown }) expected");
    }
    int pin = -1;
    bool has_pin = false;
    if (!get_opt_strict_int(ctx, argv[0], "pin", -1, &pin, &has_pin)) {
        return JS_ThrowTypeError(ctx, "GPIO pin must be an integer");
    }
    if (!has_pin || pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    /* Guard check BEFORE mode parsing so reserved pins always report EACCES */
    cp_pin_kind_t kind = cp_qjs_is_internal_pin(pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d config blocked by guard", pin);
    }
    cp_gpio_cfg_t cfg = {pin, CP_GPIO_MODE_IN, false, false};
    JSValue mv = JS_GetPropertyStr(ctx, argv[0], "mode");
    if (!JS_IsUndefined(mv) && !JS_IsNull(mv)) {
        const char *mstr = JS_ToCString(ctx, mv);
        bool valid = true;
        if (mstr && strcmp(mstr, "in") == 0) {
            cfg.mode = CP_GPIO_MODE_IN;
        } else if (mstr && strcmp(mstr, "out") == 0) {
            cfg.mode = CP_GPIO_MODE_OUT;
        } else if (mstr && strcmp(mstr, "in_out") == 0) {
            cfg.mode = CP_GPIO_MODE_IN_OUT;
        } else if (mstr && strcmp(mstr, "disable") == 0) {
            cfg.mode = CP_GPIO_MODE_DISABLE;
        } else {
            valid = false;
        }
        if (mstr) {
            JS_FreeCString(ctx, mstr);
        }
        JS_FreeValue(ctx, mv);
        if (!valid) {
            return JS_ThrowRangeError(ctx, "mode must be in|out|in_out|disable");
        }
    } else {
        JS_FreeValue(ctx, mv);
    }
    cfg.pull_up = get_opt_bool(ctx, argv[0], "pullUp", false);
    cfg.pull_down = get_opt_bool(ctx, argv[0], "pullDown", false);

    bool ok = ec->opts.gpio_config ? ec->opts.gpio_config(&cfg, ec->opts.user) : true;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static JSValue js_gpio_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    if (argc < 1 || !strict_to_int32(ctx, argv[0], &pin)) {
        return JS_ThrowTypeError(ctx, "GPIO pin must be an integer");
    }
    if (pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d get blocked by guard", (int)pin);
    }
    int val = ec->opts.gpio_get ? ec->opts.gpio_get((int)pin, ec->opts.user) : 0;
    return JS_NewInt32(ctx, val);
}

static JSValue js_gpio_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    int32_t level = 0;
    if (argc < 2 || !strict_to_int32(ctx, argv[0], &pin)) {
        return JS_ThrowTypeError(ctx, "invalid gpio.set(pin, level)");
    }
    if (JS_IsBool(argv[1])) {
        level = JS_ToBool(ctx, argv[1]) > 0 ? 1 : 0;
    } else if (!strict_to_int32(ctx, argv[1], &level)) {
        return JS_ThrowTypeError(ctx, "gpio.set level must be integer or boolean");
    }
    if (pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d set blocked by guard", (int)pin);
    }
    if (ec->opts.gpio_set) {
        ec->opts.gpio_set((int)pin, level ? 1 : 0, ec->opts.user);
    }
    return JS_NewBool(ctx, 1);
}

/* ---------- ledc.* (driver/ledc) ---------- */

static JSValue js_ledc_timer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    if (argc < 1 || !JS_IsObject(argv[0])) {
        return JS_ThrowTypeError(ctx, "ledc.timer({ id, freqHz, bits }) expected");
    }
    int id = 0;
    int freq_hz = 50;
    int bits = 14;
    if (!get_opt_strict_int(ctx, argv[0], "id", 0, &id, NULL) ||
        !get_opt_strict_int(ctx, argv[0], "freqHz", 50, &freq_hz, NULL) ||
        !get_opt_strict_int(ctx, argv[0], "bits", 14, &bits, NULL)) {
        return JS_ThrowTypeError(ctx, "ledc.timer options must be integers");
    }
    if (id < 0 || id >= (int)CP_QJS_LEDC_MAX_TIMERS || freq_hz < 1 || freq_hz > 40000 || bits < 1 ||
        bits > 14) {
        return JS_ThrowRangeError(ctx, "invalid ledc.timer config");
    }
    cp_ledc_timer_cfg_t cfg = {
        .id = id,
        .freq_hz = (uint32_t)freq_hz,
        .duty_bits = (uint8_t)bits,
    };
    bool ok = ec->opts.ledc_timer ? ec->opts.ledc_timer(&cfg, ec->opts.user) : false;
    if (ok) {
        ec->ledc_timer_bits[cfg.id] = cfg.duty_bits;
    }
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static JSValue js_ledc_channel(JSContext *ctx, JSValueConst this_val, int argc,
                               JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    if (argc < 1 || !JS_IsObject(argv[0])) {
        return JS_ThrowTypeError(ctx, "ledc.channel({ id, timer, pin, duty }) expected");
    }
    int id = 0;
    bool has_id = false;
    if (!get_opt_strict_int(ctx, argv[0], "id", 0, &id, &has_id)) {
        return JS_ThrowTypeError(ctx, "ledc.channel id must be an integer");
    }
    if (!has_id) {
        bool has_ch = false;
        if (!get_opt_strict_int(ctx, argv[0], "channel", 0, &id, &has_ch)) {
            return JS_ThrowTypeError(ctx, "ledc.channel channel must be an integer");
        }
    }
    int timer = 0;
    int pin = -1;
    int duty = 0;
    bool has_pin = false;
    if (!get_opt_strict_int(ctx, argv[0], "timer", 0, &timer, NULL) ||
        !get_opt_strict_int(ctx, argv[0], "pin", -1, &pin, &has_pin) ||
        !get_opt_strict_int(ctx, argv[0], "duty", 0, &duty, NULL)) {
        return JS_ThrowTypeError(ctx, "ledc.channel options must be integers");
    }
    if (id < 0 || id >= (int)CP_QJS_LEDC_MAX_CHANNELS || timer < 0 ||
        timer >= (int)CP_QJS_LEDC_MAX_TIMERS || !has_pin || pin < 0 || pin > 48 || duty < 0) {
        return JS_ThrowRangeError(ctx, "invalid ledc.channel config");
    }
    uint8_t bits = ec->ledc_timer_bits[timer];
    uint32_t max_duty = (1u << bits) - 1u;
    if ((uint32_t)duty > max_duty) {
        return JS_ThrowRangeError(ctx, "ledc duty %d exceeds %u-bit max %u", duty, (unsigned)bits,
                                  (unsigned)max_duty);
    }
    cp_ledc_ch_cfg_t cfg = {
        .id = id,
        .timer = timer,
        .pin = pin,
        .duty = (uint32_t)duty,
    };
    cp_pin_kind_t kind = cp_qjs_is_internal_pin(cfg.pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d ledc.channel blocked by guard", cfg.pin);
    }
    bool ok = ec->opts.ledc_channel ? ec->opts.ledc_channel(&cfg, ec->opts.user) : false;
    if (ok) {
        ec->ledc_ch_pin[cfg.id] = cfg.pin;
        ec->ledc_ch_timer[cfg.id] = cfg.timer;
    }
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static JSValue js_ledc_set_duty(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t ch = -1;
    int32_t duty = 0;
    if (argc < 2 || !strict_to_int32(ctx, argv[0], &ch) || !strict_to_int32(ctx, argv[1], &duty)) {
        return JS_ThrowTypeError(ctx, "ledc.setDuty(ch, duty) requires integers");
    }
    if (ch < 0 || ch >= (int)CP_QJS_LEDC_MAX_CHANNELS || duty < 0) {
        return JS_ThrowRangeError(ctx, "invalid ledc.setDuty(ch, duty)");
    }
    int pin = ec->ledc_ch_pin[ch];
    if (pin < 0) {
        return JS_ThrowTypeError(ctx, "ledc channel %d not configured", (int)ch);
    }
    int timer = ec->ledc_ch_timer[ch];
    uint8_t bits = ec->ledc_timer_bits[timer];
    uint32_t max_duty = (1u << bits) - 1u;
    if ((uint32_t)duty > max_duty) {
        return JS_ThrowRangeError(ctx, "ledc duty %d exceeds %u-bit max %u", (int)duty,
                                  (unsigned)bits, (unsigned)max_duty);
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin(pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: ledc.setDuty blocked by guard");
    }
    bool ok = ec->opts.ledc_set_duty
                  ? ec->opts.ledc_set_duty((int)ch, (uint32_t)duty, ec->opts.user)
                  : false;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static JSValue js_ledc_get_duty(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t ch = -1;
    if (argc < 1 || !strict_to_int32(ctx, argv[0], &ch)) {
        return JS_ThrowTypeError(ctx, "ledc channel must be an integer");
    }
    if (ch < 0 || ch >= (int)CP_QJS_LEDC_MAX_CHANNELS) {
        return JS_ThrowRangeError(ctx, "invalid ledc channel");
    }
    uint32_t d = ec->opts.ledc_get_duty ? ec->opts.ledc_get_duty((int)ch, ec->opts.user) : 0u;
    return JS_NewUint32(ctx, d);
}

static JSValue js_ledc_stop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t ch = -1;
    int32_t idle = 0;
    if (argc < 1 || !strict_to_int32(ctx, argv[0], &ch)) {
        return JS_ThrowTypeError(ctx, "ledc channel must be an integer");
    }
    if (ch < 0 || ch >= (int)CP_QJS_LEDC_MAX_CHANNELS) {
        return JS_ThrowRangeError(ctx, "invalid ledc channel");
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_IsBool(argv[1])) {
            idle = JS_ToBool(ctx, argv[1]) > 0 ? 1 : 0;
        } else if (!strict_to_int32(ctx, argv[1], &idle)) {
            return JS_ThrowTypeError(ctx, "ledc.stop idle level must be integer or boolean");
        }
    }
    int pin = ec->ledc_ch_pin[ch];
    if (pin >= 0) {
        cp_pin_kind_t kind = cp_qjs_is_internal_pin(pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
        if (!check_and_record_pin(ec, kind, CP_PIN_OP_WRITE)) {
            return JS_ThrowTypeError(ctx, "EACCES: ledc.stop blocked by guard");
        }
    }
    bool ok = ec->opts.ledc_stop ? ec->opts.ledc_stop((int)ch, idle ? 1 : 0, ec->opts.user) : false;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

/* ---------- i2c.* (driver/i2c_master) ---------- */

static JSValue js_i2c_bus_probe(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv) {
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int port = get_opt_int(ctx, this_val, "port", 0);
    int32_t addr = 0;
    if (argc < 1 || !strict_to_int32(ctx, argv[0], &addr)) {
        return JS_ThrowTypeError(ctx, "I2C address must be an integer");
    }
    if (addr < 0x08 || addr > 0x77) {
        return JS_ThrowRangeError(ctx, "invalid I2C address[0x08..0x77]");
    }
    if (!check_and_record_pin(ec, CP_PIN_EXT, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.probe blocked by guard");
    }
    bool found =
        ec->opts.i2c_probe ? ec->opts.i2c_probe(port, (uint8_t)addr, ec->opts.user) : false;
    return JS_NewBool(ctx, found ? 1 : 0);
}

static JSValue js_i2c_bus_scan(JSContext *ctx, JSValueConst this_val, int argc,
                               JSValueConst *argv) {
    (void)argc;
    (void)argv;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int port = get_opt_int(ctx, this_val, "port", 0);
    if (!check_and_record_pin(ec, CP_PIN_EXT, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.scan blocked by guard");
    }
    JSValue arr = JS_NewArray(ctx);
    uint32_t idx = 0u;
    for (uint8_t a = 0x08u; a <= 0x77u; a++) {
        if (ec->opts.i2c_probe && ec->opts.i2c_probe(port, a, ec->opts.user)) {
            JS_SetPropertyUint32(ctx, arr, idx++, JS_NewInt32(ctx, (int)a));
        }
    }
    return arr;
}

static JSValue js_i2c_bus_tx(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int port = get_opt_int(ctx, this_val, "port", 0);
    int32_t addr = 0;
    if (argc < 2 || !strict_to_int32(ctx, argv[0], &addr)) {
        return JS_ThrowTypeError(ctx, "invalid bus.tx(addr, bytes)");
    }
    if (addr < 0x08 || addr > 0x77) {
        return JS_ThrowRangeError(ctx, "invalid bus.tx(addr, bytes)");
    }
    uint8_t buf[CP_QJS_I2C_MAX_XFER];
    int n = extract_bytes(ctx, argv[1], buf, sizeof(buf));
    if (n <= 0) {
        return JS_ThrowRangeError(ctx, "bus.tx bytes must be byte, Array, or Uint8Array[1..64]");
    }
    if (!check_and_record_pin(ec, CP_PIN_EXT, CP_PIN_OP_WRITE)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.tx blocked by guard");
    }
    bool ok = ec->opts.i2c_tx ? ec->opts.i2c_tx(port, (uint8_t)addr, buf, (size_t)n, ec->opts.user)
                              : false;
    return JS_NewBool(ctx, ok ? 1 : 0);
}

static JSValue js_i2c_bus_rx(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int port = get_opt_int(ctx, this_val, "port", 0);
    int32_t addr = 0;
    int32_t len = 0;
    if (argc < 2 || !strict_to_int32(ctx, argv[0], &addr) || !strict_to_int32(ctx, argv[1], &len)) {
        return JS_ThrowTypeError(ctx, "invalid bus.rx(addr, len[1..64])");
    }
    if (addr < 0x08 || addr > 0x77 || len < 1 || (size_t)len > CP_QJS_I2C_MAX_XFER) {
        return JS_ThrowRangeError(ctx, "invalid bus.rx(addr, len[1..64])");
    }
    if (!check_and_record_pin(ec, CP_PIN_EXT, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.rx blocked by guard");
    }
    uint8_t buf[CP_QJS_I2C_MAX_XFER];
    memset(buf, 0, sizeof(buf));
    int got = ec->opts.i2c_rx
                  ? ec->opts.i2c_rx(port, (uint8_t)addr, buf, (size_t)len, ec->opts.user)
                  : -1;
    if (got < 0) {
        return JS_ThrowInternalError(ctx, "i2c.rx I/O error");
    }
    return JS_NewUint8ArrayCopy(ctx, buf, (size_t)got);
}

static JSValue js_i2c_bus_txrx(JSContext *ctx, JSValueConst this_val, int argc,
                               JSValueConst *argv) {
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int port = get_opt_int(ctx, this_val, "port", 0);
    int32_t addr = 0;
    int32_t rx_len = 0;
    if (argc < 3 || !strict_to_int32(ctx, argv[0], &addr) ||
        !strict_to_int32(ctx, argv[2], &rx_len)) {
        return JS_ThrowTypeError(ctx, "invalid bus.txrx(addr, txBytes, rxLen[1..64])");
    }
    if (addr < 0x08 || addr > 0x77 || rx_len < 1 || (size_t)rx_len > CP_QJS_I2C_MAX_XFER) {
        return JS_ThrowRangeError(ctx, "invalid bus.txrx(addr, txBytes, rxLen[1..64])");
    }
    uint8_t tx[CP_QJS_I2C_MAX_XFER];
    int tx_n = extract_bytes(ctx, argv[1], tx, sizeof(tx));
    if (tx_n <= 0) {
        return JS_ThrowRangeError(ctx, "invalid txBytes");
    }
    if (!check_and_record_pin(ec, CP_PIN_EXT, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.txrx blocked by guard");
    }
    uint8_t rx[CP_QJS_I2C_MAX_XFER];
    memset(rx, 0, sizeof(rx));
    int got = ec->opts.i2c_txrx ? ec->opts.i2c_txrx(port, (uint8_t)addr, tx, (size_t)tx_n, rx,
                                                    (size_t)rx_len, ec->opts.user)
                                : -1;
    if (got < 0) {
        return JS_ThrowInternalError(ctx, "i2c.txrx I/O error");
    }
    return JS_NewUint8ArrayCopy(ctx, rx, (size_t)got);
}

static JSValue js_i2c_bus(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    cp_i2c_bus_cfg_t cfg = {.port = 0, .sda_pin = 2, .scl_pin = 1, .clk_hz = 400000u};
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsObject(argv[0])) {
            return JS_ThrowTypeError(ctx, "i2c.bus options must be an object");
        }
        int hz = 400000;
        if (!get_opt_strict_int(ctx, argv[0], "port", 0, &cfg.port, NULL) ||
            !get_opt_strict_int(ctx, argv[0], "sda", 2, &cfg.sda_pin, NULL) ||
            !get_opt_strict_int(ctx, argv[0], "scl", 1, &cfg.scl_pin, NULL) ||
            !get_opt_strict_int(ctx, argv[0], "hz", 400000, &hz, NULL)) {
            return JS_ThrowTypeError(ctx, "i2c.bus options must be integers");
        }
        if (hz < 1000 || hz > 1000000) {
            return JS_ThrowRangeError(ctx, "invalid i2c.bus hz[1000..1000000]");
        }
        cfg.clk_hz = (uint32_t)hz;
    }
    if (cfg.port < 0 || cfg.port > 1 || cfg.sda_pin < 0 || cfg.sda_pin > 48 || cfg.scl_pin < 0 ||
        cfg.scl_pin > 48 || cfg.sda_pin == cfg.scl_pin) {
        return JS_ThrowRangeError(ctx, "invalid i2c.bus({ port, sda, scl, hz })");
    }
    /* Guard BOTH SDA and SCL pins against internal bus collision */
    cp_pin_kind_t k_sda = cp_qjs_is_internal_pin(cfg.sda_pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    cp_pin_kind_t k_scl = cp_qjs_is_internal_pin(cfg.scl_pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, k_sda, CP_PIN_OP_READ) ||
        !check_and_record_pin(ec, k_scl, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: i2c.bus pins (%d,%d) blocked by guard", cfg.sda_pin,
                                 cfg.scl_pin);
    }
    if (ec->opts.i2c_bus_init && !ec->opts.i2c_bus_init(&cfg, ec->opts.user)) {
        return JS_ThrowInternalError(ctx, "i2c_new_master_bus failed");
    }
    ec->i2c_bus_ready[cfg.port] = true;

    JSValue bus = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, bus, "port", JS_NewInt32(ctx, cfg.port));
    JS_SetPropertyStr(ctx, bus, "sda", JS_NewInt32(ctx, cfg.sda_pin));
    JS_SetPropertyStr(ctx, bus, "scl", JS_NewInt32(ctx, cfg.scl_pin));
    JS_SetPropertyStr(ctx, bus, "hz", JS_NewUint32(ctx, cfg.clk_hz));
    JS_SetPropertyStr(ctx, bus, "probe", JS_NewCFunction(ctx, js_i2c_bus_probe, "probe", 1));
    JS_SetPropertyStr(ctx, bus, "scan", JS_NewCFunction(ctx, js_i2c_bus_scan, "scan", 0));
    JS_SetPropertyStr(ctx, bus, "tx", JS_NewCFunction(ctx, js_i2c_bus_tx, "tx", 2));
    JS_SetPropertyStr(ctx, bus, "rx", JS_NewCFunction(ctx, js_i2c_bus_rx, "rx", 2));
    JS_SetPropertyStr(ctx, bus, "txrx", JS_NewCFunction(ctx, js_i2c_bus_txrx, "txrx", 3));
    return bus;
}

/* ---------- adc.* (esp_adc/adc_oneshot) ---------- */

static JSValue js_adc_read_mv(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    if (argc < 1 || !strict_to_int32(ctx, argv[0], &pin)) {
        return JS_ThrowTypeError(ctx, "ADC pin must be an integer");
    }
    if (pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid ADC pin");
    }
    int atten = 12;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1])) {
            return JS_ThrowTypeError(ctx, "adc.readMv options must be an object");
        }
        if (!get_opt_strict_int(ctx, argv[1], "atten", 12, &atten, NULL)) {
            return JS_ThrowTypeError(ctx, "adc.readMv atten must be an integer");
        }
    }
    if (atten != 0 && atten != 2 && atten != 6 && atten != 12) {
        return JS_ThrowRangeError(ctx, "atten must be 0|2|6|12 dB");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin((int)pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    if (!check_and_record_pin(ec, kind, CP_PIN_OP_READ)) {
        return JS_ThrowTypeError(ctx, "EACCES: ADC GPIO%d read blocked by guard", (int)pin);
    }
    int mv = ec->opts.adc_read_mv ? ec->opts.adc_read_mv((int)pin, atten, ec->opts.user) : 0;
    return JS_NewInt32(ctx, mv);
}

/* Async helpers built cleanly on top of the ESP-IDF primitives + Promise/timers */
static const char ASYNC_HELPERS_JS[] =
    "gpio.waitEdge = async (pinOrOpts, edge = 'rising', timeoutMs = 500) => {"
    "  let pin = pinOrOpts;"
    "  if (pinOrOpts && typeof pinOrOpts === 'object') {"
    "    pin = pinOrOpts.pin;"
    "    edge = pinOrOpts.edge !== undefined ? pinOrOpts.edge : 'rising';"
    "    timeoutMs = pinOrOpts.timeoutMs !== undefined ? pinOrOpts.timeoutMs : 500;"
    "  }"
    "  if (edge !== 'rising' && edge !== 'falling' && edge !== 'any')"
    "    throw new RangeError('edge must be rising|falling|any');"
    "  if (typeof timeoutMs !== 'number' || !Number.isFinite(timeoutMs) || timeoutMs < 0)"
    "    throw new RangeError('invalid timeoutMs');"
    "  let prev = gpio.get(pin);"
    "  const end = esp.uptimeUs() + timeoutMs * 1000;"
    "  while (esp.uptimeUs() < end) {"
    "    await sleep(5);"
    "    const cur = gpio.get(pin);"
    "    if (cur !== prev) {"
    "      if (edge === 'any' || (edge === 'rising' && cur === 1) || (edge === 'falling' && cur "
    "=== 0)) return true;"
    "      prev = cur;"
    "    }"
    "  }"
    "  return false;"
    "};"
    "ledc.fade = async (chOrOpts, targetDuty, timeMs = 200) => {"
    "  let ch = chOrOpts;"
    "  if (chOrOpts && typeof chOrOpts === 'object') {"
    "    ch = chOrOpts.id !== undefined ? chOrOpts.id :"
    "         (chOrOpts.channel !== undefined ? chOrOpts.channel : chOrOpts.ch);"
    "    targetDuty = chOrOpts.duty !== undefined ? chOrOpts.duty : chOrOpts.targetDuty;"
    "    timeMs = chOrOpts.timeMs !== undefined ? chOrOpts.timeMs : 200;"
    "  }"
    "  if (typeof timeMs !== 'number' || !Number.isFinite(timeMs) || timeMs < 0)"
    "    throw new RangeError('invalid timeMs');"
    "  const start = ledc.getDuty(ch);"
    "  const steps = Math.max(1, Math.round(timeMs / 20));"
    "  const dt = Math.max(1, Math.round(timeMs / steps));"
    "  for (let i = 1; i <= steps; i++) {"
    "    ledc.setDuty(ch, Math.round(start + (targetDuty - start) * (i / steps)));"
    "    if (i < steps) await sleep(dt);"
    "  }"
    "  return true;"
    "};";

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
    JS_SetPropertyStr(ctx, console_obj, "info", JS_NewCFunction(ctx, js_print, "info", 1));
    JS_SetPropertyStr(ctx, console_obj, "warn", JS_NewCFunction(ctx, js_print, "warn", 1));
    JS_SetPropertyStr(ctx, console_obj, "error", JS_NewCFunction(ctx, js_print, "error", 1));
    JS_SetPropertyStr(ctx, global, "console", console_obj);

    JSValue esp_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, esp_obj, "info", JS_NewCFunction(ctx, js_esp_info, "info", 0));
    JS_SetPropertyStr(ctx, esp_obj, "heap", JS_NewCFunction(ctx, js_esp_heap, "heap", 0));
    JS_SetPropertyStr(ctx, esp_obj, "uptimeUs",
                      JS_NewCFunction(ctx, js_esp_uptime_us, "uptimeUs", 0));
    JS_SetPropertyStr(ctx, esp_obj, "pins", JS_NewCFunction(ctx, js_esp_pins, "pins", 0));
    JS_SetPropertyStr(ctx, esp_obj, "battery", JS_NewCFunction(ctx, js_esp_battery, "battery", 0));
    JS_SetPropertyStr(ctx, global, "esp", esp_obj);

    JSValue gpio_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, gpio_obj, "config", JS_NewCFunction(ctx, js_gpio_config, "config", 1));
    JS_SetPropertyStr(ctx, gpio_obj, "get", JS_NewCFunction(ctx, js_gpio_get, "get", 1));
    JS_SetPropertyStr(ctx, gpio_obj, "set", JS_NewCFunction(ctx, js_gpio_set, "set", 2));
    JS_SetPropertyStr(ctx, gpio_obj, "isReserved",
                      JS_NewCFunction(ctx, js_gpio_is_reserved, "isReserved", 1));
    JS_SetPropertyStr(ctx, global, "gpio", gpio_obj);

    JSValue ledc_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ledc_obj, "timer", JS_NewCFunction(ctx, js_ledc_timer, "timer", 1));
    JS_SetPropertyStr(ctx, ledc_obj, "channel",
                      JS_NewCFunction(ctx, js_ledc_channel, "channel", 1));
    JS_SetPropertyStr(ctx, ledc_obj, "setDuty",
                      JS_NewCFunction(ctx, js_ledc_set_duty, "setDuty", 2));
    JS_SetPropertyStr(ctx, ledc_obj, "getDuty",
                      JS_NewCFunction(ctx, js_ledc_get_duty, "getDuty", 1));
    JS_SetPropertyStr(ctx, ledc_obj, "stop", JS_NewCFunction(ctx, js_ledc_stop, "stop", 2));
    JS_SetPropertyStr(ctx, global, "ledc", ledc_obj);

    JSValue i2c_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, i2c_obj, "bus", JS_NewCFunction(ctx, js_i2c_bus, "bus", 1));
    JS_SetPropertyStr(ctx, global, "i2c", i2c_obj);

    JSValue adc_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, adc_obj, "readMv", JS_NewCFunction(ctx, js_adc_read_mv, "readMv", 2));
    JS_SetPropertyStr(ctx, global, "adc", adc_obj);

    JS_FreeValue(ctx, global);

    JSValue hv =
        JS_Eval(ctx, ASYNC_HELPERS_JS, strlen(ASYNC_HELPERS_JS), "<cp_qjs>", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(ctx, hv);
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
    if (JS_IsObject(val) && !JS_IsError(val) && !JS_IsFunction(ctx, val)) {
        JSValue jstr = JS_JSONStringify(ctx, val, JS_UNDEFINED, JS_UNDEFINED);
        if (!JS_IsException(jstr) && JS_IsString(jstr)) {
            const char *s = JS_ToCString(ctx, jstr);
            if (s) {
                snprintf(dst, dst_size, "%s", s);
                JS_FreeCString(ctx, s);
                JS_FreeValue(ctx, jstr);
                return;
            }
        }
        JS_FreeValue(ctx, jstr);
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
#ifdef ESP_PLATFORM
    atomic_init(&ec.wake_callback_done, false);
#endif
    ec.world = world;
    ec.out = out;
    for (size_t c = 0; c < CP_QJS_LEDC_MAX_CHANNELS; c++) {
        ec.ledc_ch_pin[c] = -1;
        ec.ledc_ch_timer[c] = 0;
    }
    for (size_t tm = 0; tm < CP_QJS_LEDC_MAX_TIMERS; tm++) {
        ec.ledc_timer_bits[tm] = 14u;
    }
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
            int due_idx = -1;
            for (size_t t = 0; t < CP_QJS_MAX_TIMERS; t++) {
                if (!ec.timers[t].active) {
                    continue;
                }
                if (ec.timers[t].due_ms <= now) {
                    if (due_idx < 0 || ec.timers[t].due_ms < ec.timers[due_idx].due_ms ||
                        (ec.timers[t].due_ms == ec.timers[due_idx].due_ms &&
                         ec.timers[t].id < ec.timers[due_idx].id)) {
                        due_idx = (int)t;
                    }
                } else if (ec.timers[t].due_ms < next_due) {
                    next_due = ec.timers[t].due_ms;
                }
            }
            if (due_idx >= 0) {
                cp_qjs_timer_t *tmr = &ec.timers[due_idx];
                JSValue cb = JS_DupValue(ctx, tmr->callback);
                int call_argc = tmr->argc;
                JSValue call_argv[CP_QJS_TIMER_MAX_ARGS];
                for (int a = 0; a < call_argc; a++) {
                    call_argv[a] = JS_DupValue(ctx, tmr->argv[a]);
                }
                if (tmr->is_interval) {
                    tmr->due_ms = now + (uint64_t)tmr->interval_ms;
                } else {
                    free_timer_slot(ctx, tmr);
                }
                JSValue cres =
                    JS_Call(ctx, cb, JS_UNDEFINED, call_argc, call_argc > 0 ? call_argv : NULL);
                JS_FreeValue(ctx, cb);
                for (int a = 0; a < call_argc; a++) {
                    JS_FreeValue(ctx, call_argv[a]);
                }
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
                /* Drain Promise microtasks after every single macrotask */
                continue;
            }
            if (next_due == UINT64_MAX) {
                break;
            }
            uint64_t wait_ms = next_due - now;
            if (now + wait_ms > ec.deadline_ms) {
                wait_ms = ec.deadline_ms - now;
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

#ifdef ESP_PLATFORM
    if (ec.wake_timer) {
        esp_timer_delete(ec.wake_timer);
        vSemaphoreDelete(ec.wake_signal);
    }
#endif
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
