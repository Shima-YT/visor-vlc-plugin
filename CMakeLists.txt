cmake_minimum_required(VERSION 3.16)
# Ignored on Windows.
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Oldest supported macOS version")
project(vlc-visor-plugin LANGUAGES C CXX)
# SPDX-License-Identifier: GPL-3.0-only

# The VLC-free core builds without the VLC SDK. The plugin
# module is added when the matching VLC SDK is supplied with -DVLC_SDK_DIR.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_options(-Wall -Wextra)
endif()

add_library(visor_core STATIC
    src/parser/annexb.cpp
    src/transport/tcp_source.cpp
    src/codec/references.cpp
    src/plugin/visor_capi.cpp)
target_include_directories(visor_core PUBLIC include)
if(WIN32)
    target_link_libraries(visor_core PUBLIC ws2_32)
endif()


# The VLC module requires headers and libvlccore from the exact VLC version
# used at runtime. See docs/BUILD.md.
set(VLC_SDK_DIR "" CACHE PATH "VLC plugin SDK (contains include/vlc/plugins and lib)")
if(APPLE)
    include(cmake/macos.cmake)
    return()
endif()
find_path(VLC_PLUGIN_INCLUDE_DIR
    NAMES vlc_plugin.h
    HINTS "${VLC_SDK_DIR}/include/vlc/plugins" "${VLC_SDK_DIR}/include/vlc"
          "$ENV{VLC_SDK_DIR}/include/vlc/plugins"
    PATHS "C:/Program Files/VideoLAN/VLC/sdk/include/vlc/plugins"
    DOC "Directory containing vlc_plugin.h")
find_library(VLCCORE_LIBRARY
    NAMES vlccore libvlccore
    HINTS "${VLC_SDK_DIR}/lib" "$ENV{VLC_SDK_DIR}/lib"
    PATHS "C:/Program Files/VideoLAN/VLC/sdk/lib"
    DOC "libvlccore import library")

if(VLC_PLUGIN_INCLUDE_DIR AND VLCCORE_LIBRARY)
    message(STATUS "VLC plugin SDK: ${VLC_PLUGIN_INCLUDE_DIR}")
    add_library(access_visor_plugin MODULE src/plugin/access_visor.c)
    target_include_directories(access_visor_plugin PRIVATE
        "${VLC_PLUGIN_INCLUDE_DIR}"
        "${VLC_PLUGIN_INCLUDE_DIR}/.."
        "${VLC_PLUGIN_INCLUDE_DIR}/../.."
        include)
    # Standalone SDK compatibility definitions for MSVC.
    target_compile_definitions(access_visor_plugin PRIVATE
        __PLUGIN__ MODULE_STRING="visor" ssize_t=ptrdiff_t
        HAVE_LLDIV=1 HAVE_GETDELIM=1 HAVE_GETPID=1 HAVE_SWAB=1
        HAVE_DIRFD=1 HAVE_FDOPENDIR=1 HAVE_STRUCT_POLLFD=1
        HAVE_STRUCT_TIMESPEC=1 HAVE_REWIND=1 HAVE_STRDUP=1
        HAVE_STRNLEN=1 HAVE_ATOF=1 HAVE_ATOLL=1 HAVE_STRTOF=1
        HAVE_STRTOLL=1 HAVE_GETENV=1 HAVE_NANF=1)
    target_link_libraries(access_visor_plugin PRIVATE visor_core "${VLCCORE_LIBRARY}")
    set_target_properties(access_visor_plugin PROPERTIES
        PREFIX "lib" OUTPUT_NAME "access_visor_plugin")
    install(TARGETS access_visor_plugin LIBRARY DESTINATION plugins/access
                                       RUNTIME DESTINATION plugins/access)
    install(FILES lua/extensions/visor-camera.lua DESTINATION lua/extensions)
    install(FILES docs/INSTALL-VISOR.txt DESTINATION .)
else()
    message(WARNING
        "VLC plugin SDK not found: building core only.\n"
        "Pass -DVLC_SDK_DIR=<sdk> to build the module; see docs/BUILD.md.")
endif()
