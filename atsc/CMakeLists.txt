# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# The ATSC 1.0 transport: PSIP tables (A/65) and the constant-rate 19.39 Mb/s
# multiplexer (A/53). Plain C++ with no outside libraries, so it is always
# built. TSDuck checks its output in CI and on the box.
add_library(playplay_atsc src/psip.cpp src/mux.cpp src/statmux.cpp)
add_library(playplay::atsc ALIAS playplay_atsc)
target_include_directories(playplay_atsc PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_atsc PRIVATE playplay_warnings)

# AC-3 audio on libavcodec (Debian: libavcodec-dev to build, libavcodec61 to
# run). Without it the mux still builds and takes AC-3 frames from elsewhere.
find_package(PkgConfig)
if(PkgConfig_FOUND)
  pkg_check_modules(AVCODEC IMPORTED_TARGET libavcodec libavutil)
endif()
if(AVCODEC_FOUND)
  target_sources(playplay_atsc PRIVATE src/ac3.cpp)
  target_link_libraries(playplay_atsc PRIVATE PkgConfig::AVCODEC)
  target_compile_definitions(playplay_atsc PUBLIC PLAYPLAY_ATSC_HAVE_AC3=1)
  set(PLAYPLAY_HAVE_AC3 ON PARENT_SCOPE)
else()
  message(STATUS "libavcodec not found: the AC-3 encoder is not built")
  set(PLAYPLAY_HAVE_AC3 OFF PARENT_SCOPE)
endif()
