cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/Manifest.cmake")

if(NOT ROOT OR NOT IS_DIRECTORY "${ROOT}" OR IS_SYMLINK "${ROOT}"
    OR IS_SYMLINK "${ROOT}/native-build.json")
  message(FATAL_ERROR "Set ROOT to a helper bundle directory")
endif()
helper_manifest("${ROOT}" expected)
file(READ "${ROOT}/native-build.json" recorded)
if(NOT recorded STREQUAL expected)
  message(FATAL_ERROR "Source set or helper binary differs from the tested build")
endif()
