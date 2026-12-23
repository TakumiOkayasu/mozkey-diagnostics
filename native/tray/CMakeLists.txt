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
