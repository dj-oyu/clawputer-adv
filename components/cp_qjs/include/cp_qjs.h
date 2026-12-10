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
#define CP_QJS_DEFAULT_MEM_LIMIT_BYTES (192u * 1024u)
#else
#define CP_QJS_DEFAULT_MEM_LIMIT_BYTES (64u * 1024u)
#endif
#define CP_QJS_DEFAULT_STACK_LIMIT_BYTES (16u * 1024u)
#define CP_QJS_DEFAULT_TIMEOUT_MS 500u
#define CP_QJS_MAX_VALUE_LEN 256u
#define CP_QJS_MAX_ERROR_LEN 256u
#define CP_QJS_MAX_STDOUT_LEN 512u

typedef uint64_t (*cp_qjs_now_ms_fn)(void *user);
typedef int (*cp_qjs_gpio_read_fn)(int pin, void *user);
typedef void (*cp_qjs_gpio_write_fn)(int pin, int value, void *user);

typedef struct {
    size_t mem_limit_bytes;   /* 0 -> CP_QJS_DEFAULT_MEM_LIMIT_BYTES */
    size_t stack_limit_bytes; /* 0 -> CP_QJS_DEFAULT_STACK_LIMIT_BYTES */
    uint32_t timeout_ms;      /* 0 -> CP_QJS_DEFAULT_TIMEOUT_MS */
    cp_qjs_now_ms_fn now_ms;  /* NULL -> built-in monotonic clock */
    cp_qjs_gpio_read_fn gpio_read;
    cp_qjs_gpio_write_fn gpio_write;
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
