# Copyright (c) 2026 Oleg Mishlanov
# SPDX-License-Identifier: BSD-3-Clause

# Cross-compilation toolchain: Windows x86_64 (MinGW-w64 / MSVC / llvm-mingw)
#
# From macOS / Linux:
#   cmake -S . -B build/windows-x64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/windows-x86_64.cmake \
#         [-DVCPKG_ROOT=~/vcpkg -DVCPKG_TARGET_TRIPLET=x64-mingw-static]
#
# From Windows (native MSVC):
#   cmake -S . -B build/windows-x64 -G "Visual Studio 17 2022" -A x64
#   (no toolchain file needed for native MSVC builds)

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

# Try mingw-w64 cross-compiler (macOS: brew install mingw-w64; Linux: apt install mingw-w64)
find_program(_MINGW_CXX NAMES
    x86_64-w64-mingw32-g++
    x86_64-w64-mingw32-clang++
    PATHS /opt/homebrew/bin /usr/local/bin /usr/bin
    NO_DEFAULT_PATH)

find_program(_MINGW_CC NAMES
    x86_64-w64-mingw32-gcc
    x86_64-w64-mingw32-clang
    PATHS /opt/homebrew/bin /usr/local/bin /usr/bin
    NO_DEFAULT_PATH)

find_program(_MINGW_RC NAMES
    x86_64-w64-mingw32-windres
    PATHS /opt/homebrew/bin /usr/local/bin /usr/bin
    NO_DEFAULT_PATH)

if(_MINGW_CXX AND _MINGW_CC)
    set(CMAKE_C_COMPILER "${_MINGW_CC}")
    set(CMAKE_CXX_COMPILER "${_MINGW_CXX}")
    if(_MINGW_RC)
        set(CMAKE_RC_COMPILER "${_MINGW_RC}")
    endif()
else()
    message(FATAL_ERROR
        "[openhaylou] Windows x86_64 cross-compiler not found.\n"
        "  macOS:  brew install mingw-w64\n"
        "  Linux:  sudo apt install g++-mingw-w64-x86-64\n"
        "  Or set CMAKE_C_COMPILER / CMAKE_CXX_COMPILER manually.")
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Isolate pkg-config from host paths
set(ENV{PKG_CONFIG_LIBDIR} "")
set(ENV{PKG_CONFIG_PATH} "")

# Static linking for standalone .exe distribution
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static-libgcc -static-libstdc++")

# vcpkg integration (optional: set VCPKG_ROOT before invoking cmake)
if(DEFINED VCPKG_ROOT AND NOT DEFINED CMAKE_TOOLCHAIN_FILE_VCPKG)
    set(VCPKG_TARGET_TRIPLET "x64-mingw-static" CACHE STRING "")
    include("${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
endif()
