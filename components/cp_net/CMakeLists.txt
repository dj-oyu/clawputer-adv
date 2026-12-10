idf_component_register(
    SRCS "cp_net.c"
    INCLUDE_DIRS "include"
    REQUIRES cp_core esp_wifi esp_netif esp_event nvs_flash esp-tls mbedtls
)
