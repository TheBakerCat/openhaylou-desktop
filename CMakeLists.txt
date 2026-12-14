# Copyright (c) 2026 Oleg Mishlanov
# SPDX-License-Identifier: BSD-3-Clause

cmake_minimum_required(VERSION 3.20)
project(openhaylou-desktop VERSION 0.1.0 LANGUAGES C CXX)

if(APPLE)
    enable_language(OBJCXX)
endif()

option(OPENHAYLOU_DESKTOP_BUILD_TESTS "Build desktop concurrency and UI stress tests" ON)
option(OPENHAYLOU_ENABLE_DEMO_MODELS "Include demo/simulated devices in UI" OFF)
set(LIBPHON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/libphon" CACHE PATH "Path to libphon source directory")

if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR OPENHAYLOU_DESKTOP_BUILD_TESTS)
    set(_OPENHAYLOU_DEMO_VAL 1)
elseif(OPENHAYLOU_ENABLE_DEMO_MODELS)
    set(_OPENHAYLOU_DEMO_VAL 1)
else()
    set(_OPENHAYLOU_DEMO_VAL 0)
endif()

set(_OPENHAYLOU_PHON_TARGET "")
if(TARGET phon::core)
    set(_OPENHAYLOU_PHON_TARGET phon::core)
elseif(TARGET libphon::phon)
    set(_OPENHAYLOU_PHON_TARGET libphon::phon)
