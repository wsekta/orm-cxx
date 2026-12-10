module;

#include "tests/UnitTestPrelude.hpp"

module orm;

import :internal;
import :test_support;
import :foundation;
import :model;
import :expressions;
import :dynamic_query;
import :static_plan;
import :sql;
import :database;

using namespace orm::test::fixtures;

struct CoverageConnectionConfig
{
};
template <>
struct orm::db::ConnectionTraits<CoverageConnectionConfig>
{
    static constexpr auto backendType = orm::db::BackendType::Oracle;
};

namespace database_coverage_completion_models
{
struct AutoOnly
{
    int id;

    inline static constexpr orm::reflection::FixedString table_name{"coverage_auto_only"};
    inline static constexpr auto auto_increment_columns = orm::autoIncrement<&AutoOnly::id>();
};

struct NarrowModel
{
    std::optional<std::uint8_t> value;

    inline static constexpr orm::reflection::FixedString table_name{"coverage_narrow"};
};

struct ScalarProjection
{
    int value;
};

struct BoolBindingModel
{
    bool flag;

    inline static constexpr orm::reflection::FixedString table_name{"coverage_binding"};
};

struct StringTarget
{
    std::string id;

    inline static constexpr orm::reflection::FixedString table_name{"coverage_string_targets"};
};

struct IntOwner
{
    int id;
    orm::ManyToMany<StringTarget> targets;

    inline static constexpr orm::reflection::FixedString table_name{"coverage_int_owners"};
    inline static constexpr auto relations = orm::relations(orm::manyToMany<&IntOwner::targets>()
                                                                .through<"coverage_int_owner_targets">()
                                                                .ownerColumns<"owner_id">()
                                                                .targetColumns<"target_id">());
};

struct WideTarget
{
    unsigned long long id;

    inline static constexpr orm::reflection::FixedString table_name{"coverage_wide_targets"};
};

struct RelatedToWideTarget
{
    std::string id;
    WideTarget target;

    inline static constexpr orm::reflection::FixedString table_name{"coverage_related_to_wide_target"};
};

template <typename T>
struct NarrowKey
{
    T id;
    inline static constexpr auto table_name = []
    {
        if constexpr (std::same_as<T, bool>)
            return orm::reflection::FixedString{"narrow_bool"};
        else if constexpr (std::same_as<T, unsigned char>)
            return orm::reflection::FixedString{"narrow_byte"};
        else if constexpr (std::same_as<T, char>)
            return orm::reflection::FixedString{"narrow_char"};
        else if constexpr (std::same_as<T, short>)
            return orm::reflection::FixedString{"narrow_short"};
        else
            return orm::reflection::FixedString{"narrow_unsigned_short"};
    }();
};

template <typename T>
struct TemporalKey
{
    T id;
    inline static constexpr auto table_name = []
    {
        if constexpr (std::same_as<T, orm::Date>)
            return orm::reflection::FixedString{"coverage_date_key"};
        else if constexpr (std::same_as<T, orm::TimeOfDay>)
            return orm::reflection::FixedString{"coverage_time_key"};
        else
            return orm::reflection::FixedString{"coverage_timestamp_key"};
    }();
};

struct OverflowKey
{
    std::string first;
    std::string second;
    inline static constexpr auto id_columns = orm::primaryKey<&OverflowKey::first, &OverflowKey::second>();
    inline static constexpr auto string_lengths =
        orm::stringLengths(orm::stringLength<&OverflowKey::first, std::numeric_limits<std::size_t>::max() / 4>(),
                           orm::stringLength<&OverflowKey::second, std::numeric_limits<std::size_t>::max() / 4>());
};

struct LargeKeyTarget
{
    std::string id;
    inline static constexpr auto string_lengths =
        orm::stringLengths(orm::stringLength<&LargeKeyTarget::id, std::numeric_limits<std::size_t>::max() / 4>());
};

struct LargeKeyOwner
{
    std::string id;
    orm::ManyToMany<LargeKeyTarget> targets;
    inline static constexpr auto string_lengths =
        orm::stringLengths(orm::stringLength<&LargeKeyOwner::id, std::numeric_limits<std::size_t>::max() / 4>());
    inline static constexpr auto relations = orm::relations(orm::manyToMany<&LargeKeyOwner::targets>()
                                                                .through<"large_key_links">()
                                                                .ownerColumns<"owner_id">()
                                                                .targetColumns<"target_id">());
};

using Schema = orm::Schema<models::ModelWithOneField, models::SomeDataModel, models::ModelWithId,
                           models::ModelWithIdAndNamesMapping, collection_models::Author, collection_models::Book,
                           collection_models::User, collection_models::Role, AutoOnly, NarrowModel, StringTarget,
                           IntOwner, WideTarget, RelatedToWideTarget, BoolBindingModel>;
} // namespace database_coverage_completion_models

namespace
{
using namespace database_coverage_completion_models;
using namespace orm::query;

struct CommandScripts
{
    std::string create = "SELECT 1;";
    std::string drop = "SELECT 1;";
    std::string insert = "SELECT 1;";
    orm::db::Statement select{.sql = "SELECT 1;"};
    orm::db::Statement update{.sql = "SELECT 1;"};
    orm::db::Statement remove{.sql = "SELECT 1;"};
};

class ScriptedGenerator final : public orm::db::CommandGenerator
{
public:
    explicit ScriptedGenerator(CommandScripts scripts) : scripts{std::move(scripts)} {}
    auto createTable(orm::model::ModelView) const -> std::string override
    {
        return scripts.create;
    }
    auto dropTable(orm::model::ModelView) const -> std::string override
    {
        return scripts.drop;
    }
    auto insert(orm::model::ModelView) const -> std::string override
    {
        return scripts.insert;
    }
    auto select(orm::model::ModelView, const orm::db::SelectSpec&) const -> orm::db::SelectStatement override
    {
        return scripts.select;
    }
    auto update(orm::model::ModelView, const orm::db::UpdateSpec&) const -> orm::db::Statement override
    {
        return scripts.update;
    }
    auto remove(orm::model::ModelView, const orm::db::Predicate&) const -> orm::db::Statement override
    {
        return scripts.remove;
    }

private:
    CommandScripts scripts;
};

auto makeScriptedGenerator(CommandScripts scripts) -> std::unique_ptr<orm::db::CommandGenerator>
{
    return std::make_unique<ScriptedGenerator>(std::move(scripts));
}

enum class OnConnectAction
{
    Delegate,
    CloseThenThrowDriverError,
    ThrowUnknown,
    BeginTransaction,
};

enum class NormalizeAction
{
    Delegate,
    ThrowDatabaseError,
    ThrowStandardError,
};

class ConfigurableDialect final : public orm::db::SqlDialect
{
public:
    explicit ConfigurableDialect(const orm::db::SqlDialect& delegateInit) : delegate{delegateInit} {}

    [[nodiscard]] auto quoteIdentifier(std::string_view identifier) const -> std::string override
    {
        if (rejectedIdentifier == identifier)
        {
            throw std::invalid_argument{"coverage rejected identifier"};
        }

        return delegate.quoteIdentifier(identifier);
    }

    [[nodiscard]] auto bindMarker(std::string_view logicalName) const -> std::string override
    {
        return delegate.bindMarker(logicalName);
    }

    [[nodiscard]] auto
    toSqlType(orm::model::ColumnType type,
              std::optional<std::size_t> maxStringLength = std::nullopt) const -> std::string override
    {
        return delegate.toSqlType(type, maxStringLength);
    }

    [[nodiscard]] auto renderCreateTablePrefix(std::string_view tableName,
                                               bool ifNotExists) const -> std::string override
    {
        return delegate.renderCreateTablePrefix(tableName, ifNotExists);
    }

    [[nodiscard]] auto renderDropTable(std::string_view tableName, bool ifExists) const -> std::string override
    {
        return delegate.renderDropTable(tableName, ifExists);
    }

    [[nodiscard]] auto renderAutoIncrementPrimaryKey(std::string_view columnName) const -> std::string override
    {
        return delegate.renderAutoIncrementPrimaryKey(columnName);
    }

    [[nodiscard]] auto renderPagination(const orm::db::PaginationSpec& pagination) const -> std::string override
    {
        return delegate.renderPagination(pagination);
    }

    [[nodiscard]] auto renderInsertIfAbsent(const orm::db::InsertIfAbsentSpec& insert) const -> std::string override
    {
        return delegate.renderInsertIfAbsent(insert);
    }

    [[nodiscard]] auto renderAggregateResult(std::string_view expression,
                                             bool preserveExactNumeric) const -> std::string override
    {
        return delegate.renderAggregateResult(expression, preserveExactNumeric);
    }

