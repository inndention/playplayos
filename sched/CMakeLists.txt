# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Scheduling: media library, hour recipes, the week grid and the planner.
# Plain C++ with no outside libraries.
add_library(playplay_sched src/sched.cpp src/cache.cpp src/playout.cpp)
add_library(playplay::sched ALIAS playplay_sched)
target_include_directories(playplay_sched PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_sched PUBLIC Threads::Threads PRIVATE playplay_warnings)
