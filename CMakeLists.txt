# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
cmake_minimum_required(VERSION 3.25)
project(playplay_os VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(PLAYPLAY_BUILD_TESTS "Build the tests" ON)
option(PLAYPLAY_BUILD_BENCH "Build the benchmarks" ON)
option(PLAYPLAY_WERROR "Treat warnings as errors" OFF)
option(PLAYPLAY_SANITIZE "Build with address and undefined-behaviour sanitizers" OFF)

add_library(playplay_warnings INTERFACE)
target_compile_options(playplay_warnings INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
  $<$<BOOL:${PLAYPLAY_WERROR}>:-Werror>)

if(PLAYPLAY_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

add_subdirectory(core)
add_subdirectory(gfx)
add_subdirectory(link)
add_subdirectory(plugins)
add_subdirectory(encode)
find_package(Threads REQUIRED)
add_subdirectory(cast)
add_subdirectory(atsc)
add_subdirectory(sched)
add_subdirectory(edit)
add_subdirectory(spot)
add_subdirectory(mesh)
add_subdirectory(cg)
add_subdirectory(show)
add_subdirectory(console)
add_subdirectory(viewer)

if(PLAYPLAY_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(PLAYPLAY_BUILD_BENCH)
  add_subdirectory(bench)
endif()

if(PLAYPLAY_BUILD_TESTS)
  add_executable(gfx_demo examples/gfx_demo.cpp)
  target_link_libraries(gfx_demo PRIVATE playplay::gfx playplay::link playplay_warnings)
endif()

# Install: the self-test runner, tests and benchmark go to libexec so the
# phase 0 image can check itself on real or virtual hardware.
include(GNUInstallDirs)
set(PLAYPLAY_LIBEXEC ${CMAKE_INSTALL_LIBEXECDIR}/playplay)
install(PROGRAMS tools/run-selftest.sh DESTINATION ${PLAYPLAY_LIBEXEC} RENAME run-selftest)
install(PROGRAMS tools/check-atsc-ts.sh DESTINATION ${PLAYPLAY_LIBEXEC} RENAME check-atsc-ts)
# Desktop windows into the console as camera inputs (docs/io.md).
install(PROGRAMS tools/playplay-window-share DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES tools/playplay-window-share.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES bench/budgets.json DESTINATION ${CMAKE_INSTALL_DATADIR}/playplay)
# The animation engine and PlayPlay Studio (Python + GLSL), run by Star Edit's scene tools.
install(DIRECTORY anim/ DESTINATION ${CMAKE_INSTALL_DATADIR}/playplay/anim
        PATTERN "__pycache__" EXCLUDE PATTERN "demo/valley" EXCLUDE)
# The hypervisor host tools and the studio fabric (survey, live count, guest plan, join).
install(DIRECTORY host/ DESTINATION ${CMAKE_INSTALL_DATADIR}/playplay/host PATTERN "__pycache__" EXCLUDE)
install(PROGRAMS tools/playplay-studio DESTINATION ${CMAKE_INSTALL_BINDIR})
install(PROGRAMS tools/check_bench.py DESTINATION ${CMAKE_INSTALL_DATADIR}/playplay)
install(TARGETS pp_null_output LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/playplay/plugins)
install(TARGETS playplay-browser-host RUNTIME DESTINATION ${PLAYPLAY_LIBEXEC})
if(PLAYPLAY_BUILD_TESTS)
  install(TARGETS test_time test_pool test_graph test_tiers test_airlink test_cache test_air_path test_gfx test_gfx_gate test_link
          RUNTIME DESTINATION ${PLAYPLAY_LIBEXEC})
endif()
if(PLAYPLAY_BUILD_TESTS AND PLAYPLAY_HAVE_MPEG2)
  install(TARGETS test_mpeg2 test_cast_encode test_statmux_encode RUNTIME DESTINATION ${PLAYPLAY_LIBEXEC})
endif()
if(PLAYPLAY_BUILD_TESTS AND PLAYPLAY_HAVE_MPEG2 AND PLAYPLAY_HAVE_AC3)
  install(TARGETS test_atsc_encode RUNTIME DESTINATION ${PLAYPLAY_LIBEXEC})
endif()
if(PLAYPLAY_HAVE_CONSOLE)
  install(TARGETS playplay-console RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(TARGETS playplay-staredit playplay-nhtv playplay-spot playplay-mesh playplayctl pp playplay-tune playplay-standby RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES console/share/clock.html DESTINATION ${CMAKE_INSTALL_DATADIR}/playplay/console)
install(FILES show/pack/after-dark/scene.json DESTINATION ${CMAKE_INSTALL_DATADIR}/playplay/nhtv/after-dark)
install(FILES console/share/brand/logo.png console/share/brand/login.png console/share/brand/desktop.png
  console/share/brand/icon-automation.png console/share/brand/icon-edit.png console/share/brand/icon-encode.png
  console/share/brand/icon-monitor.png console/share/brand/icon-audio.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/playplay/console/brand)
install(FILES console/share/vapoursynth/_source.py console/share/vapoursynth/template.vpy
  console/share/vapoursynth/upscale-1080.vpy console/share/vapoursynth/deinterlace-bob.vpy
  DESTINATION ${CMAKE_INSTALL_DATADIR}/playplay/vapoursynth)
if(PLAYPLAY_BUILD_TESTS)
  install(TARGETS test_console test_heal test_aircheck test_handover test_onair test_command test_tray test_models test_view test_io test_audio test_out_shape test_net test_cast test_atsc test_statmux test_sched test_playout test_edit test_ai test_spot test_mesh test_mesh_connect test_cg test_buses test_show_render test_ledger test_callin test_episode test_puppet RUNTIME DESTINATION ${PLAYPLAY_LIBEXEC})
endif()
if(PLAYPLAY_BUILD_BENCH)
  install(TARGETS bench_graph bench_gfx RUNTIME DESTINATION ${PLAYPLAY_LIBEXEC})
endif()
