# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
#
# playplay-view: the console (and Star Edit) in a window on the Plasma
# desktop. Built when the Wayland client library, the protocol files and
# wayland-scanner are there (Debian: libwayland-dev, wayland-protocols).
find_package(PkgConfig)
set(PLAYPLAY_HAVE_VIEWER 0 PARENT_SCOPE)
if(NOT PkgConfig_FOUND)
  return()
endif()
pkg_check_modules(VIEW_WL IMPORTED_TARGET wayland-client)
pkg_check_modules(VIEW_WLP wayland-protocols)
find_program(WAYLAND_SCANNER wayland-scanner)
if(NOT VIEW_WL_FOUND OR NOT VIEW_WLP_FOUND OR NOT WAYLAND_SCANNER)
  message(STATUS "Wayland client, wayland-protocols or wayland-scanner not found: playplay-view is not built")
  return()
endif()
pkg_get_variable(WL_PROTOCOLS_DIR wayland-protocols pkgdatadir)

set(gen ${CMAKE_CURRENT_BINARY_DIR}/wl)
file(MAKE_DIRECTORY ${gen})
set(wl_sources)
foreach(p "stable/xdg-shell/xdg-shell" "stable/viewporter/viewporter"
          "unstable/xdg-decoration/xdg-decoration-unstable-v1")
  get_filename_component(name ${p} NAME)
  set(xml ${WL_PROTOCOLS_DIR}/${p}.xml)
  add_custom_command(OUTPUT ${gen}/${name}-client.h
    COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${gen}/${name}-client.h
    DEPENDS ${xml} VERBATIM)
  add_custom_command(OUTPUT ${gen}/${name}.c
    COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${gen}/${name}.c
    DEPENDS ${xml} VERBATIM)
  list(APPEND wl_sources ${gen}/${name}-client.h ${gen}/${name}.c)
endforeach()
# The generated protocol code is C from wayland-scanner: none of our warnings.
add_library(playplay_view_wl STATIC ${wl_sources})
target_include_directories(playplay_view_wl SYSTEM PUBLIC ${gen})
target_link_libraries(playplay_view_wl PUBLIC PkgConfig::VIEW_WL)

add_executable(playplay-view playplay-view.cpp ../console/src/view_client.cpp)
target_include_directories(playplay-view PRIVATE ${PROJECT_SOURCE_DIR}/console/include)
target_link_libraries(playplay-view PRIVATE playplay_view_wl playplay_warnings)

include(GNUInstallDirs)
install(TARGETS playplay-view RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES playplay.desktop playplay-edit.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES ${PROJECT_SOURCE_DIR}/console/share/brand/icon-monitor.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps RENAME playplay.png)
install(FILES ${PROJECT_SOURCE_DIR}/console/share/brand/icon-edit.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps RENAME playplay-edit.png)
set(PLAYPLAY_HAVE_VIEWER 1 PARENT_SCOPE)
