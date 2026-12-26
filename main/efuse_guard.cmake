# SimpleGo - efuse_guard.cmake
# Phone 38: a firmware whose first start burns eFuses changes the chip for
# good. The configuration alone must not be enough for that, whichever way
# the setting got there (an overlay, menuconfig, a kept sdkconfig): the build
# stops, unless SIMPLEGO_BURN_EFUSES_ON names the one board it is meant for by
# its MAC address. The image then burns on that board only (efuse_guard.h).
#
#   idf.py -DSIMPLEGO_BURN_EFUSES_ON=30:ed:a0:12:34:56 ... build
#
# Included by main/CMakeLists.txt once the configuration is known. Without
# ESP-IDF: cmake -DCONFIG_SECURE_BOOT=y -P main/efuse_guard.cmake
# SPDX-License-Identifier: AGPL-3.0

set(EFUSE_GUARD_WHAT "")
foreach(_c CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC CONFIG_SECURE_BOOT CONFIG_SECURE_FLASH_ENC_ENABLED
           CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK)
    if(${_c})
        list(APPEND EFUSE_GUARD_WHAT ${_c})
    endif()
endforeach()

set(EFUSE_GUARD_MAC "")
if(EFUSE_GUARD_WHAT)
    list(JOIN EFUSE_GUARD_WHAT ", " _what)
    string(TOLOWER "${SIMPLEGO_BURN_EFUSES_ON}" EFUSE_GUARD_MAC)
    if(NOT EFUSE_GUARD_MAC MATCHES "^[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]$")
        message(FATAL_ERROR
            "This configuration burns eFuses at the first start: ${_what}. That can never be undone, and a "
            "board without the right eFuse cannot read what such a firmware stored. If you want it, name the one "
            "board by its MAC address: -DSIMPLEGO_BURN_EFUSES_ON=aa:bb:cc:dd:ee:ff (esptool read-mac). "
            "See docs/BUILD_SYSTEM.md, Editions.")
    endif()
    message(WARNING "This image burns eFuses on the board ${EFUSE_GUARD_MAC}: ${_what}")
endif()
