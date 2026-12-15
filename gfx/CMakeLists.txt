# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
find_package(Freetype REQUIRED)
find_package(PNG REQUIRED)
add_library(playplay_gfx
  src/pixels.cpp
  src/nodes.cpp
  src/image.cpp
  src/text.cpp
  src/layer.cpp)
add_library(playplay::gfx ALIAS playplay_gfx)
target_include_directories(playplay_gfx PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(playplay_gfx PUBLIC playplay::core PRIVATE playplay_warnings Freetype::Freetype PNG::PNG)
