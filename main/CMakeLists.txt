idf_component_register(SRCS "main.c" "sx1262.c" "bresser.c" "config.c" "weather.c" "bmp280.c"
                            "oled.c" "font5x7.c" "led.c" "button.c" "wifi.c" "portal.c" "dns.c"
                            "uploader.c" "display.c"
                       INCLUDE_DIRS "." "${CMAKE_CURRENT_BINARY_DIR}"
                       REQUIRES esp_driver_gpio esp_driver_spi esp_driver_i2c nvs_flash esp_wifi
                                esp_netif esp_event esp_http_server esp_http_client esp-tls
                                esp_timer lwip mdns app_update
                       EMBED_TXTFILES "web/index.html")

# Display/log strings are truncated on purpose.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)

# Generate env_defaults.h from the project's .env file (never committed).
set(ENV_FILE "${PROJECT_DIR}/.env")
set(ENV_KEYS WIFI_SSID WIFI_PASSWORD AWEKAS_URL AWEKAS_ID AWEKAS_KEY
             WUNDERGROUND_ID WUNDERGROUND_KEY WEB_USER WEB_PASSWORD)
foreach(k ${ENV_KEYS})
    set(ENV_VAL_${k} "")
endforeach()
if(EXISTS "${ENV_FILE}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ENV_FILE}")
    file(STRINGS "${ENV_FILE}" ENV_LINES)
    foreach(line ${ENV_LINES})
        if(line MATCHES "^[ \t]*([A-Za-z_][A-Za-z0-9_]*)[ \t]*=(.*)$")
            set(key "${CMAKE_MATCH_1}")
            string(STRIP "${CMAKE_MATCH_2}" val)
            if(val MATCHES "^\"(.*)\"$" OR val MATCHES "^'(.*)'$")
                set(val "${CMAKE_MATCH_1}")
            endif()
            set(ENV_VAL_${key} "${val}")
        endif()
    endforeach()
else()
    message(WARNING ".env not found: firmware will start without default credentials")
endif()
set(ENV_HEADER "// Generated from .env - do not edit, do not commit\n#pragma once\n")
foreach(k ${ENV_KEYS})
    string(REPLACE "\\" "\\\\" v "${ENV_VAL_${k}}")
    string(REPLACE "\"" "\\\"" v "${v}")
    string(APPEND ENV_HEADER "#define ENV_${k} \"${v}\"\n")
endforeach()
set(ENV_OUT "${CMAKE_CURRENT_BINARY_DIR}/env_defaults.h")
set(ENV_OLD "")
if(EXISTS "${ENV_OUT}")
    file(READ "${ENV_OUT}" ENV_OLD)
endif()
if(NOT ENV_OLD STREQUAL ENV_HEADER)
    file(WRITE "${ENV_OUT}" "${ENV_HEADER}")
endif()
