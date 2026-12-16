# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# No Humans TV show engine pieces: the audio bus matrix, the stem recorder
# and the show clock. Plain C++ with no outside libraries.
add_library(playplay_show src/wav.cpp src/buses.cpp src/show_audio.cpp)
add_library(playplay::show ALIAS playplay_show)
target_include_directories(playplay_show PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_show PUBLIC Threads::Threads PRIVATE playplay_warnings)
