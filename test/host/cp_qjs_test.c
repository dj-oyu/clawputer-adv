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
    int last_set_pin;
    int last_set_val;
    int get_val;
    uint64_t fake_ms;
} mock_hw_t;

static int mock_gpio_get(int pin, void *user) {
    (void)pin;
    mock_hw_t *hw = (mock_hw_t *)user;
    return hw->get_val;
}

static void mock_gpio_set(int pin, int val, void *user) {
    mock_hw_t *hw = (mock_hw_t *)user;
    hw->last_set_pin = pin;
    hw->last_set_val = val;
    hw->get_val = val;
}

static uint64_t mock_now_ms_ticking(void *user) {
    mock_hw_t *hw = (mock_hw_t *)user;
    hw->fake_ms += 50u;
    return hw->fake_ms;
}

static uint64_t mock_now_ms_virtual(void *user) {
    mock_hw_t *hw = (mock_hw_t *)user;
    return hw->fake_ms;
}

static void mock_sleep_ms_virtual(uint32_t ms, void *user) {
    mock_hw_t *hw = (mock_hw_t *)user;
    hw->fake_ms += ms;
}

static void test_basic_eval_and_zero_resident(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_NOTE, "print('hi', 42); 1 + 2 * 3", NULL, &r);
    CHECK(ok, "eval must succeed");
    CHECK(strcmp(r.value, "7") == 0, "result value must be 7");
    CHECK(strcmp(r.stdout_buf, "hi 42\n") == 0, "stdout captured");
    CHECK(w.qjs == CP_QJS_NONE, "VM freed -> qjs owner back to NONE (0KB idle)");
    CHECK(cp_safety_ok(&w), "safety holds");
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
    CHECK(ok && strcmp(r.value, "42") == 0, "replay cells share bindings");
    CHECK(w.qjs == CP_QJS_NONE && cp_safety_ok(&w), "VM freed and safe");
}

static void test_exception_reports_failed_cell(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    const char *cells[] = {"const a = 1;", "undeclared_var + 1", "a + 2"};
    cp_qjs_result_t r;
    bool ok = cp_qjs_eval_cells(&w, CP_QJS_NOTE, cells, 3u, NULL, &r);
    CHECK(!ok && r.failed_cell == 1 && strstr(r.error, "ReferenceError") != NULL,
          "exception reports failed cell 1");
    CHECK(w.qjs == CP_QJS_NONE && w.notify == CP_NOTIFY_ERR && cp_safety_ok(&w), "safe after err");
}

