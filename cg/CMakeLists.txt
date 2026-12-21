# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# The character generator: graphics with in, out and loop animations, the
# ready-made kinds and the generator, the renderer and the on-air player.
find_package(Threads REQUIRED)
add_library(playplay_cg src/model.cpp src/render.cpp src/player.cpp)
add_library(playplay::cg ALIAS playplay_cg)
target_include_directories(playplay_cg PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_cg PUBLIC playplay::gfx playplay::edit Threads::Threads PRIVATE playplay_warnings)
