# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# Star Edit: the project, the timeline edits, JSON and .starproj files, and
# the model harness (OpenRouter, the Anthropic API, the Gemini command line
# and a local model, with failover). https needs OpenSSL.
find_package(ZLIB REQUIRED)
add_library(playplay_edit src/json.cpp src/zip.cpp src/project.cpp src/http.cpp src/ai.cpp src/probe.cpp src/render.cpp src/srt.cpp)
add_library(playplay::edit ALIAS playplay_edit)
target_include_directories(playplay_edit PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_edit PRIVATE playplay_warnings ZLIB::ZLIB)

find_package(OpenSSL)
if(OpenSSL_FOUND)
  target_link_libraries(playplay_edit PRIVATE OpenSSL::SSL)
  target_compile_definitions(playplay_edit PRIVATE PLAYPLAY_EDIT_TLS=1)
else()
  message(STATUS "OpenSSL not found: Star Edit's model harness can only reach http (local) models")
endif()

add_executable(playplay-staredit src/main.cpp)
target_link_libraries(playplay-staredit PRIVATE playplay::edit playplay_warnings)
