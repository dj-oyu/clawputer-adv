idf_component_register(
    SRCS
        "cp_ui.c"
        "cp_ui_emu_panel.c"
    INCLUDE_DIRS "include"
    REQUIRES cp_core cp_note mu esp_lcd esp_partition ime_core
)
