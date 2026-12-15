# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
foreach(t test_time test_pool test_graph)
  add_executable(${t} ${t}.cpp)
  target_link_libraries(${t} PRIVATE playplay::core playplay_warnings)
  add_test(NAME ${t} COMMAND ${t})
endforeach()

add_executable(test_air_path test_air_path.cpp ${PROJECT_SOURCE_DIR}/testing/alloc_counter.cpp)
target_link_libraries(test_air_path PRIVATE playplay::core playplay_warnings)
add_test(NAME test_air_path COMMAND test_air_path)
set_tests_properties(test_air_path PROPERTIES LABELS "gate")

# The plugin ABI must stay plain C and load with dlopen.
add_executable(test_plugin_load test_plugin_load.c)
target_link_libraries(test_plugin_load PRIVATE playplay_plugin_abi ${CMAKE_DL_LIBS})
add_dependencies(test_plugin_load pp_null_output)
add_test(NAME test_plugin_load COMMAND test_plugin_load $<TARGET_FILE:pp_null_output>)