elseif(EXISTS "${LIBPHON_DIR}/CMakeLists.txt")
    set(PHON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(PHON_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${LIBPHON_DIR}" libphon_build)
    set(_OPENHAYLOU_PHON_TARGET phon::core)
else()
    find_package(libphon CONFIG REQUIRED)
    set(_OPENHAYLOU_PHON_TARGET libphon::phon)
endif()

# --- Dependency discovery: pkg-config (native) or find_package (vcpkg / system) ---
# When cross-compiling, avoid host pkg-config contamination.
if(NOT CMAKE_CROSSCOMPILING)
    find_package(PkgConfig QUIET)
endif()

# SDL3
if(PkgConfig_FOUND AND NOT CMAKE_CROSSCOMPILING)
    pkg_check_modules(SDL3 QUIET IMPORTED_TARGET sdl3)
endif()
if(NOT TARGET PkgConfig::SDL3)
    find_package(SDL3 QUIET)
    if(NOT TARGET SDL3::SDL3)
        if(PkgConfig_FOUND)
            pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
        else()
            message(FATAL_ERROR "SDL3 not found. Install via vcpkg or system package manager.")
        endif()
    endif()
endif()

# Cairo
set(_OPENHAYLOU_CAIRO_TARGET "")
if(PkgConfig_FOUND AND NOT CMAKE_CROSSCOMPILING)
    pkg_check_modules(CAIRO QUIET IMPORTED_TARGET cairo)
    if(TARGET PkgConfig::CAIRO)
        set(_OPENHAYLOU_CAIRO_TARGET PkgConfig::CAIRO)
    endif()
endif()
if(NOT _OPENHAYLOU_CAIRO_TARGET)
    find_package(unofficial-cairo QUIET CONFIG)
    if(TARGET unofficial::cairo::cairo)
        set(_OPENHAYLOU_CAIRO_TARGET unofficial::cairo::cairo)
    else()
        find_package(cairo QUIET CONFIG)
        if(TARGET cairo::cairo)
            set(_OPENHAYLOU_CAIRO_TARGET cairo::cairo)
        elseif(PkgConfig_FOUND)
            pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
            set(_OPENHAYLOU_CAIRO_TARGET PkgConfig::CAIRO)
        else()
            message(FATAL_ERROR "Cairo not found. Install via vcpkg or system package manager.")
        endif()
    endif()
endif()

# FreeType
set(_OPENHAYLOU_FREETYPE_TARGET "")
if(PkgConfig_FOUND AND NOT CMAKE_CROSSCOMPILING)
    pkg_check_modules(FREETYPE QUIET IMPORTED_TARGET freetype2)
    if(TARGET PkgConfig::FREETYPE)
        set(_OPENHAYLOU_FREETYPE_TARGET PkgConfig::FREETYPE)
    endif()
endif()
if(NOT _OPENHAYLOU_FREETYPE_TARGET)
    find_package(Freetype QUIET)
    if(TARGET Freetype::Freetype)
        set(_OPENHAYLOU_FREETYPE_TARGET Freetype::Freetype)
    elseif(PkgConfig_FOUND)
        pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
        set(_OPENHAYLOU_FREETYPE_TARGET PkgConfig::FREETYPE)
    else()
        message(FATAL_ERROR "FreeType not found.")
    endif()
endif()

# HarfBuzz
set(_OPENHAYLOU_HARFBUZZ_TARGET "")
if(PkgConfig_FOUND AND NOT CMAKE_CROSSCOMPILING)
    pkg_check_modules(HARFBUZZ QUIET IMPORTED_TARGET harfbuzz)
    if(TARGET PkgConfig::HARFBUZZ)
        set(_OPENHAYLOU_HARFBUZZ_TARGET PkgConfig::HARFBUZZ)
    endif()
endif()
if(NOT _OPENHAYLOU_HARFBUZZ_TARGET)
    find_package(harfbuzz QUIET CONFIG)
    if(TARGET harfbuzz::harfbuzz)
        set(_OPENHAYLOU_HARFBUZZ_TARGET harfbuzz::harfbuzz)
    elseif(PkgConfig_FOUND)
        pkg_check_modules(HARFBUZZ REQUIRED IMPORTED_TARGET harfbuzz)
        set(_OPENHAYLOU_HARFBUZZ_TARGET PkgConfig::HARFBUZZ)
    else()
        message(FATAL_ERROR "HarfBuzz not found.")
    endif()
endif()

# --- Desktop library ---
set(OPENHAYLOU_DESKTOP_LIB_SOURCES
    src/core_controller.cpp
    src/github_updater.cpp
    src/platform/platform_common.cpp
    src/platform/platform_linux.cpp
    src/platform/platform_windows.cpp
    src/ui/icons.cpp
    src/ui/text_engine.cpp
    src/ui/desktop_ui.cpp
    src/ui/peq_studio_panel.cpp
)

if(APPLE)
    list(APPEND OPENHAYLOU_DESKTOP_LIB_SOURCES src/platform/platform_macos.mm)
    set_source_files_properties(src/platform/platform_macos.mm PROPERTIES
        COMPILE_FLAGS "-std=c++20 -fobjc-arc"
    )
endif()

add_library(openhaylou_desktop_lib STATIC ${OPENHAYLOU_DESKTOP_LIB_SOURCES})

set_target_properties(openhaylou_desktop_lib PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(openhaylou_desktop_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(openhaylou_desktop_lib PUBLIC
    OPENHAYLOU_ENABLE_DEMO_MODELS=${_OPENHAYLOU_DEMO_VAL}
    OPENHAYLOU_DESKTOP_VERSION="${PROJECT_VERSION}"
)

if(MSVC)
    target_compile_options(openhaylou_desktop_lib PRIVATE /W4)
else()
    target_compile_options(openhaylou_desktop_lib PRIVATE -Wall -Wextra)
endif()

target_link_libraries(openhaylou_desktop_lib PUBLIC
    ${_OPENHAYLOU_PHON_TARGET}
    ${_OPENHAYLOU_CAIRO_TARGET}
    ${_OPENHAYLOU_FREETYPE_TARGET}
    ${_OPENHAYLOU_HARFBUZZ_TARGET}
)

if(APPLE)
    target_link_libraries(openhaylou_desktop_lib PUBLIC
        "-framework Foundation"
        "-framework CoreAudio"
        "-framework CoreBluetooth"
        "-framework IOBluetooth"
    )
elseif(WIN32)
    target_link_libraries(openhaylou_desktop_lib PUBLIC
        ws2_32
        bthprops
        ole32
        uuid
        mmdevapi
    )
endif()

# --- Desktop executable ---
add_executable(openhaylou_desktop src/main.cpp)
set_target_properties(openhaylou_desktop PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
if(MSVC)
    target_compile_options(openhaylou_desktop PRIVATE /W4)
else()
    target_compile_options(openhaylou_desktop PRIVATE -Wall -Wextra)
endif()

# Windows GUI subsystem (no console window on Release)
if(WIN32)
    if(MSVC)
        set_target_properties(openhaylou_desktop PROPERTIES
            WIN32_EXECUTABLE $<IF:$<CONFIG:Debug>,FALSE,TRUE>
            LINK_FLAGS_RELEASE "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup"
        )
    elseif(MINGW)
        target_link_options(openhaylou_desktop PRIVATE
            "$<$<NOT:$<CONFIG:Debug>>:-Wl,--subsystem,windows>"
        )
    endif()
endif()

# macOS: embed Info.plist into the CLI Mach-O binary for TCC Bluetooth permission prompts,
# and also stage a companion `OpenHaylou.app` bundle in out-of-source build directories.
if(APPLE)
    set(_OPENHAYLOU_INFO_PLIST_IN "${CMAKE_CURRENT_SOURCE_DIR}/resources/Info.plist.in")
    set(_OPENHAYLOU_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist")
    if(EXISTS "${_OPENHAYLOU_INFO_PLIST_IN}")
        configure_file("${_OPENHAYLOU_INFO_PLIST_IN}" "${_OPENHAYLOU_INFO_PLIST}" @ONLY)
        target_link_options(openhaylou_desktop PRIVATE
            "-Wl,-sectcreate,__TEXT,__info_plist,${_OPENHAYLOU_INFO_PLIST}"
        )
        if(NOT CMAKE_CURRENT_BINARY_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
            add_custom_command(TARGET openhaylou_desktop POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/OpenHaylou.app/Contents/MacOS"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_OPENHAYLOU_INFO_PLIST}" "${CMAKE_CURRENT_BINARY_DIR}/OpenHaylou.app/Contents/Info.plist"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:openhaylou_desktop>" "${CMAKE_CURRENT_BINARY_DIR}/OpenHaylou.app/Contents/MacOS/openhaylou_desktop"
                COMMENT "Staging OpenHaylou.app macOS bundle"
            )
        endif()
    endif()
endif()

target_link_libraries(openhaylou_desktop PRIVATE openhaylou_desktop_lib)
if(TARGET PkgConfig::SDL3)
    target_link_libraries(openhaylou_desktop PRIVATE PkgConfig::SDL3)
elseif(TARGET SDL3::SDL3)
    target_link_libraries(openhaylou_desktop PRIVATE SDL3::SDL3)
endif()

# --- Stress tests ---
if(OPENHAYLOU_DESKTOP_BUILD_TESTS)
    enable_testing()
    add_executable(desktop_stress_test tests/desktop_stress_test.cpp)
    set_target_properties(desktop_stress_test PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    if(MSVC)
        target_compile_options(desktop_stress_test PRIVATE /W4)
    else()
        target_compile_options(desktop_stress_test PRIVATE -Wall -Wextra)
    endif()
    target_link_libraries(desktop_stress_test PRIVATE openhaylou_desktop_lib)
    add_test(NAME desktop_stress_test COMMAND desktop_stress_test)
endif()
