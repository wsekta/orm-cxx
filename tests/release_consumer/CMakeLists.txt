cmake_minimum_required(VERSION 3.31)
project(release-consumer LANGUAGES CXX)

find_package(orm-cxx CONFIG REQUIRED COMPONENTS sqlite3)
add_executable(quickstart main.cpp)
set_target_properties(quickstart PROPERTIES CXX_SCAN_FOR_MODULES ON)
target_link_libraries(quickstart PRIVATE orm-cxx::orm-cxx)

file(WRITE "${CMAKE_BINARY_DIR}/compiler.txt" "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
enable_testing()
add_test(
    NAME sqlite-quickstart
    COMMAND "${CMAKE_COMMAND}" "-DAPP=$<TARGET_FILE:quickstart>" "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/expected.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/check-output.cmake"
)