    std::string rejectedIdentifier;

private:
    const orm::db::SqlDialect& delegate;
};

struct UnexpectedTransactionFailure final : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

struct SessionOwnershipProbe
{
    int alive = 0;
    bool healthy = false;
    bool failInitialization = true;
    int cleanupFailure = 0;
    bool failBegin = false;
    bool failCommit = false;
    bool failRollback = false;
    bool failBeginUnexpectedly = false;
    bool failRollbackUnexpectedly = false;
    int commitCalls = 0;
    int rollbackCalls = 0;
};

class ProbedSession final : public soci::details::session_backend
{
public:
    explicit ProbedSession(SessionOwnershipProbe& probe) : state{probe}
    {
        ++state.alive;
    }
    ~ProbedSession() noexcept(false) override
    {
        --state.alive;
        if (state.cleanupFailure == 1)
            throw soci::soci_error{"private driver cleanup detail"};
        if (state.cleanupFailure == 2)
            throw std::runtime_error{"private unknown cleanup detail"};
    }
    auto is_connected() -> bool override
    {
        return state.healthy;
    }
    auto begin() -> void override
    {
        if (state.failBeginUnexpectedly)
            throw UnexpectedTransactionFailure{"unexpected begin failure"};
        if (state.failBegin)
            throw soci::soci_error{"private begin failure"};
    }
    auto commit() -> void override
    {
        ++state.commitCalls;
        if (state.failCommit)
            throw soci::soci_error{"private commit failure"};
    }
    auto rollback() -> void override
    {
        ++state.rollbackCalls;
        if (state.failRollbackUnexpectedly)
            throw UnexpectedTransactionFailure{"unexpected rollback failure"};
        if (state.failRollback)
            throw soci::soci_error{"private rollback failure"};
    }
    auto get_dummy_from_table() const -> std::string override
    {
        return {};
    }
    auto get_backend_name() const -> std::string override
    {
        return "ownership-probe";
    }
    auto make_statement_backend() -> soci::details::statement_backend* override
    {
        return nullptr;
    }
    auto make_rowid_backend() -> soci::details::rowid_backend* override
    {
        return nullptr;
    }
    auto make_blob_backend() -> soci::details::blob_backend* override
    {
        return nullptr;
    }

private:
    SessionOwnershipProbe& state;
};

class ProbedFactory final : public soci::backend_factory
{
public:
    SessionOwnershipProbe* state = nullptr;
    auto make_session(const soci::connection_parameters&) const -> soci::details::session_backend* override
    {
        return new ProbedSession{*state};
    }
};

using NativeValue = orm::query::QueryValue::Value;

struct NativeStatementStep
{
    std::vector<std::vector<std::optional<NativeValue>>> rows;
    std::size_t count{};
    std::vector<std::pair<std::string, orm::db::BoundValue>> bindings;
    bool requestsCount = false;
    bool executed = false;
    bool finished = false;
};

struct NativeStatementScript
{
    std::vector<NativeStatementStep> steps;
    std::size_t nextStep{};
    bool rejectPreparation = false;
};

class ScriptedNativeStatement final : public orm::db::BackendStatement
{
public:
    explicit ScriptedNativeStatement(NativeStatementStep& stepInit) : step{stepInit} {}

    auto bind(std::string_view name, const orm::db::BoundValue& value) -> void override
    {
        step.bindings.emplace_back(name, value);
    }

    auto execute() -> void override
    {
        step.executed = true;
    }

    [[nodiscard]] auto fetch() -> bool override
    {
        return ++currentRow <= step.rows.size();
    }

    [[nodiscard]] auto readColumn(std::size_t index, orm::model::ColumnType) -> std::optional<NativeValue> override
    {
        return step.rows.at(currentRow - 1).at(index);
    }

    auto finish() -> void override
    {
        step.finished = true;
    }

    [[nodiscard]] auto affectedRows() -> std::size_t override
    {
        step.finished = true;
        return step.count;
    }

private:
    NativeStatementStep& step;
    std::size_t currentRow{};
};

class ConfigurableRuntime final : public orm::db::BackendRuntime
{
public:
    explicit ConfigurableRuntime(const orm::db::BackendRuntime& delegateInit) : delegate{delegateInit} {}

    auto open(soci::session& session, orm::db::ConnectionConfigView config) const -> void override
    {
        if (config.backendType() == orm::db::BackendType::Sqlite)
        {
            delegate.open(session, config);
            return;
        }
        (void)config.get<CoverageConnectionConfig>();
        if (ownershipProbe != nullptr)
        {
            probeFactory.state = ownershipProbe;
            session.open(probeFactory, "");
            return;
        }
        const auto sqliteConfig = orm::SqliteConfig{.database = orm::SqliteMemory{}};
        delegate.open(session, orm::db::ConnectionConfigView{sqliteConfig});
    }

    auto onConnect(soci::session& session) const -> void override
    {
        if (ownershipProbe != nullptr)
        {
            if (ownershipProbe->failInitialization)
                throw std::runtime_error{"private initialization detail"};
            return;
        }
        delegate.onConnect(session);

        switch (onConnectAction)
        {
        case OnConnectAction::Delegate:
            return;
        case OnConnectAction::CloseThenThrowDriverError:
            session.close();
            throw soci::soci_error{"coverage connect driver failure"};
        case OnConnectAction::ThrowUnknown:
            throw 7;
        case OnConnectAction::BeginTransaction:
            session.begin();
            return;
        }
    }

    auto tableExists(soci::session& session, std::string_view tableName) const -> bool override
    {
        if (throwFromTableExists)
        {
            if (beforeTableExistsFailure)
            {
                beforeTableExistsFailure();
            }

            throw soci::soci_error{"coverage table inspection failure"};
        }

        return delegate.tableExists(session, tableName);
    }

    auto limits(soci::session& session) const -> orm::db::BackendRuntimeLimits override
    {
        if (throwFromLimits)
        {
            throw soci::soci_error{"coverage runtime limits failure"};
        }

        if (overrideLimits)
        {
            return limitsValue;
        }

        return delegate.limits(session);
    }

    auto normalizeAffectedRows(long long affectedRows) const -> std::size_t override
    {
        switch (normalizeAction)
        {
        case NormalizeAction::Delegate:
            return delegate.normalizeAffectedRows(affectedRows);
        case NormalizeAction::ThrowDatabaseError:
            throw orm::DatabaseError{orm::DatabaseErrorCode::Constraint, orm::db::BackendType::Oracle,
                                     "coverage mutation", "coverage database error"};
        case NormalizeAction::ThrowStandardError:
            throw std::runtime_error{"coverage affected rows failure"};
        }

        throw std::logic_error{"unreachable normalization action"};
    }

    [[nodiscard]] auto
    statementErrorInvalidatesTransaction(const soci::soci_error& /*error*/) const noexcept -> bool override
    {
        return invalidateTransactionAfterStatementError;
    }

    auto bind(soci::values& values, std::string_view name, const orm::db::BoundValue& value) const -> void override
    {
        if (throwFromBind)
        {
            throw orm::db::binding::ConversionError{"coverage binding failure"};
        }

        delegate.bind(values, name, value);
    }

    [[nodiscard]] auto usesNativeStatements() const noexcept -> bool override
    {
        return nativeStatementScript != nullptr;
    }

    [[nodiscard]] auto prepareNativeStatement(soci::session& session, std::string_view sql, bool countRows) const
        -> std::unique_ptr<orm::db::BackendStatement> override
    {
        if (nativeStatementScript == nullptr || nativeStatementScript->nextStep == nativeStatementScript->steps.size())
            return orm::db::BackendRuntime::prepareNativeStatement(session, sql, countRows);
        if (nativeStatementScript->rejectPreparation)
            throw orm::db::binding::ConversionError{"coverage native preparation failure"};
        auto& step = nativeStatementScript->steps.at(nativeStatementScript->nextStep++);
        step.requestsCount = countRows;
        return std::make_unique<ScriptedNativeStatement>(step);
    }

    auto executeInsertIfAbsent(soci::session& session, orm::db::StatementView statement,
                               const orm::db::InsertIfAbsentSpec& conflict) const -> std::size_t override
    {
        if (throwFromInsertIfAbsent)
            throw orm::db::binding::ConversionError{"coverage junction binding failure"};
        return orm::db::BackendRuntime::executeInsertIfAbsent(session, statement, conflict);
    }

    auto translateError(const soci::soci_error& /*error*/, orm::DatabaseErrorCode fallback,
                        std::string_view operation) const -> orm::DatabaseError override
    {
        return orm::DatabaseError{fallback, orm::db::BackendType::Oracle, std::string{operation},
                                  "coverage translated driver error"};
    }

    OnConnectAction onConnectAction = OnConnectAction::Delegate;
    NormalizeAction normalizeAction = NormalizeAction::Delegate;
    bool throwFromBind = false;
    bool throwFromInsertIfAbsent = false;
    bool throwFromTableExists = false;
    bool throwFromLimits = false;
    bool overrideLimits = false;
    bool invalidateTransactionAfterStatementError = false;
    std::function<void()> beforeTableExistsFailure;
    orm::db::BackendRuntimeLimits limitsValue;
    SessionOwnershipProbe* ownershipProbe = nullptr;
    NativeStatementScript* nativeStatementScript = nullptr;

private:
    const orm::db::BackendRuntime& delegate;
    mutable ProbedFactory probeFactory;
};

class ConfigurableBackend final : public orm::db::BackendProvider
{
private:
    orm::db::sqlite::SqliteBackend sqlite;

public:
    explicit ConfigurableBackend(std::unique_ptr<orm::db::CommandGenerator> customGeneratorInit = nullptr)
        : dialectStrategy{sqlite.dialect()},
          runtimeStrategy{sqlite.runtime()},
          capabilitiesValue{sqlite.capabilities()},
          customGenerator{std::move(customGeneratorInit)}
    {
    }

    auto type() const noexcept -> orm::db::BackendType override
    {
        return backendTypeValue;
    }

    auto capabilities() const noexcept -> const orm::db::BackendCapabilities& override
    {
        return capabilitiesValue;
    }

    auto dialect() const noexcept -> const orm::db::SqlDialect& override
    {
        return dialectStrategy;
    }

    auto runtime() const noexcept -> const orm::db::BackendRuntime& override
    {
        return runtimeStrategy;
    }

    auto commandGenerator() const noexcept -> const orm::db::CommandGenerator& override
    {
        return customGenerator != nullptr ? *customGenerator : sqlite.commandGenerator();
    }

    ConfigurableDialect dialectStrategy;
    ConfigurableRuntime runtimeStrategy;
    orm::db::BackendType backendTypeValue = orm::db::BackendType::Oracle;
    orm::db::BackendCapabilities capabilitiesValue;

private:
    std::unique_ptr<orm::db::CommandGenerator> customGenerator;
};

class DatabaseBundle
{
public:
    explicit DatabaseBundle(std::unique_ptr<orm::db::CommandGenerator> generator = nullptr)
    {
        auto factory = orm::db::CommandGeneratorFactory{};
        auto provider = std::make_unique<ConfigurableBackend>(std::move(generator));
        backend = provider.get();
        factory.registerBackend(std::move(provider));
        connection = std::make_unique<orm::Database>(CoverageConnectionConfig{}, std::move(factory));
        database = std::make_unique<orm::OrmContext<Schema>>(connection->orm<Schema>());
        connection->disconnect();
    }

    auto connect() -> void
    {
        connection->connect(CoverageConnectionConfig{});
    }

