# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Casting the program to screens on the network: discovery (SSDP for smart
# TVs, mDNS for Chromecasts), control (UPnP AVTransport, Cast v2) and the
# program as a live HTTP stream (MPEG-TS and HLS). Chromecasts need TLS
# (OpenSSL); the H.264 program feed needs x262.
add_library(playplay_cast src/ts.cpp src/stream.cpp src/discover.cpp src/control.cpp)
add_library(playplay::cast ALIAS playplay_cast)
target_include_directories(playplay_cast PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_cast PUBLIC playplay::core Threads::Threads PRIVATE playplay_warnings)

find_package(OpenSSL)
if(OpenSSL_FOUND)
  target_link_libraries(playplay_cast PRIVATE OpenSSL::SSL)
  target_compile_definitions(playplay_cast PRIVATE PLAYPLAY_CAST_TLS=1)
else()
  message(STATUS "OpenSSL not found: casting to Chromecasts is not built (smart TVs still work)")
endif()

if(PLAYPLAY_HAVE_MPEG2)
  target_sources(playplay_cast PRIVATE src/feed.cpp)
  target_link_libraries(playplay_cast PUBLIC playplay::encode)
  target_compile_definitions(playplay_cast PUBLIC PLAYPLAY_CAST_HAVE_ENCODER=1)
endif()
