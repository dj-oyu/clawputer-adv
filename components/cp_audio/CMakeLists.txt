idf_component_register(
    SRCS "cp_audio.c" "cp_audio_output.c"
    INCLUDE_DIRS "include"
    REQUIRES cp_core minimp3 opus
    PRIV_REQUIRES esp_driver_i2c esp_driver_i2s
)
