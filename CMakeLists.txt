# For more information about build system see
# https://docs.espressif.com/projects/esp-idf/en/latest/api-guides/build-system.html
# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# Generate config.h from .env before components are processed
set(WEATHER_API_KEY "")
set(WEATHER_USER_AGENT "Frixos/1.0 github.com/artlogicike/frixos")
set(ARTLOGIC_SSID "")
set(ARTLOGIC_PASSWORD "")
set(DISABLE_AUTO_OTA 0)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.env")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/.env" ENV_LINES)
    foreach(LINE ${ENV_LINES})
        if(LINE MATCHES "^[ \t]*WEATHER_API_KEY[ \t]*=[ \t]*(.*)$")
            string(STRIP "${CMAKE_MATCH_1}" WEATHER_API_KEY)
            string(REGEX REPLACE "^[\"']|[\"']$" "" WEATHER_API_KEY "${WEATHER_API_KEY}")
        elseif(LINE MATCHES "^[ \t]*WEATHER_USER_AGENT[ \t]*=[ \t]*(.*)$")
            string(STRIP "${CMAKE_MATCH_1}" WEATHER_USER_AGENT)
            string(REGEX REPLACE "^[\"']|[\"']$" "" WEATHER_USER_AGENT "${WEATHER_USER_AGENT}")
        elseif(LINE MATCHES "^[ \t]*ARTLOGIC_SSID[ \t]*=[ \t]*(.*)$")
            string(STRIP "${CMAKE_MATCH_1}" ARTLOGIC_SSID)
            string(REGEX REPLACE "^[\"']|[\"']$" "" ARTLOGIC_SSID "${ARTLOGIC_SSID}")
        elseif(LINE MATCHES "^[ \t]*ARTLOGIC_PASSWORD[ \t]*=[ \t]*(.*)$")
            string(STRIP "${CMAKE_MATCH_1}" ARTLOGIC_PASSWORD)
            string(REGEX REPLACE "^[\"']|[\"']$" "" ARTLOGIC_PASSWORD "${ARTLOGIC_PASSWORD}")
        elseif(LINE MATCHES "^[ \t]*DISABLE_AUTO_OTA[ \t]*=[ \t]*(.*)$")
            string(STRIP "${CMAKE_MATCH_1}" DISABLE_AUTO_OTA)
        endif()
    endforeach()
endif()
# Anything but 1 keeps automatic OTA on (release builds must never set it).
if(DISABLE_AUTO_OTA STREQUAL "1")
    message(WARNING "DISABLE_AUTO_OTA=1: this build never checks for updates; do not publish it.")
else()
    set(DISABLE_AUTO_OTA 0)
endif()
if(NOT WEATHER_USER_AGENT)
    message(STATUS "WEATHER_USER_AGENT not set; met.no requires a unique UA. Falling back to default.")
    set(WEATHER_USER_AGENT "Frixos/1.0 github.com/artlogicike/frixos")
endif()
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/main/config.h.in
               ${CMAKE_CURRENT_SOURCE_DIR}/main/include/config.h @ONLY)

if(NOT DEFINED ENV{IDF_PATH} OR NOT EXISTS "$ENV{IDF_PATH}/tools/cmake/project.cmake")
    set(_idf_fallback "C:/Espressif/frameworks/esp-idf-v6.1")
    if(EXISTS "${_idf_fallback}/tools/cmake/project.cmake")
        set(ENV{IDF_PATH} "${_idf_fallback}")
        message(STATUS "IDF_PATH unset; using ${_idf_fallback}")
    endif()
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# LVGL includes CONFIG_LV_ASSERT_CUSTOM_INCLUDE from every source; only this dir
# is added globally so main/include's headers can't shadow other components'.
idf_build_set_property(COMPILE_OPTIONS "-I${CMAKE_CURRENT_SOURCE_DIR}/main/lv_assert" APPEND)
project(frixos)
# LittleFS since fw 70 (was spiffs_create_partition_image); same partition,
# factory images are now LittleFS-formatted. Edit spiffs_plain/; every build regenerates
# spiffs/ from it with web files gzipped, as OTA ships them (uncompressed it doesn't fit).
add_custom_target(compress_spiffs ALL
    COMMAND ${PYTHON} ${CMAKE_SOURCE_DIR}/tools/compress_spiffs.py
            ${CMAKE_SOURCE_DIR}/spiffs_plain ${CMAKE_SOURCE_DIR}/spiffs
    VERBATIM)
littlefs_create_partition_image(spiffs ./spiffs FLASH_IN_PROJECT DEPENDS compress_spiffs)

# Remove the idf_component_register call from here - it belongs only in component directories