    ConfigurableBackend* backend{};
    std::unique_ptr<orm::Database> connection;
    std::unique_ptr<orm::OrmContext<Schema>> database;
};

template <typename Operation>
auto expectDatabaseError(Operation&& operation, orm::DatabaseErrorCode code,
                         std::string_view expectedOperation = {}) -> void
{
    try
    {
        std::forward<Operation>(operation)();
        FAIL() << "Expected orm::DatabaseError";
    }
    catch (const orm::DatabaseError& error)
    {
        EXPECT_EQ(error.getCode(), code);
        if (not expectedOperation.empty())
        {
            EXPECT_EQ(error.getOperation(), expectedOperation);
        }
    }
}

auto removeSupportedType(orm::db::BackendCapabilities& capabilities, orm::model::ColumnType type) -> void
{
    std::erase(capabilities.supportedColumnTypes, type);
}
} // namespace

TEST(DatabaseCoverageCompletionTest, failedConstructorReleasesOwnedSessionEvenWhenHealthCheckFails)
{
    SessionOwnershipProbe state;
    auto registry = orm::db::CommandGeneratorFactory{};
    auto provider = std::make_unique<ConfigurableBackend>();
    provider->runtimeStrategy.ownershipProbe = &state;
    registry.registerBackend(std::move(provider));
    expectDatabaseError([&]() { orm::Database owner{CoverageConnectionConfig{}, std::move(registry)}; },
                        orm::DatabaseErrorCode::Connection, "connect");
    EXPECT_EQ(state.alive, 0);
}

TEST(DatabaseCoverageCompletionTest, failedReconnectReleasesUnhealthySessionAndAllowsAnotherAttempt)
{
    SessionOwnershipProbe state;
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    expectDatabaseError([&]() { bundle.connect(); }, orm::DatabaseErrorCode::Connection, "connect");
    EXPECT_EQ(state.alive, 0);
    EXPECT_FALSE(bundle.connection->isConnected());
    EXPECT_EQ(bundle.connection->getBackendType(), orm::db::BackendType::Empty);
    state.failInitialization = false;
    state.healthy = true;
    bundle.connect();
    EXPECT_EQ(state.alive, 1);
    EXPECT_TRUE(bundle.connection->isConnected());
    state.healthy = false;
    bundle.connection->disconnect();
    EXPECT_EQ(state.alive, 0);
    EXPECT_NO_THROW(bundle.connection->disconnect());
}

TEST(DatabaseCoverageCompletionTest, destructorReleasesUnhealthySession)
{
    SessionOwnershipProbe state;
    state.failInitialization = false;
    {
        DatabaseBundle bundle;
        bundle.backend->runtimeStrategy.ownershipProbe = &state;
        bundle.connect();
        EXPECT_FALSE(bundle.connection->isConnected());
        EXPECT_EQ(state.alive, 1);
    }
    EXPECT_EQ(state.alive, 0);
}

TEST(DatabaseCoverageCompletionTest, failedInitializationKeepsItsErrorWhenCleanupAlsoThrows)
{
    SessionOwnershipProbe state;
    state.cleanupFailure = 1;
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    expectDatabaseError([&]() { bundle.connect(); }, orm::DatabaseErrorCode::Connection, "connect");
    EXPECT_EQ(state.alive, 0);
    EXPECT_FALSE(bundle.connection->isConnected());
    state.cleanupFailure = 0;
    state.failInitialization = false;
    EXPECT_NO_THROW(bundle.connect());
    EXPECT_NO_THROW(bundle.connection->disconnect());
}

TEST(DatabaseCoverageCompletionTest, cleanupErrorsAreSanitizedAfterDisconnectClearsTheOwnedSession)
{
    for (const auto failure : {1, 2})
    {
        SessionOwnershipProbe state;
        state.cleanupFailure = failure;
        state.failInitialization = false;
        DatabaseBundle bundle;
        bundle.backend->runtimeStrategy.ownershipProbe = &state;
        bundle.connect();
        expectDatabaseError([&]() { bundle.connection->disconnect(); }, orm::DatabaseErrorCode::Connection,
                            "disconnect");
        EXPECT_EQ(state.alive, 0);
        EXPECT_EQ(bundle.connection->getBackendType(), orm::db::BackendType::Empty);
        EXPECT_NO_THROW(bundle.connection->disconnect());
    }
}

TEST(DatabaseCoverageCompletionTest, destructorDoesNotPropagateCleanupFailure)
{
    SessionOwnershipProbe state;
    state.cleanupFailure = 1;
    state.failInitialization = false;
    {
        DatabaseBundle bundle;
        bundle.backend->runtimeStrategy.ownershipProbe = &state;
        bundle.connect();
    }
    EXPECT_EQ(state.alive, 0);
}
TEST(DatabaseCoverageCompletionTest, constructorRequiresRegisteredConfigurationBackend)
{
    expectDatabaseError(
        []()
        {
            orm::Database owner{
                CoverageConnectionConfig{},
                orm::db::CommandGeneratorFactory{std::vector<std::unique_ptr<orm::db::BackendProvider>>{}}};
        },
        orm::DatabaseErrorCode::UnsupportedBackend, "connect");
}
TEST(DatabaseCoverageCompletionTest, serializedModelBindingRejectsIncompatibleLogicalStorage)
{
    const orm::db::sqlite::SqliteBackend sqlite;
    soci::values serialized;
    soci::values target;
    serialized.set("flag", 2);

    constexpr auto descriptor = orm::modelView<Schema, BoolBindingModel>();
    EXPECT_THROW(orm::detail::bindModelParameters(sqlite.runtime(), target, serialized, descriptor),
                 orm::db::binding::ConversionError);
}

TEST(DatabaseCoverageCompletionTest, typedConnectRejectsAlreadyConnectedDatabase)
{
    DatabaseBundle bundle;
    bundle.connect();

    expectDatabaseError([&bundle]() { bundle.connection->connect(CoverageConnectionConfig{}); },
                        orm::DatabaseErrorCode::AlreadyConnected, "connect");
    bundle.connection->disconnect();
}

TEST(DatabaseCoverageCompletionTest, driverConnectFailureHandlesSessionAlreadyClosedByRuntime)
{
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.onConnectAction = OnConnectAction::CloseThenThrowDriverError;

    expectDatabaseError([&bundle]() { bundle.connect(); }, orm::DatabaseErrorCode::Connection, "connect");
    EXPECT_FALSE(bundle.connection->isConnected());
}

TEST(DatabaseCoverageCompletionTest, unknownConnectFailureClosesTheOpenedSession)
{
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.onConnectAction = OnConnectAction::ThrowUnknown;

    expectDatabaseError([&bundle]() { bundle.connect(); }, orm::DatabaseErrorCode::Connection, "connect");
    EXPECT_FALSE(bundle.connection->isConnected());

    bundle.backend->runtimeStrategy.onConnectAction = OnConnectAction::Delegate;
    EXPECT_NO_THROW(bundle.connect());
    EXPECT_TRUE(bundle.connection->isConnected());
    bundle.connection->disconnect();
}

TEST(DatabaseCoverageCompletionTest, disconnectWithoutBackendIsIdempotent)
{
    orm::Database databaseConnection{orm::SqliteConfig{.database = orm::SqliteMemory{}}};
    databaseConnection.disconnect();

    EXPECT_NO_THROW(databaseConnection.disconnect());
    EXPECT_EQ(databaseConnection.getBackendType(), orm::db::BackendType::Empty);
}

TEST(DatabaseCoverageCompletionTest, nestedDriverTransactionIsTranslatedByBeginTransaction)
{
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.onConnectAction = OnConnectAction::BeginTransaction;
    bundle.connect();

    expectDatabaseError([&bundle]() { bundle.connection->beginTransaction(); }, orm::DatabaseErrorCode::Transaction,
                        "begin transaction");
}

TEST(DatabaseCoverageCompletionTest, scopedBeginFailureClosesSessionAndKeepsItsError)
{
    SessionOwnershipProbe state{.healthy = true, .failInitialization = false, .cleanupFailure = 1, .failBegin = true};
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    bundle.connect();

    expectDatabaseError([&]() { (void)bundle.connection->scopedTransaction(); }, orm::DatabaseErrorCode::Transaction,
                        "begin transaction");
    EXPECT_EQ(state.alive, 0);
    EXPECT_FALSE(bundle.connection->isConnected());
}

TEST(DatabaseCoverageCompletionTest, scopedCommitFailureClosesWithoutRetryAndReportsUncertainty)
{
    SessionOwnershipProbe state{.healthy = true, .failInitialization = false, .cleanupFailure = 1, .failCommit = true};
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    bundle.connect();
    {
        auto transaction = bundle.connection->scopedTransaction();
        expectDatabaseError([&]() { transaction.commit(); }, orm::DatabaseErrorCode::CommitUncertain,
                            "commit transaction");
        expectDatabaseError([&]() { transaction.rollback(); }, orm::DatabaseErrorCode::Transaction,
                            "rollback transaction");
    }
    EXPECT_EQ(state.alive, 0);
    EXPECT_EQ(state.commitCalls, 1);
    EXPECT_EQ(state.rollbackCalls, 0);
    EXPECT_FALSE(bundle.connection->isConnected());
}

TEST(DatabaseCoverageCompletionTest, unexpectedScopedBeginExceptionClosesTheSessionAndPropagates)
{
    SessionOwnershipProbe state{.healthy = true, .failInitialization = false, .failBeginUnexpectedly = true};
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    bundle.connect();

    EXPECT_THROW((void)bundle.connection->scopedTransaction(), UnexpectedTransactionFailure);
    EXPECT_FALSE(bundle.connection->isConnected());
    EXPECT_EQ(state.alive, 0);
    EXPECT_EQ(state.rollbackCalls, 0);
}

