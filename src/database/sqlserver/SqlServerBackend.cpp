module;

#include <limits>

module orm;

import :internal;

namespace orm::db::sqlserver
{
[[nodiscard]] auto sqlServerRuntime() noexcept -> const BackendRuntime&;

SqlServerBackend::SqlServerBackend()
    : capabilities_{.schema = {.createTableIfNotExists = true,
                               .dropTableIfExists = true,
                               .autoIncrementPrimaryKey = true,
                               .compositePrimaryKeys = true,
                               .foreignKeys = true,
                               .onDeleteCascade = true,
                               .transactionalDdl = true,
                               .boundedStringKeys = true},
                    .query = {.limit = true,
                              .offset = true,
                              .offsetWithoutLimit = true,
                              .offsetRequiresOrderBy = true,
                              .projections = true,
                              .groupBy = true,
                              .having = true,
                              .collectionPredicates = true,
                              .distinctOrderByRequiresProjectedColumn = true,
                              .strictProjectionGrouping = true},
                    .mutations = {.insert = true,
                                  .update = true,
                                  .remove = true,
                                  .atomicInsertIfAbsent = true,
                                  .affectedRows = AffectedRowsSupport::Reliable},
                    .relations = {.toOne = true,
                                  .oneToMany = true,
                                  .manyToMany = true,
                                  .collectionIncludes = true,
                                  .collectionPredicates = true,
                                  .junctionTables = true,
                                  .compositeEndpointKeys = true},
                    .valueLimits = {.maxUnsignedLongLong =
                                        static_cast<unsigned long long>(std::numeric_limits<long long>::max())},
                    .migrations = {},
                    .supportedColumnTypes = {model::ColumnType::Bool, model::ColumnType::Char,
                                             model::ColumnType::UnsignedChar, model::ColumnType::Short,
                                             model::ColumnType::UnsignedShort, model::ColumnType::Int,
                                             model::ColumnType::UnsignedInt, model::ColumnType::LongLong,
                                             model::ColumnType::UnsignedLongLong, model::ColumnType::Float,
                                             model::ColumnType::Double, model::ColumnType::String},
                    .transactions = true},
      commandGenerator_{dialect_, BackendType::SqlServer}
{
}

auto SqlServerBackend::type() const noexcept -> BackendType
{
    return BackendType::SqlServer;
}

auto SqlServerBackend::capabilities() const noexcept -> const BackendCapabilities&
{
    return capabilities_;
}

auto SqlServerBackend::dialect() const noexcept -> const SqlDialect&
{
    return dialect_;
}

auto SqlServerBackend::runtime() const noexcept -> const BackendRuntime&
{
    return sqlServerRuntime();
}

auto SqlServerBackend::commandGenerator() const noexcept -> const CommandGenerator&
{
    return commandGenerator_;
}
} // namespace orm::db::sqlserver
