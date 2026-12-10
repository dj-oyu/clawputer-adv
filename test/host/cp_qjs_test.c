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

static void test_sys_info_pins_and_battery(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_NOTE,
                          "const i = sys.info(); const p = sys.pins(); const b = sys.battery();"
                          "[i.board, i.chip, i.psram, i.screen, i.guard, i.dramLimitKb,"
                          " p.ext.includes(1), p.reserved.lcd.includes(37), b.mv > 3000].join(',')",
                          NULL, &r);
    CHECK(ok, "sys.* eval must succeed");
    CHECK(strcmp(r.value, "cardputer-adv,esp32s3,false,note,EXT_ONLY,334,true,true,true") == 0,
          "sys.info/pins/battery must match Cardputer ADV specs");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_gpio_full_api_and_guard_policies(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    cp_qjs_result_t r;
    /* Stateful default sim backend: mode + write + toggle + read + analogRead + pwm + isReserved */
    bool ok = cp_qjs_eval(
        &w, CP_QJS_NOTE,
        "gpio.mode(1, 'out'); gpio.write(1, 1); const a = gpio.read(1);"
        "const b = gpio.toggle(1); const mv = gpio.analogRead(1);"
        "const pwmOk = gpio.pwm(2, 1000, 50);"
        "[a, b, mv >= 0 && mv <= 3300, pwmOk, gpio.isReserved(37), gpio.isReserved(1)].join(',')",
        NULL, &r);
    CHECK(ok, "full gpio API must succeed on ext pins under EXT_ONLY");
    CHECK(strcmp(r.value, "1,0,true,true,true,false") == 0, "gpio values must match");

    /* Internal pin mode/pwm/toggle MUST be blocked */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "gpio.pwm(37, 1000, 50)", NULL, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "gpio.pwm on internal LCD pin 37 blocked");

    /* Switch guard to READ_ONLY (via HOME settings): read & analogRead allowed, write/mode/pwm blocked */
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_GO_BACK, 0, 0}), "back to home");
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_SET_GUARD, (int)CP_GUARD_READ_ONLY, 0}), "set READ_ONLY");
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "re-open note");
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "gpio.read(1) >= 0 && gpio.analogRead(1) >= 0", NULL, &r);
    CHECK(ok && strcmp(r.value, "true") == 0, "READ_ONLY allows read and analogRead");
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "gpio.mode(1, 'out')", NULL, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "READ_ONLY blocks gpio.mode");

    /* Switch guard to LOCKED: even read blocked */
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_GO_BACK, 0, 0}), "back to home");
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_SET_GUARD, (int)CP_GUARD_LOCKED, 0}), "set LOCKED");
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "re-open note");
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "gpio.read(1)", NULL, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "LOCKED blocks gpio.read");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_i2c_scan_read_write_and_guard(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_NOTE,
                          "const devs = i2c.scan(0);"
                          "i2c.write(0x76, 0xF4, [0x27, 0xA0]);"
                          "const buf = i2c.read(0x76, 0xF4, 2);"
                          "[devs.length >= 2, buf instanceof Uint8Array, buf[0], buf[1]].join(',')",
                          NULL, &r);
    CHECK(ok, "i2c scan/write/read must succeed under EXT_ONLY");
    CHECK(strcmp(r.value, "true,true,39,160") == 0, "i2c readback must match written bytes");

    /* Under READ_ONLY, i2c.scan succeeds but i2c.write is blocked */
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_GO_BACK, 0, 0}), "back to home");
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_SET_GUARD, (int)CP_GUARD_READ_ONLY, 0}), "set READ_ONLY");
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "re-open note");
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "i2c.scan(0).length >= 2", NULL, &r);
    CHECK(ok && strcmp(r.value, "true") == 0, "READ_ONLY allows i2c.scan");
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "i2c.write(0x76, 0xF4, [1])", NULL, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "READ_ONLY blocks i2c.write");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static uint64_t mock_now_ms_virtual(void *user) {
    mock_hw_t *hw = (mock_hw_t *)user;
    return hw->fake_ms;
}

static void mock_sleep_ms_virtual(uint32_t ms, void *user) {
    mock_hw_t *hw = (mock_hw_t *)user;
    hw->fake_ms += ms;
}

static void test_promise_sleep_timers_and_pwm_us_pulse_in(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    mock_hw_t hw = {-1, -1, 0, 1000};
    cp_qjs_opts_t opts = {0};
    opts.now_ms = mock_now_ms_virtual;
    opts.sleep_ms = mock_sleep_ms_virtual;
    opts.timeout_ms = 2000u;
    opts.user = &hw;

    /* Async servo sweep using generic pwmUs + sleep + concurrent setInterval monitor + pulseIn */
    cp_qjs_result_t r;
    bool ok =
        cp_qjs_eval(&w, CP_QJS_NOTE,
                    "(async () => {"
                    "  const seen = [];"
                    "  const id = setInterval(() => { seen.push(gpio.pulseIn(1, 1, 30000)); }, 25);"
                    "  for (const us of [500, 1500, 2500]) {"
                    "    gpio.pwmUs(1, 50, us);"
                    "    await sleep(30);"
                    "  }"
                    "  clearInterval(id);"
                    "  return seen.join(',');"
                    "})()",
                    &opts, &r);
    CHECK(ok, "async pwmUs + sleep + setInterval + pulseIn must succeed");
    CHECK(strcmp(r.value, "500,1500,2500") == 0, "concurrent interval observed exact pulse widths");
    CHECK(w.qjs == CP_QJS_NONE, "VM freed after async completion");
    CHECK(cp_safety_ok(&w), "safety holds");

    /* Rejected Promise surfaces as error */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "Promise.reject(new Error('boom'))", &opts, &r);
    CHECK(!ok && strstr(r.error, "boom") != NULL, "rejected promise reports error");

    /* pwmUs on internal LCD pin 37 MUST be blocked */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "gpio.pwmUs(37, 50, 1500)", &opts, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "pwmUs on internal pin 37 blocked");
    CHECK(cp_safety_ok(&w), "safety holds");
}

int main(void) {
    printf("cp_qjs host tests (upstream QuickJS-ng v0.18.0):\n");
    RUN_TEST(test_basic_eval_and_zero_resident);
    RUN_TEST(test_replay_cells_share_bindings);
    RUN_TEST(test_exception_reports_failed_cell);
    RUN_TEST(test_gpio_guard_blocks_internal_pin_and_allows_ext);
    RUN_TEST(test_timeout_and_memory_limit);
    RUN_TEST(test_sys_info_pins_and_battery);
    RUN_TEST(test_gpio_full_api_and_guard_policies);
    RUN_TEST(test_i2c_scan_read_write_and_guard);
    RUN_TEST(test_promise_sleep_timers_and_pwm_us_pulse_in);
    printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
