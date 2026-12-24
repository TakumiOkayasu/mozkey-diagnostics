add_executable(helper_fixture Fixture.cpp)
add_test(NAME helper_manifest COMMAND "${CMAKE_COMMAND}" "-DFIXTURE=$<TARGET_FILE:helper_fixture>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/TestManifest.cmake")

if(NOT WIN32)
  return()
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
  message(FATAL_ERROR "Build the native helpers with an x64 Visual Studio compiler")
endif()

include(Manifest.cmake)
set(source "${PROJECT_SOURCE_DIR}")
helper_paths("${source}" paths)
foreach(path IN LISTS paths)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}/${path}")
endforeach()
helper_sources("${source}" sources)
string(SHA256 revision "${sources}")

add_executable(Decode-MozkeyTrace "${source}/Decode-MozkeyTrace.cpp" "${source}/interop/EtwTraceReader.cpp")
add_executable(MozkeyTraceControl "${source}/MozkeyTraceControl.cpp" "${source}/interop/EtwTraceSession.cpp")
add_executable(Mozkey472Emulation "${source}/Mozkey472Emulation.cpp" "${source}/interop/TsfEmulation.cpp")
target_link_libraries(Decode-MozkeyTrace PRIVATE advapi32)
target_link_libraries(MozkeyTraceControl PRIVATE advapi32)
target_link_libraries(Mozkey472Emulation PRIVATE ole32 oleaut32 user32 uuid dbghelp)
target_compile_options(Mozkey472Emulation PRIVATE /W4)

foreach(tool IN LISTS helper_tools)
  target_compile_definitions(${tool} PRIVATE MOZKEY_HELPER_REVISION=${revision})
  add_custom_command(TARGET ${tool} POST_BUILD
    COMMAND "${CMAKE_COMMAND}" "-DBINARY=$<TARGET_FILE:${tool}>" "-DREVISION=${revision}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/Seal.cmake" VERBATIM)
endforeach()

set(bundle "${CMAKE_BINARY_DIR}/native-helpers/$<CONFIG>")
add_custom_target(native_helpers ALL
  COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${source}" "-DREVISION=${revision}"
    "-DBIN=$<TARGET_FILE_DIR:Decode-MozkeyTrace>" "-DROOT=${bundle}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/Publish.cmake"
  DEPENDS ${helper_tools} VERBATIM)
add_test(NAME helper_binaries COMMAND "${CMAKE_COMMAND}" "-DROOT=${bundle}"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/TestBinaries.cmake")
set_tests_properties(helper_binaries PROPERTIES FIXTURES_SETUP VerifiedHelpers)
add_test(NAME decoder_contracts COMMAND "${bundle}/Decode-MozkeyTrace.exe" --self-test)
set_tests_properties(decoder_contracts PROPERTIES FIXTURES_REQUIRED VerifiedHelpers TIMEOUT 60)
