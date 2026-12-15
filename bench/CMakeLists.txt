# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
add_executable(bench_graph bench_graph.cpp ${PROJECT_SOURCE_DIR}/testing/alloc_counter.cpp)
target_link_libraries(bench_graph PRIVATE playplay::core playplay_warnings)

add_executable(bench_gfx bench_gfx.cpp)
target_link_libraries(bench_gfx PRIVATE playplay::gfx playplay_warnings)
