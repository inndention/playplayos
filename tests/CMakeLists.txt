# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
foreach(t test_time test_pool test_graph test_tiers test_airlink)
  add_executable(${t} ${t}.cpp)
  target_link_libraries(${t} PRIVATE playplay::core playplay_warnings)
  add_test(NAME ${t} COMMAND ${t})
endforeach()

add_executable(test_air_path test_air_path.cpp ${PROJECT_SOURCE_DIR}/testing/alloc_counter.cpp)
target_link_libraries(test_air_path PRIVATE playplay::core playplay_warnings)
add_test(NAME test_air_path COMMAND test_air_path)
set_tests_properties(test_air_path PROPERTIES LABELS "gate")

add_executable(test_gfx test_gfx.cpp)
target_link_libraries(test_gfx PRIVATE playplay::gfx playplay_warnings)
add_test(NAME test_gfx COMMAND test_gfx)

add_executable(test_gfx_gate test_gfx_gate.cpp ${PROJECT_SOURCE_DIR}/testing/alloc_counter.cpp)
target_link_libraries(test_gfx_gate PRIVATE playplay::gfx playplay_warnings)
add_test(NAME test_gfx_gate COMMAND test_gfx_gate)
set_tests_properties(test_gfx_gate PROPERTIES LABELS "gate")

add_executable(test_link test_link.cpp ${PROJECT_SOURCE_DIR}/testing/alloc_counter.cpp)
target_link_libraries(test_link PRIVATE playplay::link playplay_warnings)
add_test(NAME test_link COMMAND test_link $<TARGET_FILE:playplay-browser-host>)
add_executable(test_quality test_quality.cpp)
target_link_libraries(test_quality PRIVATE playplay::link playplay_warnings)
add_test(NAME test_quality COMMAND test_quality)
set_tests_properties(test_link PROPERTIES LABELS "gate")

add_executable(test_sched test_sched.cpp)
target_link_libraries(test_sched PRIVATE playplay::sched playplay_warnings)
add_test(NAME test_sched COMMAND test_sched)

add_executable(test_playout test_playout.cpp)
target_link_libraries(test_playout PRIVATE playplay::sched playplay_warnings)
add_test(NAME test_playout COMMAND test_playout)

add_executable(test_edit test_edit.cpp)
target_link_libraries(test_edit PRIVATE playplay::edit playplay_warnings)
add_test(NAME test_edit COMMAND test_edit)

add_executable(test_ai test_ai.cpp)
target_link_libraries(test_ai PRIVATE playplay::edit Threads::Threads playplay_warnings)
add_test(NAME test_ai COMMAND test_ai)

add_executable(test_spot test_spot.cpp)
target_link_libraries(test_spot PRIVATE playplay::spot playplay::sched playplay::gfx playplay_warnings)
add_test(NAME test_spot COMMAND test_spot)

add_executable(test_mesh test_mesh.cpp)
target_link_libraries(test_mesh PRIVATE playplay::mesh playplay::edit playplay_warnings)
add_test(NAME test_mesh COMMAND test_mesh)
add_executable(test_mesh_connect test_mesh_connect.cpp)
target_link_libraries(test_mesh_connect PRIVATE playplay::mesh playplay::edit playplay_warnings)
add_test(NAME test_mesh_connect COMMAND test_mesh_connect)

add_executable(test_cg test_cg.cpp)
target_link_libraries(test_cg PRIVATE playplay::cg playplay_warnings)
add_test(NAME test_cg COMMAND test_cg)

add_executable(test_console test_console.cpp)
target_link_libraries(test_console PRIVATE playplay::console playplay_warnings)
add_test(NAME test_console COMMAND test_console)
add_executable(test_aircheck test_aircheck.cpp)
target_link_libraries(test_aircheck PRIVATE playplay::console playplay_warnings)
add_test(NAME test_aircheck COMMAND test_aircheck)
add_executable(test_handover test_handover.cpp)
target_link_libraries(test_handover PRIVATE playplay::console playplay_warnings)
add_test(NAME test_handover COMMAND test_handover)
add_executable(test_onair test_onair.cpp)
target_link_libraries(test_onair PRIVATE playplay::console playplay_warnings)
add_test(NAME test_onair COMMAND test_onair)

