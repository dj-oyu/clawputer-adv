cmake_minimum_required(VERSION 3.16)
# ESP Component Registry versions esp_lcd_touch 1.2.1 and littlefs 1.23.4.
# Keep these available in the Broker's offline source build.
set(EXTRA_COMPONENT_DIRS "third_party/esp_lcd_touch" "third_party/littlefs")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(clawputer)
