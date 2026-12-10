include_guard(GLOBAL)

function(orm_cxx_require_soci_version soci_target)
    get_target_property(soci_include_dirs "${soci_target}" INTERFACE_INCLUDE_DIRECTORIES)
    set(version_header_found OFF)
    foreach(directory IN LISTS soci_include_dirs)
        string(REGEX REPLACE "\\$<BUILD_INTERFACE:([^<>]*)>" "\\1" directory "${directory}")
        if(EXISTS "${directory}/soci/version.h")
            file(STRINGS "${directory}/soci/version.h" version_line REGEX "^#define SOCI_VERSION [0-9]+")
            string(REGEX REPLACE "^#define SOCI_VERSION ([0-9]+).*" "\\1" version_number "${version_line}")
            if(NOT version_number MATCHES "^[0-9]+$" OR version_number LESS 400104)
                message(FATAL_ERROR "orm-cxx requires SOCI 4.1.4 or newer.")
            endif()
            set(version_header_found ON)
        endif()
    endforeach()
    if(NOT version_header_found)
        message(
            FATAL_ERROR "Cannot verify the parent-provided SOCI version; expose soci/version.h in its public includes."
        )
    endif()
endfunction()

function(orm_cxx_require_oracle_mysql_client soci_target)
    # Resolve headers from the selected driver graph before trying platform defaults.
    set(pending_targets "${soci_target}")
    get_property(
        imported_targets
        DIRECTORY
        PROPERTY IMPORTED_TARGETS
    )
    foreach(imported_target IN LISTS imported_targets)
        if(imported_target MATCHES "[Mm][Yy][Ss][Qq][Ll]")
            list(APPEND pending_targets "${imported_target}")
        endif()
    endforeach()
    set(visited_targets)
    set(client_include_hints ${MYSQL_INCLUDE_DIR} ${MYSQL_INCLUDE_DIRS})
    while(pending_targets)
        list(POP_FRONT pending_targets current_target)
        if(NOT TARGET "${current_target}" OR current_target IN_LIST visited_targets)
            continue()
        endif()
        list(APPEND visited_targets "${current_target}")
        foreach(property INCLUDE_DIRECTORIES INTERFACE_INCLUDE_DIRECTORIES)
            get_target_property(target_includes "${current_target}" "${property}")
            # Conan CMakeDeps wraps its include paths in configuration expressions. Both configurations use the
            # package's public headers; unwrap these simple expressions before the configure-time probe.
            string(REGEX REPLACE "\\$<\\$<CONFIG:[^>]+>:([^<>]*)>" "\\1" target_includes "${target_includes}")
            string(REGEX REPLACE "\\$<BUILD_INTERFACE:([^<>]*)>" "\\1" target_includes "${target_includes}")
            foreach(directory IN LISTS target_includes)
                if(NOT directory MATCHES "\\$<" AND IS_DIRECTORY "${directory}")
                    list(APPEND client_include_hints "${directory}")
                endif()
            endforeach()
        endforeach()
        get_target_property(target_libraries "${current_target}" INTERFACE_LINK_LIBRARIES)
        foreach(library IN LISTS target_libraries)
            if(TARGET "${library}")
                list(APPEND pending_targets "${library}")
            endif()
        endforeach()
    endwhile()
    find_path(
        orm_cxx_mysql_client_include mysql.h
        HINTS ${client_include_hints}
        PATH_SUFFIXES mysql include/mysql include NO_CACHE
    )
    if(NOT orm_cxx_mysql_client_include)
        message(
            FATAL_ERROR
                "MySQL and MariaDB require the Oracle MySQL C client development headers (libmysql/libmysqlclient)."
        )
    endif()
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_INCLUDES "${orm_cxx_mysql_client_include}" ${client_include_hints})
    unset(orm_cxx_oracle_mysql_client CACHE)
    check_cxx_source_compiles(
        "#include <mysql.h>
#include <soci/version.h>
#if defined(MARIADB_BASE_VERSION) || defined(MARIADB_VERSION_ID)
#error ORM_CXX_REQUIRES_ORACLE_MYSQL_CLIENT
#endif
static_assert(SOCI_VERSION >= 400104, \"orm-cxx requires SOCI 4.1.4 or newer\");
int main() { auto mode = MYSQL_OPT_SSL_MODE; (void)mode; }"
        orm_cxx_oracle_mysql_client
    )
    if(NOT orm_cxx_oracle_mysql_client)
        message(
            FATAL_ERROR
                "MySQL and MariaDB require Oracle libmysql/libmysqlclient with SSL mode support; MariaDB Connector/C is not supported by this dependency contract."
        )
    endif()
endfunction()

function(orm_cxx_add_runtime_dependencies source_dir)
    if(ORM_CXX_ENABLE_SQLITE_BACKEND)
        find_package(SQLite3 REQUIRED)
        # SOCI and CMake's FindSQLite3 use different target namespaces for the same selected client.
        if(TARGET SQLite::SQLite3 AND NOT TARGET SQLite3::SQLite3)
            add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
        endif()
    endif()
    set(ORM_CXX_SOCI_NEEDS_OPENSSL
        OFF
        PARENT_SCOPE
    )
    set(soci_components core)
    if(ORM_CXX_ENABLE_SQLITE_BACKEND)
        list(APPEND soci_components sqlite3)
    endif()
    if(ORM_CXX_ENABLE_POSTGRESQL_BACKEND)
        list(APPEND soci_components postgresql)
    endif()
    set(mysql_family_enabled OFF)
    if(ORM_CXX_ENABLE_MYSQL_BACKEND OR ORM_CXX_ENABLE_MARIADB_BACKEND)
        set(mysql_family_enabled ON)
        list(APPEND soci_components mysql)
    endif()
    set(ORM_CXX_ODBC_TARGET
        ""
        PARENT_SCOPE
    )
    if(ORM_CXX_ENABLE_SQLSERVER_BACKEND)
        list(APPEND soci_components odbc)
        if(WIN32)
            set(ORM_CXX_ODBC_TARGET
                odbc32
                PARENT_SCOPE
            )
        elseif(VCPKG_TARGET_TRIPLET AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # The vcpkg target also supplies the libltdl dependency of static unixODBC.
            find_package(unofficial-unixodbc CONFIG REQUIRED)
            set(ORM_CXX_ODBC_TARGET
                unofficial::unixodbc::unixodbc
                PARENT_SCOPE
            )
        else()
            find_package(ODBC REQUIRED)
            set(ORM_CXX_ODBC_TARGET
                ODBC::ODBC
                PARENT_SCOPE
            )
        endif()
    endif()
    set(soci_export_core Core)
    set(soci_export_sqlite3 SQLite3)
    set(soci_export_postgresql PostgreSQL)
    set(soci_export_mysql MySQL)
    set(soci_export_odbc ODBC)
    set(soci_export_components)
    foreach(component IN LISTS soci_components)
        list(APPEND soci_export_components "${soci_export_${component}}")
    endforeach()
    set(ORM_CXX_SOCI_COMPONENTS
        "${soci_export_components}"
        PARENT_SCOPE
    )
    # Clear inherited targets so disabled drivers never leak into the link interface.
    foreach(component CORE SQLITE3 POSTGRESQL MYSQL ODBC)
        set(ORM_CXX_SOCI_${component}_TARGET
            ""
            PARENT_SCOPE
        )
        set(ORM_CXX_SOCI_${component}_INSTALLED_TARGET
            ""
            PARENT_SCOPE
        )
    endforeach()
    if(ORM_CXX_USE_SYSTEM_SOCI)
        find_package(SOCI 4.1.4 CONFIG REQUIRED COMPONENTS ${soci_export_components})

        foreach(component IN LISTS soci_components)
            # Recent SOCI exports component names; older packages and Conan distinguish static and shared targets. Keep
            # the exact exported name so installed consumers use the same linkage.
            if(TARGET SOCI::${soci_export_${component}})
                set(soci_target "SOCI::${soci_export_${component}}")
            elseif(TARGET SOCI::soci_${component})
                set(soci_target "SOCI::soci_${component}")
            elseif(TARGET SOCI::soci_${component}_static)
                set(soci_target "SOCI::soci_${component}_static")
            elseif(component STREQUAL "odbc" AND TARGET soci::soci_odbc)
                set(soci_target soci::soci_odbc)
            else()
                message(FATAL_ERROR "The installed SOCI package does not provide its ${component} target.")
            endif()

            if(component STREQUAL "mysql")
                orm_cxx_require_oracle_mysql_client("${soci_target}")
            endif()

            # Older SOCI PostgreSQL exports name OpenSSL::SSL in their static link interface without finding it. Inspect
            # both modern and legacy configuration-specific properties, and resolve only declared dependencies.
            if(NOT component STREQUAL "core")
                get_target_property(soci_link_libraries "${soci_target}" INTERFACE_LINK_LIBRARIES)
                get_target_property(soci_configurations "${soci_target}" IMPORTED_CONFIGURATIONS)
                foreach(config IN LISTS soci_configurations)
                    string(TOUPPER "${config}" config_upper)
                    get_target_property(
                        soci_config_libraries "${soci_target}" "IMPORTED_LINK_INTERFACE_LIBRARIES_${config_upper}"
                    )
                    list(APPEND soci_link_libraries "${soci_config_libraries}")
                endforeach()
                if(soci_link_libraries MATCHES "OpenSSL::(SSL|Crypto)")
                    find_package(OpenSSL REQUIRED)
                    set(ORM_CXX_SOCI_NEEDS_OPENSSL
                        ON
                        PARENT_SCOPE
                    )
                endif()
            endif()
            string(TOUPPER "${component}" component_upper)
            set(ORM_CXX_SOCI_${component_upper}_TARGET
                "${soci_target}"
                PARENT_SCOPE
            )
            set(ORM_CXX_SOCI_${component_upper}_INSTALLED_TARGET
                "${soci_target}"
                PARENT_SCOPE
            )
        endforeach()
        return()
    endif()

    if(TARGET soci_core)
        orm_cxx_require_soci_version(soci_core)
        foreach(component IN LISTS soci_components)
            if(NOT TARGET soci_${component})
                message(
                    FATAL_ERROR "The selected backend requires parent-provided soci_${component} alongside soci_core."
                )
            endif()
        endforeach()
    elseif(
        TARGET soci_sqlite3
        OR TARGET soci_postgresql
        OR TARGET soci_mysql
        OR TARGET soci_odbc
    )
        message(FATAL_ERROR "orm-cxx requires soci_core when SOCI targets are supplied by a parent project.")
    else()
        # Keep all SOCI configuration local to this function/directory tree. In particular, do not overwrite a parent
        # project's cache or BUILD_SHARED_LIBS setting.
        set(SOCI_SHARED ON)
        set(SOCI_STATIC OFF)
        set(SOCI_TESTS OFF)
        # SOCI 4.1.4 disables installation when embedded unless explicitly enabled.
        set(SOCI_INSTALL ON)
        set(WITH_BOOST OFF)
        set(SOCI_BOOST OFF)
        set(SOCI_EMPTY OFF)
        set(SOCI_DB2 OFF)
        set(SOCI_FIREBIRD OFF)
        set(SOCI_MYSQL "${mysql_family_enabled}")
        set(SOCI_ODBC "${ORM_CXX_ENABLE_SQLSERVER_BACKEND}")
        set(SOCI_ORACLE OFF)
        set(SOCI_POSTGRESQL "${ORM_CXX_ENABLE_POSTGRESQL_BACKEND}")
        set(SOCI_SQLITE3 "${ORM_CXX_ENABLE_SQLITE_BACKEND}")

        if(ORM_CXX_ENABLE_SQLITE_BACKEND)
            set(SOCI_SQLITE3_TEST_CONNSTR ":memory:")
        endif()

        add_subdirectory("${source_dir}/externals/soci" "${CMAKE_CURRENT_BINARY_DIR}/externals/soci" EXCLUDE_FROM_ALL)

        foreach(component IN LISTS soci_components)
            if(NOT TARGET soci_${component})
                message(
                    FATAL_ERROR
                        "Bundled SOCI could not create soci_${component}. Install the selected backend client development package."
                )
            endif()
        endforeach()

    endif()

    foreach(component IN LISTS soci_components)
        if(TARGET soci_${component})
            if(component STREQUAL "mysql")
                orm_cxx_require_oracle_mysql_client(soci_mysql)
            endif()
            string(TOUPPER "${component}" component_upper)
            set(ORM_CXX_SOCI_${component_upper}_TARGET
                "soci_${component}"
                PARENT_SCOPE
            )
            set(ORM_CXX_SOCI_${component_upper}_INSTALLED_TARGET
                "SOCI::${soci_export_${component}}"
                PARENT_SCOPE
            )
        endif()
    endforeach()
endfunction()

function(orm_cxx_add_test_dependencies source_dir)
    if(NOT TARGET gtest_main OR NOT TARGET gmock_main)
        if(TARGET gtest_main OR TARGET gmock_main)
            message(
                FATAL_ERROR
                    "orm-cxx requires both gtest_main and gmock_main when GoogleTest targets are supplied by a parent project."
            )
        endif()

        set(BUILD_GMOCK ON)
        set(INSTALL_GTEST OFF)
        set(BUILD_SHARED_LIBS OFF)
        add_subdirectory(
            "${source_dir}/externals/googletest" "${CMAKE_CURRENT_BINARY_DIR}/externals/googletest" EXCLUDE_FROM_ALL
        )
    endif()
endfunction()
