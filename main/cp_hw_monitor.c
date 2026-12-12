#include "cp_hw_monitor.h"
#include "cp_music.h"

#include "cp_qjs.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CONFIG_CLAWPUTER_QEMU
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#endif

static cp_ui_hardware_t view;
static uint64_t due[CP_HW_PROBE_COUNT];
static cp_qjs_result_t run_result;

void cp_hw_reset(void) {
    view = (cp_ui_hardware_t){.probes = {
                                  [CP_HW_ADC] = {.interval_s = 5},
                                  [CP_HW_I2C] = {.active = true, .interval_s = 10},
                                  [CP_HW_PIR] = {.interval_s = 3},
                              }};
    uint64_t now = (uint64_t)esp_timer_get_time() / 1000;
    for (unsigned i = 0; i < CP_HW_PROBE_COUNT; i++) {
        due[i] = now + (uint64_t)view.probes[i].interval_s * 1000;
    }
    cp_ui_sync_hardware(&view);
}

const cp_ui_hardware_t *cp_hw_state(void) { return &view; }

bool cp_hw_toggle(cp_world_t *world, unsigned probe, uint64_t now) {
    bool active = !view.probes[probe].active;
    if (!cp_apply(world, (cp_event_t){CP_EV_TOGGLE_PROBE, active, 0})) {
        return false;
    }
    view.probes[probe].active = active;
    if (probe == CP_HW_ADC) {
        view.adc_status = CP_HW_ADC_WAITING;
    }
    due[probe] = now;
    static const char *const names[] = {"GPIO1 PROBE", "I2C PROBE", "GPIO2 PROBE"};
    char message[20];
    snprintf(message, sizeof(message), "%s %s", names[probe], active ? "ON" : "OFF");
    cp_ui_notify(CP_NOTIFY_INFO, message);
    cp_ui_sync_hardware(&view);
    return true;
}

void cp_hw_legacy_disabled(const cp_world_t *world) {
    int named = 0;
    for (unsigned i = 0; i < CP_HW_PROBE_COUNT; i++) {
        named += view.probes[i].active;
    }
    if (named <= world->probes_active) {
        return;
    }
    for (int i = CP_HW_PROBE_COUNT - 1; i >= 0; i--) {
        if (view.probes[i].active) {
            view.probes[i].active = false;
            if (i == CP_HW_ADC) {
                view.adc_status = CP_HW_ADC_WAITING;
            }
            cp_ui_sync_hardware(&view);
            return;
        }
    }
}

bool cp_hw_key(cp_world_t *world, cp_key_t key, uint64_t now) {
    if (key == CP_KEY_ENTER) {
        return cp_hw_toggle(world, view.selected, now);
    }
    if (key != CP_KEY_UP && key != CP_KEY_DOWN) {
        return false;
    }
    unsigned step = key == CP_KEY_UP ? CP_HW_PROBE_COUNT - 1 : 1;
    view.selected = (view.selected + step) % CP_HW_PROBE_COUNT;
    cp_ui_sync_hardware(&view);
    return true;
}

#ifndef CONFIG_CLAWPUTER_QEMU
static int read_g1_mv(int pin, int atten_db, void *user) {
    (void)atten_db;
    (void)user;
    adc_unit_t unit_id;
    adc_channel_t channel;
    if (adc_oneshot_io_to_channel(pin, &unit_id, &channel) != ESP_OK) {
        return -1;
    }
    adc_oneshot_unit_handle_t unit;
    const adc_oneshot_unit_init_cfg_t unit_cfg = {.unit_id = unit_id};
    if (adc_oneshot_new_unit(&unit_cfg, &unit) != ESP_OK) {
        return -1;
    }
    const adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    const adc_cali_curve_fitting_config_t cal_cfg = {
        .unit_id = unit_id,
        .chan = channel,
        .atten = chan_cfg.atten,
        .bitwidth = chan_cfg.bitwidth,
    };
    int mv = -1;
    adc_cali_handle_t cal;
    int raw;
    if (adc_oneshot_config_channel(unit, channel, &chan_cfg) == ESP_OK &&
        adc_oneshot_read(unit, channel, &raw) == ESP_OK &&
        adc_cali_create_scheme_curve_fitting(&cal_cfg, &cal) == ESP_OK) {
        if (adc_cali_raw_to_voltage(cal, raw, &mv) != ESP_OK) {
            mv = -1;
        }
        adc_cali_delete_scheme_curve_fitting(cal);
    }
    adc_oneshot_del_unit(unit);
    return mv;
}

static int read_g2(int pin, void *user) {
    (void)user;
    return gpio_input_enable(pin) == ESP_OK ? gpio_get_level(pin) : -1;
}
#endif

enum { I2C_OLED = 0x3c, I2C_SENSOR = 0x76 };

