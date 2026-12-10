# mu（MIT、dj-oyu）。dj-oyu/esp32s31-rss-signage の 1237b62 の components/mu_ttf を写し、StackChan で手を入れたもの（MU_PANEL_GRAM、字の関数）。mu の独立したリポジトリができるまでここで育てる
idf_component_register(SRCS "mu_ttf.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES heap)