static void test_esp_module_info_heap_pins_battery(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(
        &w, CP_QJS_NOTE,
        "const i = esp.info(); const h = esp.heap(); const p = esp.pins(); const b = esp.battery();"
        "[i.board, i.chip, i.psram, i.screen, i.guard, i.dramLimitKb,"
        " h.free > 0, h.largest > 0, esp.uptimeUs() >= 0,"
        " p.ext.includes(1), p.reserved.lcd.includes(37), b.mv > 3000].join(',')",
        NULL, &r);
    CHECK(ok, "esp.* eval must succeed");
    CHECK(strcmp(r.value,
                 "cardputer-adv,esp32s3,false,note,EXT_ONLY,334,true,true,true,true,true,true") ==
              0,
          "esp.* values must match Cardputer ADV");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_gpio_config_get_set_and_guard_policies(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_ZCLAW_START_TLS, 0, 0}), "start zclaw tls");

    mock_hw_t hw = {-1, -1, 0, 0};
    cp_qjs_opts_t opts = {0};
    opts.gpio_get = mock_gpio_get;
    opts.gpio_set = mock_gpio_set;
    opts.user = &hw;

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_AGENT,
                          "gpio.config({ pin: 1, mode: 'out' }); gpio.set(1, 1);"
                          "[gpio.get(1), gpio.isReserved(37), gpio.isReserved(1)].join(',')",
                          &opts, &r);
    CHECK(ok && strcmp(r.value, "1,true,false") == 0, "ext pin config/set/get works");
    CHECK(hw.last_set_pin == 1 && hw.last_set_val == 1, "gpio_set hook called");

    /* Internal LCD pin 37 MUST be blocked */
    ok = cp_qjs_eval(&w, CP_QJS_AGENT, "gpio.set(37, 1)", &opts, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "internal LCD pin 37 set blocked");
    CHECK(w.pin_blocked_count == 1 && hw.last_set_pin == 1, "hardware hook not called for pin 37");

    /* READ_ONLY allows gpio.get + adc.readMv, blocks gpio.config / gpio.set */
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_SET_GUARD, (int)CP_GUARD_READ_ONLY, 0}), "set READ_ONLY");
    ok = cp_qjs_eval(&w, CP_QJS_AGENT, "gpio.get(1) >= 0 && adc.readMv(1, { atten: 12 }) > 0",
                     &opts, &r);
    CHECK(ok && strcmp(r.value, "true") == 0, "READ_ONLY allows get & adc.readMv");
    ok = cp_qjs_eval(&w, CP_QJS_AGENT, "gpio.config({ pin: 1, mode: 'out' })", &opts, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "READ_ONLY blocks gpio.config");

    /* LOCKED blocks even gpio.get */
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_SET_GUARD, (int)CP_GUARD_LOCKED, 0}), "set LOCKED");
    ok = cp_qjs_eval(&w, CP_QJS_AGENT, "gpio.get(1)", &opts, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "LOCKED blocks gpio.get");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_ledc_multichannel_fade_and_wait_edge(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    mock_hw_t hw = {-1, -1, 0, 1000};
    cp_qjs_opts_t opts = {0};
    opts.now_ms = mock_now_ms_virtual;
    opts.sleep_ms = mock_sleep_ms_virtual;
    opts.timeout_ms = 2000u;
    opts.user = &hw;

    /* Two independent LEDC channels + async fade + concurrent waitEdge */
    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_NOTE,
                          "(async () => {"
                          "  ledc.timer({ id: 0, freqHz: 50, bits: 14 });"
                          "  ledc.channel({ id: 0, timer: 0, pin: 1, duty: 410 });"
                          "  ledc.channel({ id: 1, timer: 0, pin: 2, duty: 1200 });"
                          "  gpio.config({ pin: 3, mode: 'in_out' });"
                          "  gpio.set(3, 0);"
                          "  setTimeout(() => gpio.set(3, 1), 30);"
                          "  const [faded, edged] = await Promise.all(["
                          "    ledc.fade(0, 2048, 80),"
                          "    gpio.waitEdge(3, 'rising', 200)"
                          "  ]);"
                          "  return [faded, edged, ledc.getDuty(0), ledc.getDuty(1)].join(',');"
                          "})()",
                          &opts, &r);
    CHECK(ok, "ledc multi-channel fade + concurrent waitEdge must succeed");
    CHECK(strcmp(r.value, "true,true,2048,1200") == 0,
          "ch0 faded to 2048, ch1 preserved 1200, edge detected");

    /* Internal pin on ledc.channel MUST be blocked */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "ledc.channel({ id: 0, timer: 0, pin: 37, duty: 500 })",
                     &opts, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "ledc.channel on internal pin 37 blocked");
    CHECK(w.qjs == CP_QJS_NONE && cp_safety_ok(&w), "VM freed and safe");
}