TEST(DatabaseCoverageCompletionTest, unexpectedScopedRollbackExceptionClosesTheSessionAndRetiresTheGuard)
{
    SessionOwnershipProbe state{.healthy = true, .failInitialization = false, .failRollbackUnexpectedly = true};
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    bundle.connect();
    {
        auto transaction = bundle.connection->scopedTransaction();
        EXPECT_THROW(transaction.rollback(), UnexpectedTransactionFailure);
        EXPECT_FALSE(bundle.connection->isConnected());
        expectDatabaseError([&]() { transaction.commit(); }, orm::DatabaseErrorCode::Transaction, "commit transaction");
    }
    EXPECT_EQ(state.alive, 0);
    EXPECT_EQ(state.rollbackCalls, 1);
    EXPECT_EQ(state.commitCalls, 0);
}

TEST(DatabaseCoverageCompletionTest, scopedExplicitRollbackFailureClosesSessionAndKeepsItsError)
{
    SessionOwnershipProbe state{
        .healthy = true, .failInitialization = false, .cleanupFailure = 1, .failRollback = true};
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    bundle.connect();
    {
        auto transaction = bundle.connection->scopedTransaction();
        expectDatabaseError([&]() { transaction.rollback(); }, orm::DatabaseErrorCode::Transaction,
                            "rollback transaction");
    }
    EXPECT_EQ(state.alive, 0);
    EXPECT_EQ(state.rollbackCalls, 1);
    EXPECT_FALSE(bundle.connection->isConnected());
}

TEST(DatabaseCoverageCompletionTest, scopedDestructorPreservesApplicationErrorWhenRollbackFails)
{
    struct ApplicationError
    {
    };
    SessionOwnershipProbe state{.healthy = true, .failInitialization = false, .failRollback = true};
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    bundle.connect();

    EXPECT_THROW(
        {
            auto transaction = bundle.connection->scopedTransaction();
            throw ApplicationError{};
        },
        ApplicationError);
    EXPECT_EQ(state.alive, 0);
    EXPECT_EQ(state.rollbackCalls, 1);
    EXPECT_FALSE(bundle.connection->isConnected());
}

TEST(DatabaseCoverageCompletionTest, lostConnectionBeforeScopedCommitDoesNotSendCommit)
{
    SessionOwnershipProbe state{.healthy = true, .failInitialization = false};
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.ownershipProbe = &state;
    bundle.connect();
    auto transaction = bundle.connection->scopedTransaction();
    state.healthy = false;

    expectDatabaseError([&]() { transaction.commit(); }, orm::DatabaseErrorCode::NotConnected);
    expectDatabaseError([&]() { transaction.rollback(); }, orm::DatabaseErrorCode::Transaction);
    EXPECT_EQ(state.alive, 0);
    EXPECT_EQ(state.commitCalls, 0);
    EXPECT_EQ(state.rollbackCalls, 0);
}

TEST(DatabaseCoverageCompletionTest, commitFailureResetsTheTransactionAndTranslatesTheDriverError)
{
    DatabaseBundle bundle{makeScriptedGenerator(CommandScripts{.create = "COMMIT;"})};
    bundle.connect();
    bundle.connection->beginTransaction();
    bundle.database->createTable<models::ModelWithOneField>();

    expectDatabaseError([&bundle]() { bundle.connection->commitTransaction(); }, orm::DatabaseErrorCode::Transaction,
                        "commit transaction");
    EXPECT_NO_THROW(bundle.connection->disconnect());
}

TEST(DatabaseCoverageCompletionTest, rollbackFailureResetsTheTransactionAndTranslatesTheDriverError)
{
    DatabaseBundle bundle{makeScriptedGenerator(CommandScripts{.create = "ROLLBACK;"})};
    bundle.connect();
    bundle.connection->beginTransaction();
    bundle.database->createTable<models::ModelWithOneField>();

    expectDatabaseError([&bundle]() { bundle.connection->rollbackTransaction(); }, orm::DatabaseErrorCode::Transaction,
                        "rollback transaction");
    EXPECT_NO_THROW(bundle.connection->disconnect());
}

TEST(DatabaseCoverageCompletionTest, disconnectReportsRollbackFailureAfterTransactionWasHandledExternally)
{
    DatabaseBundle bundle{makeScriptedGenerator(CommandScripts{.create = "COMMIT;"})};
    bundle.connect();
    bundle.connection->beginTransaction();
    bundle.database->createTable<models::ModelWithOneField>();

    expectDatabaseError([&bundle]() { bundle.connection->disconnect(); }, orm::DatabaseErrorCode::Transaction,
                        "rollback during disconnect");
    EXPECT_FALSE(bundle.connection->isConnected());
}

TEST(DatabaseCoverageCompletionTest, nativeStatementsExecuteSchemaAndCountedMutations)
{
    NativeStatementScript script;
    script.steps.resize(5);
    script.steps[2].count = 3;
    script.steps[3].count = 2;
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.nativeStatementScript = &script;
    bundle.connect();

    using Model = models::SomeDataModel;
    bundle.database->createTable<Model>();
    bundle.database->insert(Model{1, "one", 1.0});
    orm::Update<Model> update;
    update.set(col<&Model::field2>(), "updated").where(col<&Model::field1>() == 1);
    EXPECT_EQ(bundle.database->update(update), 3U);
    EXPECT_EQ(bundle.database->remove<Model>(col<&Model::field1>() == 1), 2U);
    bundle.database->deleteTable<Model>();

    EXPECT_EQ(script.nextStep, script.steps.size());
    EXPECT_FALSE(script.steps[0].requestsCount);
    EXPECT_FALSE(script.steps[1].requestsCount);
    EXPECT_TRUE(script.steps[2].requestsCount);
    EXPECT_TRUE(script.steps[3].requestsCount);
    EXPECT_FALSE(script.steps[4].requestsCount);
    for (const auto& step : script.steps)
    {
        EXPECT_TRUE(step.executed);
        EXPECT_TRUE(step.finished);
    }
    ASSERT_EQ(script.steps[1].bindings.size(), 3U);
    EXPECT_EQ(script.steps[1].bindings[1].first, "field2");
    EXPECT_EQ(script.steps[1].bindings[1].second.value, NativeValue{std::string{"one"}});
    EXPECT_EQ(script.steps[2].bindings.size(), 2U);
    EXPECT_EQ(script.steps[3].bindings.size(), 1U);
}

TEST(DatabaseCoverageCompletionTest, nativeRowsHydrateModelsProjectionsAndCollections)
{
    using collection_models::User;
    NativeStatementScript script;
    script.steps.resize(4);
    script.steps[0].rows = {{std::nullopt}};
    script.steps[1].rows = {{NativeValue{7}}};
    script.steps[2].rows = {{NativeValue{1}, NativeValue{std::string{"a user"}}}};
    script.steps[3].rows = {{NativeValue{1}, NativeValue{2}, NativeValue{std::string{"a role"}}}};
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.nativeStatementScript = &script;
    bundle.connect();

    orm::Query<NarrowModel> model;
    const auto modelRows = bundle.database->select(model);
    ASSERT_EQ(modelRows.size(), 1U);
    EXPECT_FALSE(modelRows.front().value.has_value());

    orm::ProjectionQuery<models::ModelWithOneField, ScalarProjection> projection;
    projection.project(as("value", col<&models::ModelWithOneField::field1>()));
    const auto projected = bundle.database->select(projection);
    ASSERT_EQ(projected.size(), 1U);
    EXPECT_EQ(projected.front().value, 7);

    orm::Query<User> query;
    query.include<&User::roles>();
    const auto users = bundle.database->select(query);
    ASSERT_EQ(users.size(), 1U);
    ASSERT_EQ(users.front().roles.size(), 1U);
    EXPECT_EQ(users.front().roles[0].id, 2);
    EXPECT_EQ(users.front().roles[0].name, "a role");
    ASSERT_EQ(script.steps[3].bindings.size(), 1U);
    EXPECT_EQ(script.steps[3].bindings.front().second.value, NativeValue{1});
    EXPECT_EQ(script.nextStep, script.steps.size());
    for (const auto& step : script.steps)
    {
        EXPECT_FALSE(step.requestsCount);
        EXPECT_TRUE(step.executed);
        EXPECT_TRUE(step.finished);
    }
}

TEST(DatabaseCoverageCompletionTest, nativeStatementsValidateEndpointsAndCountJunctionLinks)
{
    using collection_models::Role;
    using collection_models::User;
    NativeStatementScript script;
    script.steps.resize(3);
    script.steps[0].rows = {{NativeValue{1LL}}};
    script.steps[1].rows = {{NativeValue{1LL}}};
    script.steps[2].count = 1;
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.nativeStatementScript = &script;
    bundle.connect();

    EXPECT_EQ(bundle.database->link<&User::roles>(User{1, "a user", {}}, Role{2, "a role", {}}), 1U);
    EXPECT_EQ(script.nextStep, script.steps.size());
    EXPECT_FALSE(script.steps[0].requestsCount);
    EXPECT_FALSE(script.steps[1].requestsCount);
    EXPECT_TRUE(script.steps[2].requestsCount);
    ASSERT_EQ(script.steps[0].bindings.size(), 1U);
    ASSERT_EQ(script.steps[1].bindings.size(), 1U);
    EXPECT_EQ(script.steps[0].bindings.front().second.value, NativeValue{1});
    EXPECT_EQ(script.steps[1].bindings.front().second.value, NativeValue{2});
    EXPECT_EQ(script.steps[2].bindings.size(), 2U);
}

TEST(DatabaseCoverageCompletionTest, nativeStatementGuardsRejectInvalidResultsAndBindings)
{
    NativeStatementScript script;
    script.steps.resize(1);
    script.steps[0].rows = {
        {NativeValue{orm::Date{std::chrono::year{2026}, std::chrono::December, std::chrono::day{10}}}}};
    DatabaseBundle bundle;
    auto& runtime = bundle.backend->runtimeStrategy;
    runtime.nativeStatementScript = &script;
    bundle.connect();

    script.rejectPreparation = true;
    expectDatabaseError([&] { bundle.database->createTable<models::ModelWithOneField>(); },
                        orm::DatabaseErrorCode::Conversion, "create table");

    script.rejectPreparation = false;
    orm::Query<models::ModelWithOneField> query;
    expectDatabaseError([&] { (void)bundle.database->select(query); }, orm::DatabaseErrorCode::Conversion, "select");

    soci::session session;
    orm::db::binding::StatementBindings bindings;
    const orm::db::BoundValue textUuid{.logicalType = orm::model::ColumnType::Uuid,
                                       .value = std::nullopt,
                                       .uuidStorage = orm::model::UuidStorage::Text36};
    EXPECT_THROW(bindings.add(session, runtime, "text_uuid", textUuid), orm::db::binding::ConversionError);
    EXPECT_THROW((void)bindings.prepareNative(session, runtime, "SELECT 1"), std::logic_error);
}

