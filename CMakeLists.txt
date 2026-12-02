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
