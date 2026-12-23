# SPDX-License-Identifier: GPL-3.0-only
# macOS plugin build, included from the top-level CMakeLists.txt.
#
# VLC.app includes libvlccore but not the plugin headers, so VLC_SDK_DIR points
# at the VLC source tree instead of a binary SDK.
set(VLC_APP "/Applications/VLC.app" CACHE PATH "VLC.app to link against")
find_path(VLC_PLUGIN_INCLUDE_DIR NAMES vlc_plugin.h
    HINTS "${VLC_SDK_DIR}/include" "$ENV{VLC_SDK_DIR}/include"
    NO_DEFAULT_PATH
    DOC "include directory of the VLC source tree")
find_library(VLCCORE_LIBRARY NAMES vlccore
    HINTS "${VLC_APP}/Contents/MacOS/lib"
    NO_DEFAULT_PATH
    DOC "libvlccore inside VLC.app")

if(NOT VLC_PLUGIN_INCLUDE_DIR OR NOT VLCCORE_LIBRARY)
    message(WARNING
        "VLC headers or VLC.app not found: building core only.\n"
        "Pass -DVLC_SDK_DIR=<VLC source tree> to build the module; see docs/BUILD.md.")
    return()
endif()

message(STATUS "VLC headers: ${VLC_PLUGIN_INCLUDE_DIR}")
add_library(access_visor_plugin MODULE src/plugin/access_visor.c)
target_include_directories(access_visor_plugin PRIVATE include)
target_include_directories(access_visor_plugin SYSTEM PRIVATE "${VLC_PLUGIN_INCLUDE_DIR}")
# VLC's configure script normally defines these. Without them vlc_fixups.h
# redeclares functions that macOS already provides.
target_compile_definitions(access_visor_plugin PRIVATE
    __PLUGIN__ MODULE_STRING="visor"
    HAVE_ALIGNED_ALLOC=1 HAVE_ASPRINTF=1 HAVE_ATOF=1 HAVE_ATOLL=1
    HAVE_DIRFD=1 HAVE_FDOPENDIR=1 HAVE_FFSLL=1 HAVE_FLOCKFILE=1
    HAVE_FSYNC=1 HAVE_GETDELIM=1 HAVE_GETENV=1 HAVE_GETPID=1
    HAVE_GETTIMEOFDAY=1 HAVE_GMTIME_R=1 HAVE_IF_NAMEINDEX=1
    HAVE_IF_NAMETOINDEX=1 HAVE_INET_PTON=1 HAVE_LLDIV=1
    HAVE_LOCALTIME_R=1 HAVE_MAX_ALIGN_T=1 HAVE_NANF=1
    HAVE_NETINET_TCP_H=1 HAVE_NEWLOCALE=1 HAVE_PATHCONF=1 HAVE_POLL=1
    HAVE_RECVMSG=1 HAVE_REWIND=1 HAVE_SEARCH_H=1 HAVE_SENDMSG=1
    HAVE_SETENV=1 HAVE_STATIC_ASSERT=1 HAVE_STRCASECMP=1
    HAVE_STRCASESTR=1 HAVE_STRDUP=1 HAVE_STRLCPY=1 HAVE_STRNDUP=1
    HAVE_STRNLEN=1 HAVE_STRNSTR=1 HAVE_STRSEP=1 HAVE_STRTOF=1
    HAVE_STRTOK_R=1 HAVE_STRTOLL=1 HAVE_STRUCT_IF_NAMEINDEX=1
    HAVE_STRUCT_POLLFD=1 HAVE_STRUCT_TIMESPEC=1 HAVE_SWAB=1
    HAVE_THREAD_LOCAL=1 HAVE_TIMEGM=1 HAVE_TIMESPEC_GET=1
    HAVE_USELOCALE=1 HAVE_VASPRINTF=1)
target_compile_options(access_visor_plugin PRIVATE
    "-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=.")
target_link_libraries(access_visor_plugin PRIVATE visor_core "${VLCCORE_LIBRARY}")
set_target_properties(access_visor_plugin PROPERTIES
    PREFIX "lib" OUTPUT_NAME "access_visor_plugin" SUFFIX ".dylib")
add_custom_command(TARGET access_visor_plugin POST_BUILD
    COMMAND codesign --force --sign - "$<TARGET_FILE:access_visor_plugin>"
    COMMENT "Ad-hoc signing libaccess_visor_plugin.dylib"
    VERBATIM)

# install(PROGRAMS) keeps the signed file unchanged. The layout matches
# VLC.app/Contents/MacOS.
install(PROGRAMS "$<TARGET_FILE:access_visor_plugin>" DESTINATION plugins)
install(FILES lua/extensions/visor-camera.lua DESTINATION share/lua/extensions)
install(FILES docs/INSTALL-VISOR-macOS.txt DESTINATION .)
