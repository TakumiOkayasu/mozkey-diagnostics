cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/Verify.cmake")

# Invalid commands must fail before an ETW session is started or a TIP is loaded.
function(check_usage tool status)
  execute_process(COMMAND "${ROOT}/${tool}.exe" RESULT_VARIABLE result TIMEOUT 15)
  if(NOT result STREQUAL status)
    message(FATAL_ERROR "${tool} returned ${result}, expected ${status}")
  endif()
endfunction()
check_usage(MozkeyTraceControl 87)
check_usage(Mozkey472Emulation 2)