TEST(DatabaseCoverageCompletionTest, mutationTranslatesConversionAndAffectedRowFailures)
{
    DatabaseBundle bundle;
    bundle.connect();
    bundle.database->createTable<models::SomeDataModel>();
    bundle.database->insert(models::SomeDataModel{1, "one", 1.0});
    orm::Update<models::SomeDataModel> update;
    update.set(col<&models::SomeDataModel::field2>(), "updated").where(col<&models::SomeDataModel::field1>() == 1);

    bundle.backend->runtimeStrategy.throwFromBind = true;
    expectDatabaseError([&bundle, &update]() { (void)bundle.database->update(update); },
                        orm::DatabaseErrorCode::Conversion, "update");

    bundle.backend->runtimeStrategy.throwFromBind = false;
    bundle.backend->runtimeStrategy.normalizeAction = NormalizeAction::ThrowDatabaseError;
    expectDatabaseError([&bundle, &update]() { (void)bundle.database->update(update); },
                        orm::DatabaseErrorCode::Constraint, "coverage mutation");

    bundle.backend->runtimeStrategy.normalizeAction = NormalizeAction::ThrowStandardError;
    expectDatabaseError([&bundle, &update]() { (void)bundle.database->update(update); },
                        orm::DatabaseErrorCode::AffectedRowsUnavailable, "update");
}

TEST(DatabaseCoverageCompletionTest, executeSqlTranslatesDriverErrors)
{
    DatabaseBundle bundle{makeScriptedGenerator(CommandScripts{.create = "THIS IS NOT SQL;"})};
    bundle.connect();

    expectDatabaseError([&bundle]() { bundle.database->createTable<models::ModelWithOneField>(); },
                        orm::DatabaseErrorCode::Statement, "create table");
}

TEST(DatabaseCoverageCompletionTest, relationEndpointValidationTranslatesBindingAndDriverErrors)
{
    DatabaseBundle bundle;
    bundle.connect();
    bundle.database->createTable<collection_models::Author>();
    bundle.database->createTable<collection_models::Book>();
    const auto author = collection_models::Author{1, "author", {}};
    const auto book = collection_models::Book{10, "book", std::nullopt};
    bundle.database->insert(author);
    bundle.database->insert(book);

    bundle.backend->runtimeStrategy.throwFromBind = true;
    expectDatabaseError([&bundle, &author, &book]()
                        { (void)bundle.database->link<&collection_models::Author::books>(author, book); },
                        orm::DatabaseErrorCode::Conversion, "validate relation endpoint");

    bundle.backend->runtimeStrategy.throwFromBind = false;
    bundle.database->deleteTable<collection_models::Book>();
    expectDatabaseError([&bundle, &author, &book]()
                        { (void)bundle.database->link<&collection_models::Author::books>(author, book); },
                        orm::DatabaseErrorCode::Statement, "validate relation endpoint");
}

TEST(DatabaseCoverageCompletionTest, relationTableEndpointInspectionTranslatesDriverErrors)
{
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.throwFromTableExists = true;
    bundle.connect();

    expectDatabaseError([&bundle]() { bundle.database->createRelationTables<collection_models::User>(); },
                        orm::DatabaseErrorCode::Statement, "inspect schema");
}

TEST(DatabaseCoverageCompletionTest, driverErrorAfterReentrantDisconnectUsesNotConnectedFallback)
{
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.throwFromTableExists = true;
    bundle.backend->runtimeStrategy.beforeTableExistsFailure = [&bundle]() { bundle.connection->disconnect(); };
    bundle.connect();

    expectDatabaseError([&bundle]() { bundle.database->createRelationTables<collection_models::User>(); },
                        orm::DatabaseErrorCode::NotConnected, "database operation");
}

TEST(DatabaseCoverageCompletionTest, relationEndpointCapabilityCheckRejectsUnsupportedTargetType)
{
    DatabaseBundle bundle;
    removeSupportedType(bundle.backend->capabilitiesValue, orm::model::ColumnType::String);
    bundle.connect();
    expectDatabaseError([&bundle]() { bundle.database->createRelationTables<IntOwner>(); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "create relation tables");
}

TEST(DatabaseCoverageCompletionTest, includeTranslatesRuntimeLimitErrorsAndRejectsAnInsufficientBudget)
{
    DatabaseBundle bundle;
    bundle.connect();
    bundle.database->createTable<collection_models::Author>();
    bundle.database->createTable<collection_models::Book>();
    bundle.database->insert(collection_models::Author{1, "author", {}});
    orm::Query<collection_models::Author> query;
    query.include<&collection_models::Author::books>();

    bundle.backend->runtimeStrategy.throwFromLimits = true;
    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::Statement, "read backend limits");

    bundle.backend->runtimeStrategy.throwFromLimits = false;
    bundle.backend->runtimeStrategy.overrideLimits = true;
    bundle.backend->runtimeStrategy.limitsValue.maxBindParameters = 0;
    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "include collection");
}

TEST(DatabaseCoverageCompletionTest, modelCapabilityChecksDistinguishRelatedAndDirectColumnTypes)
{
    {
        DatabaseBundle bundle;
        removeSupportedType(bundle.backend->capabilitiesValue, orm::model::ColumnType::UnsignedLongLong);
        bundle.connect();
        expectDatabaseError([&bundle]() { bundle.database->createTable<RelatedToWideTarget>(); },
                            orm::DatabaseErrorCode::UnsupportedFeature, "create table");
    }

    {
        DatabaseBundle bundle;
        removeSupportedType(bundle.backend->capabilitiesValue, orm::model::ColumnType::Int);
        bundle.connect();
        expectDatabaseError([&bundle]() { bundle.database->createTable<models::ModelWithOneField>(); },
                            orm::DatabaseErrorCode::UnsupportedFeature, "create table");
    }
}

TEST(DatabaseCoverageCompletionTest, queryCapabilityChecksHandleNegatedCollectionsAndOrderedOffsetRequirement)
{
    {
        DatabaseBundle bundle;
        bundle.backend->capabilitiesValue.query.collectionPredicates = false;
        bundle.connect();
        orm::Query<collection_models::Author> query;
        query.where(!any<&collection_models::Author::books>(col<&collection_models::Book::title>() == "book"));

        expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                            orm::DatabaseErrorCode::UnsupportedFeature, "select");
    }

    {
        DatabaseBundle bundle;
        bundle.backend->capabilitiesValue.query.offsetRequiresOrderBy = true;
        bundle.connect();
        orm::Query<models::ModelWithOneField> query;
        query.offset(1);

        expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                            orm::DatabaseErrorCode::UnsupportedFeature, "select");
    }
}

TEST(DatabaseCoverageCompletionTest, logicalMutationPredicatesCannotHideUnsupportedCollectionsOnEitherSide)
{
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.query.collectionPredicates = false;
    bundle.connect();
    const auto scalar = col<&collection_models::Author::id>() == 1;
    const auto collection = any<&collection_models::Author::books>(col<&collection_models::Book::title>() == "book");
    for (const bool collectionFirst : {false, true})
    {
        orm::Update<collection_models::Author> update;
        update.set(col<&collection_models::Author::id>(), 2);
        if (collectionFirst)
            update.where(collection && scalar);
        else
            update.where(scalar && collection);
        expectDatabaseError([&] { (void)bundle.database->update(update); }, orm::DatabaseErrorCode::UnsupportedFeature,
                            "update");
    }
}

TEST(DatabaseCoverageCompletionTest, internalCollectionValidationRejectsInvalidFieldsAndTargetTypes)
{
    constexpr auto owner = orm::model::modelView<Schema, collection_models::User>();
    const auto* relation = orm::detail::requireCollectionRelation(owner, "roles");
    ASSERT_NE(relation, nullptr);
    EXPECT_EQ(relation->fieldName, "roles");
    EXPECT_THROW((void)orm::detail::requireCollectionRelation(owner, "missing"), std::invalid_argument);
    EXPECT_THROW((void)orm::detail::requireCollectionRelation(owner, "name"), std::invalid_argument);
    EXPECT_THROW(
        (void)orm::detail::requireCollectionTarget(owner, *relation, orm::model::typeId<collection_models::User>()),
        std::invalid_argument);
    EXPECT_EQ(
        orm::detail::requireCollectionTarget(owner, *relation, orm::model::typeId<collection_models::Role>())->type,
        orm::model::typeId<collection_models::Role>());
}

TEST(DatabaseCoverageCompletionTest, collectionWritesRequireBothPredicateCapabilities)
{
    for (const bool disableQueryCapability : {true, false})
    {
        DatabaseBundle bundle;
        if (disableQueryCapability)
        {
            bundle.backend->capabilitiesValue.query.collectionPredicates = false;
        }
        else
        {
            bundle.backend->capabilitiesValue.relations.collectionPredicates = false;
        }
        bundle.connect();
        const auto predicate =
            !none<&collection_models::Author::books>(col<&collection_models::Book::title>() == "book");
        orm::Update<collection_models::Author> update;
        update.set(col<&collection_models::Author::name>(), "changed").where(predicate);

        expectDatabaseError([&bundle, &update]() { (void)bundle.database->update(update); },
                            orm::DatabaseErrorCode::UnsupportedFeature, "update");
        expectDatabaseError([&bundle, &predicate]()
                            { (void)bundle.database->remove<collection_models::Author>(predicate); },
                            orm::DatabaseErrorCode::UnsupportedFeature, "remove");
    }
}

