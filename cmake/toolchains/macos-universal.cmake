# Copyright (c) 2026 Oleg Mishlanov
# SPDX-License-Identifier: BSD-3-Clause

# Toolchain: macOS Universal (arm64 + x86_64 fat binary)
#
# Native on macOS only:
#   cmake -S . -B build/macos-universal \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/macos-universal.cmake

# Do NOT set CMAKE_SYSTEM_NAME on a Darwin host — it is already Darwin, and
# setting it explicitly flips CMAKE_CROSSCOMPILING=TRUE, breaking host
# pkg-config discovery of Homebrew / system libraries.

if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    message(FATAL_ERROR
        "[openhaylou] Universal macOS builds require a macOS host (lipo is needed).\n"
        "  Build arm64 and x86_64 slices separately on non-macOS hosts.")
endif()

set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "")
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "")
