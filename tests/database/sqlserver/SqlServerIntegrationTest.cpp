module;

#include <future>

#include "tests/UnitTestPrelude.hpp"

module orm;

import :foundation;
import :connection_config;
import :model;
import :expressions;
import :dynamic_query;
import :sql;
import :database;
import :migrations;
import :test_support;

using namespace orm::query;

namespace
{
struct Message
{
    int id;
    std::string body;
    std::optional<long long> value;

    inline static constexpr orm::reflection::FixedString table_name{"sqlserver_messages"};
};

struct WideTarget
{
    std::string id;

    inline static constexpr orm::reflection::FixedString table_name{"sqlserver_wide_target"};
    inline static constexpr auto string_lengths = orm::stringLengths(orm::stringLength<&WideTarget::id, 128>());
};

struct MessageAverage
{
    std::optional<double> mean;
};

struct WideOwner
{
    std::string id;
    orm::ManyToMany<WideTarget> targets;

    inline static constexpr orm::reflection::FixedString table_name{"sqlserver_wide_owner"};
    inline static constexpr auto string_lengths = orm::stringLengths(orm::stringLength<&WideOwner::id, 128>());
    inline static constexpr auto relations =
        orm::relations(orm::manyToMany<&WideOwner::targets>().through<"sqlserver_wide_links">());
};

using User = collection_models::User;
using Role = collection_models::Role;
using CompositeOwner = collection_models::CompositeOwner;
using CompositeTag = collection_models::CompositeTag;
using Schema = orm::Schema<Message, User, Role, CompositeOwner, CompositeTag, WideOwner, WideTarget>;

class SqlServerIntegrationTest : public ::testing::Test
{
protected:
    orm::test::fixtures::SqlServerTestDatabase testDatabase{orm::test::sqlServerConfigFromEnvironment()};
    orm::Database connection{testDatabase.connectionConfig()};
    orm::OrmContext<Schema> database = connection.orm<Schema>();

    auto TearDown() -> void override
    {
        if (connection.isConnected())
            connection.disconnect();
        testDatabase.drop();
    }
};
}

TEST_F(SqlServerIntegrationTest, roundTripsLongUnicodeAndMixedPreparedParameters)
{
    database.createTable<Message>();
    const auto text = std::string(4094, 'x') + "\xF0\x9F\x99\x82" + std::string(9000, 'x');
    const auto integer = (std::numeric_limits<long long>::max)();
    database.insert(Message{.id = 1, .body = text, .value = integer});
    database.insert(Message{.id = 2, .body = "", .value = std::nullopt});
    const std::string withNul{"a\0b", 3};
    database.insert(Message{.id = 3, .body = withNul, .value = std::nullopt});

    orm::Query<Message> match;
    match.where(col<&Message::body>() == text and col<&Message::value>() == integer);
    const auto rows = database.select(match);
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows.front().id, 1);
    EXPECT_EQ(rows.front().body, text);
    EXPECT_EQ(rows.front().value, integer);

    orm::Query<Message> empty;
    empty.where(col<&Message::body>() == "" and col<&Message::value>().isNull());
    const auto emptyRows = database.select(empty);
    ASSERT_EQ(emptyRows.size(), 1U);
    EXPECT_TRUE(emptyRows.front().body.empty());
    EXPECT_FALSE(emptyRows.front().value.has_value());

    orm::Query<Message> nul;
    nul.where(col<&Message::id>() == 3);
    const auto nulRows = database.select(nul);
    ASSERT_EQ(nulRows.size(), 1U);
    EXPECT_EQ(nulRows.front().body, withNul);
}

TEST_F(SqlServerIntegrationTest, updateCountsOnlyOuterRowsWhenTriggerRunsAnotherMutation)
{
    database.createTable<Message>();
    database.insert(Message{1, "old", std::nullopt});
    database.insert(Message{2, "old", std::nullopt});

    soci::session setup;
    orm::test::fixtures::SqlServerTestDatabase::open(setup, testDatabase.connectionConfig());
    setup << "CREATE TABLE dbo.sqlserver_audit (message_id INT NOT NULL)";
    setup << "CREATE TRIGGER dbo.sqlserver_message_audit ON dbo.sqlserver_messages AFTER UPDATE AS BEGIN "
             "SET NOCOUNT OFF; INSERT INTO dbo.sqlserver_audit SELECT id FROM inserted UNION ALL "
             "SELECT id FROM inserted; END";

    orm::Update<Message> update;
    update.set(col<&Message::body>(), "new").where(col<&Message::id>() >= 1);
    EXPECT_EQ(database.update(update), 2U);
    int auditRows{};
    setup << "SELECT COUNT(*) FROM dbo.sqlserver_audit", soci::into(auditRows);
    EXPECT_EQ(auditRows, 4);
}

