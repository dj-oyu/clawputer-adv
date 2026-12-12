set(cp_main_sources "main.c" "cp_hw_monitor.c" "cp_wifi_menu.c" "cp_books.c" "cp_music.c" "cp_endpoint_menu.c")
if(NOT CONFIG_CLAWPUTER_QEMU)
    list(APPEND cp_main_sources "cp_keyboard.c")
endif()

idf_component_register(
    SRCS ${cp_main_sources}
    INCLUDE_DIRS "."
    REQUIRES cp_core cp_qjs cp_note cp_storage cp_ui cp_audio cp_net ime_core skk_core esp_timer esp_partition
    PRIV_REQUIRES esp_driver_uart esp_driver_usb_serial_jtag esp_app_format esp_driver_i2c esp_driver_gpio esp_adc nvs_flash
)

set(CP_JP_FONT "${CMAKE_CURRENT_SOURCE_DIR}/../assets/fonts/jp_sans.ttf")
if(NOT EXISTS "${CP_JP_FONT}")
    message(FATAL_ERROR "Required Japanese font missing: assets/fonts/jp_sans.ttf")
endif()
set(CP_JP_FONT_IMAGE "${CMAKE_BINARY_DIR}/jp_font.bin")
configure_file("${CP_JP_FONT}" "${CP_JP_FONT_IMAGE}" COPYONLY)
esptool_py_flash_to_partition(flash "jp_font" "${CP_JP_FONT_IMAGE}")

set(CP_SKK_DICT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../assets/dict")
set(CP_SKK_DICT "${CP_SKK_DICT_DIR}/skk_dict.bin")
if(NOT EXISTS "${CP_SKK_DICT}")
    set(CP_SKK_DICT "${CP_SKK_DICT_DIR}/SKK-JISYO.M.bin")
endif()
set(CP_SKK_DICT_IMAGE "${CMAKE_BINARY_DIR}/skk_dict.bin")
configure_file("${CP_SKK_DICT}" "${CP_SKK_DICT_IMAGE}" COPYONLY)
esptool_py_flash_to_partition(flash "skk_dict" "${CP_SKK_DICT_IMAGE}")

if(CONFIG_CLAWPUTER_QEMU)
    # ESP-IDF v6.2 rtc_clk_bbpll_add_consumer() polls I2C_MST_BBPLL_CAL_DONE,
    # which QEMU esp32s3 does not emulate. Wrap it to a no-op for QEMU builds only.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=rtc_clk_bbpll_add_consumer")
endif()