static int probe_i2c_address(uint8_t address, void *user) {
    (void)user;
    if (address != I2C_OLED && address != I2C_SENSOR) {
        return -1;
    }
#ifdef CONFIG_CLAWPUTER_QEMU
    return 1;
#else
    i2c_master_bus_handle_t bus;
    if (i2c_master_get_bus_handle(I2C_NUM_0, &bus) != ESP_OK) {
        return -1;
    }
    esp_err_t reply = i2c_master_probe(bus, address, 5);
    return reply == ESP_OK ? 1 : reply == ESP_ERR_NOT_FOUND ? 0 : -1;
#endif
}

static const char *i2c_result(int mask) {
    static const char *const replies[] = {"NO DEVICE", "0X3C", "0X76", "0X3C,0X76"};
    return mask >= 0 && mask < 4 ? replies[mask] : "BUS ERROR";
}

static void publish_i2c(const char *result, int64_t start, bool manual) {
    cp_ui_probe_t *probe = &view.probes[CP_HW_I2C];
    bool changed = strcmp(probe->result, result) != 0;
    bool found = strncmp(result, "0X", 2) == 0;
    bool lost = strncmp(probe->result, "0X", 2) == 0 && !found;
    snprintf(probe->result, sizeof(probe->result), "%s", result);
    probe->elapsed_ms = (uint32_t)((esp_timer_get_time() - start) / 1000);
    cp_ui_sync_hardware(&view);
    bool failed = strcmp(result, "BLOCKED") == 0 || strcmp(result, "BUS ERROR") == 0;
    if (manual || (changed && (lost || failed))) {
        char message[26];
        snprintf(message, sizeof(message), "I2C: %s", result);
        cp_ui_notify(found ? CP_NOTIFY_OK : CP_NOTIFY_WARN, message);
    }
}

static void scan_probe(const cp_world_t *world) {
    int64_t start = esp_timer_get_time();
    if (!cp_pin_allowed(world->guard, CP_PIN_EXT, CP_PIN_OP_READ)) {
        publish_i2c("BLOCKED", start, false);
        return;
    }
    int oled = probe_i2c_address(I2C_OLED, NULL);
    int sensor = probe_i2c_address(I2C_SENSOR, NULL);
    publish_i2c(i2c_result(oled < 0 || sensor < 0 ? -1 : oled | (sensor << 1)), start, false);
}

bool cp_hw_scan_once(cp_world_t *world) {
    int64_t start = esp_timer_get_time();
    if (!cp_pin_allowed(world->guard, CP_PIN_EXT, CP_PIN_OP_READ)) {
        publish_i2c("BLOCKED", start, true);
        return false;
    }
    if (world->qjs != CP_QJS_NONE) {
        cp_ui_notify(CP_NOTIFY_WARN, "I2C: QUICKJS BUSY");
        return false;
    }
    const cp_qjs_opts_t opts = {.timeout_ms = 100, .i2c_diagnostic = probe_i2c_address};
    const char *script = "const oled = i2c.probeAddress(0x3c);"
                         "const sensor = i2c.probeAddress(0x76);"
                         "oled < 0 || sensor < 0 ? -1 : oled | (sensor << 1);";
    cp_music_prepare_qjs(world, CP_QJS_DIAGNOSTIC);
    cp_ui_prepare_qjs(world, CP_QJS_DIAGNOSTIC);
    bool ok = cp_qjs_eval(world, CP_QJS_DIAGNOSTIC, script, &opts, &run_result);
    int mask = ok ? atoi(run_result.value) : -1;
    publish_i2c(ok ? i2c_result(mask) : "SCAN FAILED", start, true);
    return ok && mask >= 0 && mask < 4;
}

static void record_guard_write(int pin, int level, void *user) {
    (void)pin;
    (void)level;
    bool *write_reached = user;
    *write_reached = true;
}

bool cp_hw_test_guard(cp_world_t *world) {
    if (world->qjs != CP_QJS_NONE) {
        view.guard_result = "QUICKJS BUSY";
        cp_ui_sync_hardware(&view);
        cp_ui_notify(CP_NOTIFY_WARN, view.guard_result);
        return false;
    }

    // A guard regression must never touch the real LCD or SD bus during the test.
    bool write_reached = false;
    const cp_qjs_opts_t opts = {
        .timeout_ms = 100,
        .gpio_set = record_guard_write,
        .user = &write_reached,
    };
    const char *script = "let denied = 0;"
                         "for (const pin of [37, 40]) {"
                         "  try { gpio.set(pin, 1); }"
                         "  catch (e) { if (!(e instanceof TypeError) ||"
                         "    !e.message.startsWith('EACCES:')) throw e; denied++; }"
                         "} denied === 2;";
    int blocked_before = world->pin_blocked_count;
    cp_music_prepare_qjs(world, CP_QJS_DIAGNOSTIC);
    cp_ui_prepare_qjs(world, CP_QJS_DIAGNOSTIC);
    bool ok = cp_qjs_eval(world, CP_QJS_DIAGNOSTIC, script, &opts, &run_result);
    bool pass = ok && strcmp(run_result.value, "true") == 0 && !write_reached &&
                world->pin_blocked_count - blocked_before == 2;
    view.guard_result = pass ? "LCD / SD LOCKED" : "GUARD FAILED";
    cp_ui_sync_hardware(&view);
    cp_ui_notify(pass ? CP_NOTIFY_OK : CP_NOTIFY_ERR, view.guard_result);
    return pass;
}

