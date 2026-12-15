# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
add_library(playplay_plugin_abi INTERFACE)
target_include_directories(playplay_plugin_abi INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

# Example output plugin that accepts frames and throws them away.
add_library(pp_null_output MODULE null_output/null_output.c)
target_link_libraries(pp_null_output PRIVATE playplay_plugin_abi)
set_target_properties(pp_null_output PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
