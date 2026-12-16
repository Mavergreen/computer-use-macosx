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

set(CU_YYJSON_PIN "${CMAKE_CURRENT_SOURCE_DIR}/components/yyjson/version")
file(STRINGS "${CU_YYJSON_PIN}" CU_YYJSON_PIN_LINES REGEX "^(REPO|DIGEST|SHA256)=")
foreach(l IN LISTS CU_YYJSON_PIN_LINES)
  string(REGEX REPLACE "^([A-Z0-9]+)=(.*)$" "\\1" k "${l}")
  string(REGEX REPLACE "^([A-Z0-9]+)=(.*)$" "\\2" v "${l}")
  set(CU_YYJSON_${k} "${v}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CU_YYJSON_PIN}")
# platform: the tree's path names its commit, so a bump compiles fresh objects; the tarball's mtimes are the
# commit's, older than any object built before, and a fixed path would leave Make keeping the old ones.
set(CU_YYJSON_SOURCE_DIR "${CMAKE_CURRENT_BINARY_DIR}/yyjson-${CU_YYJSON_DIGEST}")
execute_process(COMMAND sh "${MavericksShipyard_SCRIPTS}/fetch_pinned_source.sh" "${CU_YYJSON_REPO}"
    "${CU_YYJSON_DIGEST}" "${CU_YYJSON_SHA256}" "${CU_YYJSON_SOURCE_DIR}"
  ERROR_VARIABLE CU_YYJSON_ERR RESULT_VARIABLE CU_YYJSON_RC)
if(NOT CU_YYJSON_RC EQUAL 0 OR NOT EXISTS "${CU_YYJSON_SOURCE_DIR}/src/yyjson.h")
  message(FATAL_ERROR "computer-use-macosx parses JSON with the yyjson pinned in components/yyjson/version "
    "(REPO '${CU_YYJSON_REPO}', DIGEST '${CU_YYJSON_DIGEST}', SHA256 '${CU_YYJSON_SHA256}'): "
    "fetch_pinned_source.sh exited ${CU_YYJSON_RC} and said: ${CU_YYJSON_ERR}")
endif()
message(STATUS "Computer use: yyjson ${CU_YYJSON_DIGEST} in ${CU_YYJSON_SOURCE_DIR}")
add_library(cu_yyjson OBJECT "${CU_YYJSON_SOURCE_DIR}/src/yyjson.c")
target_include_directories(cu_yyjson PUBLIC "${CU_YYJSON_SOURCE_DIR}/src")
set_target_properties(cu_yyjson PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(cu_yyjson PRIVATE -O2)
install(FILES "${CU_YYJSON_SOURCE_DIR}/LICENSE" DESTINATION share/doc/computer-use-macosx RENAME LICENSE-yyjson)
install(FILES man/computer-use-macosx.1 DESTINATION share/man/man1)

add_executable(computer-use-macosx
  src/main.c
  src/core/apps.c
  src/core/approval.c
  src/core/args.c
  src/core/batch.c
  src/core/capture.c
  src/core/coords.c
  src/core/core.c
  src/core/grants.c
  src/core/text.c
  src/core/tools.c
  src/host_walk.c
  src/loop_shared.c
  src/sys_posix.c
  src/sys_files.c
  src/mac/backend.m
  src/mac/host_mac.m
  src/mac/loop_gcd.m)
set_target_properties(computer-use-macosx PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(computer-use-macosx PRIVATE -fno-objc-arc -Wall -Werror)
target_compile_definitions(computer-use-macosx PRIVATE CU_VERSION="${COMPUTER_USE_VERSION}")
# spec: the compat guard's strict Objective-C analyzer reads an isKindOfClass: downcast only
#       from optimized code (src/mac/backend.m's header says how the backend is written for it).
target_compile_options(computer-use-macosx PRIVATE -Os)
option(CU_AX_DIAGNOSTIC "Include the disposable desktop trust probe" OFF)
if(CU_AX_DIAGNOSTIC)
  target_compile_definitions(computer-use-macosx PRIVATE CU_AX_DIAGNOSTIC=1)
  add_executable(ax-fixture MACOSX_BUNDLE tests/action-review/ax_fixture.m)
  set_target_properties(ax-fixture PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Button Fixture"
    MACOSX_BUNDLE_GUI_IDENTIFIER local.mavergreen.ButtonFixture)
  target_compile_options(ax-fixture PRIVATE -fno-objc-arc -Wall -Werror)
  target_link_libraries(ax-fixture PRIVATE "-framework AppKit" "-framework Foundation")
endif()
target_link_libraries(computer-use-macosx PRIVATE cu_yyjson
  "-framework AppKit" "-framework ApplicationServices" "-framework Foundation")
mavericks_assert_binary_compatible(computer-use-macosx OBJC_STRICT)
