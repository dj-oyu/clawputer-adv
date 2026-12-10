#include "cp_net.h"

#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_tls.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <string.h>

static bool s_net_inited = false;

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
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        return err;
    }
#endif
    s_net_inited = true;
    return ESP_OK;
}

esp_err_t cp_net_scan(cp_wifi_ap_t *out_aps, size_t max_aps, size_t *out_count) {
    if (!out_aps || max_aps == 0u || !out_count) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0u;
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
    wifi_scan_config_t sc = {0};
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK) {
        return err;
    }
    uint16_t num = (uint16_t)max_aps;
    wifi_ap_record_t *recs = (wifi_ap_record_t *)calloc(num, sizeof(wifi_ap_record_t));
    if (!recs) {
        return ESP_ERR_NO_MEM;
    }
    err = esp_wifi_scan_get_ap_records(&num, recs);
    if (err == ESP_OK) {
        for (uint16_t i = 0; i < num; i++) {
            snprintf(out_aps[i].ssid, sizeof(out_aps[i].ssid), "%s", (const char *)recs[i].ssid);
            out_aps[i].rssi = recs[i].rssi;
            out_aps[i].secured = (recs[i].authmode != WIFI_AUTH_OPEN);
        }
        *out_count = num;
    }
    free(recs);
    return err;
#endif
}

esp_err_t cp_net_connect(const char *ssid, const char *password) {
    if (!ssid || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
#ifdef CONFIG_CLAWPUTER_QEMU
    (void)password;
    return ESP_OK;
#else
    wifi_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf((char *)cfg.sta.ssid, sizeof(cfg.sta.ssid), "%s", ssid);
    if (password) {
        snprintf((char *)cfg.sta.password, sizeof(cfg.sta.password), "%s", password);
    }
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (err != ESP_OK) {
        return err;
    }
    return esp_wifi_connect();
#endif
}

esp_err_t cp_net_disconnect(void) {
#ifdef CONFIG_CLAWPUTER_QEMU
    return ESP_OK;
#else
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
