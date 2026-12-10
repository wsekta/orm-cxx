set(ORM_CXX_SOURCES
    Database.cpp
    foundation/Uuid.cpp
    foundation/ValueCodec.cpp
    migrations/Catalog.cpp
    migrations/SqlValidation.cpp
    migrations/Runner.cpp
    migrations/MigrationState.cpp
    migrations/CommandLine.cpp
    migrations/ConnectionEnvironment.cpp
    migrations/SchemaSnapshot.cpp
    migrations/SchemaDiff.cpp
    migrations/SchemaGeneration.cpp
    migrations/SchemaJson.cpp
    migrations/MigrationProject.cpp
    model/ColumnType.cpp
    query/QueryValue.cpp
    database/CommandGeneratorFactory.cpp
    database/ValueLimits.cpp
    utils/StringUtils.cpp
    database/defaults/SqlRenderer.cpp
    database/defaults/RelationStatements.cpp
    database/DefaultCommandGenerator.cpp
)

if(ORM_CXX_ENABLE_SQLITE_BACKEND)
    list(APPEND ORM_CXX_SOURCES database/sqlite/SqliteBackend.cpp database/sqlite/SqliteDialect.cpp
         database/sqlite/SqliteTypeTranslator.cpp
    )
endif()
if(ORM_CXX_ENABLE_POSTGRESQL_BACKEND)
    list(APPEND ORM_CXX_SOURCES database/postgresql/PostgresqlBackend.cpp database/postgresql/PostgresqlDialect.cpp
         database/postgresql/PostgresqlTypeTranslator.cpp
    )
endif()

if(ORM_CXX_ENABLE_MYSQL_BACKEND OR ORM_CXX_ENABLE_MARIADB_BACKEND)
    list(APPEND ORM_CXX_SOURCES database/mysql_family/MysqlFamily.cpp)
endif()
foreach(backend Mysql Mariadb SqlServer)
    string(TOUPPER "${backend}" backend_upper)
    string(TOLOWER "${backend}" backend_dir)
    if(ORM_CXX_ENABLE_${backend_upper}_BACKEND)
        list(APPEND ORM_CXX_SOURCES database/${backend_dir}/${backend}Backend.cpp
             database/${backend_dir}/${backend}Dialect.cpp database/${backend_dir}/${backend}TypeTranslator.cpp
        )
    endif()
endforeach()
if(ORM_CXX_ENABLE_SQLSERVER_BACKEND)
    list(APPEND ORM_CXX_SOURCES database/sqlserver/SqlServerRuntime.cpp)
endif()

set(ORM_CXX_GENERATED_MODULE_DIR "${PROJECT_BINARY_DIR}/generated/modules")
file(MAKE_DIRECTORY "${ORM_CXX_GENERATED_MODULE_DIR}")
foreach(backend Sqlite Postgresql Mysql Mariadb SqlServer)
    string(TOUPPER "${backend}" backend_upper)
    set(ORM_CXX_${backend_upper}_BACKEND_ENABLED false)
    set_property(
        DIRECTORY
        APPEND
        PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/cmake/${backend}BackendDeclarations.cppm.in"
    )
    if(ORM_CXX_ENABLE_${backend_upper}_BACKEND)
        set(ORM_CXX_${backend_upper}_BACKEND_ENABLED true)
        file(READ "${PROJECT_SOURCE_DIR}/cmake/${backend}BackendDeclarations.cppm.in"
             ORM_CXX_${backend_upper}_BACKEND_DECLARATIONS
        )
    else()
        string(TOLOWER "${backend}" backend_namespace)
        set(ORM_CXX_${backend_upper}_BACKEND_DECLARATIONS
            "namespace orm::db::${backend_namespace} { class ${backend}Backend; }"
        )
    endif()
endforeach()
configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/BuildConfig.cppm.in" "${ORM_CXX_GENERATED_MODULE_DIR}/orm.config.cppm" @ONLY
)
configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/BackendRelations.cppm.in" "${ORM_CXX_GENERATED_MODULE_DIR}/orm.backend_relations.cppm"
    @ONLY
)
if(ORM_CXX_ENABLE_PERF_TEST_SEAM)
    set(ORM_CXX_PERF_SEAM_MODULE "${PROJECT_SOURCE_DIR}/modules/orm/database/perf_test_seam.cppm")
else()
    set(ORM_CXX_PERF_SEAM_MODULE "${ORM_CXX_GENERATED_MODULE_DIR}/orm.perf_test_seam.cppm")
    file(CONFIGURE OUTPUT "${ORM_CXX_PERF_SEAM_MODULE}" CONTENT "export module orm:perf_test_seam;\n" @ONLY)
