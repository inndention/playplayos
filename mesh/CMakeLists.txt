# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# The mesh: this box as a peer on the station group's file mesh (browse,
# ranged downloads, chunked uploads, peer-to-peer copies), announced to the
# mesh's bridge and checked in with the fleet hub. Uses Star Edit's JSON and
# HTTP client.
find_package(Threads REQUIRED)
add_library(playplay_mesh src/config.cpp src/peer.cpp src/agent.cpp src/client.cpp src/connect.cpp)
add_library(playplay::mesh ALIAS playplay_mesh)
target_include_directories(playplay_mesh PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_mesh PUBLIC playplay::edit PRIVATE playplay::core Threads::Threads playplay_warnings)

add_executable(playplay-mesh src/main.cpp)
target_link_libraries(playplay-mesh PRIVATE playplay::mesh playplay::core playplay_warnings)
