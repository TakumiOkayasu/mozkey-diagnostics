add_library(mozkey_completion STATIC Report.cpp)
target_link_libraries(mozkey_completion PUBLIC mozkey_interval PRIVATE nlohmann_json::nlohmann_json)
mozkey_test(completion_contracts CompletionTest.cpp)
target_link_libraries(completion_contracts PRIVATE mozkey_completion nlohmann_json::nlohmann_json)
mozkey_test(diagnosis_arguments OptionsTest.cpp)

add_test(NAME preview_contents COMMAND "${CMAKE_COMMAND}" "-DFIXTURE=$<TARGET_FILE:helper_fixture>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/TestPreview.cmake")

if(WIN32)
  enable_language(RC)
  add_library(mozkey_trace STATIC ../../interop/EtwTraceSession.cpp ../../interop/EtwTraceReader.cpp)
  target_compile_definitions(mozkey_trace PRIVATE MOZKEY_STRUCTURED)
  target_link_libraries(mozkey_trace PUBLIC advapi32 PRIVATE tdh)
  add_executable(MozkeyDiagnosticsNative Main.cpp Native.rc ../../resident/EtwBroker.cpp)
  target_compile_definitions(MozkeyDiagnosticsNative PRIVATE UNICODE _UNICODE)
  target_link_libraries(MozkeyDiagnosticsNative PRIVATE mozkey_completion mozkey_protection mozkey_archive mozkey_analysis mozkey_manual mozkey_tray mozkey_buttons mozkey_guided
    mozkey_trace shell32 user32 ole32 uuid)
  if(MSVC)
    target_link_options(MozkeyDiagnosticsNative PRIVATE /DEPENDENTLOADFLAG:0x800)
  endif()
  mozkey_test(standalone_preview StandaloneTest.cpp)
  add_dependencies(standalone_preview MozkeyDiagnosticsNative)
  target_link_libraries(standalone_preview PRIVATE mozkey_archive nlohmann_json::nlohmann_json)
  set_tests_properties(standalone_preview PROPERTIES TIMEOUT 55)

  install(TARGETS MozkeyDiagnosticsNative RUNTIME DESTINATION . COMPONENT NativePreview)
  install(FILES ../archive/ThirdPartyNotices.txt json-license.txt DESTINATION . COMPONENT NativePreview)
  install(CODE "
    set(ROOT \"\${CMAKE_INSTALL_PREFIX}\")
    set(BINARY \"$<TARGET_FILE:MozkeyDiagnosticsNative>\")
    include(\"${CMAKE_CURRENT_SOURCE_DIR}/VerifyPreview.cmake\")
  " COMPONENT NativePreview)
endif()
