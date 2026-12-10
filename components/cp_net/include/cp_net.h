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
esp_err_t cp_net_scan(cp_wifi_ap_t *out_aps, size_t max_aps, size_t *out_count);
esp_err_t cp_net_connect(const char *ssid, const char *password);
esp_err_t cp_net_disconnect(void);

/* TLS probe/GET wrapped in cp_core ZCLAW_START_TLS / ZCLAW_FINISH_TLS lease. */
esp_err_t cp_net_tls_probe(cp_world_t *w, const char *host, uint16_t port);

#ifdef __cplusplus
}
#endif