static void test_i2c_master_bus_and_guard(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(
        &w, CP_QJS_NOTE,
        "const b = i2c.bus({ port: 0, sda: 2, scl: 1, hz: 400000 });"
        "const id = b.txrx(0x76, [0xD0], 1)[0];"
        "b.tx(0x76, [0xF4, 0x27, 0xA0]);"
        "const rb = b.txrx(0x76, [0xF4], 2);"
        "[b.probe(0x76), b.scan().length, id, rb instanceof Uint8Array, rb[0], rb[1]].join(',')",
        NULL, &r);
    CHECK(ok, "i2c.bus probe/scan/tx/txrx must succeed");
    CHECK(strcmp(r.value, "true,2,96,true,39,160") == 0, "BME280 id=0x60 (96) and readback match");

    /* Attempting to attach I2C bus to reserved LCD pin 37 MUST be blocked */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "i2c.bus({ port: 0, sda: 37, scl: 1 })", NULL, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "i2c.bus on reserved LCD pin 37 blocked");

    /* READ_ONLY allows probe/scan/txrx, blocks tx */
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_GO_BACK, 0, 0}), "back to home");
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_SET_GUARD, (int)CP_GUARD_READ_ONLY, 0}), "set READ_ONLY");
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "re-open note");
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "i2c.bus().probe(0x76)", NULL, &r);
    CHECK(ok && strcmp(r.value, "true") == 0, "READ_ONLY allows i2c.bus().probe");
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "i2c.bus().tx(0x76, [0xF4, 0x01])", NULL, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL, "READ_ONLY blocks i2c.bus().tx");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_timeout_and_memory_limit(void) {
    cp_world_t w;
    cp_init(&w);

    mock_hw_t hw = {-1, -1, 0, 1000};
    cp_qjs_opts_t opts = {0};
    opts.timeout_ms = 200u;
    opts.now_ms = mock_now_ms_ticking;
    opts.user = &hw;

    cp_qjs_result_t r;
    bool ok = cp_qjs_eval(&w, CP_QJS_PROBE, "while (true) {}", &opts, &r);
    CHECK(!ok && r.timed_out && strstr(r.error, "TimeoutError") != NULL, "infinite loop times out");

    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");
    cp_qjs_opts_t mem_opts = {0};
    mem_opts.mem_limit_bytes = CP_QJS_DEFAULT_MEM_LIMIT_BYTES;
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "new Uint8Array(512 * 1024)", &mem_opts, &r);
    CHECK(!ok && !r.ok, "runaway allocation fails under memory limit");
    CHECK(w.qjs == CP_QJS_NONE && cp_safety_ok(&w), "VM freed and safe");
}