add_executable(test_heal test_heal.cpp)
target_link_libraries(test_heal PRIVATE playplay::console playplay_warnings)
add_test(NAME test_heal COMMAND test_heal)
# The standby engine program end to end (it needs loopback for its UDP).
add_test(NAME test_heal_standby COMMAND test_heal --standby $<TARGET_FILE:playplay-standby>)
add_executable(test_command test_command.cpp)
target_link_libraries(test_command PRIVATE playplay::console playplay_warnings)
add_test(NAME test_command COMMAND test_command)
add_executable(test_scene_actions test_scene_actions.cpp)
target_link_libraries(test_scene_actions PRIVATE playplay::console playplay_warnings)
add_test(NAME test_scene_actions COMMAND test_scene_actions ${PROJECT_SOURCE_DIR}/anim)

add_executable(test_pp test_pp.cpp)
target_link_libraries(test_pp PRIVATE playplay::console playplay_warnings)
add_test(NAME test_pp COMMAND test_pp)
add_executable(test_models test_models.cpp)
target_link_libraries(test_models PRIVATE playplay::console playplay_warnings)
add_test(NAME test_models COMMAND test_models)
add_executable(test_view test_view.cpp)
target_link_libraries(test_view PRIVATE playplay::console playplay_warnings)
add_test(NAME test_view COMMAND test_view)
add_executable(test_tray test_tray.cpp)
target_link_libraries(test_tray PRIVATE playplay::console playplay_warnings)
add_test(NAME test_tray COMMAND test_tray)

add_executable(test_io test_io.cpp)
target_link_libraries(test_io PRIVATE playplay::console playplay_warnings)
add_test(NAME test_io COMMAND test_io)
add_executable(test_audio test_audio.cpp)
target_link_libraries(test_audio PRIVATE playplay::console playplay_warnings)
add_test(NAME test_audio COMMAND test_audio)
add_executable(test_out_shape test_out_shape.cpp)
target_link_libraries(test_out_shape PRIVATE playplay::console playplay_warnings)
add_test(NAME test_out_shape COMMAND test_out_shape)
add_executable(test_links test_links.cpp)
target_link_libraries(test_links PRIVATE playplay::console playplay_warnings)
add_test(NAME test_links COMMAND test_links)

add_executable(test_mv test_mv.cpp)
target_link_libraries(test_mv PRIVATE playplay::console playplay_warnings)
add_test(NAME test_mv COMMAND test_mv)

add_executable(test_net test_net.cpp)
target_link_libraries(test_net PRIVATE playplay::console playplay_warnings)
add_test(NAME test_net COMMAND test_net)

# NDI against a made-up runtime, loaded with dlopen like a real one.
add_library(fakendi SHARED fake_ndi.cpp)
target_link_libraries(fakendi PRIVATE Threads::Threads)
add_executable(test_ndi test_ndi.cpp)
target_link_libraries(test_ndi PRIVATE playplay::console playplay_warnings ${CMAKE_DL_LIBS})
target_compile_definitions(test_ndi PRIVATE FAKE_NDI_LIB="$<TARGET_FILE:fakendi>")
add_dependencies(test_ndi fakendi)
add_test(NAME test_ndi COMMAND test_ndi)

# The plugin ABI must stay plain C and load with dlopen.
add_executable(test_plugin_load test_plugin_load.c)
target_link_libraries(test_plugin_load PRIVATE playplay_plugin_abi ${CMAKE_DL_LIBS})
add_dependencies(test_plugin_load pp_null_output)
add_test(NAME test_plugin_load COMMAND test_plugin_load $<TARGET_FILE:pp_null_output>)

if(PLAYPLAY_HAVE_MPEG2)
  add_executable(test_mpeg2 test_mpeg2.cpp ${PROJECT_SOURCE_DIR}/testing/alloc_counter.cpp)
  target_link_libraries(test_mpeg2 PRIVATE playplay::encode playplay::gfx playplay_warnings)
  add_test(NAME test_mpeg2 COMMAND test_mpeg2)

  add_executable(test_cast_encode test_cast_encode.cpp)
  target_link_libraries(test_cast_encode PRIVATE playplay::cast playplay_warnings)
  add_test(NAME test_cast_encode COMMAND test_cast_encode)
endif()

add_executable(test_cast test_cast.cpp)
target_link_libraries(test_cast PRIVATE playplay::cast playplay_warnings)
add_test(NAME test_cast COMMAND test_cast)

add_executable(test_atsc test_atsc.cpp)
target_link_libraries(test_atsc PRIVATE playplay::atsc playplay_warnings)
add_test(NAME test_atsc COMMAND test_atsc)

add_executable(test_statmux test_statmux.cpp)
target_link_libraries(test_statmux PRIVATE playplay::atsc playplay_warnings)
add_test(NAME test_statmux COMMAND test_statmux)