endif()

add_library(orm-cxx-reflection STATIC)
add_library(orm-cxx::reflection ALIAS orm-cxx-reflection)
set_target_properties(orm-cxx-reflection PROPERTIES EXPORT_NAME reflection CXX_SCAN_FOR_MODULES ON)
target_compile_features(orm-cxx-reflection PUBLIC cxx_std_20)
# GCC's lazy module reader corrupts this partition graph. Apply the option to producers, importers, and rebuilt
# installed interfaces through the public compile options.
target_compile_options(orm-cxx-reflection PUBLIC "$<$<CXX_COMPILER_ID:GNU>:-fno-module-lazy>")
# Installed interfaces are rebuilt by the consumer. Keep the source encoding identical for every MSVC BMI and importer.
target_compile_options(orm-cxx-reflection PUBLIC "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
target_sources(
    orm-cxx-reflection
    PUBLIC FILE_SET
           modules
           TYPE
           CXX_MODULES
           BASE_DIRS
           "${PROJECT_SOURCE_DIR}/modules"
           FILES
           "${PROJECT_SOURCE_DIR}/modules/orm.reflection.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/aggregate.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/binding_traits.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/compiler_signatures.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/field_metadata.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/fixed_string.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_0_7.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_100_104.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_105_109.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_110_113.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_114_117.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_118_121.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_122_125.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_126_127.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_128_128.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_16_23.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_24_31.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_32_39.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_40_47.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_48_55.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_56_63.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_64_70.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_71_77.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_78_83.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_84_89.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_8_15.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_90_94.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated/arity_95_99.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/generated.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/storage.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/type_names.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/value_names.cppm"
           "${PROJECT_SOURCE_DIR}/modules/reflection/visitation.cppm"
)
target_link_libraries(orm-cxx-reflection PRIVATE "$<BUILD_INTERFACE:orm-cxx-project-warnings>")

add_library(orm-cxx STATIC ${ORM_CXX_SOURCES})
add_library(orm-cxx::orm-cxx ALIAS orm-cxx)
set_target_properties(orm-cxx PROPERTIES CXX_SCAN_FOR_MODULES ON)
if(NOT DEFINED CMAKE_POSITION_INDEPENDENT_CODE)
    set_target_properties(orm-cxx orm-cxx-reflection PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
target_compile_features(orm-cxx PUBLIC cxx_std_20)
target_include_directories(orm-cxx SYSTEM PRIVATE "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/externals/nlohmann_json>")
target_compile_options(orm-cxx PUBLIC "$<$<CXX_COMPILER_ID:GNU>:-fno-module-lazy>")
target_compile_options(orm-cxx PUBLIC "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
target_sources(
    orm-cxx
    PUBLIC FILE_SET
           modules
           TYPE
           CXX_MODULES
           BASE_DIRS
           "${PROJECT_SOURCE_DIR}/modules"
           "${ORM_CXX_GENERATED_MODULE_DIR}"
           FILES
           "${PROJECT_SOURCE_DIR}/modules/orm.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/connection.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/config.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/context.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/numeric.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/object_binding.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/payload.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/result_binding.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/result_storage.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database/soci.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/database.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/migrations.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/migrations/schema.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/migrations/internal.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/dynamic_query/projection.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/dynamic_query/select.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/dynamic_query/update.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/dynamic_query.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/expressions.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/foundation/relation_collections.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/foundation/relation_descriptors.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/foundation/types.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/foundation/utilities.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/foundation/values.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/foundation/value_codec.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/foundation.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/internal.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/model/columns.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/model/mapping.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/model/relations.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/model/schema.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/model/views.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/model.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/query/aggregate.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/query/columns.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/query/expression.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/query/parameters.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/query/projection.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/query/runtime_predicate.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/query/value.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/sql/commands.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/sql/compiled.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/sql/contracts.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/sql/emitter.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/sql/program.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/sql.cppm"
           "${PROJECT_SOURCE_DIR}/modules/orm/static_plan.cppm"
           "${ORM_CXX_GENERATED_MODULE_DIR}/orm.config.cppm"
           "${ORM_CXX_GENERATED_MODULE_DIR}/orm.backend_relations.cppm"
           "${ORM_CXX_PERF_SEAM_MODULE}"
)
target_link_libraries(
    orm-cxx
    PUBLIC "$<BUILD_INTERFACE:${ORM_CXX_SOCI_CORE_TARGET}>" "$<INSTALL_INTERFACE:${ORM_CXX_SOCI_CORE_INSTALLED_TARGET}>"
           orm-cxx::reflection
    PRIVATE "$<BUILD_INTERFACE:orm-cxx-project-warnings>"
)
if(ORM_CXX_ENABLE_SQLITE_BACKEND)
    # Migration execution calls the native client directly, regardless of the SOCI driver's linkage.
    target_link_libraries(orm-cxx PRIVATE SQLite::SQLite3)
endif()
if(ORM_CXX_ENABLE_SQLSERVER_BACKEND)
    target_link_libraries(orm-cxx PRIVATE ${ORM_CXX_ODBC_TARGET})
endif()
foreach(backend CORE SQLITE3 POSTGRESQL MYSQL ODBC)
    if(ORM_CXX_SOCI_${backend}_TARGET)
        if(NOT backend STREQUAL "CORE")
            target_link_libraries(
                orm-cxx PUBLIC "$<BUILD_INTERFACE:${ORM_CXX_SOCI_${backend}_TARGET}>"
                               "$<INSTALL_INTERFACE:${ORM_CXX_SOCI_${backend}_INSTALLED_TARGET}>"
            )
        endif()
        # SOCI headers are a third-party dependency, including when its targets come from a parent project. Propagate
        # system includes to test and source consumers; installed imported SOCI targets retain their system semantics.
        target_include_directories(
            orm-cxx SYSTEM
            PUBLIC
                "$<BUILD_INTERFACE:$<TARGET_PROPERTY:${ORM_CXX_SOCI_${backend}_TARGET},INTERFACE_INCLUDE_DIRECTORIES>>"
            PRIVATE "$<BUILD_INTERFACE:$<TARGET_PROPERTY:${ORM_CXX_SOCI_${backend}_TARGET},INCLUDE_DIRECTORIES>>"
        )
    endif()
endforeach()
install(FILES "${PROJECT_SOURCE_DIR}/modules/detail/SociTypes.inc"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/orm-cxx/modules/detail"
)

if(MSVC)
    # MSVC re-emits SOCI's STL/DLL diagnostics at module import sites, outside the dependency's /external:W0 scope.
    # Consumers rebuild these module sources.
    target_compile_options(orm-cxx PUBLIC /wd4251 /wd4275)
    # The standard getenv API is portable and only reads a process-owned variable.
    set_source_files_properties(
        migrations/CommandLine.cpp migrations/ConnectionEnvironment.cpp PROPERTIES COMPILE_OPTIONS /wd4996
    )
endif()

include(CMakePackageConfigHelpers)
foreach(package orm-cxx orm-cxx-reflection)
    if(ORM_CXX_ENABLE_PERF_TEST_SEAM AND package STREQUAL "orm-cxx")
        continue()
    endif()
    get_target_property(ORM_CXX_MODULE_MSVC_RUNTIME_LIBRARY ${package} MSVC_RUNTIME_LIBRARY)
    if(ORM_CXX_MODULE_MSVC_RUNTIME_LIBRARY STREQUAL "ORM_CXX_MODULE_MSVC_RUNTIME_LIBRARY-NOTFOUND")
        set(ORM_CXX_MODULE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    endif()
    configure_package_config_file(
        "${PROJECT_SOURCE_DIR}/cmake/${package}-config.cmake.in" "${PROJECT_BINARY_DIR}/${package}-config.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${package}"
    )
    write_basic_package_version_file(
        "${PROJECT_BINARY_DIR}/${package}-config-version.cmake"
        VERSION "${PROJECT_VERSION}"
        COMPATIBILITY SameMinorVersion
    )
    install(
        TARGETS ${package}
        EXPORT ${package}-targets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
                FILE_SET modules
                DESTINATION "${CMAKE_INSTALL_DATADIR}/orm-cxx/modules"
                CXX_MODULES_BMI
                DESTINATION ""
    )
    install(
        EXPORT ${package}-targets
        FILE ${package}-targets.cmake
        NAMESPACE orm-cxx::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${package}"
        CXX_MODULES_DIRECTORY cxx-modules
    )
    install(FILES "${PROJECT_BINARY_DIR}/${package}-config.cmake"
                  "${PROJECT_BINARY_DIR}/${package}-config-version.cmake"
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${package}"
    )
endforeach()
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/orm-cxx"
)
install(
    FILES "${PROJECT_SOURCE_DIR}/externals/nlohmann_json/LICENSE.MIT"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/orm-cxx/licenses"
    RENAME nlohmann-json-MIT.txt
)
