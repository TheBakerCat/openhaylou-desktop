# Copyright (c) 2026 Oleg Mishlanov
# SPDX-License-Identifier: BSD-3-Clause

# Cross-compilation toolchain: Linux ARM64 (aarch64)
#
# Native on Linux ARM64:
#   cmake -S . -B build/linux-arm64 (no toolchain needed)
#
# Cross from Linux x86_64:
#   sudo apt install g++-aarch64-linux-gnu
#   cmake -S . -B build/linux-arm64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/linux-arm64.cmake
#
# Cross from macOS / Windows: use `cross_build.py --target linux-arm64` (container mode)

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    # Native build
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    find_program(_CROSS_CXX NAMES aarch64-linux-gnu-g++ aarch64-linux-gnu-clang++)
    find_program(_CROSS_CC NAMES aarch64-linux-gnu-gcc aarch64-linux-gnu-clang)
    if(_CROSS_CXX AND _CROSS_CC)
        set(CMAKE_C_COMPILER "${_CROSS_CC}")
        set(CMAKE_CXX_COMPILER "${_CROSS_CXX}")
    else()
        message(FATAL_ERROR
            "[openhaylou] Linux ARM64 cross-compiler not found.\n"
            "  sudo apt install g++-aarch64-linux-gnu")
    endif()
else()
    if(DEFINED OPENHAYLOU_LINUX_SYSROOT)
        set(CMAKE_SYSROOT "${OPENHAYLOU_LINUX_SYSROOT}")
        find_program(_CROSS_CXX NAMES aarch64-linux-gnu-g++ clang++)
        find_program(_CROSS_CC NAMES aarch64-linux-gnu-gcc clang)
        if(_CROSS_CXX AND _CROSS_CC)
            set(CMAKE_C_COMPILER "${_CROSS_CC}")
            set(CMAKE_CXX_COMPILER "${_CROSS_CXX}")
            if(CMAKE_CXX_COMPILER MATCHES "clang")
                set(CMAKE_C_COMPILER_TARGET "aarch64-linux-gnu")
                set(CMAKE_CXX_COMPILER_TARGET "aarch64-linux-gnu")
            endif()
        else()
            message(FATAL_ERROR "[openhaylou] No cross-compiler found for Linux ARM64 from ${CMAKE_HOST_SYSTEM_NAME}")
        endif()
    else()
        message(FATAL_ERROR
            "[openhaylou] Cannot cross-compile for Linux ARM64 from ${CMAKE_HOST_SYSTEM_NAME} without a sysroot.\n"
            "  Use: python3 scripts/cross_build.py --target linux-arm64 (uses Docker)\n"
            "  Or set -DOPENHAYLOU_LINUX_SYSROOT=/path/to/linux-arm64-sysroot")
    endif()
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
