#include "cp_core.h"
#include "cp_qjs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg));                    \
            g_fail++;                                                                              \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define RUN_TEST(fn)                                                                               \
    do {                                                                                           \
        int before = g_fail;                                                                       \
        fn();                                                                                      \
        if (g_fail == before) {                                                                    \
            printf("  [PASS] %s\n", #fn);                                                          \
            g_pass++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    int last_write_pin;
    int last_write_val;
    int read_val;
    uint64_t fake_ms;
} mock_hw_t;

static int mock_gpio_read(int pin, void *user) {
    (void)pin;
    mock_hw_t *hw = (mock_hw_t *)user;
    return hw->read_val;
}

static void mock_gpio_write(int pin, int val, void *user) {
    mock_hw_t *hw = (mock_hw_t *)user;
    hw->last_write_pin = pin;
    hw->last_write_val = val;
}

static uint64_t mock_now_ms_ticking(void *user) {
    mock_hw_t *hw = (mock_hw_t *)user;
    hw->fake_ms += 50u;
    return hw->fake_ms;
}

static void test_basic_eval_and_zero_resident(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_NOTE, "print('hi', 42); 1 + 2 * 3", NULL, &r);
    if (!ok) {
        fprintf(stderr, "    error=%s mem=%zu\n", r.error, r.mem_used_bytes);
    }
    CHECK(ok, "eval must succeed");
    CHECK(r.ok && !r.rejected_by_core && !r.timed_out, "result flags ok");
    CHECK(strcmp(r.value, "7") == 0, "result value must be 7");
    CHECK(strcmp(r.stdout_buf, "hi 42\n") == 0, "stdout captured");
    CHECK(w.qjs == CP_QJS_NONE, "VM freed -> qjs owner back to NONE (0KB idle)");
    CHECK(cp_safety_ok(&w), "safety holds after eval");
}

static void test_replay_cells_share_bindings(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    const char *cells[] = {
        "const base = 10; function twice(n) { return n * 2; }",
        "let acc = twice(base) + 5;",
        "acc + 17",
    };
    cp_qjs_result_t r;
    bool ok = cp_qjs_eval_cells(&w, CP_QJS_NOTE, cells, 3u, NULL, &r);
    CHECK(ok, "replay eval must succeed");
    CHECK(strcmp(r.value, "42") == 0, "cell 2 must see bindings from cell 0 and 1");
    CHECK(w.qjs == CP_QJS_NONE, "VM freed after replay");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_exception_reports_failed_cell(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    const char *cells[] = {
        "const a = 1;",
        "undeclared_var + 1",
        "a + 2",
    };
    cp_qjs_result_t r;
    bool ok = cp_qjs_eval_cells(&w, CP_QJS_NOTE, cells, 3u, NULL, &r);
    CHECK(!ok && !r.ok, "exception must fail");
    CHECK(r.failed_cell == 1, "failed_cell must be 1");
    CHECK(strstr(r.error, "ReferenceError") != NULL, "error must include ReferenceError");
    CHECK(w.qjs == CP_QJS_NONE, "VM still freed on exception");
    CHECK(w.notify == CP_NOTIFY_ERR, "notify level set to ERR");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_gpio_guard_blocks_internal_pin_and_allows_ext(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_ZCLAW_START_TLS, 0, 0}), "start zclaw tls");

    mock_hw_t hw = {-1, -1, 1, 0};
    cp_qjs_opts_t opts = {0};
    opts.gpio_read = mock_gpio_read;
    opts.gpio_write = mock_gpio_write;
    opts.user = &hw;

    /* External pin write allowed under EXT_ONLY */
    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_AGENT, "gpio.write(1, 1); gpio.read(1)", &opts, &r);
    CHECK(ok, "ext pin write+read must succeed under EXT_ONLY");
    CHECK(hw.last_write_pin == 1 && hw.last_write_val == 1, "gpio_write hook invoked");
    CHECK(strcmp(r.value, "1") == 0, "gpio.read returned 1");
    CHECK(w.pin_blocked_count == 0, "no pin blocked yet");

    /* Internal LCD pin 37 write MUST be blocked by cp_core guard */
    ok = cp_qjs_eval(&w, CP_QJS_AGENT, "gpio.write(37, 1)", &opts, &r);
    CHECK(!ok && !r.ok, "internal LCD pin 37 write must throw");
    CHECK(strstr(r.error, "EACCES") != NULL, "error must report EACCES");
    CHECK(w.pin_blocked_count == 1, "pin_blocked_count incremented");
    CHECK(hw.last_write_pin == 1, "hardware write hook NOT called for pin 37");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_timeout_and_memory_limit(void) {
    cp_world_t w;
    cp_init(&w);

    /* Deterministic timeout via fake clock */
    mock_hw_t hw = {-1, -1, 0, 1000};
    cp_qjs_opts_t opts = {0};
    opts.timeout_ms = 200u;
    opts.now_ms = mock_now_ms_ticking;
    opts.user = &hw;

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_PROBE, "while (true) {}", &opts, &r);
    CHECK(!ok && r.timed_out, "infinite loop must trigger timeout");
    CHECK(strstr(r.error, "TimeoutError") != NULL, "error must mention TimeoutError");
    CHECK(w.qjs == CP_QJS_NONE, "VM freed after timeout");

    /* Memory limit stops runaway allocation */
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");
    cp_qjs_opts_t mem_opts = {0};
    mem_opts.mem_limit_bytes = CP_QJS_DEFAULT_MEM_LIMIT_BYTES;
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "new Uint8Array(512 * 1024)", &mem_opts, &r);
    CHECK(!ok && !r.ok, "runaway allocation must fail under memory limit");
    CHECK(w.qjs == CP_QJS_NONE, "VM freed after OOM");
    CHECK(cp_safety_ok(&w), "safety holds");
}

int main(void) {
    printf("cp_qjs host tests (upstream QuickJS-ng v0.18.0):\n");
    RUN_TEST(test_basic_eval_and_zero_resident);
    RUN_TEST(test_replay_cells_share_bindings);
    RUN_TEST(test_exception_reports_failed_cell);
    RUN_TEST(test_gpio_guard_blocks_internal_pin_and_allows_ext);
    RUN_TEST(test_timeout_and_memory_limit);
    printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
