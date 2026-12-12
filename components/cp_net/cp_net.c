#include "cp_net.h"

#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_tls.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SCAN_IDLE, SCAN_RUNNING, SCAN_READY, SCAN_FAILED };
static bool s_net_inited = false;
static bool s_radio_on;
static atomic_int s_scan = SCAN_IDLE;
static atomic_bool s_connected;
static bool s_sntp_active;
#ifdef CONFIG_CLAWPUTER_QEMU
static char s_sim_ssid[33];
#endif

#ifndef CONFIG_CLAWPUTER_QEMU
static esp_netif_t *s_station;
static atomic_bool s_associated;

static void net_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        const wifi_event_sta_scan_done_t *done = data;
        int expected = SCAN_RUNNING;
        atomic_compare_exchange_strong(&s_scan, &expected,
                                       done->status == 0 ? SCAN_READY : SCAN_FAILED);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        atomic_store(&s_associated, true);
    } else if (base == WIFI_EVENT &&
               (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP)) {
        atomic_store(&s_associated, false);
        atomic_store(&s_connected, false);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        atomic_store(&s_connected, atomic_load(&s_associated));
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        atomic_store(&s_connected, false);
    }
}
#endif

esp_err_t cp_net_init(void) {
    if (s_net_inited) {
        return ESP_OK;
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

#ifndef CONFIG_CLAWPUTER_QEMU
    s_station = esp_netif_create_default_wifi_sta();
    if (!s_station) {
        return ESP_ERR_NO_MEM;
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, net_event, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, net_event, NULL);
    if (err != ESP_OK) {
        return err;
    }
#endif
    s_net_inited = true;
    return ESP_OK;
}

esp_err_t cp_net_set_radio(bool on) {
    if (!s_net_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (on == s_radio_on) {
        return ESP_OK;
    }
#ifndef CONFIG_CLAWPUTER_QEMU
    esp_err_t err = on ? esp_wifi_start() : esp_wifi_stop();
    if (err != ESP_OK) {
        return err;
    }
#endif
    s_radio_on = on;
    if (!on) {
        atomic_store(&s_scan, SCAN_IDLE);
        atomic_store(&s_connected, false);
    }
    return ESP_OK;
}

bool cp_net_connected(void) { return s_radio_on && atomic_load(&s_connected); }

bool cp_net_link_matches(const char *ssid) {
    if (!ssid || !cp_net_connected()) {
        return false;
    }
#ifdef CONFIG_CLAWPUTER_QEMU
    return strcmp(s_sim_ssid, ssid) == 0;
#else
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return false;
    }
    size_t length = strnlen((const char *)ap.ssid, sizeof(ap.ssid));
    return length == strlen(ssid) && memcmp(ap.ssid, ssid, length) == 0;
#endif
}

void cp_net_time_sync(bool automatic) {
    bool active = automatic && cp_net_connected();
    if (active == s_sntp_active) {
        return;
    }
#ifndef CONFIG_CLAWPUTER_QEMU
    if (active) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        config.wait_for_sync = false;
        if (esp_netif_sntp_init(&config) != ESP_OK) {
            return;
        }
    } else {
        esp_netif_sntp_deinit();
    }
#endif
    s_sntp_active = active;
}

bool cp_net_time_sync_active(void) { return s_sntp_active; }

bool cp_net_ip(char *out, size_t size) {
    if (!out || !size || !cp_net_connected()) {
        return false;
    }
#ifdef CONFIG_CLAWPUTER_QEMU
    int count = snprintf(out, size, "192.0.2.2");
#else
    esp_netif_ip_info_t ip;
    if (!s_station || esp_netif_get_ip_info(s_station, &ip) != ESP_OK || !ip.ip.addr) {
        return false;
    }
    int count = snprintf(out, size, IPSTR, IP2STR(&ip.ip));
#endif
    return count >= 0 && (size_t)count < size;
}

