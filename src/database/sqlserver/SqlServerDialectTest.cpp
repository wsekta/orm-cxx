module;

#include "tests/UnitTestPrelude.hpp"

module orm;

import :internal;
import :test_support;
import :foundation;
import :model;
import :expressions;
import :dynamic_query;
import :sql;
import :database;

namespace
{
const orm::db::sqlserver::SqlServerDialect dialect;
using orm::model::ColumnType;
} // namespace

TEST(SqlServerDialectTest, quotesIdentifiersWithinUtf16LimitAndUsesPortableBindNames)
{
    EXPECT_EQ(dialect.quoteIdentifier("order"), "[order]");
    EXPECT_EQ(dialect.quoteIdentifier("a]'b"), "[a]]'b]");
    EXPECT_EQ(dialect.quoteIdentifier("\xc5\x82"), "[\xc5\x82]");
    EXPECT_EQ(dialect.bindMarker("value_1"), ":value_1");
    EXPECT_THROW((void)dialect.bindMarker("A-B"), std::invalid_argument);
    EXPECT_THROW((void)dialect.quoteIdentifier(""), std::invalid_argument);
    EXPECT_THROW((void)dialect.quoteIdentifier("#temp"), std::invalid_argument);
    EXPECT_THROW((void)dialect.quoteIdentifier("\xff"), std::invalid_argument);
    EXPECT_THROW((void)dialect.quoteIdentifier(std::string{"a\0b", 3}), std::invalid_argument);

    const auto exact = std::string(126, 'x') + "\xf0\x9f\x98\x80";
    EXPECT_NO_THROW((void)dialect.quoteIdentifier(exact));
    EXPECT_THROW((void)dialect.quoteIdentifier(exact + 'x'), std::invalid_argument);
}

TEST(SqlServerDialectTest, rendersIdempotentDdlWithDboQualification)
{
    EXPECT_EQ(dialect.renderCreateTablePrefix("a]'b", true),
              "IF OBJECT_ID(N'[dbo].[a]]''b]', N'U') IS NULL CREATE TABLE [dbo].[a]]'b] (");
    EXPECT_EQ(dialect.renderCreateTablePrefix("order", false), "CREATE TABLE [dbo].[order] (");
    EXPECT_EQ(dialect.renderDropTable("order", true), "DROP TABLE IF EXISTS [dbo].[order];");
    EXPECT_EQ(dialect.renderDropTable("order", false), "DROP TABLE [dbo].[order];");
    EXPECT_EQ(dialect.renderAutoIncrementPrimaryKey("id"), "[id] INT IDENTITY(1,1) PRIMARY KEY");
    EXPECT_EQ(dialect.renderDefaultInsert("order"), "INSERT INTO [order] DEFAULT VALUES;");
}

TEST(SqlServerDialectTest, rendersUnicodeStorageAndLogicalCharacterLimit)
{
    EXPECT_EQ(dialect.toSqlType(ColumnType::Bool), "BIT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::UnsignedChar), "TINYINT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::Char), "SMALLINT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::Short), "SMALLINT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::Int), "INT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::UnsignedShort), "INT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::UnsignedInt), "BIGINT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::LongLong), "BIGINT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::UnsignedLongLong), "BIGINT");
    EXPECT_EQ(dialect.toSqlType(ColumnType::Float), "REAL");
    EXPECT_EQ(dialect.toSqlType(ColumnType::Double), "FLOAT(53)");
    EXPECT_EQ(dialect.toSqlType(ColumnType::String), "NVARCHAR(MAX)");
    EXPECT_EQ(dialect.toSqlType(ColumnType::String, 2000), "NVARCHAR(4000)");
    EXPECT_EQ(dialect.toSqlType(ColumnType::String, 2001), "NVARCHAR(MAX)");
    EXPECT_THROW((void)dialect.toSqlType(ColumnType::Date), std::invalid_argument);
    EXPECT_EQ(dialect.renderStringLengthConstraint("note", 3),
              " CHECK (LEN((CONVERT(nvarchar(max), [note]) + N'!') COLLATE Latin1_General_100_CI_AS_SC) - 1 <= 3)");
    EXPECT_TRUE(dialect.renderStringLengthConstraint("note", std::nullopt).empty());

    const orm::db::DefaultCommandGenerator commands{dialect, orm::db::BackendType::SqlServer};
    const auto sql = commands.createTable(orm::modelView<models::Schema, models::SomeDataModel>());
    EXPECT_NE(sql.find("NVARCHAR(MAX)"), std::string::npos);
}

