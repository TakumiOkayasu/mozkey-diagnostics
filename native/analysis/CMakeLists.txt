add_library(mozkey_analysis STATIC Analysis.cpp Resident.cpp Immediate.cpp Timeline.cpp)
target_include_directories(mozkey_analysis PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(mozkey_analysis PRIVATE mozkey_archive nlohmann_json::nlohmann_json)

mozkey_test(resident_analysis ResidentTest.cpp)
target_link_libraries(resident_analysis PRIVATE mozkey_analysis mozkey_archive)

mozkey_test(immediate_analysis ImmediateTest.cpp)
target_link_libraries(immediate_analysis PRIVATE mozkey_analysis mozkey_archive nlohmann_json::nlohmann_json)
