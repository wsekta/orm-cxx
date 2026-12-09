cmake_minimum_required(VERSION 3.23)
project(orm_cxx_sqlserver_odbc_probe LANGUAGES CXX)

option(SQLSERVER_PROBE_USE_SYSTEM_SOCI "Use an installed SOCI 4.1.4 with ODBC support" OFF)

if(SQLSERVER_PROBE_USE_SYSTEM_SOCI)
    if(VCPKG_TARGET_TRIPLET AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # The vcpkg target carries libltdl for static unixODBC, which FindODBC does not discover.
        find_package(unofficial-unixodbc CONFIG REQUIRED)
        set(probe_odbc_target unofficial::unixodbc::unixodbc)
    endif()
    find_package(SOCI 4.1.4 EXACT CONFIG REQUIRED)
else()
    set(SOCI_SHARED OFF)
    set(SOCI_TESTS OFF)
    set(SOCI_INSTALL OFF)
    set(SOCI_LTO OFF)
    set(WITH_BOOST OFF)
    foreach(
        backend
        DB2
        EMPTY
        FIREBIRD
        MYSQL
        ORACLE
        POSTGRESQL
        SQLITE3
    )
        set(SOCI_${backend} OFF)
    endforeach()
    set(SOCI_ODBC ON)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../../externals/soci" soci EXCLUDE_FROM_ALL)
endif()

foreach(candidate SOCI::ODBC SOCI::soci_odbc SOCI::soci_odbc_static soci::soci_odbc)
    if(TARGET ${candidate})
        set(soci_odbc_target ${candidate})
        break()
    endif()
endforeach()
if(NOT soci_odbc_target)
    message(FATAL_ERROR "The SQL Server probe needs SOCI 4.1.4 built with its ODBC backend.")
endif()

add_executable(orm_cxx_sqlserver_odbc_probe Probe.cpp)
target_compile_features(orm_cxx_sqlserver_odbc_probe PRIVATE cxx_std_20)
target_compile_definitions(orm_cxx_sqlserver_odbc_probe PRIVATE NOMINMAX)
target_link_libraries(orm_cxx_sqlserver_odbc_probe PRIVATE ${soci_odbc_target} ${probe_odbc_target})

enable_testing()
add_test(NAME sqlserver-odbc-probe COMMAND orm_cxx_sqlserver_odbc_probe)
set_tests_properties(sqlserver-odbc-probe PROPERTIES TIMEOUT 180)
