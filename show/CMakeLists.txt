# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# No Humans TV show engine: the audio bus matrix, the stem recorder and the
# show clock (phase 1); the puppet compositor, lip sync and batch renders
# (phase 2); the station ledger, karend (phase 3), kept in SQLite. Plain C++;
# renders go to FFmpeg when it's installed.
find_package(SQLite3 REQUIRED)
add_library(playplay_show src/wav.cpp src/buses.cpp src/show_audio.cpp src/raster.cpp src/lipsync.cpp src/scene.cpp src/puppet_perform.cpp src/puppet_draw.cpp src/render.cpp src/ledger.cpp src/callin.cpp src/episode.cpp)
add_library(playplay::show ALIAS playplay_show)
target_include_directories(playplay_show PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_show PUBLIC playplay::cg playplay::gfx playplay::edit Threads::Threads PRIVATE SQLite::SQLite3 playplay_warnings)

add_executable(playplay-nhtv tools/playplay-nhtv.cpp)
target_link_libraries(playplay-nhtv PRIVATE playplay::show playplay::spot playplay_warnings)
