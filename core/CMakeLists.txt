# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
add_library(playplay_core
  src/counters.cpp
  src/frame.cpp
  src/frame_pool.cpp
  src/graph.cpp
  src/nodes.cpp
  src/rational_time.cpp)
add_library(playplay::core ALIAS playplay_core)
target_include_directories(playplay_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(playplay_core PRIVATE playplay_warnings)
find_package(Threads REQUIRED)
target_link_libraries(playplay_core PUBLIC Threads::Threads)
