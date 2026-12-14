# Copyright (c) 2026 Oleg Mishlanov
# SPDX-License-Identifier: BSD-3-Clause

# Cross-compilation toolchain: Windows ARM64 (llvm-mingw / MSVC)
#
# Requires llvm-mingw (https://github.com/mstorsjo/llvm-mingw):
#   export PATH=/path/to/llvm-mingw/bin:$PATH
#   cmake -S . -B build/windows-arm64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/windows-arm64.cmake
#
# From Windows (native MSVC):
#   cmake -S . -B build/windows-arm64 -G "Visual Studio 17 2022" -A ARM64

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR ARM64)

find_program(_MINGW_CXX NAMES
    aarch64-w64-mingw32-clang++
    aarch64-w64-mingw32-g++
    NO_DEFAULT_PATH
    PATHS ENV PATH)

find_program(_MINGW_CC NAMES
    aarch64-w64-mingw32-clang
    aarch64-w64-mingw32-gcc
    NO_DEFAULT_PATH
    PATHS ENV PATH)

find_program(_MINGW_RC NAMES
    aarch64-w64-mingw32-windres
    NO_DEFAULT_PATH
    PATHS ENV PATH)

if(_MINGW_CXX AND _MINGW_CC)
    set(CMAKE_C_COMPILER "${_MINGW_CC}")
    set(CMAKE_CXX_COMPILER "${_MINGW_CXX}")
    if(_MINGW_RC)
        set(CMAKE_RC_COMPILER "${_MINGW_RC}")
    endif()
else()
    message(FATAL_ERROR
        "[openhaylou] Windows ARM64 cross-compiler not found.\n"
        "  Install llvm-mingw: https://github.com/mstorsjo/llvm-mingw\n"
        "  Ensure aarch64-w64-mingw32-clang++ is on PATH.")
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(ENV{PKG_CONFIG_LIBDIR} "")
set(ENV{PKG_CONFIG_PATH} "")

set(CMAKE_EXE_LINKER_FLAGS_INIT "-static-libgcc -static-libstdc++")

if(DEFINED VCPKG_ROOT AND NOT DEFINED CMAKE_TOOLCHAIN_FILE_VCPKG)
    set(VCPKG_TARGET_TRIPLET "arm64-mingw-static" CACHE STRING "")
    include("${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
endif()
