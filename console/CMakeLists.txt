# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# The operator console. The switcher, multiviewer and web control are a
# library so the tests can drive them; the program adds the screen (DRM/KMS
# through libdrm) and the keyboard (evdev).
include(GNUInstallDirs)
add_library(playplay_console src/switcher.cpp src/multiview.cpp src/control.cpp src/page.cpp src/desktop.cpp src/cast_hub.cpp src/star_edit.cpp src/spot_lab.cpp src/files.cpp src/actions.cpp src/settings.cpp src/agent.cpp src/desktop_actions.cpp src/desktop_settings.cpp src/tray.cpp)
add_library(playplay::console ALIAS playplay_console)
target_include_directories(playplay_console PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_console PUBLIC playplay::gfx playplay::link playplay::cast playplay::sched playplay::edit playplay::spot playplay::mesh Threads::Threads PRIVATE playplay_warnings)
target_compile_definitions(playplay_console PRIVATE
  PLAYPLAY_CONSOLE_SHARE_DIR="${CMAKE_INSTALL_FULL_DATADIR}/playplay/console")

# Runs the console's actions from a shell, through its API.
add_executable(playplayctl src/playplayctl.cpp)
target_link_libraries(playplayctl PRIVATE playplay::console playplay_warnings)

set(PLAYPLAY_HAVE_CONSOLE 0 PARENT_SCOPE)
find_package(PkgConfig)
if(PkgConfig_FOUND)
  pkg_check_modules(DRM IMPORTED_TARGET libdrm)
endif()
if(DRM_FOUND)
  add_executable(playplay-console src/main.cpp src/devices.cpp)
  target_link_libraries(playplay-console PRIVATE playplay::console PkgConfig::DRM playplay_warnings)
  set(PLAYPLAY_HAVE_CONSOLE 1 PARENT_SCOPE)
else()
  message(STATUS "libdrm not found: the operator console program is not built")
endif()