TEST(SqlServerDialectTest, emitsTopAndOffsetPagingInTheirSqlPositions)
{
    EXPECT_EQ(dialect.renderSelectPrefix({.limit = 2}), "TOP (2) ");
    EXPECT_TRUE(dialect.renderSelectPrefix({.limit = 2, .offset = 0, .hasOrderBy = true}).empty());
    EXPECT_EQ(dialect.renderSelectPrefix({.limit = 0, .offset = 4, .hasOrderBy = true}), "TOP (0) ");
    EXPECT_TRUE(dialect.renderPagination({.limit = 0, .offset = 4, .hasOrderBy = true}).empty());
    EXPECT_EQ(dialect.renderPagination({.offset = 3, .hasOrderBy = true}), " OFFSET 3 ROWS");
    EXPECT_EQ(dialect.renderPagination({.limit = 2, .offset = 0, .hasOrderBy = true}),
              " OFFSET 0 ROWS FETCH NEXT 2 ROWS ONLY");
    EXPECT_EQ(dialect.renderPagination({.offset = 2'147'483'648, .hasOrderBy = true}),
              " OFFSET CONVERT(bigint, 2147483648) ROWS");
    EXPECT_THROW((void)dialect.renderPagination({.offset = 1}), std::invalid_argument);
    EXPECT_TRUE(dialect.supportsPagination({.limit = 0}));
    if constexpr (std::numeric_limits<std::size_t>::digits > std::numeric_limits<long long>::digits)
        EXPECT_FALSE(dialect.supportsPagination({.limit = std::numeric_limits<std::size_t>::max()}));

    const orm::db::DefaultCommandGenerator commands{dialect, orm::db::BackendType::SqlServer};
    orm::Query<models::ModelWithOneField> query;
    query.distinct().limit(2);
    const auto select = commands.select(orm::modelView<models::Schema, models::ModelWithOneField>(),
                                        orm::detail::QueryTestAccess::getSelectSpec(query));
    EXPECT_TRUE(select.sql.starts_with("SELECT DISTINCT TOP (2) "));
}

TEST(SqlServerDialectTest, locksJunctionKeysAndUsesEachBindOnce)
{
    const orm::db::InsertIfAbsentSpec insert{.tableName = "user_roles",
                                             .columns = {"user_id", "role_id"},
                                             .valueExpressions = {":user", ":role"},
                                             .conflictColumns = {"user_id", "role_id"}};
    EXPECT_EQ(dialect.renderInsertIfAbsent(insert),
              "INSERT INTO [dbo].[user_roles] ([user_id], [role_id]) SELECT src.[user_id], src.[role_id] "
              "FROM (VALUES (:user, :role)) AS src ([user_id], [role_id]) WHERE NOT EXISTS "
              "(SELECT 1 FROM [dbo].[user_roles] AS dst WITH (UPDLOCK, HOLDLOCK) "
              "WHERE dst.[user_id] = src.[user_id] AND dst.[role_id] = src.[role_id]);");
    EXPECT_THROW((void)dialect.renderInsertIfAbsent({}), std::invalid_argument);
    EXPECT_THROW((void)dialect.renderInsertIfAbsent({.tableName = "junction",
                                                     .columns = {"owner"},
                                                     .valueExpressions = {":owner"},
                                                     .conflictColumns = {"target"}}),
                 std::invalid_argument);
    EXPECT_TRUE(dialect.supportsJunctionEndpoints("owner", "target"));
    EXPECT_FALSE(dialect.supportsJunctionEndpoints("Owner", "owner"));
}

TEST(SqlServerDialectTest, preservesAggregateSemanticsInSelectAndHaving)
{
    EXPECT_EQ(dialect.renderAggregate("COUNT", "*", std::nullopt, true), "COUNT_BIG(*)");
    EXPECT_EQ(dialect.renderAggregate("COUNT", "[n]", ColumnType::Int, false), "COUNT_BIG([n])");
    EXPECT_EQ(dialect.renderAggregate("SUM", "[n]", ColumnType::Int, false), "SUM(CAST([n] AS DECIMAL(38,0)))");
    EXPECT_EQ(dialect.renderAggregate("SUM", "[n]", ColumnType::LongLong, true),
              "CAST(SUM(CAST([n] AS DECIMAL(38,0))) AS VARCHAR(40))");
    EXPECT_EQ(dialect.renderAggregate("AVG", "[n]", ColumnType::Int, true),
              "(CAST(SUM(CAST([n] AS DECIMAL(38,0))) AS FLOAT(53)) / NULLIF(COUNT_BIG([n]), 0))");
    EXPECT_EQ(dialect.renderAggregate("AVG", "[n]", ColumnType::Double, true), "AVG([n])");
    EXPECT_EQ(dialect.renderAggregate("MIN", "[n]", ColumnType::String, true), "MIN([n])");
    EXPECT_EQ(dialect.indexColumnBytes(ColumnType::UnsignedShort, 2), 4U);
    EXPECT_EQ(dialect.indexColumnBytes(ColumnType::UnsignedInt, 4), 8U);
}

TEST(SqlServerDialectTest, providerKeepsStaticPlansOnTheRuntimeDialect)
{
    const orm::db::sqlserver::SqlServerBackend backend;
    EXPECT_EQ(backend.type(), orm::db::BackendType::SqlServer);
    EXPECT_EQ(backend.compiledSqlFlavor(), orm::db::CompiledSqlFlavor::None);
    EXPECT_TRUE(backend.capabilities().schema.transactionalDdl);
    EXPECT_TRUE(backend.capabilities().query.offsetRequiresOrderBy);
    EXPECT_TRUE(backend.capabilities().mutations.atomicInsertIfAbsent);
    EXPECT_FALSE(backend.capabilities().mutations.insertMany);
    EXPECT_FALSE(backend.capabilities().migrations.supported);
    EXPECT_FALSE(backend.capabilities().supportsColumnType(ColumnType::Uuid));
}
