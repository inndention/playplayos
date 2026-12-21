# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
add_library(playplay_core
  src/counters.cpp
  src/frame.cpp
  src/frame_pool.cpp
  src/graph.cpp
  src/nodes.cpp
  src/rational_time.cpp
  src/tiers.cpp
  src/airlink.cpp)
add_library(playplay::core ALIAS playplay_core)
target_include_directories(playplay_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(playplay_core PRIVATE playplay_warnings)
find_package(Threads REQUIRED)
target_link_libraries(playplay_core PUBLIC Threads::Threads)

# Applies the CPU plan at boot (playplay-tune.service).
add_executable(playplay-tune tools/playplay_tune.cpp)
target_link_libraries(playplay-tune PRIVATE playplay_core playplay_warnings)
