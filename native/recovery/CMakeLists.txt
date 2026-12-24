# The source checkout is optional for native-only local tests. CI checks it
# out before configuring the native targets.
if(NOT DEFINED MOZKEY_SOURCE)
  set(MOZKEY_SOURCE "${PROJECT_SOURCE_DIR}/.upstream-mozkey")
  if(NOT EXISTS "${MOZKEY_SOURCE}")
    message(STATUS "Skipping recovery probes: configure with -DMOZKEY_SOURCE=<Mozkey v1.4.0>")
    return()
  endif()
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)
cmake_path(ABSOLUTE_PATH MOZKEY_SOURCE BASE_DIRECTORY "${PROJECT_SOURCE_DIR}" NORMALIZE)
set(tip "${MOZKEY_SOURCE}/src/win32/tip")
set(root "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(probes baseline/Lookup.inc recovery/Lookup.inc baseline/Observation.inc recovery/Observation.inc
           producer/Lookup.inc producer/Observation.inc producer/Observer.inc)
add_custom_command(
  OUTPUT ${probes}
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/extract.py"
          "${MOZKEY_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}"
  DEPENDS extract.py producer/RecoveryProbe.patch
          "${root}/Mozkey-v1.4.0-diagnostics.patch" "${root}/Mozkey-545-focus.patch"
          "${tip}/tip_keyevent_handler.cc" "${tip}/tip_edit_session.cc"
          "${tip}/tip_text_service.cc" "${tip}/tip_text_service.h"
  VERBATIM
)
add_custom_target(focus_probes DEPENDS ${probes})
foreach(variant IN ITEMS baseline recovery producer)
  mozkey_test(focus_${variant} FocusRecoveryTest.cpp)
  add_dependencies(focus_${variant} focus_probes)
  target_include_directories(focus_${variant} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${variant}")
  target_compile_definitions(focus_${variant} PRIVATE EXPECT_RECOVERY=$<NOT:$<STREQUAL:${variant},baseline>>)
endforeach()
target_compile_definitions(focus_producer PRIVATE TEST_RECOVERY_WINDOW)
mozkey_test(recovery_window producer/ObserverTest.cpp)
add_dependencies(recovery_window focus_probes)
target_include_directories(recovery_window PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/producer")
