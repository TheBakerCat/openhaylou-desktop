# Copyright (c) 2026 Oleg Mishlanov
# SPDX-License-Identifier: BSD-3-Clause

# Cross-compilation toolchain: macOS x86_64 (Intel)
#
# Native on macOS (ARM64 or x86_64 -> x86_64 slice):
#   cmake -S . -B build/macos-x64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/macos-x86_64.cmake
#
# Cross from Linux / Windows via osxcross:
#   export OSXCROSS_ROOT=/path/to/osxcross
#   cmake -S . -B build/macos-x64 \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/macos-x86_64.cmake

set(CMAKE_SYSTEM_PROCESSOR x86_64)

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    # Native macOS: do NOT set CMAKE_SYSTEM_NAME (already Darwin) to avoid
    # CMAKE_CROSSCOMPILING=TRUE breaking host pkg-config discovery.
    set(CMAKE_OSX_ARCHITECTURES "x86_64" CACHE STRING "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "")
elseif(DEFINED ENV{OSXCROSS_ROOT} OR DEFINED OSXCROSS_ROOT)
    set(CMAKE_SYSTEM_NAME Darwin)
    if(DEFINED ENV{OSXCROSS_ROOT})
        set(_OXC "$ENV{OSXCROSS_ROOT}")
    else()
        set(_OXC "${OSXCROSS_ROOT}")
    endif()
    find_program(_OXC_CXX NAMES o64-clang++ x86_64-apple-darwin-clang++
        PATHS "${_OXC}/bin" NO_DEFAULT_PATH)
    find_program(_OXC_CC NAMES o64-clang x86_64-apple-darwin-clang
        PATHS "${_OXC}/bin" NO_DEFAULT_PATH)
    if(_OXC_CXX AND _OXC_CC)
        set(CMAKE_C_COMPILER "${_OXC_CC}")
        set(CMAKE_CXX_COMPILER "${_OXC_CXX}")
    else()
        message(FATAL_ERROR "[openhaylou] osxcross x86_64 compiler not found in ${_OXC}/bin")
    endif()
    file(GLOB _SDK_DIRS "${_OXC}/SDK/MacOSX*.sdk")
    if(_SDK_DIRS)
        list(SORT _SDK_DIRS)
        list(GET _SDK_DIRS -1 _SDK)
        set(CMAKE_OSX_SYSROOT "${_SDK}" CACHE PATH "")
    endif()
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "")
elseif(DEFINED MACOSX_SDK_PATH)
    set(CMAKE_C_COMPILER "clang")
    set(CMAKE_CXX_COMPILER "clang++")
    set(CMAKE_C_COMPILER_TARGET "x86_64-apple-macos13")
    set(CMAKE_CXX_COMPILER_TARGET "x86_64-apple-macos13")
    set(CMAKE_OSX_SYSROOT "${MACOSX_SDK_PATH}" CACHE PATH "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "")
else()
    message(FATAL_ERROR
        "[openhaylou] Cannot build for macOS x86_64 from ${CMAKE_HOST_SYSTEM_NAME}.\n"
        "  Install osxcross: export OSXCROSS_ROOT=/path/to/osxcross\n"
        "  Or set -DMACOSX_SDK_PATH=/path/to/MacOSX.sdk")
endif()

# Cross-compilation search path restrictions (only when actually cross-compiling)
if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
    set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
    set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
    set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
endif()
