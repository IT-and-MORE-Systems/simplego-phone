# SimpleGo - Native SimpleX SMP Client for ESP32
# Part of the Sentinel Secure Messenger Suite
#
# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)

# The device is chosen by its defaults file, devices/<board>/sdkconfig.defaults:
# it sets the Kconfig choice SIMPLEGO_DEVICE, the target (CONFIG_IDF_TARGET)
# and the partition table. Without SDKCONFIG_DEFAULTS the build is for the
# SimpleGo Phone (ESP32-P4). See docs/ADDING_NEW_DEVICE.md.
if(NOT SDKCONFIG_DEFAULTS AND NOT DEFINED ENV{SDKCONFIG_DEFAULTS})
    set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/devices/esp32p4_jc4880/sdkconfig.defaults")
endif()

# The ESP32-P4 boards share settings: before a board's
# devices/esp32p4_<board>/sdkconfig.defaults (and .devtor) goes the file of
# the same name in devices/esp32p4_common, so the board's own values win.
set(_sg_given "${SDKCONFIG_DEFAULTS}")
if(NOT _sg_given)
    set(_sg_given "$ENV{SDKCONFIG_DEFAULTS}")
endif()
set(_sg_list "")
foreach(_f IN LISTS _sg_given)
    string(REPLACE "\\" "/" _p "${_f}")
    if(_p MATCHES "devices/esp32p4_([a-z0-9]+)/(sdkconfig\\.defaults(\\.[a-z]+)?)$" AND NOT CMAKE_MATCH_1 STREQUAL "common")
        set(_c "${CMAKE_CURRENT_LIST_DIR}/devices/esp32p4_common/${CMAKE_MATCH_2}")
        if(EXISTS "${_c}" AND NOT _c IN_LIST _sg_list)
            list(APPEND _sg_list "${_c}")
        endif()
    endif()
    list(APPEND _sg_list "${_p}")
endforeach()
set(SDKCONFIG_DEFAULTS "${_sg_list}")

# Include ESP-IDF CMake functions
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Component versions of the ESP32-P4 boards are locked in one shared lock file.
if(IDF_TARGET STREQUAL "esp32p4")
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/devices/esp32p4_common/dependencies.lock")
endif()

# Phone 19t: the Tor transport (components/simplego_tor of the Native Tor
# repository, pinned archive) is in the image only of a P4 build with the
# development overlay sdkconfig.defaults.devtor (its 10.25 MB app slot holds
# Phone plus Tor).
set(_sg_defaults "${SDKCONFIG_DEFAULTS};$ENV{SDKCONFIG_DEFAULTS}")
if(IDF_TARGET STREQUAL "esp32p4" AND _sg_defaults MATCHES "sdkconfig\\.defaults\\.devtor")
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/devices/esp32p4_common/components/simplego_tor")
    idf_build_set_property(SIMPLEGO_TOR 1)
endif()

# Apps 19: Moneypenny's repository is not public yet, so main/idf_component.yml
# does not name it: whoever has it gives its folder, as a CMake or environment
# variable, and switches CONFIG_SIMPLEGO_APP_MONEYPENNY on. Without the folder
# nothing of it is looked for.
if(NOT SIMPLEGO_MONEYPENNY_DIR AND DEFINED ENV{SIMPLEGO_MONEYPENNY_DIR})
    set(SIMPLEGO_MONEYPENNY_DIR "$ENV{SIMPLEGO_MONEYPENNY_DIR}")
endif()
if(IDF_TARGET STREQUAL "esp32p4" AND SIMPLEGO_MONEYPENNY_DIR)
    file(TO_CMAKE_PATH "${SIMPLEGO_MONEYPENNY_DIR}/app/phone/esp-idf/simplego-app-moneypenny" _sg_mp)
    if(NOT EXISTS "${_sg_mp}/CMakeLists.txt")
        message(FATAL_ERROR "SIMPLEGO_MONEYPENNY_DIR is not the folder of simplego-app-moneypenny: ${SIMPLEGO_MONEYPENNY_DIR}")
    endif()
    list(APPEND EXTRA_COMPONENT_DIRS "${_sg_mp}")
    idf_build_set_property(SIMPLEGO_MONEYPENNY 1)
endif()

# Apps 16: the host's Inter fonts an App component may link instead of its
# own copies (the same file, size and characters, but fewer kerning pairs:
# lines can get a few pixels wider). SOS Light uses them, its pages look the
# same; Tradecraft brings its own, a line wrapped with these.
if(IDF_TARGET STREQUAL "esp32p4")
    idf_build_set_property(SG_APP_HOST_FONTS
        "inter_400_13;inter_400_14;inter_400_15;inter_400_16;inter_400_17;inter_400_18;inter_400_20;inter_500_14;inter_500_15;inter_500_17;inter_500_21;inter_600_14;inter_600_17")
endif()

# Project name
project(simplex_client)

# Phone 38: the NVS keeps the old or the new value of a record over a power cut
include("${CMAKE_CURRENT_LIST_DIR}/tools/cmake/nvs_page_fix.cmake")
sg_nvs_page_fix()

# Phone 29: a warning after each build when the app fills more than 85 % of
# its partition. The IDF's own size check only stops a build
# that no longer fits.
idf_build_get_property(sg_python PYTHON)
idf_build_get_property(sg_table_bin PARTITION_TABLE_BIN_PATH)
add_custom_target(sg_app_fill ALL
    COMMAND ${sg_python} "${CMAKE_CURRENT_LIST_DIR}/tools/check_app_fill.py"
            --table "${sg_table_bin}"
            --app "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin"
            --limit 85
    DEPENDS gen_project_binary partition_table_bin
    VERBATIM)

# Phone 37: a warning when the sizes the Store shows are no longer the image's
if(IDF_TARGET STREQUAL "esp32p4")
    add_custom_target(sg_app_sizes ALL
        COMMAND ${sg_python} "${CMAKE_CURRENT_LIST_DIR}/tools/app_sizes.py"
                --map "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.map" --check
        DEPENDS gen_project_binary
        VERBATIM)
endif()

# The P4 (Phone 17b): libsodium's Argon2id takes its 9 MB from the shared
# block of sg_mem (components/sg_mem/argon2/sg_argon2_mman.h) through its
# mmap path, built for argon2-core.c alone.
if(IDF_TARGET STREQUAL "esp32p4")
    idf_component_get_property(sodium_lib espressif__libsodium COMPONENT_LIB)
    idf_component_get_property(sodium_dir espressif__libsodium COMPONENT_DIR)
    idf_component_get_property(sg_mem_lib sg_mem COMPONENT_LIB)
    idf_component_get_property(sg_mem_dir sg_mem COMPONENT_DIR)
    set(argon2_core "${sodium_dir}/libsodium/src/libsodium/crypto_pwhash/argon2/argon2-core.c")
    set_property(SOURCE "${argon2_core}" TARGET_DIRECTORY ${sodium_lib}
                 APPEND PROPERTY COMPILE_DEFINITIONS HAVE_MMAP=1)
    set_property(SOURCE "${argon2_core}" TARGET_DIRECTORY ${sodium_lib}
                 APPEND PROPERTY COMPILE_OPTIONS "-include${sg_mem_dir}/argon2/sg_argon2_mman.h")
    target_link_libraries(${sodium_lib} PRIVATE ${sg_mem_lib})
endif()
