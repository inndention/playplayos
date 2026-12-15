# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# The frame link and browser inputs. The browser host's web engine (WPE
# WebKit) is optional at build time: without it the host still builds with
# its test picture, so the engine and its tests never depend on a browser.
add_library(playplay_link src/link.cpp src/browser.cpp)
add_library(playplay::link ALIAS playplay_link)
target_include_directories(playplay_link PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(playplay_link PUBLIC playplay::core PRIVATE playplay_warnings)
include(GNUInstallDirs)
target_compile_definitions(playplay_link PRIVATE
  PLAYPLAY_LIBEXEC_DIR="${CMAKE_INSTALL_FULL_LIBEXECDIR}/playplay")

set(PLAYPLAY_BROWSER_WPE AUTO CACHE STRING "Build the WPE WebKit browser backend: AUTO (if found), ON or OFF")
set(PLAYPLAY_HAVE_WPE 0)
if(NOT PLAYPLAY_BROWSER_WPE STREQUAL "OFF")
  find_package(PkgConfig)
  if(PkgConfig_FOUND)
    pkg_check_modules(WPE IMPORTED_TARGET wpe-webkit-2.0 wpe-1.0 wpebackend-fdo-1.0 wayland-server glib-2.0)
  endif()
  if(WPE_FOUND)
    set(PLAYPLAY_HAVE_WPE 1)
  elseif(PLAYPLAY_BROWSER_WPE STREQUAL "ON")
    message(FATAL_ERROR "PLAYPLAY_BROWSER_WPE=ON but WPE WebKit was not found")
  else()
    message(STATUS "WPE WebKit not found: the browser host builds with its test picture only")
  endif()
endif()

add_executable(playplay-browser-host host/main.cpp host/backend_test.cpp)
target_link_libraries(playplay-browser-host PRIVATE playplay::link playplay_warnings)
target_compile_definitions(playplay-browser-host PRIVATE PLAYPLAY_HAVE_WPE=${PLAYPLAY_HAVE_WPE})
if(PLAYPLAY_HAVE_WPE)
  target_sources(playplay-browser-host PRIVATE host/backend_wpe.cpp)
  target_link_libraries(playplay-browser-host PRIVATE PkgConfig::WPE)
endif()
