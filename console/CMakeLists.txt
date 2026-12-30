# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# The operator console. The switcher, multiviewer and web control are a
# library so the tests can drive them; the program adds the screen (DRM/KMS
# through libdrm) and the keyboard (evdev).
include(GNUInstallDirs)
add_library(playplay_console src/switcher.cpp src/multiview.cpp src/control.cpp src/page.cpp src/show_page.cpp src/desktop.cpp src/cast_hub.cpp src/star_edit.cpp src/spot_lab.cpp src/files.cpp src/actions.cpp src/settings.cpp src/agent.cpp src/desktop_actions.cpp src/desktop_settings.cpp src/desktop_links.cpp src/desktop_mv.cpp
    src/desktop_share.cpp src/desktop_show.cpp src/desktop_ledger.cpp src/desktop_callin.cpp src/show_out.cpp src/tray.cpp src/io_scan.cpp src/io_capture.cpp src/io_virtual.cpp src/out_shape.cpp src/io_hub.cpp src/audio_hub.cpp
    src/desktop_io.cpp src/desktop_cg.cpp src/desktop_agent.cpp src/desktop_render.cpp src/desktop_cache.cpp src/desktop_studio.cpp src/desktop_scene.cpp src/desktop_heal.cpp src/desktop_aircheck.cpp src/desktop_plasma.cpp
    src/desktop_onair.cpp src/aircheck.cpp src/handover.cpp src/playout.cpp src/heal.cpp src/standby.cpp src/render_queue.cpp src/remote.cpp src/links.cpp src/mv_build.cpp src/remote_page.cpp src/net_find.cpp src/net_hub.cpp src/ndi.cpp src/brand.cpp src/models.cpp src/local_view.cpp src/view_client.cpp)
add_library(playplay::console ALIAS playplay_console)
target_include_directories(playplay_console PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(playplay_console PUBLIC playplay::gfx playplay::link playplay::cast playplay::sched playplay::edit playplay::spot playplay::mesh playplay::cg playplay::show Threads::Threads PRIVATE playplay_warnings ${CMAKE_DL_LIBS})
target_compile_definitions(playplay_console PRIVATE
  PLAYPLAY_CONSOLE_SHARE_DIR="${CMAKE_INSTALL_FULL_DATADIR}/playplay/console"
  PLAYPLAY_VAPOURSYNTH_DIR="${CMAKE_INSTALL_FULL_DATADIR}/playplay/vapoursynth"
  PLAYPLAY_CONSOLE_SOURCE_SHARE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/share")

# MJPEG cameras need a decoder: libavcodec when it is there (Debian:
# libavcodec-dev to build). Without it, cameras that send YUYV, UYVY or NV12
# still work.
find_package(PkgConfig)
if(PkgConfig_FOUND)
  pkg_check_modules(CONSOLE_AV IMPORTED_TARGET libavcodec libavutil)
endif()
if(CONSOLE_AV_FOUND)
  target_link_libraries(playplay_console PRIVATE PkgConfig::CONSOLE_AV)
  target_compile_definitions(playplay_console PRIVATE PLAYPLAY_CONSOLE_HAVE_MJPEG=1)
else()
  message(STATUS "libavcodec not found: MJPEG cameras are not read")
endif()

# Runs the console's actions from a shell, through its API.
add_executable(playplayctl src/playplayctl.cpp)
target_link_libraries(playplayctl PRIVATE playplay::console playplay_warnings)
# The standby engine: filler on the console's outputs while it is down.
add_executable(playplay-standby src/standby_main.cpp)
target_link_libraries(playplay-standby PRIVATE playplay::console playplay_warnings)
# pp: the PlayPlay command line, with the assistant first.
add_executable(pp src/pp.cpp)
target_link_libraries(pp PRIVATE playplay::console playplay_warnings)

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