TEST(DatabaseCoverageCompletionTest, fullModelGroupingRequiresItsDedicatedCapability)
{
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.query.fullModelGrouping = false;
    bundle.connect();

    orm::Query<models::ModelWithOneField> groupedQuery;
    groupedQuery.groupBy(orm::query::col<&models::ModelWithOneField::field1>());
    expectDatabaseError([&bundle, &groupedQuery]() { (void)bundle.database->select(groupedQuery); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "select");

    orm::Query<models::ModelWithOneField> havingQuery;
    havingQuery.having(orm::query::countAll<models::ModelWithOneField>() > 0);
    expectDatabaseError([&bundle, &havingQuery]() { (void)bundle.database->select(havingQuery); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "select");
}

TEST(DatabaseCoverageCompletionTest, distinctProjectionRejectsOrderingByAnUnprojectedColumnWhenRequired)
{
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.query.distinctOrderByRequiresProjectedColumn = true;
    bundle.connect();

    orm::ProjectionQuery<models::ModelWithId, ScalarProjection> query;
    query.project(as("value", col<&models::ModelWithId::field1>()))
        .distinct()
        .orderBy(asc(col<&models::ModelWithId::field2>()));

    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "select projection");
}

TEST(DatabaseCoverageCompletionTest, distinctProjectionAcceptsTypedColumnWithRenamedSqlMapping)
{
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.query.distinctOrderByRequiresProjectedColumn = true;
    bundle.connect();
    bundle.database->createTable<models::ModelWithIdAndNamesMapping>();
    bundle.database->insert(models::ModelWithIdAndNamesMapping{1, 7, "mapped"});

    orm::ProjectionQuery<models::ModelWithIdAndNamesMapping, ScalarProjection> query;
    query.project(as("value", col<&models::ModelWithIdAndNamesMapping::field1>()))
        .distinct()
        .orderBy(asc(col<&models::ModelWithIdAndNamesMapping::field1>()));

    const auto rows = bundle.database->select(query);
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(rows.front().value, 7);
}

TEST(DatabaseCoverageCompletionTest, strictProjectionGroupingRejectsUngroupedProjectionAndOrderingColumns)
{
    {
        DatabaseBundle bundle;
        bundle.backend->capabilitiesValue.query.strictProjectionGrouping = true;
        bundle.connect();
        orm::ProjectionQuery<models::ModelWithId, ScalarProjection> query;
        query.project(as("value", col<&models::ModelWithId::field1>())).groupBy(col<&models::ModelWithId::field2>());

        expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                            orm::DatabaseErrorCode::UnsupportedFeature, "select projection");
    }

    {
        DatabaseBundle bundle;
        bundle.backend->capabilitiesValue.query.strictProjectionGrouping = true;
        bundle.connect();
        orm::ProjectionQuery<models::ModelWithId, ScalarProjection> query;
        query.project(as("value", col<&models::ModelWithId::field1>()))
            .groupBy(col<&models::ModelWithId::field1>())
            .orderBy(asc(col<&models::ModelWithId::field2>()));

        expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                            orm::DatabaseErrorCode::UnsupportedFeature, "select projection");
    }
}

TEST(DatabaseCoverageCompletionTest, distinctProjectionRejectsRelatedNonKeyOrderingWithoutJoining)
{
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.query.distinctOrderByRequiresProjectedColumn = true;
    bundle.connect();
    orm::ProjectionQuery<collection_models::Book, ScalarProjection> query;
    query.project(as("value", col<&collection_models::Book::author, &collection_models::Author::name>()))
        .distinct()
        .disableJoining()
        .orderBy(asc(col<&collection_models::Book::author, &collection_models::Author::name>()));

    try
    {
        (void)bundle.database->select(query);
        FAIL() << "Expected std::invalid_argument";
    }
    catch (const std::invalid_argument& error)
    {
        EXPECT_EQ(std::string{error.what()},
                  "Cannot filter by non-id related field when joining is disabled: author.name");
    }
}

TEST(DatabaseCoverageCompletionTest, statementBindLimitIsEnforcedBeforeExecution)
{
    DatabaseBundle bundle;
    bundle.backend->runtimeStrategy.overrideLimits = true;
    bundle.backend->runtimeStrategy.limitsValue.maxBindParameters = 2;
    bundle.connect();
    orm::Query<models::ModelWithOneField> query;
    query.where(col<&models::ModelWithOneField::field1>().in({1, 2, 3}));

    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "select");
}

TEST(DatabaseCoverageCompletionTest, mutationRejectsBackendWithoutReliableAffectedRows)
{
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.mutations.affectedRows = orm::db::AffectedRowsSupport::Unavailable;
    bundle.connect();
    orm::Update<models::ModelWithOneField> update;
    update.set(col<&models::ModelWithOneField::field1>(), 2).where(col<&models::ModelWithOneField::field1>() == 1);

    expectDatabaseError([&bundle, &update]() { (void)bundle.database->update(update); },
                        orm::DatabaseErrorCode::AffectedRowsUnavailable, "update");
}

TEST(DatabaseCoverageCompletionTest, fullModelSelectTranslatesHydrationConversionErrors)
{
    auto scripts = CommandScripts{};
    scripts.create = "CREATE TABLE \"coverage_narrow\" (\"value\" TINYINT);";
    scripts.insert = "INSERT INTO \"coverage_narrow\" (\"value\") VALUES (300);";
    scripts.select.sql = "SELECT \"value\" AS \"coverage_narrow_value\" FROM \"coverage_narrow\";";
    DatabaseBundle bundle{makeScriptedGenerator(std::move(scripts))};
    bundle.connect();
    bundle.database->createTable<NarrowModel>();
    bundle.database->insert(AutoOnly{});
    orm::Query<NarrowModel> query;

    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::Conversion, "select");
}

TEST(DatabaseCoverageCompletionTest, failedSelectInvalidatesTransactionUntilRollback)
{
    auto scripts = CommandScripts{};
    scripts.select.sql = "THIS IS NOT SQL;";
    DatabaseBundle bundle{makeScriptedGenerator(std::move(scripts))};
    bundle.backend->runtimeStrategy.invalidateTransactionAfterStatementError = true;
    bundle.connect();
    bundle.connection->beginTransaction();
    orm::Query<models::ModelWithOneField> query;

    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::Statement, "select");
    expectDatabaseError([&bundle]() { bundle.connection->commitTransaction(); }, orm::DatabaseErrorCode::Transaction,
                        "commit transaction");
    EXPECT_NO_THROW(bundle.connection->rollbackTransaction());
}

TEST(DatabaseCoverageCompletionTest, modelIdentifierErrorsAreReportedAsUnsupportedFeatures)
{
    DatabaseBundle bundle;
    bundle.backend->dialectStrategy.rejectedIdentifier = orm::modelView<Schema, models::ModelWithOneField>()->tableName;
    bundle.connect();
    orm::Query<models::ModelWithOneField> query;

    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "select");
}

TEST(DatabaseCoverageCompletionTest, projectionAliasErrorsAreReportedAsUnsupportedFeatures)
{
    DatabaseBundle bundle;
    bundle.backend->dialectStrategy.rejectedIdentifier = "value";
    bundle.connect();
    orm::ProjectionQuery<models::ModelWithOneField, ScalarProjection> query;
    query.project(as("value", col<&models::ModelWithOneField::field1>()));

    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "select projection");
}

TEST(DatabaseCoverageCompletionTest, projectionSelectTranslatesDriverErrors)
{
    DatabaseBundle bundle;
    bundle.connect();
    orm::ProjectionQuery<models::ModelWithOneField, ScalarProjection> query;
    query.project(as("value", col<&models::ModelWithOneField::field1>()));

    expectDatabaseError([&bundle, &query]() { (void)bundle.database->select(query); },
                        orm::DatabaseErrorCode::Statement, "select projection");
}

TEST(DatabaseCoverageCompletionTest, insertExecutesUnboundCommandForAutoOnlyModel)
{
    auto scripts = CommandScripts{};
    scripts.create = "CREATE TABLE \"coverage_auto_only\" (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT);";
    scripts.insert = "INSERT INTO \"coverage_auto_only\" DEFAULT VALUES;";
    DatabaseBundle bundle{makeScriptedGenerator(std::move(scripts))};
    bundle.connect();

    bundle.database->createTable<AutoOnly>();
    EXPECT_NO_THROW(bundle.database->insert(AutoOnly{}));
}

TEST(DatabaseCoverageCompletionTest, serializedModelBindingSkipsAutoIncrementWithoutReadingItsValue)
{
    const orm::db::sqlite::SqliteBackend backend;
    soci::values serialized;
    soci::values bound;

    EXPECT_EQ(
        orm::detail::bindModelParameters(backend.runtime(), bound, serialized, orm::modelView<Schema, AutoOnly>()), 0U);
    EXPECT_THROW((void)bound.get_indicator("id"), soci::soci_error);
}

TEST(DatabaseCoverageCompletionTest, serializedModelBindingFlattensOnlyRelatedPrimaryKeysAndPreservesNull)
{
    const orm::db::sqlite::SqliteBackend backend;
    const orm::SqliteConfig config{.database = orm::SqliteMemory{}};
    soci::session session;
    backend.runtime().open(session, orm::db::ConnectionConfigView{config});

    for (const bool nullAuthor : {false, true})
    {
        SCOPED_TRACE(nullAuthor);
        soci::values serialized;
        soci::values bound;
        serialized.set("id", 7);
        serialized.set("title", std::string{"book"});
        serialized.set("author_id", 42, nullAuthor ? soci::i_null : soci::i_ok);
        // The source has no author_name: non-key fields must not be read or bound.
        [[maybe_unused]] soci::statement sourceOwner =
            (session.prepare << "SELECT :id, :title, :author_id", soci::use(serialized));

        EXPECT_EQ(orm::detail::bindModelParameters(backend.runtime(), bound, serialized,
                                                   orm::modelView<Schema, collection_models::Book>()),
                  3U);
        EXPECT_EQ(bound.get<int>("id"), 7);
        EXPECT_EQ(bound.get<std::string>("title"), "book");
        EXPECT_EQ(bound.get_indicator("author_id"), nullAuthor ? soci::i_null : soci::i_ok);
        EXPECT_THROW((void)bound.get_indicator("author_name"), soci::soci_error);

        int id{}, authorId{};
        std::string title;
        soci::indicator authorIndicator = soci::i_ok;
        soci::statement statement = (session.prepare << "SELECT :id, :title, :author_id", soci::use(bound),
                                     soci::into(id), soci::into(title), soci::into(authorId, authorIndicator));
        statement.execute(true);
        EXPECT_EQ(id, 7);
        EXPECT_EQ(title, "book");
        EXPECT_EQ(authorIndicator, nullAuthor ? soci::i_null : soci::i_ok);
        if (!nullAuthor)
            EXPECT_EQ(authorId, 42);
    }
}

