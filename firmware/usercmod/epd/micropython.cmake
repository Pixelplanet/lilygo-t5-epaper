# micropython.cmake - USER_C_MODULES entry for the ED047TC1 e-paper driver.
#
# Compiles FastEPD 2.2.0 (C++, ESP32-S3 LCD i80 + DMA) together with our V2.4
# board glue (epd_v24.cpp) and the MicroPython binding (modepd.c).
#
# FastEPD needs the `esp_lcd` IDF component. It is added to the port's
# IDF_COMPONENTS list by a patch applied in build_epd_firmware.sh (it cannot be
# added from here because this file is not include()d during IDF's
# early-expansion pass, which is when the component dependency graph is built).
#
# NOTE: We must NOT target_link_libraries against idf:: targets here -- doing so
# re-evaluates those components' interface include dirs out of context and fails.
#
# The FastEPD sources are staged into ./fastepd/ by build_epd_firmware.sh.

add_library(usermod_epd INTERFACE)

target_sources(usermod_epd INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/modepd.c
    ${CMAKE_CURRENT_LIST_DIR}/epd_v24.cpp
    ${CMAKE_CURRENT_LIST_DIR}/fastepd/FastEPD.cpp
    ${CMAKE_CURRENT_LIST_DIR}/fastepd/Group5.cpp
)

target_include_directories(usermod_epd INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/fastepd
)

target_link_libraries(usermod INTERFACE usermod_epd)
