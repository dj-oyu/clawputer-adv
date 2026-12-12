idf_component_register(
    SRCS "cp_storage.c" "cp_storage_sd.c" "epub/epub.c"
    INCLUDE_DIRS "include" "epub"
    REQUIRES littlefs
    PRIV_REQUIRES esp_rom fatfs esp_driver_sdspi esp_driver_spi esp_driver_gpio sdmmc
)
