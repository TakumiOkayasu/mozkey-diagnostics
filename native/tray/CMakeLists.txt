add_library(mozkey_tray STATIC Save.cpp)
target_link_libraries(mozkey_tray PRIVATE mozkey_archive)
if(WIN32)
  target_sources(mozkey_tray PRIVATE ../../resident/Tray.cpp ../../Decode-MozkeyTrace.cpp)
  target_compile_definitions(mozkey_tray PRIVATE UNICODE _UNICODE MOZKEY_RESIDENT MOZKEY_NATIVE_TRAY)
  target_link_libraries(mozkey_tray PRIVATE mozkey_observation mozkey_trace user32 shell32 ole32 uuid advapi32 wtsapi32)
endif()

mozkey_test(tray_archive SaveTest.cpp)
target_link_libraries(tray_archive PRIVATE mozkey_tray mozkey_archive)

mozkey_test(tray_field FieldTest.cpp)
target_link_libraries(tray_field PRIVATE mozkey_observation)

if(WIN32 AND MOZKEY_ETW_PROBE)
  add_executable(tray_rotation ../recovery/structured/EtwProbe.cpp ../../resident/Tray.cpp
    ../../resident/EtwBroker.cpp ../../Decode-MozkeyTrace.cpp Save.cpp)
  target_compile_definitions(tray_rotation PRIVATE UNICODE _UNICODE MOZKEY_RESIDENT MOZKEY_NATIVE_TRAY
    MOZKEY_TRAY_ROTATION_TEST)
  target_link_libraries(tray_rotation PRIVATE mozkey_archive mozkey_observation mozkey_trace
    user32 shell32 ole32 uuid advapi32 wtsapi32)
  add_test(NAME tray_rotation COMMAND tray_rotation)
  set_tests_properties(tray_rotation PROPERTIES RUN_SERIAL TRUE TIMEOUT 90)
endif()
