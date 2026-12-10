idf_component_register(
    SRCS
        "cp_qjs.c"
        "cp_qjs_hw.c"
    INCLUDE_DIRS "include"
    REQUIRES cp_core quickjs-ng esp_timer esp_driver_gpio esp_driver_ledc
)
