# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# MPEG-2 encoding on x262 (the patched one in third_party/x262, built static by
# tools/build-x262.sh). Debian's libx264 has the same library name, so x262 is
# linked statically from its own prefix and never from the system.
set(PLAYPLAY_X262_PREFIX "" CACHE PATH "Prefix where tools/build-x262.sh installed x262")

find_path(X262_INCLUDE_DIR x264.h PATHS ${PLAYPLAY_X262_PREFIX}/include NO_DEFAULT_PATH)
find_library(X262_LIBRARY NAMES libx264.a PATHS ${PLAYPLAY_X262_PREFIX}/lib NO_DEFAULT_PATH)

if(NOT PLAYPLAY_X262_PREFIX OR NOT X262_INCLUDE_DIR OR NOT X262_LIBRARY)
  message(STATUS "x262 not found (set PLAYPLAY_X262_PREFIX); MPEG-2 encoding is not built")
  set(PLAYPLAY_HAVE_MPEG2 OFF PARENT_SCOPE)
  return()
endif()

file(STRINGS ${X262_INCLUDE_DIR}/x264_config.h _x262_mpeg2 REGEX "#define X264_MPEG2 +1")
if(NOT _x262_mpeg2)
  message(FATAL_ERROR "${X262_INCLUDE_DIR} is not x262 built with --enable-mpeg2 and the PlayPlay OS patches")
endif()

find_package(Threads REQUIRED)
add_library(x262 STATIC IMPORTED GLOBAL)
set_target_properties(x262 PROPERTIES
  IMPORTED_LOCATION ${X262_LIBRARY}
  INTERFACE_INCLUDE_DIRECTORIES ${X262_INCLUDE_DIR}
  INTERFACE_LINK_LIBRARIES "Threads::Threads;m;${CMAKE_DL_LIBS}")

add_library(playplay_encode src/mpeg2.cpp src/h264.cpp)
add_library(playplay::encode ALIAS playplay_encode)
target_include_directories(playplay_encode PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(playplay_encode PUBLIC playplay::core PRIVATE x262 playplay_warnings)
set(PLAYPLAY_HAVE_MPEG2 ON PARENT_SCOPE)
