idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES cp_core cp_qjs cp_note cp_ui cp_audio cp_net ime_core skk_core esp_driver_uart esp_timer
)

if(CONFIG_CLAWPUTER_QEMU)
    # ESP-IDF v6.2 rtc_clk_bbpll_add_consumer() polls I2C_MST_BBPLL_CAL_DONE,
    # which QEMU esp32s3 does not emulate. Wrap it to a no-op for QEMU builds only.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=rtc_clk_bbpll_add_consumer")
endif()
