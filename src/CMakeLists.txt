# ESP-IDF reads this file in script mode first to collect dependencies.
if(NOT CMAKE_SCRIPT_MODE_FILE)
    set(setup_page "${CMAKE_CURRENT_SOURCE_DIR}/setup.html")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${setup_page}")
    file(READ "${setup_page}" setup_page_hex HEX)
    string(REGEX REPLACE "(..)" "0x\\1," setup_page_bytes "${setup_page_hex}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/setup_page.h"
         "static const char setup_page[] = { ${setup_page_bytes} };\n")
endif()

# Project Nayuki's MIT-licensed encoder bundled with the pinned ESP-IDF.
set(qr_dir "$ENV{IDF_PATH}/examples/common_components/qrcode")
idf_component_register(SRCS "release.c" "setup_screen.c" "${qr_dir}/qrcodegen.c" "main.c" "pattern.c" "tuning.c" "artwork.c" "spotify.c" "setup.c"
                       INCLUDE_DIRS "."
                       PRIV_INCLUDE_DIRS "${qr_dir}" "${CMAKE_CURRENT_BINARY_DIR}"
                       REQUIRES esp32_composite_video_lib
                       PRIV_REQUIRES app_update bootloader_support driver esp_event esp_http_client
                                     esp_http_server esp_netif esp_timer
                                     esp_wifi json lwip mbedtls mdns nvs_flash)
