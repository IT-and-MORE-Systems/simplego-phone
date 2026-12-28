# SimpleGo - the device's application
# SPDX-License-Identifier: AGPL-3.0
#
# The protocol core is components/simplego_core. This component builds the
# device's part: devices/<board>/device.cmake lists its sources, include
# directories and requirements. The board is the Kconfig choice
# SIMPLEGO_DEVICE (CONFIG_SIMPLEGO_DEVICE_DIR), set by the board's defaults
# file. See docs/ADDING_NEW_DEVICE.md.

set(SIMPLEGO_DEVICE "${CONFIG_SIMPLEGO_DEVICE_DIR}")
if(NOT SIMPLEGO_DEVICE)
    # First pass of the build (requirements): no sdkconfig yet. Sources
    # are not read in this pass; requirements follow the target.
    if(IDF_TARGET STREQUAL "esp32p4")
        set(SIMPLEGO_DEVICE "esp32p4_jc4880")
    elseif(CMAKE_BUILD_EARLY_EXPANSION)
        set(SIMPLEGO_DEVICE "template")
    else()
        message(FATAL_ERROR
            "SimpleGo has no device for the chip ${IDF_TARGET}. The SimpleGo "
            "Phone is an ESP32-P4: use a fresh build directory and do not run "
            "set-target. For another board see docs/ADDING_NEW_DEVICE.md.")
    endif()
endif()
set(DEVICE_DIR "${CMAKE_CURRENT_LIST_DIR}/../devices/${SIMPLEGO_DEVICE}")

# Sets DEVICE_SRC_DIRS, DEVICE_INCLUDE_DIRS, DEVICE_REQUIRES and, optionally,
# DEVICE_EMBED_FILES
include("${DEVICE_DIR}/device.cmake")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    message(STATUS "SimpleGo device: ${SIMPLEGO_DEVICE}")
    # stops a build that would burn eFuses unless it names its board
    include("${CMAKE_CURRENT_LIST_DIR}/efuse_guard.cmake")
endif()

idf_component_register(
    SRC_DIRS ${DEVICE_SRC_DIRS}
    INCLUDE_DIRS "." ${DEVICE_INCLUDE_DIRS}
    EMBED_FILES ${DEVICE_EMBED_FILES}
    REQUIRES simplego_core ${DEVICE_REQUIRES}
)
# Phone 38c: the pictures of the App pages, with "idf.py flash" (pictures.cmake)
if(P4_PICTURES_BIN)
    esptool_py_flash_to_partition(flash "pictures" "${P4_PICTURES_BIN}")
endif()
if(EFUSE_GUARD_MAC)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "SIMPLEGO_BURN_EFUSES_ON=\"${EFUSE_GUARD_MAC}\"")
endif()
