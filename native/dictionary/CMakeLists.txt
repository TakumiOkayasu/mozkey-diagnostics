if(NOT DEFINED MOZKEY_SOURCE)
  set(MOZKEY_SOURCE "${PROJECT_SOURCE_DIR}/.upstream-mozkey")
endif()
cmake_path(ABSOLUTE_PATH MOZKEY_SOURCE BASE_DIRECTORY "${PROJECT_SOURCE_DIR}" NORMALIZE)
if(NOT EXISTS "${MOZKEY_SOURCE}/tools/dictionary")
  message(STATUS "Skipping offline daily profile: no Mozkey dictionary tools in MOZKEY_SOURCE")
  return()
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME daily_dictionary_offline COMMAND Python3::Interpreter -B
  "${CMAKE_CURRENT_SOURCE_DIR}/test_daily.py" "${MOZKEY_SOURCE}")
set_tests_properties(daily_dictionary_offline PROPERTIES TIMEOUT 60)
