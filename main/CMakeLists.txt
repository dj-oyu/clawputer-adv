idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES cp_core cp_qjs cp_note cp_storage cp_ui cp_audio cp_net ime_core skk_core esp_driver_uart esp_timer esp_partition
)

set(CP_JP_FONT "${CMAKE_CURRENT_SOURCE_DIR}/../assets/fonts/jp_sans.ttf")
if(EXISTS "${CP_JP_FONT}")
    esptool_py_flash_to_partition(flash "jp_font" "${CP_JP_FONT}")
endif()

if(CONFIG_CLAWPUTER_QEMU)
    # ESP-IDF v6.2 rtc_clk_bbpll_add_consumer() polls I2C_MST_BBPLL_CAL_DONE,
    # which QEMU esp32s3 does not emulate. Wrap it to a no-op for QEMU builds only.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=rtc_clk_bbpll_add_consumer")
endif()
