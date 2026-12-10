idf_component_register(
    SRCS "cp_qjs.c"
    INCLUDE_DIRS "include"
    REQUIRES cp_core quickjs-ng esp_timer
)
