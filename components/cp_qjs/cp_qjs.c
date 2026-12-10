#include "cp_qjs.h"

#include "quickjs.h"

#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_timer.h"
#else
#include <time.h>
#endif

typedef struct {
    cp_world_t *world;
    cp_qjs_opts_t opts;
    cp_qjs_result_t *out;
    uint64_t start_ms;
    uint64_t deadline_ms;
    bool timed_out;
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
    if (exec_now_ms(ec) >= ec->deadline_ms) {
        ec->timed_out = true;
        return 1;
    }
    return 0;
}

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

static JSValue js_gpio_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    cp_qjs_exec_ctx_t *ec = (cp_qjs_exec_ctx_t *)JS_GetContextOpaque(ctx);
    int32_t pin = -1;
    if (argc < 1 || JS_ToInt32(ctx, &pin, argv[0]) != 0 || pin < 0 || pin > 48) {
        return JS_ThrowRangeError(ctx, "invalid GPIO pin");
    }
    cp_pin_kind_t kind = cp_qjs_is_internal_pin(pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    bool allowed = cp_pin_allowed(ec->world->guard, kind, CP_PIN_OP_READ);
    cp_event_t ev = {CP_EV_ATTEMPT_PIN, (int)kind, (int)CP_PIN_OP_READ};
    cp_apply(ec->world, ev);
    if (!allowed) {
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
    cp_pin_kind_t kind = cp_qjs_is_internal_pin(pin) ? CP_PIN_INTERNAL : CP_PIN_EXT;
    bool allowed = cp_pin_allowed(ec->world->guard, kind, CP_PIN_OP_WRITE);
    cp_event_t ev = {CP_EV_ATTEMPT_PIN, (int)kind, (int)CP_PIN_OP_WRITE};
    cp_apply(ec->world, ev);
    if (!allowed) {
        return JS_ThrowTypeError(ctx, "EACCES: GPIO%d write blocked by guard", (int)pin);
    }
    if (ec->opts.gpio_write) {
        ec->opts.gpio_write((int)pin, val ? 1 : 0, ec->opts.user);
    }
    return JS_NewBool(ctx, 1);
}

static void install_sandbox_globals(JSContext *ctx) {
    JSValue global = JS_GetGlobalObject(ctx);

    JS_SetPropertyStr(ctx, global, "print", JS_NewCFunction(ctx, js_print, "print", 1));

    JSValue console_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console_obj, "log", JS_NewCFunction(ctx, js_print, "log", 1));
    JS_SetPropertyStr(ctx, global, "console", console_obj);

    JSValue gpio_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, gpio_obj, "read", JS_NewCFunction(ctx, js_gpio_read, "read", 1));
    JS_SetPropertyStr(ctx, gpio_obj, "write", JS_NewCFunction(ctx, js_gpio_write, "write", 2));
    JS_SetPropertyStr(ctx, global, "gpio", gpio_obj);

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
        JS_AddIntrinsicMapSet(ctx) < 0 || JS_AddIntrinsicTypedArrays(ctx) < 0) {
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
            } else {
                copy_js_value_str(ctx, exc, out->error, sizeof(out->error));
            }
            JS_FreeValue(ctx, exc);
            JS_FreeValue(ctx, val);
            break;
        }
        if (i + 1u == count) {
            copy_js_value_str(ctx, val, out->value, sizeof(out->value));
        }
        JS_FreeValue(ctx, val);
    }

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
