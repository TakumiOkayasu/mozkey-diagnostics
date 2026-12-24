include(FetchContent)
enable_language(C)

# Use the same static CRT as the EXE, also in libzip's pre-CMP0091 subproject.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
get_property(project_options DIRECTORY PROPERTY COMPILE_OPTIONS)
set_property(DIRECTORY PROPERTY COMPILE_OPTIONS "")
set(ZLIB_BUILD_SHARED OFF)
set(ZLIB_BUILD_TESTING OFF)
set(ZLIB_INSTALL OFF)
# zlib 1.3.2, libzip 1.12.1. Use the verified sources for libzip's find_package(ZLIB).
FetchContent_Declare(ZLIB
  URL https://codeload.github.com/madler/zlib/tar.gz/da607da739fa6047df13e66a2af6b8bec7c2a498
  URL_HASH SHA256=b9258cf6254e7f7c37f1cd61dba943a1c5ea3cff5718c789834dac359094f5f7
  OVERRIDE_FIND_PACKAGE)
FetchContent_MakeAvailable(ZLIB)
add_library(ZLIB::ZLIB ALIAS zlibstatic)

foreach(option BUILD_SHARED_LIBS BUILD_TOOLS BUILD_REGRESS BUILD_OSSFUZZ BUILD_DOC
    BUILD_EXAMPLES LIBZIP_DO_INSTALL ENABLE_BZIP2 ENABLE_LZMA ENABLE_ZSTD
    ENABLE_GNUTLS ENABLE_MBEDTLS ENABLE_FDOPEN)
  set(${option} OFF)
endforeach()
if(WIN32)
  set(ENABLE_OPENSSL OFF)
  set(ENABLE_WINDOWS_CRYPTO ON)
endif()
FetchContent_Declare(libzip
  URL https://codeload.github.com/nih-at/libzip/tar.gz/8e037534ccd62f444abbe4ce265443ee74bbfeb3
  URL_HASH SHA256=2f0ebf5cec497beaebe0b91e00c8572904864d1e7a3c1c43c644d8d39ad3ea13)
FetchContent_MakeAvailable(libzip)
set_property(DIRECTORY PROPERTY COMPILE_OPTIONS "${project_options}")

add_library(mozkey_archive STATIC Archive.cpp)
target_include_directories(mozkey_archive PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(mozkey_archive PUBLIC cxx_std_23)
target_link_libraries(mozkey_archive PRIVATE libzip::zip)

if(NOT DEFINED BUILD_TESTING OR BUILD_TESTING)
  add_executable(archive_test ArchiveTest.cpp)
  target_link_libraries(archive_test PRIVATE mozkey_archive libzip::zip)
  if(MSVC)
    target_compile_options(archive_test PRIVATE /utf-8)
  endif()
  add_test(NAME archive_test COMMAND archive_test)
  find_package(Python3 QUIET COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME archive_interop COMMAND Python3::Interpreter
      "${CMAKE_CURRENT_SOURCE_DIR}/Interop.py" "$<TARGET_FILE:archive_test>")
  endif()
endif()