TEST_F(SqlServerIntegrationTest, staticPaginationUsesTheSqlServerDialect)
{
    database.createTable<Message>();
    database.insert(Message{1, "first", std::nullopt});
    database.insert(Message{2, "second", std::nullopt});

    constexpr auto page = select<Message>().orderBy(asc(col<&Message::id>())).offset(1).limit(1);
    const auto rows = database.select(page);
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows.front().id, 2);

    constexpr auto empty = select<Message>().orderBy(asc(col<&Message::id>())).offset(1).limit(0);
    EXPECT_TRUE(database.select(empty).empty());
}

TEST_F(SqlServerIntegrationTest, integralAverageKeepsTheFractionWhenLargeValuesCancel)
{
    database.createTable<Message>();
    database.insert(Message{1, "positive", (std::numeric_limits<long long>::max)()});
    database.insert(Message{2, "negative", (std::numeric_limits<long long>::min)()});

    constexpr auto average = selectAs<Message, MessageAverage>(as<"mean">(avg(col<&Message::value>())));
    const auto rows = database.select(average);
    ASSERT_EQ(rows.size(), 1U);
    ASSERT_TRUE(rows.front().mean.has_value());
    EXPECT_EQ(*rows.front().mean, -0.5);
}

TEST_F(SqlServerIntegrationTest, linkAcrossTwoSessionsIsIdempotent)
{
    database.createTable<User>();
    database.createTable<Role>();
    database.createRelationTables<User>();
    const User user{.id = 1, .name = "user", .roles = {}};
    const Role role{.id = 10, .name = "role", .users = {}};
    database.insert(user);
    database.insert(role);

    orm::Database peer{testDatabase.connectionConfig()};
    std::promise<void> start;
    auto started = start.get_future();
    std::future<std::size_t> second;
    auto transaction = connection.scopedTransaction();
    ASSERT_EQ(database.link<&User::roles>(user, role), 1U);

    second = std::async(std::launch::async,
                        [&]
                        {
                            start.set_value();
                            return peer.orm<Schema>().link<&User::roles>(user, role);
                        });
    started.get();
    EXPECT_EQ(second.wait_for(std::chrono::milliseconds{50}), std::future_status::timeout);
    transaction.commit();
    EXPECT_EQ(second.get(), 0U);
}

TEST_F(SqlServerIntegrationTest, includesResolveTextKeysUsingTheDatabaseCollation)
{
    database.createTable<CompositeOwner>();
    database.createTable<CompositeTag>();
    database.createRelationTables<CompositeOwner>();
    const CompositeOwner owner{"Abc", 1, "owner", {}};
    const CompositeTag tag{"Scope", 2, "tag"};
    database.insert(owner);
    database.insert(tag);

    const CompositeOwner alternateOwner{"ABC ", owner.id, "", {}};
    ASSERT_EQ(database.link<&CompositeOwner::tags>(alternateOwner, tag), 1U);
    orm::Query<CompositeOwner> query;
    query.include<&CompositeOwner::tags>();
    const auto rows = database.select(query);
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows.front().tenant, owner.tenant);
    ASSERT_EQ(rows.front().tags.size(), 1U);
    EXPECT_EQ(rows.front().tags[0].scope, tag.scope);
}

TEST_F(SqlServerIntegrationTest, rejectsJunctionKeyWiderThanItsIndexBudget)
{
    database.createTable<WideOwner>();
    database.createTable<WideTarget>();
    try
    {
        database.createRelationTables<WideOwner>();
        FAIL() << "Expected the 1024-byte junction key to be rejected";
    }
    catch (const orm::DatabaseError& error)
    {
        EXPECT_EQ(error.getCode(), orm::DatabaseErrorCode::UnsupportedFeature);
        EXPECT_EQ(error.getOperation(), "create relation tables");
    }
}

TEST_F(SqlServerIntegrationTest, migrationsAreRejectedByTheRunner)
{
    EXPECT_FALSE(connection.getBackendCapabilities().migrations.supported);
    orm::migrations::Runner runner{connection, orm::migrations::Catalog{}};
    try
    {
        runner.up();
        FAIL() << "Expected SQL Server migrations to be rejected";
    }
    catch (const orm::migrations::MigrationError& error)
    {
        EXPECT_EQ(error.getCode(), orm::migrations::ErrorCode::UnsupportedBackend);
    }
}
