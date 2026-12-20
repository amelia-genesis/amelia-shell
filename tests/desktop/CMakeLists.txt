cmake_minimum_required(VERSION 3.16)
project(amelia_desktop_tests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)
find_program(WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)

pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
set(XDG_SHELL_XML "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml")
if(NOT EXISTS "${XDG_SHELL_XML}")
  message(FATAL_ERROR "xdg-shell.xml not found at ${XDG_SHELL_XML}")
endif()

set(GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GENERATED_DIR}")

add_custom_command(
  OUTPUT "${GENERATED_DIR}/xdg-shell-client-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" client-header "${XDG_SHELL_XML}"
          "${GENERATED_DIR}/xdg-shell-client-protocol.h"
  DEPENDS "${XDG_SHELL_XML}"
  VERBATIM)

add_custom_command(
  OUTPUT "${GENERATED_DIR}/xdg-shell-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" private-code "${XDG_SHELL_XML}"
          "${GENERATED_DIR}/xdg-shell-protocol.c"
  DEPENDS "${XDG_SHELL_XML}"
  VERBATIM)

add_executable(wayland_probe
  wayland_probe.cc
  "${GENERATED_DIR}/xdg-shell-client-protocol.h"
  "${GENERATED_DIR}/xdg-shell-protocol.c")
target_include_directories(wayland_probe PRIVATE "${GENERATED_DIR}")
target_link_libraries(wayland_probe PRIVATE PkgConfig::WAYLAND_CLIENT)