if(PLAYPLAY_HAVE_MPEG2 AND PLAYPLAY_HAVE_AC3)
  add_executable(test_atsc_encode test_atsc_encode.cpp)
  target_link_libraries(test_atsc_encode PRIVATE playplay::atsc playplay::encode playplay_warnings)
  add_test(NAME test_atsc_encode COMMAND test_atsc_encode)
endif()

if(PLAYPLAY_HAVE_MPEG2)
  add_executable(test_statmux_encode test_statmux_encode.cpp)
  target_link_libraries(test_statmux_encode PRIVATE playplay::atsc playplay::encode playplay_warnings)
  add_test(NAME test_statmux_encode COMMAND test_statmux_encode)
endif()

add_executable(test_render test_render.cpp)
target_link_libraries(test_render PRIVATE playplay::edit playplay_warnings)
add_test(NAME test_render COMMAND test_render)

add_executable(test_remote test_remote.cpp)
target_link_libraries(test_remote PRIVATE playplay::console playplay_warnings)
add_test(NAME test_remote COMMAND test_remote)

add_executable(test_tune test_tune.cpp)
target_link_libraries(test_tune PRIVATE playplay_warnings)
add_test(NAME test_tune COMMAND test_tune $<TARGET_FILE:playplay-tune>)

add_executable(test_cache test_cache.cpp)
target_link_libraries(test_cache PRIVATE playplay::sched playplay_warnings)
add_test(NAME test_cache COMMAND test_cache)

# The desktop's window-share tool, without a desktop.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME test_window_share
           COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_window_share.py
                   ${PROJECT_SOURCE_DIR}/tools/playplay-window-share)
  # Every test the image's self-test runs is installed into the image.
  add_test(NAME test_selftest_list
           COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_selftest_list.py ${PROJECT_SOURCE_DIR})
  # Shader animation libraries and examples: compile, render small, check.
  # Passes with a skip where there's no OpenGL 3.3; the anim CI job requires it.
  add_test(NAME test_anim
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_anim.py ${PROJECT_SOURCE_DIR})
  # The scene renderer (anim/scene): looks, motion, fluids, audio and review notes; the GPU part skips
  # where there's no OpenGL 4.5, and the anim CI job requires it.
  add_test(NAME test_scene
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_scene.py ${PROJECT_SOURCE_DIR})
  add_test(NAME test_host
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_host.py ${PROJECT_SOURCE_DIR})
  add_test(NAME test_studio
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_studio.py ${PROJECT_SOURCE_DIR})
endif()

add_executable(test_buses test_buses.cpp)
target_link_libraries(test_buses PRIVATE playplay::show playplay_warnings)
add_test(NAME test_buses COMMAND test_buses)

add_executable(test_show_render test_show_render.cpp)
target_link_libraries(test_show_render PRIVATE playplay::show playplay_warnings)
add_test(NAME test_show_render COMMAND test_show_render)

add_executable(test_ledger test_ledger.cpp)
target_link_libraries(test_ledger PRIVATE playplay::show playplay_warnings)
add_test(NAME test_ledger COMMAND test_ledger)
if(NOT PLAYPLAY_SANITIZE)
  # The whole 30 s at 1080p60 (docs/nhtv.md, phase 2); too slow with the sanitizers.
  add_test(NAME nhtv_render_30s COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/nhtv_render_30s.sh
    $<TARGET_FILE:playplay-nhtv> ${PROJECT_SOURCE_DIR}/show/pack/after-dark/scene.json)
  # It renders the 30 s twice; an unoptimised (Debug) build takes about
  # 5 minutes a pass on a cloud runner, so give it room.
  set_tests_properties(nhtv_render_30s PROPERTIES TIMEOUT 1200)
endif()

add_executable(test_puppet test_puppet.cpp)
target_link_libraries(test_puppet PRIVATE playplay::show playplay_warnings)
add_test(NAME test_puppet COMMAND test_puppet)

add_executable(test_callin test_callin.cpp)
target_link_libraries(test_callin PRIVATE playplay::show playplay_warnings)
add_test(NAME test_callin COMMAND test_callin)

add_executable(test_episode test_episode.cpp)
target_link_libraries(test_episode PRIVATE playplay::show playplay_warnings)
add_test(NAME test_episode COMMAND test_episode)
set_tests_properties(test_episode test_sched PROPERTIES ENVIRONMENT "PLAYPLAY_SOURCE_DIR=${PROJECT_SOURCE_DIR}")
