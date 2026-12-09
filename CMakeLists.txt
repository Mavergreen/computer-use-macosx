cmake_minimum_required(VERSION 3.25)
project(ComputerUseMacOSX LANGUAGES C OBJC)

find_package(MavericksShipyard REQUIRED)
include(MavericksSparkle)

if(NOT DEFINED COMPUTER_USE_VERSION)
  message(FATAL_ERROR "Set COMPUTER_USE_VERSION to the Shipyard-derived package version")
endif()

mavericks_add_updater_app(
  PRODUCT computer-use-macosx
  PRODUCT_NAME "Mavericks Computer Use"
  ALLOW_GENERIC
  VERSION "${COMPUTER_USE_VERSION}"
  CONFIRM_TITLE "Mavericks Computer Use updated"
  CONFIRM_BODY "Computer use sessions started after updating use the new server.")

add_executable(computer-use-macosx
  src/main.c
  src/server.c
  src/json.c
  src/py.c
  src/b64.c
  src/sys_posix.c
  src/sys_files.c
  src/stdin_loop.c
  src/mac/cu_actions.m)
set_target_properties(computer-use-macosx PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(computer-use-macosx PRIVATE -fno-objc-arc -Wall -Werror)
# spec: the compat guard's strict Objective-C analyzer reads an isKindOfClass: downcast only
#       from optimized code (src/mac/cu_actions.m's header says how the backend is written for it).
target_compile_options(computer-use-macosx PRIVATE -Os)
target_link_libraries(computer-use-macosx PRIVATE
  "-framework AppKit" "-framework ApplicationServices" "-framework Foundation")
mavericks_assert_binary_compatible(computer-use-macosx OBJC_STRICT)
