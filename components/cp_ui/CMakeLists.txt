set(cp_ui_sources "cp_ui.c" "cp_ui_avatar.c" "cp_ui_scene.c" "cp_ui_emu_panel.c" "cp_xmb.c")
if(NOT CONFIG_CLAWPUTER_QEMU)
    list(APPEND cp_ui_sources "cp_ui_cardputer.c" "cp_ui_msp2807.c")
    set(cp_ui_native_requires cp_storage esp_timer)
endif()

idf_component_register(
    SRCS ${cp_ui_sources}
    INCLUDE_DIRS "include"
    REQUIRES cp_core cp_note mu esp_lcd ime_core
    PRIV_REQUIRES cp_assets esp_driver_gpio esp_driver_spi esp_driver_mcpwm ${cp_ui_native_requires}
)

set_source_files_properties("cp_ui_avatar.c" PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