static void test_footgun_regressions(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "enter note screen");

    mock_hw_t hw = {-1, -1, 0, 1000};
    cp_qjs_opts_t opts = {0};
    opts.now_ms = mock_now_ms_virtual;
    opts.sleep_ms = mock_sleep_ms_virtual;
    opts.timeout_ms = 2000u;
    opts.user = &hw;

    cp_qjs_result_t r;

    /* 1. Microtasks must drain between two simultaneous timers (T1, M1, T2) */
    bool ok = cp_qjs_eval(&w, CP_QJS_NOTE,
                          "new Promise(resolve => {"
                          "  const log = [];"
                          "  setTimeout(() => {"
                          "    log.push('T1');"
                          "    Promise.resolve().then(() => log.push('M1'));"
                          "  }, 10);"
                          "  setTimeout(() => {"
                          "    log.push('T2');"
                          "    resolve(log.join(','));"
                          "  }, 10);"
                          "})",
                          &opts, &r);
    CHECK(ok && strcmp(r.value, "T1,M1,T2") == 0,
          "microtasks must drain between simultaneous timers");

    /* 2. ledc.channel accepts 'channel' alias and enforces timer resolution duty max */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE,
                     "ledc.timer({ id: 0, freqHz: 1000, bits: 8 });"
                     "ledc.channel({ channel: 2, timer: 0, pin: 1, duty: 100 });"
                     "ledc.getDuty(2)",
                     &opts, &r);
    CHECK(ok && strcmp(r.value, "100") == 0, "ledc.channel accepts channel alias on 8-bit timer");

    ok = cp_qjs_eval(&w, CP_QJS_NOTE,
                     "ledc.timer({ id: 0, freqHz: 1000, bits: 8 });"
                     "ledc.channel({ channel: 2, timer: 0, pin: 1, duty: 100 });"
                     "ledc.setDuty(2, 300)",
                     &opts, &r);
    CHECK(!ok && strstr(r.error, "RangeError") != NULL,
          "ledc.setDuty > 255 on 8-bit timer throws RangeError");

    /* 3. setTimeout forwards extra args & setInterval(2**31) throws RangeError */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE,
                     "new Promise(resolve => setTimeout((a, b) => resolve(a + ':' + b), 10, 'hi', "
                     "42))",
                     &opts, &r);
    CHECK(ok && strcmp(r.value, "hi:42") == 0, "setTimeout forwards extra arguments");

    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "setInterval(() => {}, 2 ** 31)", &opts, &r);
    CHECK(!ok && strstr(r.error, "RangeError") != NULL,
          "setInterval(2**31) throws RangeError instead of int32 overflow");

    /* 4. Strict integer parsing (NaN/undefined rejected) & guard check before mode parse */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "adc.readMv(NaN)", &opts, &r);
    CHECK(!ok && strstr(r.error, "TypeError") != NULL, "adc.readMv(NaN) throws TypeError");

    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "adc.readMv(undefined)", &opts, &r);
    CHECK(!ok && strstr(r.error, "TypeError") != NULL, "adc.readMv(undefined) throws TypeError");

    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "gpio.config({ pin: 33, mode: 'output' })", &opts, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL,
          "gpio.config on reserved pin 33 throws EACCES even with invalid mode");

    /* 5. gpio.waitEdge & ledc.fade options-object forms + waitEdge guard check */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE,
                     "(async () => {"
                     "  ledc.timer({ id: 0, freqHz: 1000, bits: 8 });"
                     "  ledc.channel({ channel: 2, timer: 0, pin: 1, duty: 10 });"
                     "  gpio.config({ pin: 3, mode: 'in_out' });"
                     "  gpio.set(3, 0);"
                     "  setTimeout(() => gpio.set(3, 1), 20);"
                     "  const [edged, faded] = await Promise.all(["
                     "    gpio.waitEdge({ pin: 3, edge: 'rising', timeoutMs: 80 }),"
                     "    ledc.fade({ channel: 2, duty: 200, timeMs: 40 })"
                     "  ]);"
                     "  return [edged, faded, ledc.getDuty(2)].join(',');"
                     "})()",
                     &opts, &r);
    CHECK(ok && strcmp(r.value, "true,true,200") == 0,
          "gpio.waitEdge and ledc.fade options-object forms work");

    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "gpio.waitEdge(37)", &opts, &r);
    CHECK(!ok && strstr(r.error, "EACCES") != NULL,
          "gpio.waitEdge on reserved pin 37 rejects with EACCES");

    /* 6. console.info/warn/error exist and format objects as JSON */
    ok = cp_qjs_eval(&w, CP_QJS_NOTE, "console.error({ a: 1 }); console.warn([2, 3]); 'ok'", &opts,
                     &r);
    CHECK(ok && strcmp(r.value, "ok") == 0, "console.error/warn succeed");
    CHECK(strstr(r.stdout_buf, "{\"a\":1}") != NULL && strstr(r.stdout_buf, "[2,3]") != NULL,
          "console formats objects and arrays as JSON");
    CHECK(w.qjs == CP_QJS_NONE && cp_safety_ok(&w), "VM freed and safe");
}

int main(void) {
    printf("cp_qjs host tests (ESP-IDF translated JS APIs on QuickJS-ng v0.18.0):\n");
    RUN_TEST(test_basic_eval_and_zero_resident);
    RUN_TEST(test_replay_cells_share_bindings);
    RUN_TEST(test_exception_reports_failed_cell);
    RUN_TEST(test_esp_module_info_heap_pins_battery);
    RUN_TEST(test_gpio_config_get_set_and_guard_policies);
    RUN_TEST(test_ledc_multichannel_fade_and_wait_edge);
    RUN_TEST(test_i2c_master_bus_and_guard);
    RUN_TEST(test_timeout_and_memory_limit);
    RUN_TEST(test_footgun_regressions);
    printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