TEST(DatabaseCoverageCompletionTest, serializedModelBindingRejectsOverLimitValueBeforeBindingAndAcceptsBoundary)
{
    const orm::db::sqlite::SqliteBackend backend;
    const orm::SqliteConfig config{.database = orm::SqliteMemory{}};
    soci::session session;
    backend.runtime().open(session, orm::db::ConnectionConfigView{config});
    soci::values serialized;
    soci::values bound;
    serialized.set("id", 8ULL);
    [[maybe_unused]] soci::statement sourceOwner = (session.prepare << "SELECT :id", soci::use(serialized));
    const orm::db::BackendValueLimits limits{.maxUnsignedLongLong = 7ULL};

    try
    {
        (void)orm::detail::bindModelParameters(backend.runtime(), bound, serialized,
                                               orm::modelView<Schema, WideTarget>(), limits);
        FAIL() << "Expected a backend value-limit error";
    }
    catch (const orm::db::binding::ConversionError& error)
    {
        EXPECT_EQ(std::string{error.what()}, "A model value exceeds the backend value limits");
    }
    EXPECT_THROW((void)bound.get_indicator("id"), soci::soci_error);

    serialized.set("id", 7ULL);
    EXPECT_EQ(orm::detail::bindModelParameters(backend.runtime(), bound, serialized,
                                               orm::modelView<Schema, WideTarget>(), limits),
              1U);
    // SQLite binds representable unsigned values through its signed 64-bit transport.
    EXPECT_EQ(bound.get<long long>("id"), 7LL);
    long long echoed{};
    soci::statement statement = (session.prepare << "SELECT :id", soci::use(bound), soci::into(echoed));
    statement.execute(true);
    EXPECT_EQ(echoed, 7);
}

TEST(DatabaseCoverageCompletionTest, binaryModelBindingRejectsToOneColumnWithoutSchemaTarget)
{
    const std::array<orm::model::ColumnView, 1> columns{{{.fieldIndex = 0,
                                                          .fieldName = "owner",
                                                          .name = "owner",
                                                          .kind = orm::model::FieldKind::ToOne,
                                                          .targetModelIndex = orm::model::noTargetModel}}};
    const orm::model::ModelDataView data{
        .type = orm::model::typeId<int>(), .schemaIndex = 0, .tableName = "missing_binary_target", .columns = columns};
    const std::array<const orm::model::ModelDataView*, 1> models{&data};
    const orm::model::SchemaView schema{.models = models};
    const orm::db::sqlite::SqliteBackend backend;
    const orm::SqliteConfig config{.database = orm::SqliteMemory{}};
    soci::session session;
    backend.runtime().open(session, orm::db::ConnectionConfigView{config});
    soci::values serialized;
    orm::db::binding::StatementBindings bound;

    try
    {
        (void)orm::detail::bindModelParameters(backend.runtime(), bound, session, orm::db::BackendType::Sqlite,
                                               serialized, schema.at(0), {}, {});
        FAIL() << "Expected a missing to-one target error";
    }
    catch (const std::invalid_argument& error)
    {
        EXPECT_EQ(std::string{error.what()}, "To-one column has no target model in the schema");
    }
    EXPECT_FALSE(bound.hasBinary());
    EXPECT_THROW((void)bound.values().get_indicator("owner_id"), soci::soci_error);
}

TEST(DatabaseCoverageCompletionTest, binaryBindingRejectsRuntimeWithoutParameterInspectionBeforeExecuting)
{
    const orm::db::sqlite::SqliteBackend backend;
    const ConfigurableRuntime runtime{backend.runtime()};
    const orm::SqliteConfig config{.database = orm::SqliteMemory{}};
    soci::session session;
    backend.runtime().open(session, orm::db::ConnectionConfigView{config});
    session << "CREATE TABLE binary_inspection_guard (id BLOB)";
    orm::db::binding::StatementBindings bound;
    bound.add(session, runtime, "id",
              orm::db::BoundValue{.logicalType = orm::model::ColumnType::Uuid,
                                  .value = orm::Uuid{},
                                  .uuidStorage = orm::model::UuidStorage::Binary16});
    ASSERT_TRUE(bound.hasBinary());
    soci::statement statement{session};
    statement.alloc();
    statement.prepare("INSERT INTO binary_inspection_guard (id) VALUES (:id)");

    try
    {
        bound.exchange(statement);
        FAIL() << "Expected unsupported Binary16 parameter inspection";
    }
    catch (const orm::DatabaseError& error)
    {
        EXPECT_EQ(error.getCode(), orm::DatabaseErrorCode::UnsupportedFeature);
        EXPECT_EQ(error.getBackendType(), orm::db::BackendType::Empty);
        EXPECT_EQ(error.getOperation(), "bind parameter");
        EXPECT_EQ(std::string{error.what()}, "Backend does not support Binary16 parameter inspection");
    }
    int count{};
    session << "SELECT COUNT(*) FROM binary_inspection_guard", soci::into(count);
    EXPECT_EQ(count, 0);
}

TEST(DatabaseCoverageCompletionTest, physicalColumnSupportRejectsAnUntypedScalar)
{
    const orm::db::sqlite::SqliteBackend backend;
    orm::model::ColumnView column{.fieldName = "id", .name = "id", .kind = orm::model::FieldKind::Scalar};
    EXPECT_FALSE(orm::detail::supportsPhysicalColumn(backend.capabilities(), column, backend.type()));

    column.type = orm::model::ColumnType::Int;
    EXPECT_TRUE(orm::detail::supportsPhysicalColumn(backend.capabilities(), column, backend.type()));
}

TEST(DatabaseCoverageCompletionTest, explicitUuidStorageIsRejectedOnUnsupportedBackendWithoutMutating)
{
    DatabaseBundle bundle;
    bundle.connect();
    bundle.database->createTable<BoolBindingModel>();
    bundle.database->insert(BoolBindingModel{true});

    for (const auto storage : {orm::model::UuidStorage::Binary16, orm::model::UuidStorage::Text36})
    {
        SCOPED_TRACE(static_cast<int>(storage));
        orm::Update<BoolBindingModel> update;
        update.set(col<&BoolBindingModel::flag>(), false)
            .where(raw<BoolBindingModel>("1 = 1 OR :uuid IS NULL", param("uuid", orm::Uuid{}, storage)));
        expectDatabaseError([&] { (void)bundle.database->update(update); }, orm::DatabaseErrorCode::UnsupportedFeature,
                            "update");

        orm::Query<BoolBindingModel> query;
        const auto rows = bundle.database->select(query);
        ASSERT_EQ(rows.size(), 1U);
        EXPECT_TRUE(rows.front().flag);
    }
}

TEST(DatabaseCoverageCompletionTest, incompatibleExplicitUuidStorageFromGeneratorCannotExecuteMutation)
{
    for (const auto storage : {orm::model::UuidStorage::Binary16, orm::model::UuidStorage::Text36})
    {
        SCOPED_TRACE(static_cast<int>(storage));
        CommandScripts scripts;
        scripts.create = "CREATE TABLE coverage_binding (flag INTEGER NOT NULL)";
        scripts.insert = "INSERT INTO coverage_binding (flag) VALUES (:flag)";
        scripts.select.sql = "SELECT flag AS coverage_binding_flag FROM coverage_binding";
        scripts.update.sql = "UPDATE coverage_binding SET flag = 0 WHERE :uuid IS NOT NULL";
        scripts.update.parameters.push_back({.name = "uuid", .value = orm::Uuid{}, .uuidStorage = storage});
        // Fault-inject malformed generator output: public QueryValue factories
        // prevent this mismatch, but Database must still reject it at its boundary.
        auto& value = scripts.update.parameters.front().value.value();
        const_cast<orm::query::QueryValue::Value&>(value.get()) = std::string{"not a UUID"};
        auto provider = std::make_unique<ConfigurableBackend>(makeScriptedGenerator(std::move(scripts)));
        provider->backendTypeValue = orm::db::BackendType::Sqlite;
        orm::db::CommandGeneratorFactory registry{std::vector<std::unique_ptr<orm::db::BackendProvider>>{}};
        registry.registerBackend(std::move(provider));
        orm::Database connection{orm::SqliteConfig{.database = orm::SqliteMemory{}}, std::move(registry)};
        auto context = connection.orm<Schema>();
        context.createTable<BoolBindingModel>();
        context.insert(BoolBindingModel{true});
        orm::Update<BoolBindingModel> update;
        update.set(col<&BoolBindingModel::flag>(), false).where(col<&BoolBindingModel::flag>() == true);

        try
        {
            (void)context.update(update);
            FAIL() << "Expected incompatible explicitly represented UUID storage";
        }
        catch (const orm::DatabaseError& error)
        {
            EXPECT_EQ(error.getCode(), orm::DatabaseErrorCode::Conversion);
            EXPECT_EQ(error.getBackendType(), orm::db::BackendType::Sqlite);
            EXPECT_EQ(error.getOperation(), "update");
            EXPECT_EQ(std::string{error.what()}, "An explicitly represented UUID has incompatible storage");
        }
        orm::Query<BoolBindingModel> query;
        const auto rows = context.select(query);
        ASSERT_EQ(rows.size(), 1U);
        EXPECT_TRUE(rows.front().flag);
    }
}

