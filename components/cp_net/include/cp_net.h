#pragma once

#include "cp_core.h"

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secured;
} cp_wifi_ap_t;

esp_err_t cp_net_init(void);
esp_err_t cp_net_set_radio(bool on);
esp_err_t cp_net_scan(cp_wifi_ap_t *out_aps, size_t max_aps, size_t *out_count);
esp_err_t cp_net_scan_start(void);
esp_err_t cp_net_scan_poll(cp_wifi_ap_t *out_aps, size_t max_aps, size_t *out_count);
esp_err_t cp_net_connect(const char *ssid, const char *password);
esp_err_t cp_net_disconnect(void);
bool cp_net_connected(void);
bool cp_net_link_matches(const char *ssid);
bool cp_net_ip(char *out, size_t size);
void cp_net_time_sync(bool automatic);
bool cp_net_time_sync_active(void);

/* TLS probe/GET wrapped in cp_core ZCLAW_START_TLS / ZCLAW_FINISH_TLS lease. */
esp_err_t cp_net_tls_probe(cp_world_t *w, const char *host, uint16_t port);

#ifdef __cplusplus
}
#endif