static void record_adc(bool ok, uint64_t now, const cp_ui_probe_t *probe) {
    char *end;
    unsigned long mv = strtoul(probe->result, &end, 10);
    if (!ok || end == probe->result || strcmp(end, " MV") != 0 || mv > UINT16_MAX) {
        view.adc_status = CP_HW_ADC_ERROR;
        return;
    }
    unsigned previous = (view.adc_next + CP_HW_ADC_HISTORY - 1) % CP_HW_ADC_HISTORY;
    uint32_t elapsed = (uint32_t)now - view.adc_history[previous].time_ms;
    bool joins_previous =
        view.adc_status == CP_HW_ADC_CURRENT && elapsed <= (unsigned)probe->interval_s * 1500u;
    view.adc_history[view.adc_next] =
        (cp_ui_adc_sample_t){(uint32_t)now, (uint16_t)mv, joins_previous};
    view.adc_next = (view.adc_next + 1u) % CP_HW_ADC_HISTORY;
    if (view.adc_count < CP_HW_ADC_HISTORY) {
        view.adc_count++;
    }
    view.adc_status = CP_HW_ADC_CURRENT;
}

void cp_hw_poll(cp_world_t *world, uint64_t now) {
    if (world->qjs != CP_QJS_NONE) {
        return;
    }
    for (unsigned i = 0; i < CP_HW_PROBE_COUNT; i++) {
        cp_ui_probe_t *probe = &view.probes[i];
        if (!probe->active || now < due[i]) {
            continue;
        }
        due[i] = now + (uint64_t)probe->interval_s * 1000;
        if (i == CP_HW_I2C) {
            scan_probe(world);
            return;
        }
        if (!cp_pin_allowed(world->guard, CP_PIN_EXT, CP_PIN_OP_READ)) {
            if (i == CP_HW_ADC) {
                view.adc_status = CP_HW_ADC_WAITING;
            }
            if (strcmp(probe->result, "BLOCKED") != 0) {
                cp_ui_notify(CP_NOTIFY_WARN, "PROBE BLOCKED BY GPIO GUARD");
            }
            snprintf(probe->result, sizeof(probe->result), "BLOCKED");
            probe->elapsed_ms = 0;
            cp_ui_sync_hardware(&view);
            return;
        }
        cp_qjs_opts_t opts = {.timeout_ms = 100};
#ifndef CONFIG_CLAWPUTER_QEMU
        opts.adc_read_mv = read_g1_mv;
        opts.gpio_get = read_g2;
#endif
        const char *script = i == CP_HW_ADC ? "let mv=adc.readMv(1); mv<0?'ADC ERROR':mv+' MV'"
                                            : "let v=gpio.get(2); v<0?'INPUT ERROR':v?'HIGH':'LOW'";
        cp_music_prepare_qjs(world, CP_QJS_PROBE);
        cp_ui_prepare_qjs(world, CP_QJS_PROBE);
        bool ok = cp_qjs_eval(world, CP_QJS_PROBE, script, &opts, &run_result);
        cp_music_sync(world);
        const char *result = ok ? run_result.value : "PROBE ERROR";
        bool read_error =
            !ok || strcmp(result, "ADC ERROR") == 0 || strcmp(result, "INPUT ERROR") == 0;
        if (read_error && strcmp(probe->result, result) != 0) {
            cp_ui_notify(CP_NOTIFY_ERR,
                         i == CP_HW_ADC ? "GPIO1 PROBE FAILED" : "GPIO2 PROBE FAILED");
        } else if (ok && i == CP_HW_PIR && probe->result[0] &&
                   strcmp(probe->result, run_result.value) != 0) {
            if (strcmp(run_result.value, "HIGH") == 0) {
                cp_ui_notify(CP_NOTIFY_INFO, "GPIO2 HIGH");
            } else if (strcmp(run_result.value, "LOW") == 0) {
                cp_ui_notify(CP_NOTIFY_INFO, "GPIO2 LOW");
            }
        }
        snprintf(probe->result, sizeof(probe->result), "%.19s", result);
        probe->elapsed_ms = run_result.elapsed_ms;
        if (i == CP_HW_ADC) {
            record_adc(ok, now, probe);
        }
        cp_ui_sync_hardware(&view);
        return;
    }
}