TEST(DatabaseCoverageCompletionTest, serializedUuidColumnIsRejectedBeforeBackendBinding)
{
    std::array<orm::model::ColumnView, 1> columns{
        {{.fieldIndex = 0, .fieldName = "id", .name = "id", .type = orm::model::ColumnType::Uuid}}};
    const orm::model::ModelDataView data{
        .type = orm::model::typeId<int>(), .schemaIndex = 0, .tableName = "synthetic_uuid", .columns = columns};
    const std::array<const orm::model::ModelDataView*, 1> models{&data};
    const orm::model::SchemaView schema{.models = models};
    const orm::db::sqlite::SqliteBackend backend;
    soci::values serialized;
    soci::values bound;
    serialized.set("id", 7);

    EXPECT_THROW((void)orm::detail::bindModelParameters(backend.runtime(), bound, serialized, schema.at(0)),
                 orm::db::binding::ConversionError);
}

TEST(DatabaseCoverageCompletionTest, serializedModelBindingRejectsUnknownColumnTypes)
{
    // Deliberately invalid metadata exercises rejection before binding any value.
    constexpr auto unknownType =
        static_cast<orm::model::ColumnType>(-1); // NOLINT(clang-analyzer-optin.core.EnumCastOutOfRange)
    const std::array<orm::model::ColumnView, 1> columns{
        {{.fieldIndex = 0, .fieldName = "id", .name = "id", .type = unknownType}}};
    const orm::model::ModelDataView data{
        .type = orm::model::typeId<int>(), .schemaIndex = 0, .tableName = "invalid_column_type", .columns = columns};
    const std::array<const orm::model::ModelDataView*, 1> models{&data};
    const orm::model::SchemaView schema{.models = models};
    const orm::db::sqlite::SqliteBackend backend;
    const orm::SqliteConfig config{.database = orm::SqliteMemory{}};
    soci::session session;
    backend.runtime().open(session, orm::db::ConnectionConfigView{config});
    soci::values serialized;
    soci::values bound;
    serialized.set("id", 7);
    // A statement owns the SOCI exchange data, even when metadata validation prevents execution.
    [[maybe_unused]] soci::statement owner = (session.prepare << "SELECT :id", soci::use(serialized));

    EXPECT_THROW((void)orm::detail::bindModelParameters(backend.runtime(), bound, serialized, schema.at(0)),
                 std::invalid_argument);
}

TEST(DatabaseCoverageCompletionTest, temporalRelationKeysPreserveTheirTypeAndMicroseconds)
{
    using namespace std::chrono;
    constexpr auto unknownType =
        static_cast<orm::model::ColumnType>(-1); // NOLINT(clang-analyzer-optin.core.EnumCastOutOfRange)
    const orm::db::sqlite::SqliteBackend backend;
    const orm::SqliteConfig config{.database = orm::SqliteMemory{}};
    soci::session session;
    backend.runtime().open(session, orm::db::ConnectionConfigView{config});
    const orm::Date date{year{2024}, February, day{29}};
    const orm::TimeOfDay timeOfDay{hours{12} + minutes{34} + seconds{56} + microseconds{123456}};
    const orm::LocalDateTime local{local_days{date} + timeOfDay.sinceMidnight()};
    const orm::UtcTimestamp instant{sys_days{date} + hours{10} + minutes{34} + seconds{56} + microseconds{123456}};
    soci::rowset<soci::row> rows =
        (session.prepare << "SELECT '12:34:56.123456' AS time_key, '2024-02-29 12:34:56.123456' AS local_key, "
                            "'2024-02-29 12:34:56.123456+02:00' AS utc_key");
    std::size_t count{};
    for (const auto& row : rows)
    {
        ++count;
        EXPECT_EQ(orm::db::binding::getPrimaryKeyValue(row, "time_key", orm::model::ColumnType::TimeOfDay),
                  orm::query::QueryValue{timeOfDay});
        EXPECT_EQ(orm::db::binding::getPrimaryKeyValue(row, "local_key", orm::model::ColumnType::LocalDateTime),
                  orm::query::QueryValue{local});
        EXPECT_EQ(orm::db::binding::getPrimaryKeyValue(row, "utc_key", orm::model::ColumnType::UtcTimestamp),
                  orm::query::QueryValue{instant});
        EXPECT_THROW((void)orm::db::binding::getPrimaryKeyValue(row, "time_key", unknownType), std::invalid_argument);
    }
    EXPECT_EQ(count, 1U);
}

TEST(DatabaseCoverageCompletionTest, modelBindingRejectsToOneColumnWithoutSchemaTarget)
{
    std::array<orm::model::ColumnView, 1> columns{{{.fieldIndex = 0,
                                                    .fieldName = "owner",
                                                    .name = "owner",
                                                    .kind = orm::model::FieldKind::ToOne,
                                                    .targetModelIndex = orm::model::noTargetModel}}};
    const orm::model::ModelDataView data{
        .type = orm::model::typeId<int>(), .schemaIndex = 0, .tableName = "synthetic_relation", .columns = columns};
    const std::array<const orm::model::ModelDataView*, 1> models{&data};
    const orm::model::SchemaView schema{.models = models};
    const orm::db::sqlite::SqliteBackend backend;
    soci::values serialized;
    soci::values bound;

    EXPECT_THROW((void)orm::detail::bindModelParameters(backend.runtime(), bound, serialized, schema.at(0)),
                 std::invalid_argument);
}

TEST(DatabaseCoverageCompletionTest, junctionInsertTranslatesConversionErrorsAfterEndpointValidation)
{
    DatabaseBundle bundle;
    bundle.connect();
    bundle.database->createTable<collection_models::User>();
    bundle.database->createTable<collection_models::Role>();
    bundle.database->createRelationTables<collection_models::User>();
    const collection_models::User user{.id = 1, .name = "user", .roles = {}};
    const collection_models::Role role{.id = 2, .name = "role", .users = {}};
    bundle.database->insert(user);
    bundle.database->insert(role);
    bundle.backend->runtimeStrategy.throwFromInsertIfAbsent = true;
    expectDatabaseError([&] { (void)bundle.database->link<&collection_models::User::roles>(user, role); },
                        orm::DatabaseErrorCode::Conversion, "link relation");
    bundle.backend->runtimeStrategy.throwFromInsertIfAbsent = false;
    EXPECT_EQ(bundle.database->link<&collection_models::User::roles>(user, role), 1U);
}

TEST(DatabaseCoverageCompletionTest, indexBudgetUsesBackendWidthsForNarrowKeys)
{
    using KeySchema = orm::Schema<NarrowKey<bool>, NarrowKey<unsigned char>, NarrowKey<char>, NarrowKey<short>,
                                  NarrowKey<unsigned short>>;
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.schema.boundedStringKeys = true;
    bundle.backend->runtimeStrategy.overrideLimits = true;
    bundle.backend->runtimeStrategy.limitsValue.maxIndexBytes = 1;
    bundle.connect();
    auto context = bundle.connection->orm<KeySchema>();
    EXPECT_NO_THROW(context.createTable<NarrowKey<bool>>());
    EXPECT_NO_THROW(context.createTable<NarrowKey<unsigned char>>());
    expectDatabaseError([&] { context.createTable<NarrowKey<char>>(); }, orm::DatabaseErrorCode::UnsupportedFeature,
                        "create table");
    expectDatabaseError([&] { context.createTable<NarrowKey<short>>(); }, orm::DatabaseErrorCode::UnsupportedFeature,
                        "create table");
    expectDatabaseError([&] { context.createTable<NarrowKey<unsigned short>>(); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "create table");
}

TEST(DatabaseCoverageCompletionTest, indexBudgetIncludesNativeTemporalKeyWidths)
{
    using KeySchema = orm::Schema<TemporalKey<orm::Date>, TemporalKey<orm::TimeOfDay>, TemporalKey<orm::UtcTimestamp>>;
    // A scripted provider checks the budget independently of the SQLite dialect's unsupported native types.
    DatabaseBundle bundle{makeScriptedGenerator(CommandScripts{})};
    bundle.backend->capabilitiesValue.supportedColumnTypes.insert(
        bundle.backend->capabilitiesValue.supportedColumnTypes.end(),
        {orm::model::ColumnType::Date, orm::model::ColumnType::TimeOfDay, orm::model::ColumnType::UtcTimestamp});
    bundle.backend->capabilitiesValue.schema.boundedStringKeys = true;
    bundle.backend->runtimeStrategy.overrideLimits = true;
    bundle.connect();
    auto context = bundle.connection->orm<KeySchema>();
    const auto checkWidth = [&]<typename T>(std::size_t bytes)
    {
        bundle.backend->runtimeStrategy.limitsValue.maxIndexBytes = bytes;
        EXPECT_NO_THROW(context.createTable<TemporalKey<T>>());
        bundle.backend->runtimeStrategy.limitsValue.maxIndexBytes = bytes - 1;
        expectDatabaseError([&] { context.createTable<TemporalKey<T>>(); }, orm::DatabaseErrorCode::UnsupportedFeature,
                            "create table");
    };
    checkWidth.template operator()<orm::Date>(3);
    checkWidth.template operator()<orm::TimeOfDay>(6);
    checkWidth.template operator()<orm::UtcTimestamp>(7);
}

TEST(DatabaseCoverageCompletionTest, oversizedCompositeKeysAreRejectedWithoutWrapping)
{
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.schema.boundedStringKeys = true;
    bundle.backend->runtimeStrategy.overrideLimits = true;
    bundle.connect();
    auto context = bundle.connection->orm<orm::Schema<OverflowKey, LargeKeyOwner, LargeKeyTarget>>();
    expectDatabaseError([&] { context.createTable<OverflowKey>(); }, orm::DatabaseErrorCode::UnsupportedFeature,
                        "create table");
    expectDatabaseError([&] { context.createRelationTables<LargeKeyOwner>(); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "create relation tables");
}

TEST(DatabaseCoverageCompletionTest, junctionKeyCannotExceedTheBackendColumnLimit)
{
    DatabaseBundle bundle;
    bundle.backend->capabilitiesValue.schema.boundedStringKeys = true;
    bundle.backend->runtimeStrategy.overrideLimits = true;
    bundle.backend->runtimeStrategy.limitsValue.maxIndexColumns = 1;
    bundle.connect();
    expectDatabaseError([&] { bundle.database->createRelationTables<collection_models::User>(); },
                        orm::DatabaseErrorCode::UnsupportedFeature, "create relation tables");
}
