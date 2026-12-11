# mu（MIT、dj-oyu）。dj-oyu/esp32s31-rss-signage の 1237b62 の components/mu を写し、StackChan で手を入れたもの（MU_PANEL_GRAM、字の関数）。mu の独立したリポジトリができるまでここで育てる
idf_component_register(SRCS "src/mu_core.c" "src/mu_disp.c" "src/mu_dma.c" "src/mu_draw.c" "src/mu_text.c"
                            "src/mu_pie.S"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES esp_lcd esp_lcd_touch
                       PRIV_REQUIRES mu_ttf esp_driver_dma esp_mm esp_timer esp_hal_lcd esp_hal_i2s heap hal soc freertos log
                       LDFRAGMENTS "linker.lf")

# Debug switches for src/mu_dma.c and src/mu_disp.c, e.g.
# idf.py -DMU_DMA_CHECK=1 build. They stay in the CMake cache: turn one off
# again with -DMU_DMA_CHECK=0. MU_DMA_PAIRS=1 and MU_COPY_CPU=1 copy the
# strips as the P4 and the S3 do.
foreach(opt MU_DMA_DIRECT MU_DMA_SYNC MU_DMA_TRACE MU_DMA_CHECK MU_DMA_PAIRS MU_COPY_CPU)
    if(DEFINED ${opt})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${opt}=${${opt}})
    endif()
endforeach()