static esp_err_t scan_collect(cp_wifi_ap_t *out_aps, size_t max_aps, size_t *out_count) {
#ifdef CONFIG_CLAWPUTER_QEMU
    static const cp_wifi_ap_t SIM[] = {
        {"ClawLab-5G", -46, true},
        {"MakerSpace-2.4G", -62, true},
        {"M5-FieldAP", -74, false},
    };
    size_t n = sizeof(SIM) / sizeof(SIM[0]);
    if (n > max_aps) {
        n = max_aps;
    }
    memcpy(out_aps, SIM, n * sizeof(cp_wifi_ap_t));
    *out_count = n;
    return ESP_OK;
#else
    uint16_t num = (uint16_t)max_aps;
    wifi_ap_record_t *recs = (wifi_ap_record_t *)calloc(num, sizeof(wifi_ap_record_t));
    if (!recs) {
        esp_wifi_clear_ap_list();
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_wifi_scan_get_ap_records(&num, recs);
    if (err == ESP_OK) {
        for (uint16_t i = 0; i < num; i++) {
            snprintf(out_aps[i].ssid, sizeof(out_aps[i].ssid), "%s", (const char *)recs[i].ssid);
            out_aps[i].rssi = recs[i].rssi;
            out_aps[i].secured = (recs[i].authmode != WIFI_AUTH_OPEN);
        }
        *out_count = num;
    } else {
        esp_wifi_clear_ap_list();
    }
    free(recs);
    return err;
#endif
}

esp_err_t cp_net_scan(cp_wifi_ap_t *out_aps, size_t max_aps, size_t *out_count) {
    if (!out_aps || max_aps == 0 || max_aps > UINT16_MAX || !out_count) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0;
    if (!s_radio_on || atomic_load(&s_scan) != SCAN_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }
#ifndef CONFIG_CLAWPUTER_QEMU
    esp_err_t err = esp_wifi_scan_start(NULL, true);
    if (err != ESP_OK) {
        return err;
    }
#endif
    return scan_collect(out_aps, max_aps, out_count);
}

esp_err_t cp_net_scan_start(void) {
    if (!s_radio_on || atomic_load(&s_scan) != SCAN_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }
#ifdef CONFIG_CLAWPUTER_QEMU
    atomic_store(&s_scan, SCAN_READY);
#else
    atomic_store(&s_scan, SCAN_RUNNING);
    esp_err_t err = esp_wifi_scan_start(NULL, false);
    if (err != ESP_OK) {
        atomic_store(&s_scan, SCAN_IDLE);
        return err;
    }
#endif
    return ESP_OK;
}

esp_err_t cp_net_scan_poll(cp_wifi_ap_t *out_aps, size_t max_aps, size_t *out_count) {
    if (!out_aps || max_aps == 0 || max_aps > UINT16_MAX || !out_count) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0;
    int scan = atomic_load(&s_scan);
    if (scan == SCAN_IDLE || scan == SCAN_RUNNING) {
        return ESP_ERR_NOT_FINISHED;
    }
    atomic_store(&s_scan, SCAN_IDLE);
    if (scan == SCAN_FAILED) {
#ifndef CONFIG_CLAWPUTER_QEMU
        esp_wifi_clear_ap_list();
#endif
        return ESP_FAIL;
    }
    return scan_collect(out_aps, max_aps, out_count);
}

esp_err_t cp_net_connect(const char *ssid, const char *password) {
    size_t ssid_len = ssid ? strlen(ssid) : 0;
    size_t pass_len = password ? strlen(password) : 0;
    if (!ssid_len || ssid_len > 32 || pass_len > 64) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_radio_on || atomic_load(&s_scan) != SCAN_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }
#ifdef CONFIG_CLAWPUTER_QEMU
    memcpy(s_sim_ssid, ssid, ssid_len + 1);
    atomic_store(&s_connected, true);
    return ESP_OK;
#else
    esp_err_t err = esp_wifi_disconnect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_CONNECT) {
        return err;
    }
    atomic_store(&s_associated, false);
    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, ssid, ssid_len);
    if (pass_len) {
        memcpy(cfg.sta.password, password, pass_len);
        cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    }
    atomic_store(&s_connected, false);
    err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    explicit_bzero(cfg.sta.password, sizeof(cfg.sta.password));
    if (err != ESP_OK) {
        return err;
    }
    return esp_wifi_connect();
#endif
}

esp_err_t cp_net_disconnect(void) {
    atomic_store(&s_connected, false);
#ifdef CONFIG_CLAWPUTER_QEMU
    return ESP_OK;
#else
    atomic_store(&s_associated, false);
    return esp_wifi_disconnect();
#endif
}

esp_err_t cp_net_tls_probe(cp_world_t *w, const char *host, uint16_t port) {
    if (!w || !host || port == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    cp_event_t start_ev = {CP_EV_ZCLAW_START_TLS, 0, 0};
    if (!cp_apply(w, start_ev)) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_tls_cfg_t cfg = {
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 5000,
    };
    esp_tls_t *tls = esp_tls_init();
    esp_err_t err = ESP_FAIL;
    if (tls) {
        int rc = esp_tls_conn_new_sync(host, (int)strlen(host), (int)port, &cfg, tls);
        err = (rc == 1) ? ESP_OK : ESP_FAIL;
        esp_tls_conn_destroy(tls);
    }

    cp_event_t fin_ev = {CP_EV_ZCLAW_FINISH_TLS, 0, 0};
    cp_apply(w, fin_ev);
    return err;
}
