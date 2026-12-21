# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# The spot generator: script writers, the speech rewriter, the music
# composer, the voice engines (piper or espeak-ng when installed), the scene
# pictures, and the job with its stages. Builds on Star Edit and the schedule.
add_library(playplay_spot src/script.cpp src/audio.cpp src/look.cpp src/job.cpp)
add_library(playplay::spot ALIAS playplay_spot)
target_include_directories(playplay_spot PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_spot PUBLIC playplay::edit playplay::sched PRIVATE playplay::gfx playplay_warnings)

add_executable(playplay-spot src/main.cpp)
target_link_libraries(playplay-spot PRIVATE playplay::spot playplay_warnings)
