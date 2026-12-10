module;

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <charconv>
#include <cmath>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "soci/soci.h"

module orm;

import :internal;
import :value_codec;

namespace
{
auto containsCollectionPredicate(const orm::query::detail::PredicateNode& node) -> bool;

auto serializedBoundValue(const soci::values& values, const std::string& name,
                          orm::model::ColumnType type) -> orm::db::BoundValue
{
    if (values.get_indicator(name) == soci::i_null)
    {
        return orm::db::BoundValue{.logicalType = type, .value = std::nullopt};
    }

    auto makeValue = [type, &name](orm::query::QueryValue::Value value)
    {
        if (not orm::query::QueryValue::isCompatibleStorage(type, value))
        {
            throw orm::db::binding::ConversionError{"Serialized model value does not match its logical column type: " +
                                                    name};
        }

        return orm::db::BoundValue{.logicalType = type, .value = std::move(value)};
    };

    try
    {
        switch (type)
        {
        case orm::model::ColumnType::Bool:
        case orm::model::ColumnType::Char:
        case orm::model::ColumnType::UnsignedChar:
        case orm::model::ColumnType::Short:
        case orm::model::ColumnType::UnsignedShort:
        case orm::model::ColumnType::Int:
            return makeValue(values.get<int>(name));
        case orm::model::ColumnType::UnsignedInt:
        case orm::model::ColumnType::UnsignedLongLong:
            return makeValue(values.get<unsigned long long>(name));
        case orm::model::ColumnType::LongLong:
            return makeValue(values.get<long long>(name));
        case orm::model::ColumnType::Float:
        case orm::model::ColumnType::Double:
            return makeValue(values.get<double>(name));
        case orm::model::ColumnType::String:
            return makeValue(values.get<std::string>(name));
        case orm::model::ColumnType::Date:
            return makeValue(orm::detail::values::parseDate(values.get<std::string>(name)));
        case orm::model::ColumnType::TimeOfDay:
            return makeValue(orm::detail::values::parseTimeOfDay(values.get<std::string>(name)));
        case orm::model::ColumnType::LocalDateTime:
            return makeValue(orm::detail::values::parseLocalDateTime(values.get<std::string>(name)));
        case orm::model::ColumnType::UtcTimestamp:
            return makeValue(orm::detail::values::parseUtcTimestamp(values.get<std::string>(name)));
        case orm::model::ColumnType::Uuid:
            return makeValue(orm::Uuid::parse(values.get<std::string>(name)));
        }
    }
    catch (const orm::db::binding::ConversionError&)
    {
        throw;
    }
    catch (const std::exception&)
    {
        throw orm::db::binding::ConversionError{"Serialized model value has an incompatible representation"};
    }

    throw std::invalid_argument{"Cannot bind a serialized model value with an unsupported column type: " + name};
}

auto containsCollectionPredicate(const orm::query::detail::PredicateNode& node) -> bool
{
    return std::visit(
        [](const auto& expression) -> bool
        {
            using expression_t = std::decay_t<decltype(expression)>;

            if constexpr (std::is_same_v<expression_t, orm::query::detail::CollectionExpression>)
            {
                return true;
            }
            else if constexpr (std::is_same_v<expression_t, orm::query::detail::LogicalExpression>)
            {
                return containsCollectionPredicate(*expression.left) or containsCollectionPredicate(*expression.right);
            }
            else if constexpr (std::is_same_v<expression_t, orm::query::detail::NotExpression>)
            {
                return containsCollectionPredicate(*expression.predicate);
            }
            else
            {
                return false;
            }
        },
        node.expression);
}

auto validateModelIdentifiers(const orm::db::SqlDialect& dialect, const orm::model::ModelView& model,
                              std::unordered_set<std::size_t>& visited) -> void
{
    if (not visited.insert(model.modelIndex).second)
    {
        return;
    }

    (void)dialect.quoteIdentifier(model->tableName);

    for (const auto& column : model->columns)
    {
        (void)dialect.quoteIdentifier(column.name);

        if (column.kind == orm::model::FieldKind::Scalar)
        {
            (void)dialect.quoteIdentifier(orm::db::aliases::modelColumn(model->tableName, column.name));

            if (column.isPrimaryKey)
            {
                (void)dialect.quoteIdentifier(orm::db::binding::relationOwnerAlias(column));
            }

            if (not column.isAutoIncrement)
            {
                (void)dialect.bindMarker(column.name);
            }

            continue;
        }

        const auto relatedModel = orm::detail::requireToOneTarget(model, column);
        (void)dialect.quoteIdentifier(relatedModel->tableName);

        for (const auto& relatedColumn : relatedModel->columns)
        {
            (void)dialect.quoteIdentifier(relatedColumn.name);
            (void)dialect.quoteIdentifier(orm::db::aliases::joinedRelationColumn(column.name, relatedColumn.name));

            if (relatedColumn.isPrimaryKey)
            {
                const auto localColumn = orm::db::aliases::joinedRelationColumn(column.name, relatedColumn.name);
                (void)dialect.quoteIdentifier(localColumn);
                (void)dialect.bindMarker(localColumn);
                (void)dialect.quoteIdentifier(
                    orm::db::aliases::unjoinedRelationColumn(model->tableName, column.name, relatedColumn.name));
            }
        }

        validateModelIdentifiers(dialect, *relatedModel, visited);
    }

    for (const auto& relation : model->relations)
    {
        (void)dialect.quoteIdentifier(relation.columnName);
        const auto targetModel = orm::detail::requireRelationTarget(model, relation);
        (void)dialect.quoteIdentifier(targetModel->tableName);

        for (const auto& targetColumn : targetModel->columns)
        {
            (void)dialect.quoteIdentifier(targetColumn.name);

            if (targetColumn.isPrimaryKey)
            {
                (void)dialect.quoteIdentifier(
                    orm::db::aliases::joinedRelationColumn(relation.columnName, targetColumn.name));
            }
        }

        if (relation.junction.isConfigured())
        {
            const auto& junction = relation.junction;
            (void)dialect.quoteIdentifier(junction.tableName);

            for (const auto& column : junction.ownerColumns)
            {
                (void)dialect.quoteIdentifier(column);
            }

            for (const auto& column : junction.targetColumns)
            {
                (void)dialect.quoteIdentifier(column);
            }
        }

        validateModelIdentifiers(dialect, *targetModel, visited);
    }
}

auto validateModelIdentifiers(const orm::db::SqlDialect& dialect, const orm::model::ModelView& model) -> void
{
    std::unordered_set<std::size_t> visited;
    validateModelIdentifiers(dialect, model, visited);
}
} // namespace

namespace orm
{
// Keep the SOCI template calls in this implementation unit. Analyzing them
// through an imported module can lose track of the statement's initialized handle.
auto db::binding::Binary16Buffer::exchangeUse(soci::statement& statement, const std::string& name) -> void
{
    statement.exchange(soci::use(blob_, indicator_, name));
}

auto db::binding::Binary16Buffer::exchangeInto(soci::statement& statement) -> void
{
    statement.exchange(soci::into(blob_, indicator_));
}

auto db::binding::StatementBindings::exchange(soci::statement& statement) -> void
{
    statement.exchange(soci::use(values()));
    for (auto& binary : binaries_)
        if (binary->runtime.hasStatementParameter(statement, binary->name))
            binary->buffer.exchangeUse(statement, binary->name);
}

auto detail::supportsPhysicalColumn(const db::BackendCapabilities& capabilities, const model::ColumnView& column,
                                    db::BackendType backend) -> bool
{
    if (!column.type)
        return false;
    if (*column.type == model::ColumnType::Uuid && column.uuidStorage(backend) != model::UuidStorage::Native)
    {
        const auto storage = column.uuidStorage(backend);
        return (backend == db::BackendType::Mysql || backend == db::BackendType::Sqlite) &&
               (storage == model::UuidStorage::Binary16 || storage == model::UuidStorage::Text36);
    }
    return capabilities.supportsColumnType(*column.type);
}

auto detail::hasOwningJunction(model::ModelView owner) -> bool
{
    return std::ranges::any_of(owner->relations,
                               [](const auto& relation)
                               {
                                   return relation.kind == model::RelationKind::ManyToMany and
                                          relation.junction.isConfigured() and relation.junction.owningSide;
                               });
}

auto detail::requireToOneTarget(model::ModelView owner, const model::ColumnView& column) -> model::ModelView
{
    const auto target = owner.resolveTarget(column);
    if (target == nullptr)
    {
        throw std::invalid_argument{"To-one column has no target model in the schema"};
    }
    return target;
}

auto detail::requireRelationTarget(model::ModelView owner, const model::RelationView& relation) -> model::ModelView
{
    const auto target = owner.resolveTarget(relation);
    if (target == nullptr)
    {
        throw std::invalid_argument{"Collection relation has no target model in the schema"};
    }
    return target;
}

auto detail::requireEndpointKeyColumns(model::ModelView descriptor,
                                       const db::binding::PrimaryKey& key) -> std::vector<const model::ColumnView*>
{
    auto columns = db::binding::getPrimaryKeyColumns(descriptor);
    if (columns.size() != key.size())
    {
        throw std::invalid_argument{"Incomplete relation endpoint primary key"};
    }
    return columns;
}

auto detail::owningJunctionRelations(model::ModelView owner) -> std::vector<const model::RelationView*>
{
    std::vector<const model::RelationView*> relations;
    for (const auto& relation : owner->relations)
    {
        if (relation.kind != model::RelationKind::ManyToMany or not relation.junction.isConfigured() or
            not relation.junction.owningSide)
        {
            continue;
        }
        relations.push_back(&relation);
    }
    return relations;
}

auto detail::requireOwningJunctionTarget(model::ModelView owner,
                                         const model::RelationView& relation) -> model::ModelView
{
    const auto target = owner.resolveTarget(relation);
    if (target == nullptr)
    {
        throw std::invalid_argument{"ManyToMany relation target is outside the selected schema"};
    }
    return target;
}

auto detail::requireSupportedRelatedTarget(model::ModelView owner, const model::ColumnView& column,
                                           db::BackendType backendType, std::string_view operation) -> model::ModelView
{
    const auto target = owner.resolveTarget(column);
    if (target == nullptr)
    {
        throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                            "A related model is outside the selected schema"};
    }
    return target;
}

auto detail::requireIncludedRelationTarget(model::ModelView owner, const model::RelationView& relation,
                                           db::BackendType backendType) -> model::ModelView
{
    const auto target = owner.resolveTarget(relation);
    if (target == nullptr)
    {
        throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, "include collection",
                            "An included relation target is outside the selected schema"};
    }
    return target;
}

auto detail::requireCollectionRelation(model::ModelView owner, std::string_view fieldName) -> const model::RelationView*
{
    const auto* relation = owner.findRelation(fieldName);
    if (relation == nullptr or relation->kind == model::RelationKind::ToOne)
    {
        throw std::invalid_argument{"Unknown collection relation: " + std::string{fieldName}};
    }
    return relation;
}

auto detail::requireCollectionTarget(model::ModelView owner, const model::RelationView& relation,
                                     model::TypeId expectedType) -> model::ModelView
{
    const auto target = owner.resolveTarget(relation);
    if (target == nullptr or target->type != expectedType)
    {
        throw std::invalid_argument{"Collection wrapper target does not match relation metadata: " +
                                    std::string{relation.fieldName}};
    }
    return target;
}

auto detail::bindModelParameters(const db::BackendRuntime& runtime, soci::values& targetValues,
                                 const soci::values& serializedModel, model::ModelView descriptor,
                                 const db::BackendValueLimits& valueLimits,
                                 const db::BackendRuntimeLimits& runtimeLimits) -> std::size_t
{
    std::size_t parameterCount{};
    auto bind = [&](std::string_view name, const db::BoundValue& value)
    {
        if (!db::binding::isWithinValueLimits(value, valueLimits, runtimeLimits))
            throw db::binding::ConversionError{"A model value exceeds the backend value limits"};
        runtime.bind(targetValues, name, value);
    };

    for (const auto& binding : db::detail::insertColumnBindings(descriptor))
    {
        bind(binding.logicalName,
             serializedBoundValue(serializedModel, binding.logicalName, binding.column->type.value()));
        ++parameterCount;
    }

    return parameterCount;
}

namespace detail
{
namespace
{
template <typename NameMapper>
auto bindSerializedModelParameters(const db::BackendRuntime& runtime, db::binding::StatementBindings& targetValues,
                                   soci::session& session, db::BackendType backend, const soci::values& serializedModel,
                                   model::ModelView descriptor, const db::BackendValueLimits& valueLimits,
                                   const db::BackendRuntimeLimits& runtimeLimits, NameMapper&& mapName) -> std::size_t
{
    std::size_t parameterCount{};

    for (const auto& binding : db::detail::insertColumnBindings(descriptor))
    {
        const auto& column = *binding.column;
        auto value = serializedBoundValue(serializedModel, binding.logicalName, column.type.value());
        value.uuidStorage = column.uuidStorage(backend);
        if (value.uuidStorage != model::UuidStorage::Binary16 &&
            !db::binding::isWithinValueLimits(value, valueLimits, runtimeLimits))
            throw db::binding::ConversionError{"A model value exceeds the backend value limits"};
        targetValues.add(session, runtime, mapName(binding.logicalName), value);
        ++parameterCount;
    }

    return parameterCount;
}
} // namespace
} // namespace detail

auto detail::bindModelParameters(const db::BackendRuntime& runtime, db::binding::StatementBindings& targetValues,
                                 soci::session& session, db::BackendType backend, const soci::values& serializedModel,
                                 model::ModelView descriptor, const db::BackendValueLimits& valueLimits,
                                 const db::BackendRuntimeLimits& runtimeLimits) -> std::size_t
{
    return bindSerializedModelParameters(runtime, targetValues, session, backend, serializedModel, descriptor,
                                         valueLimits, runtimeLimits,
                                         [](std::string_view name) { return std::string{name}; });
}

auto detail::bindModelParameters(const db::BackendRuntime& runtime, db::binding::StatementBindings& targetValues,
                                 soci::session& session, db::BackendType backend, const soci::values& serializedModel,
                                 model::ModelView descriptor, std::size_t rowIndex,
                                 const db::BackendValueLimits& valueLimits,
                                 const db::BackendRuntimeLimits& runtimeLimits) -> std::size_t
{
    return bindSerializedModelParameters(runtime, targetValues, session, backend, serializedModel, descriptor,
                                         valueLimits, runtimeLimits, [rowIndex](std::string_view name)
                                         { return db::insertManyParameterName(rowIndex, name); });
}

auto detail::normalizeAffectedRows(long long affectedRows) -> std::size_t
{
    if (affectedRows < 0)
    {
        throw std::runtime_error{"Database backend did not report affected row count"};
    }

    return static_cast<std::size_t>(affectedRows);
}

auto db::BackendRuntime::executeInsertIfAbsent(soci::session& session, StatementView statement,
                                               const InsertIfAbsentSpec&) const -> std::size_t
{
    binding::StatementBindings values;
    for (const auto& parameter : statement.parameters)
        values.add(session, *this, parameter);
    if (usesNativeStatements())
    {
        auto prepared = values.prepareNative(session, *this, statement.sql, true);
        prepared->execute();
        return prepared->affectedRows();
    }
    // `values.exchange` also wires the binary buffers, which `soci::use(values)`
    // alone cannot do, so the prepare-then-exchange order has to stay. The
    // analyzer's "impl_ uninitialized" report is a false positive on SOCI's
    // handle, whose constructor always allocates it.
    soci::statement prepared{session};
    prepared.alloc();
    prepared.prepare(std::string{statement.sql});
    values.exchange(prepared); // NOLINT(clang-analyzer-core.CallAndMessage)
    prepared.define_and_bind();
    prepared.execute(true);
    return normalizeAffectedRows(prepared.get_affected_rows());
}

Database::Database(db::CommandGeneratorFactory registry, db::ConnectionConfigView config)
    : backendType{db::BackendType::Empty}, commandGeneratorFactory{std::move(registry)}
{
    connect(config);
}

Database::~Database() noexcept
{
    try
    {
        disconnect();
    }
    catch (...)
    {
        // Destruction must release owned resources without propagating rollback errors.
    }
}

auto Database::connect(db::ConnectionConfigView config) -> void
{
    if (backend != nullptr)
    {
        throw DatabaseError{DatabaseErrorCode::AlreadyConnected, backendType, "connect",
                            "A database session is already connected"};
    }

    const auto requestedBackend = config.backendType();
    const db::BackendProvider* selectedBackend{};
    try
    {
        selectedBackend = &commandGeneratorFactory.getBackend(requestedBackend);
    }
    catch (const std::out_of_range&)
    {
        throw DatabaseError{DatabaseErrorCode::UnsupportedBackend, requestedBackend, "connect",
                            "The requested backend is not registered"};
    }

    auto closeFailedSession = [this]() noexcept
    {
        // close() releases the owned backend even when its health check fails.
        try
        {
            sql.close();
        }
        catch (...)
        {
            // SOCI clears its owned pointer before deleting the backend.
            // Preserve the original initialization error if cleanup also fails.
        }
    };

    try
    {
        selectedBackend->runtime().open(sql, config);
        selectedBackend->runtime().onConnect(sql);
    }
    catch (const DatabaseError&)
    {
        closeFailedSession();
        throw;
    }
    catch (const soci::soci_error& error)
    {
        closeFailedSession();
        throw selectedBackend->runtime().translateError(error, DatabaseErrorCode::Connection, "connect");
    }
    catch (...)
    {
        closeFailedSession();
        throw DatabaseError{DatabaseErrorCode::Connection, requestedBackend, "connect",
                            "Backend session initialization failed"};
    }

    backend = selectedBackend;
    backendType = requestedBackend;
}
auto Database::disconnect() -> void
{
    if (backend == nullptr)
    {
        backendType = db::BackendType::Empty;
        return;
    }

    const auto* connectedBackend = backend;
    std::optional<DatabaseError> failure;

    if (hasApplicationTransaction())
    {
        try
        {
            if (scopedOwner != nullptr)
                sql.rollback();
            else
                transaction->rollback();
        }
        catch (const soci::soci_error& error)
        {
            failure = connectedBackend->runtime().translateError(error, DatabaseErrorCode::Transaction,
                                                                 "rollback during disconnect");
        }

        transaction.reset();
        scopedOwner = nullptr;
        transactionFailed = false;
    }

    try
    {
        sql.close();
    }
    catch (const soci::soci_error& error)
    {
        if (not failure.has_value())
            failure = connectedBackend->runtime().translateError(error, DatabaseErrorCode::Connection, "disconnect");
    }
    catch (...)
    {
        if (not failure.has_value())
            failure = DatabaseError{DatabaseErrorCode::Connection, backendType, "disconnect",
                                    "Backend session cleanup failed"};
    }

    backend = nullptr;
    backendType = db::BackendType::Empty;
    transactionFailed = false;
    migrationActive = false;

    if (failure.has_value())
    {
        throw failure.value();
    }
}

auto Database::getBackendType() const noexcept -> db::BackendType
{
    return backendType;
}

auto Database::isConnected() const noexcept -> bool
{
    return backend != nullptr and sql.is_connected();
}

auto Database::getBackendCapabilities() const -> const db::BackendCapabilities&
{
    return getBackend().capabilities();
}

ScopedTransaction::ScopedTransaction(Database& databaseInit) : database{databaseInit}
{
    database.startScopedTransaction(*this);
}

ScopedTransaction::~ScopedTransaction() noexcept
{
    if (database.scopedOwner != this)
        return;

    try
    {
        rollback();
    }
    catch (...)
    {
        // Preserve an exception already being unwound.
    }
}

auto ScopedTransaction::commit() -> void
{
    database.finishScopedTransaction(*this, true);
}

auto ScopedTransaction::rollback() -> void
{
    database.finishScopedTransaction(*this, false);
}

auto Database::scopedTransaction() & -> ScopedTransaction
{
    return ScopedTransaction{*this};
}

auto Database::hasApplicationTransaction() const noexcept -> bool
{
    return transaction != nullptr || scopedOwner != nullptr;
}

auto Database::checkTransactionStart() const -> void
{
    const auto& capabilities = getBackendCapabilities();
    requireCapability(capabilities.transactions, "begin transaction", "transactions are not supported");

    if (hasApplicationTransaction() || migrationActive)
    {
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, "begin transaction",
                            "A transaction is already active"};
    }
}

auto Database::startScopedTransaction(const ScopedTransaction& owner) -> void
{
    checkTransactionStart();
    const auto* connectedBackend = backend;
    try
    {
        sql.begin();
    }
    catch (const soci::soci_error& error)
    {
        closeFailedTransactionSession();
        throw connectedBackend->runtime().translateError(error, DatabaseErrorCode::Transaction, "begin transaction");
    }
    catch (...)
    {
        closeFailedTransactionSession();
        throw;
    }

    scopedOwner = &owner;
    transactionFailed = false;
}

auto Database::finishScopedTransaction(const ScopedTransaction& owner, bool commit) -> void
{
    const std::string_view operation = commit ? "commit transaction" : "rollback transaction";
    if (scopedOwner != &owner)
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, std::string{operation},
                            "This scoped transaction is no longer active"};

    const auto* connectedBackend = backend;
    const auto connectedType = backendType;
    try
    {
        (void)getBackend();
    }
    catch (...)
    {
        closeFailedTransactionSession();
        throw;
    }

    if (commit && transactionFailed)
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, std::string{operation},
                            "The transaction contains a failed statement and must be rolled back"};

    try
    {
        if (commit)
            sql.commit();
        else
            sql.rollback();
    }
    catch (const soci::soci_error& error)
    {
        closeFailedTransactionSession();
        const auto translated =
            connectedBackend->runtime().translateError(error, DatabaseErrorCode::Transaction, operation);
        if (commit)
            throw DatabaseError{DatabaseErrorCode::CommitUncertain, connectedType, std::string{operation},
                                std::string{"Commit outcome is uncertain: "} + translated.what(),
                                translated.getNativeCode()};
        throw translated;
    }
    catch (...)
    {
        closeFailedTransactionSession();
        throw;
    }

    scopedOwner = nullptr;
    transactionFailed = false;
}

auto Database::closeFailedTransactionSession() noexcept -> void
{
    scopedOwner = nullptr;
    transactionFailed = false;
    try
    {
        disconnect();
    }
    catch (...)
    {
        // Disconnect clears local session state before reporting a close error.
    }
}

auto Database::beginTransaction() -> void
{
    checkTransactionStart();

    try
    {
        transaction = std::make_unique<soci::transaction>(sql);
        transactionFailed = false;
    }
    catch (const soci::soci_error& error)
    {
        throwTranslatedError(error, DatabaseErrorCode::Transaction, "begin transaction");
    }
}

auto Database::commitTransaction() -> void
{
    if (scopedOwner != nullptr)
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, "commit transaction",
                            "The scoped transaction must be committed through its guard"};
    (void)getBackend();

    if (transaction == nullptr)
    {
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, "commit transaction",
                            "No transaction is active"};
    }

    if (transactionFailed)
    {
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, "commit transaction",
                            "The transaction contains a failed statement and must be rolled back"};
    }

    try
    {
        transaction->commit();
        transaction.reset();
        transactionFailed = false;
    }
    catch (const soci::soci_error& error)
    {
        transaction.reset();
        transactionFailed = false;
        throwTranslatedError(error, DatabaseErrorCode::Transaction, "commit transaction");
    }
}

auto Database::rollbackTransaction() -> void
{
    if (scopedOwner != nullptr)
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, "rollback transaction",
                            "The scoped transaction must be rolled back through its guard"};
    (void)getBackend();

    if (transaction == nullptr)
    {
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, "rollback transaction",
                            "No transaction is active"};
    }

    try
    {
        transaction->rollback();
        transaction.reset();
        transactionFailed = false;
    }
    catch (const soci::soci_error& error)
    {
        transaction.reset();
        transactionFailed = false;
        throwTranslatedError(error, DatabaseErrorCode::Transaction, "rollback transaction");
    }
}

auto Database::beginInsertManySavepoint() -> std::string
{
    // insertManyImpl has already verified the session and caller-transaction state through
    // ensureSessionUsable() and ensureModelSupported(), so this only has to open the savepoint.
    const auto& capabilities = getBackendCapabilities();
    requireCapability(capabilities.transactions, "insert many",
                      "insertMany cannot reuse a caller transaction because transactions are not supported");

    auto name = std::format("orm_insert_many_{}", ++insertManySavepointSequence);
    executeSavepointCommand("SAVEPOINT " + getBackend().dialect().quoteIdentifier(name), "insert many");
    return name;
}

auto Database::rollbackToInsertManySavepoint(std::string_view name) -> void
{
    executeSavepointCommand("ROLLBACK TO SAVEPOINT " + getBackend().dialect().quoteIdentifier(name), "insert many");
}

auto Database::releaseInsertManySavepoint(std::string_view name) -> void
{
    executeSavepointCommand("RELEASE SAVEPOINT " + getBackend().dialect().quoteIdentifier(name), "insert many");
}

auto Database::executeSavepointCommand(std::string_view command, std::string_view operation) -> void
{
    // Savepoint recovery must run even when a chunk failure already marked the transaction as failed;
    // this deliberately skips ensureSessionUsable().
    try
    {
        sql << std::string{command};
    }
    catch (const soci::soci_error& error)
    {
        throwTranslatedError(error, DatabaseErrorCode::Transaction, operation);
    }
}

auto Database::markTransactionFailed() noexcept -> void
{
    transactionFailed = true;
}

auto Database::restoreHealthyTransactionState() noexcept -> void
{
    transactionFailed = false;
}

auto Database::executeMutation(const db::Statement& statement, std::string_view operation) -> std::size_t
{
    return executeMutation(db::StatementView{statement.sql, statement.parameters}, operation);
}

auto Database::executeMutation(db::StatementView statement, std::string_view operation) -> std::size_t
{
    ensureSessionUsable(operation);
    ensureStatementWithinBindLimit(statement.parameters.size(), operation);
    ensureAffectedRowsAvailable(operation);
    for (const auto& parameter : statement.parameters)
        ensureBoundValueSupported(parameter.getBoundValue(), operation);
    db::binding::StatementBindings parameterValues;

    try
    {
        const auto& runtime = getBackend().runtime();
        for (const auto& parameter : statement.parameters)
            parameterValues.add(sql, runtime, parameter);

        if (runtime.usesNativeStatements())
        {
            auto prepared = parameterValues.prepareNative(sql, runtime, statement.sql, true);
            prepared->execute();
            return prepared->affectedRows();
        }

        auto executeAndGetAffectedRows = [this](soci::statement& preparedStatement) -> std::size_t
        {
            preparedStatement.execute(true);

            return getBackend().runtime().normalizeAffectedRows(preparedStatement.get_affected_rows());
        };

        if (statement.parameters.empty())
        {
            soci::statement preparedStatement = (sql.prepare << statement.sql);

            return executeAndGetAffectedRows(preparedStatement);
        }

        soci::statement preparedStatement{sql};
        preparedStatement.alloc();
        preparedStatement.prepare(std::string{statement.sql});
        parameterValues.exchange(preparedStatement); // NOLINT(clang-analyzer-core.CallAndMessage)
        preparedStatement.define_and_bind();

        return executeAndGetAffectedRows(preparedStatement);
    }
    catch (const DatabaseError&)
    {
        throw;
    }
    catch (const db::binding::ConversionError&)
    {
        throw DatabaseError{DatabaseErrorCode::Conversion, backendType, std::string{operation},
                            "A mutation value cannot be represented by the selected backend"};
    }
    catch (const soci::soci_error& error)
    {
        throwTranslatedError(error, DatabaseErrorCode::Statement, operation);
    }
    catch (const std::exception&)
    {
        throw DatabaseError{DatabaseErrorCode::AffectedRowsUnavailable, backendType, std::string{operation},
                            "The backend did not provide a usable affected-row count"};
    }
}

auto Database::executeSql(std::string_view statement, std::string_view operation) -> void
{
    ensureDdlSupported(operation);

    try
    {
        const auto& runtime = getBackend().runtime();
        if (runtime.usesNativeStatements())
        {
            const db::binding::StatementBindings bindings;
            auto prepared = bindings.prepareNative(sql, runtime, statement);
            prepared->execute();
            prepared->finish();
        }
        else
        {
            sql << std::string{statement};
        }
    }
    catch (const db::binding::ConversionError&)
    {
        throw DatabaseError{DatabaseErrorCode::Conversion, backendType, std::string{operation},
                            "A schema statement cannot be represented by the selected backend"};
    }
    catch (const soci::soci_error& error)
    {
        throwTranslatedError(error, DatabaseErrorCode::Statement, operation);
    }
}

auto Database::executeInsertIfAbsent(const db::Statement& statement, const db::InsertIfAbsentSpec& conflict,
                                     std::string_view operation) -> std::size_t
{
    ensureSessionUsable(operation);
    ensureStatementWithinBindLimit(statement.parameters.size(), operation);
    ensureAffectedRowsAvailable(operation);
    for (const auto& parameter : statement.parameters)
        ensureBoundValueSupported(parameter.getBoundValue(), operation);
    try
    {
        // The analyzer follows SOCI's prepare-then-exchange into statement.h and
        // reports impl_ as uninitialized; the handle constructor always allocates
        // it, and the pattern cannot use soci::use(values) because that drops the
        // binary buffers Text36 and Binary16 rely on.
        return getBackend().runtime().executeInsertIfAbsent( // NOLINT(clang-analyzer-core.CallAndMessage)
            sql, db::StatementView{statement.sql, statement.parameters}, conflict);
    }
    catch (const db::binding::ConversionError&)
    {
        throw DatabaseError{DatabaseErrorCode::Conversion, backendType, std::string{operation},
                            "A relation value cannot be represented by the selected backend"};
    }
    catch (const soci::soci_error& error)
    {
        throwTranslatedError(error, DatabaseErrorCode::Statement, operation);
    }
}

auto Database::ensureSessionUsable(std::string_view operation) const -> void
{
    (void)getBackend();
    if (transactionFailed)
    {
        throw DatabaseError{DatabaseErrorCode::Transaction, backendType, std::string{operation},
                            "The failed transaction must be rolled back before another SQL operation"};
    }
}

auto Database::ensureDdlSupported(std::string_view operation) const -> void
{
    ensureSessionUsable(operation);
    if (hasApplicationTransaction() && !getBackendCapabilities().schema.transactionalDdl)
    {
        throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                            "The backend cannot execute schema operations inside an application transaction"};
    }
}

auto Database::ensureStringValueSupported(const model::ColumnView& column,
                                          const std::optional<query::QueryValue>& value,
                                          std::string_view operation) const -> void
{
    if (!column.maxStringLength || !value)
        return;
    if (const auto* text = std::get_if<std::string>(&value->get()))
    {
        try
        {
            db::binding::validateStringLength(*text, column.maxStringLength);
        }
        catch (const db::binding::ConversionError&)
        {
            throw DatabaseError{DatabaseErrorCode::Conversion, backendType, std::string{operation},
                                "A string cannot be represented by its declared character limit"};
        }
    }
}

auto Database::ensureSchemaSupported(model::ModelView descriptor, bool includeJunctions,
                                     std::string_view operation) -> void
{
    ensureDdlSupported(operation);
    if (!getBackendCapabilities().schema.boundedStringKeys)
        return;
    const auto limits = getBackendRuntimeLimits();
    const auto& dialect = getBackend().dialect();
    auto checkColumns = [&](std::size_t count)
    {
        if (limits.maxIndexColumns && count > *limits.maxIndexColumns)
            throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                                "The declared key has too many columns for the backend"};
    };
    auto keySize = [&](model::ModelView endpoint)
    {
        checkColumns(endpoint->primaryKeyIndices.size());
        std::size_t bytes{};
        for (const auto index : endpoint->primaryKeyIndices)
        {
            const auto& column = endpoint->columns[index];
            std::size_t part{};
            switch (column.type.value())
            {
            case model::ColumnType::String:
                if (!column.maxStringLength || *column.maxStringLength > std::numeric_limits<std::size_t>::max() / 4)
                    throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                                        "Textual keys require a supported explicit string length"};
                part = *column.maxStringLength * 4;
                break;
            case model::ColumnType::Bool:
            case model::ColumnType::UnsignedChar:
                part = 1;
                break;
            case model::ColumnType::Char:
            case model::ColumnType::Short:
            case model::ColumnType::UnsignedShort:
                part = 2;
                break;
            case model::ColumnType::Int:
            case model::ColumnType::UnsignedInt:
                part = 4;
                break;
            case model::ColumnType::Date:
                part = 3;
                break;
            case model::ColumnType::TimeOfDay:
                part = 6;
                break;
            case model::ColumnType::UtcTimestamp:
                part = 7;
                break;
            case model::ColumnType::Uuid:
                part = 16;
                break;
            default:
                part = 8;
                break;
            }
            part = dialect.indexColumnBytes(column.type.value(), part);
            if (part > std::numeric_limits<std::size_t>::max() - bytes)
                throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                                    "The declared key exceeds the backend index budget"};
            bytes += part;
        }
        return bytes;
    };
    auto checkBudget = [&](std::size_t bytes)
    {
        if (limits.maxIndexBytes && bytes > *limits.maxIndexBytes)
            throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                                "The declared key exceeds the backend index budget"};
    };
    const auto ownerBytes = keySize(descriptor);
    checkBudget(ownerBytes);
    for (const auto& column : descriptor->columns)
        if (column.kind == model::FieldKind::ToOne)
            checkBudget(keySize(descriptor.resolveTarget(column)));
    if (includeJunctions)
        for (const auto& relation : descriptor->relations)
            if (relation.kind == model::RelationKind::ManyToMany && relation.junction.owningSide)
            {
                const auto target = descriptor.resolveTarget(relation);
                const auto targetBytes = keySize(target);
                checkColumns(descriptor->primaryKeyIndices.size() + target->primaryKeyIndices.size());
                if (targetBytes > std::numeric_limits<std::size_t>::max() - ownerBytes)
                    throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                                        "The declared junction key exceeds the backend index budget"};
                checkBudget(ownerBytes + targetBytes);
            }
}

auto Database::relationEndpointExists(model::ModelView model, const db::binding::PrimaryKey& key) -> bool
{
    ensureEndpointKeySupported(model, key, "link relation");
    const auto primaryKeyColumns = detail::requireEndpointKeyColumns(model, key);

    const auto& dialect = getBackend().dialect();
    db::Statement statement;
    std::string where;

    for (std::size_t i = 0; i < primaryKeyColumns.size(); ++i)
    {
        if (not where.empty())
        {
            where += " AND ";
        }

        const auto parameterName = std::format("orm_endpoint_{}", i);
        where += std::format("{} = {}", dialect.quoteIdentifier(primaryKeyColumns[i]->name),
                             dialect.bindMarker(parameterName));
        statement.parameters.push_back(
            db::StatementParameter{.name = parameterName,
                                   .value = db::binding::toQueryValue(key[i]),
                                   .nullType = std::nullopt,
                                   .uuidStorage = primaryKeyColumns[i]->uuidStorage(backendType)});
    }

    statement.sql = std::format("SELECT COUNT(*) FROM {} WHERE {};", dialect.quoteIdentifier(model->tableName), where);
    for (const auto& parameter : statement.parameters)
        ensureBoundValueSupported(parameter.getBoundValue(), "validate relation endpoint");
    ensureStatementWithinBindLimit(statement.parameters.size(), "validate relation endpoint");
    db::binding::StatementBindings parameterValues;
    long long count{};

    try
    {
        const auto& runtime = getBackend().runtime();
        for (const auto& parameter : statement.parameters)
            parameterValues.add(sql, runtime, parameter);
        if (runtime.usesNativeStatements())
        {
            auto prepared = parameterValues.prepareNative(sql, runtime, statement.sql);
            prepared->execute();
            const auto result = prepared->fetch() ? prepared->readColumn(0, model::ColumnType::LongLong) : std::nullopt;
            prepared->finish();
            return result && std::get<long long>(*result) > 0;
        }
        soci::statement prepared{sql};
        prepared.alloc();
        prepared.prepare(statement.sql);
        parameterValues.exchange(prepared); // NOLINT(clang-analyzer-core.CallAndMessage)
        prepared.exchange(soci::into(count));
        prepared.define_and_bind();
        prepared.execute(true);
    }
    catch (const db::binding::ConversionError&)
    {
        throw DatabaseError{DatabaseErrorCode::Conversion, backendType, "validate relation endpoint",
                            "A relation key cannot be represented by the selected backend"};
    }
    catch (const soci::soci_error& error)
    {
        throwTranslatedError(error, DatabaseErrorCode::Statement, "validate relation endpoint");
    }

    return count > 0;
}

auto Database::ensureEndpointKeySupported(model::ModelView descriptor, const db::binding::PrimaryKey& key,
                                          std::string_view operation) const -> void
{
    const auto columns = detail::requireEndpointKeyColumns(descriptor, key);
    for (std::size_t index = 0; index < columns.size(); ++index)
        ensureStringValueSupported(*columns[index], key[index], operation);
}

auto Database::tableExists(std::string_view tableName) -> bool
{
    ensureSessionUsable("inspect schema");
    try
    {
        return getBackend().runtime().tableExists(sql, tableName);
    }
    catch (const soci::soci_error& error)
    {
        throwTranslatedError(error, DatabaseErrorCode::Statement, "inspect schema");
    }
}

auto Database::ensureRelationTableEndpointsExist(model::ModelView owner) -> void
{
    const auto& capabilities = getBackendCapabilities();
    const auto& dialect = getBackend().dialect();
    requireCapability(capabilities.schema.createTableIfNotExists, "create relation tables",
                      "idempotent table creation is not supported");
    requireCapability(capabilities.schema.compositePrimaryKeys, "create relation tables",
                      "composite primary keys are not supported");
    requireCapability(capabilities.schema.foreignKeys, "create relation tables", "foreign keys are not supported");
    requireCapability(capabilities.schema.onDeleteCascade, "create relation tables",
                      "cascading foreign keys are not supported");
    requireCapability(capabilities.relations.junctionTables, "create relation tables",
                      "junction tables are not supported");
    requireCapability(capabilities.relations.manyToMany, "create relation tables",
                      "many-to-many relations are not supported");

    for (const auto* relation : detail::owningJunctionRelations(owner))
    {
        const auto target = detail::requireOwningJunctionTarget(owner, *relation);
        requireCapability(dialect.supportsJunctionEndpoints(owner->tableName, target->tableName),
                          "create relation tables", "The backend cannot cascade both sides of this junction");
        const auto ownerPrimaryKey = db::binding::getPrimaryKeyColumns(owner);
        const auto targetPrimaryKey = db::binding::getPrimaryKeyColumns(*target);

        if (ownerPrimaryKey.size() > 1 or targetPrimaryKey.size() > 1)
        {
            requireCapability(capabilities.relations.compositeEndpointKeys, "create relation tables",
                              "composite relation endpoint keys are not supported");
        }

        for (const auto* column : targetPrimaryKey)
        {
            if (not detail::supportsPhysicalColumn(capabilities, *column, backendType))
            {
                throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, "create relation tables",
                                    "A target primary-key type is not supported by the backend"};
            }
        }

        if (not tableExists(owner->tableName) or not tableExists(target->tableName))
        {
            throw std::invalid_argument{"ManyToMany endpoint tables must exist before creating relation tables"};
        }
    }
}

auto Database::getBackend() const -> const db::BackendProvider&
{
    if (backend == nullptr or not sql.is_connected())
    {
        throw DatabaseError{DatabaseErrorCode::NotConnected, db::BackendType::Empty, "database operation",
                            "No database session is connected"};
    }

    return *backend;
}

auto Database::getCommandGenerator() const -> const db::CommandGenerator&
{
    return getBackend().commandGenerator();
}

auto Database::getBackendRuntimeLimits() -> db::BackendRuntimeLimits
{
    ensureSessionUsable("read backend limits");
    try
    {
        return getBackend().runtime().limits(sql);
    }
    catch (const soci::soci_error& error)
    {
        throwTranslatedError(error, DatabaseErrorCode::Statement, "read backend limits");
    }
}

auto Database::ensureModelSupported(model::ModelView descriptor, std::string_view operation) const -> void
{
    ensureSessionUsable(operation);
    const auto& capabilities = getBackendCapabilities();
    const auto& dialect = getBackend().dialect();

    try
    {
        validateModelIdentifiers(dialect, descriptor);
    }
    catch (const std::invalid_argument&)
    {
        throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                            "A model identifier is not supported by the selected backend"};
    }

    if (operation == "create table")
    {
        if (descriptor->primaryKeyIndices.size() > 1)
        {
            requireCapability(capabilities.schema.compositePrimaryKeys, operation,
                              "composite primary keys are not supported");
        }

        if (std::ranges::any_of(descriptor->columns,
                                [](const auto& column) { return column.kind == model::FieldKind::ToOne; }))
        {
            requireCapability(capabilities.schema.foreignKeys, operation, "foreign keys are not supported");
        }
    }

    for (const auto& column : descriptor->columns)
    {
        if (column.isAutoIncrement and operation == "create table")
        {
            requireCapability(capabilities.schema.autoIncrementPrimaryKey, operation,
                              "auto-increment primary keys are not supported");
        }

        if (column.kind == model::FieldKind::ToOne)
        {
            requireCapability(capabilities.relations.toOne, operation, "to-one relations are not supported");
            const auto relatedModel = detail::requireSupportedRelatedTarget(descriptor, column, backendType, operation);

            for (const auto primaryKeyIndex : relatedModel->primaryKeyIndices)
            {
                const auto& relatedColumn = relatedModel->columns[primaryKeyIndex];
                if (not detail::supportsPhysicalColumn(capabilities, relatedColumn, backendType))
                {
                    throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                                        "A related primary-key column type is not supported by the backend"};
                }
            }

            continue;
        }

        if (not detail::supportsPhysicalColumn(capabilities, column, backendType))
        {
            throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                                "A model column type is not supported by the backend"};
        }
    }
}

auto Database::ensurePredicateSupported(model::ModelView model, const query::detail::Predicate& predicate,
                                        std::string_view operation) const -> void
{
    ensurePredicateSupported(predicate, operation);
    db::detail::SqlProgram requirements;
    requirements.shouldJoin = false;
    query::detail::SelectSpec spec;
    spec.predicate = predicate;
    db::commands::RenderContext context{.model = model, .dialect = getBackend().dialect(), .shouldJoin = false};
    db::commands::appendSelectPredicates(requirements, context, spec);
    ensureQueryTypesSupported(model, requirements.view(), operation);
}

auto Database::ensurePredicateSupported(const query::detail::Predicate& predicate,
                                        std::string_view operation) const -> void
{
    ensurePredicateSupported(containsCollectionPredicate(predicate.getNode()), operation);
}

auto Database::ensurePredicateSupported(bool containsCollection, std::string_view operation) const -> void
{
    if (containsCollection)
    {
        const auto& capabilities = getBackendCapabilities();
        requireCapability(capabilities.query.collectionPredicates, operation,
                          "collection predicates are not supported");
        requireCapability(capabilities.relations.collectionPredicates, operation,
                          "collection predicates are not supported");
    }
}

auto Database::ensureQuerySupported(model::ModelView descriptor, const query::detail::SelectSpec& spec) const -> void
{
    auto columnSource = [](const query::detail::Column& column)
    { return db::detail::parseSqlSource(column.getPath()); };
    db::detail::SqlProgram requirements;
    requirements.isDistinct = spec.isDistinct;
    requirements.shouldJoin = spec.shouldJoin;
    requirements.hasLimit = spec.limit.has_value();
    requirements.hasOffset = spec.offset.has_value();
    requirements.literalLimit = spec.limit.value_or(0);
    requirements.literalOffset = spec.offset.value_or(0);
    for (const auto& order : spec.orderBy)
        requirements.orders.push_back({order.isRaw ? db::detail::SqlSource{} : columnSource(order.column),
                                       order.direction, order.isRaw, order.rawSql});
    for (const auto& group : spec.groupBy)
        requirements.groups.push_back(columnSource(group));
    for (const auto& projection : spec.projections)
    {
        auto source = std::visit(
            [&](const auto& expression)
            {
                if constexpr (std::same_as<std::remove_cvref_t<decltype(expression)>, query::detail::Column>)
                    return columnSource(expression);
                else
                {
                    auto result =
                        expression.column.has_value() ? columnSource(*expression.column) : db::detail::SqlSource{};
                    result.isAggregate = true;
                    result.function = expression.function;
                    return result;
                }
            },
            projection.source);
        requirements.projections.push_back({source, projection.resultField});
    }
    for (const auto& include : spec.includes)
        requirements.includes.push_back(include);
    db::commands::RenderContext context{
        .model = descriptor, .dialect = getBackend().dialect(), .shouldJoin = spec.shouldJoin};
    db::commands::appendSelectPredicates(requirements, context, spec);
    ensureQuerySupported(descriptor, requirements.view());
}

auto Database::ensureQueryTypesSupported(model::ModelView descriptor, db::detail::SqlQueryView spec,
                                         std::string_view operation) const -> void
{
    const auto& capabilities = getBackendCapabilities();
    auto checkSource = [&](const db::detail::SqlSource& source, model::ModelView sourceModel)
    {
        if (source.pathSize == 0)
            return;
        const auto info = db::detail::resolveSqlColumn(source, sourceModel);
        requireCapability(detail::supportsPhysicalColumn(capabilities, *info.column, backendType), operation,
                          "A query column type is not supported by the backend");
    };
    auto checkNode = [&](auto&& self, std::size_t index, model::ModelView sourceModel) -> void
    {
        if (index == db::detail::noSqlNode || index >= spec.nodes.size())
            return;
        const auto& node = spec.nodes[index];
        if (node.kind == db::detail::SqlNodeKind::Collection)
        {
            const auto* relation = detail::requireCollectionRelation(sourceModel, node.relation);
            const auto target = detail::requireRelationTarget(sourceModel, *relation);
            for (const auto key : target->primaryKeyIndices)
                requireCapability(detail::supportsPhysicalColumn(capabilities, target->columns[key], backendType),
                                  operation, "A collection key type is not supported by the backend");
            self(self, node.left, target);
        }
        else if (node.kind == db::detail::SqlNodeKind::And || node.kind == db::detail::SqlNodeKind::Or ||
                 node.kind == db::detail::SqlNodeKind::Not)
        {
            self(self, node.left, sourceModel);
            self(self, node.right, sourceModel);
        }
        else if (node.kind != db::detail::SqlNodeKind::Raw)
            checkSource(node.source, sourceModel);
    };
    checkNode(checkNode, spec.predicate, descriptor);
    checkNode(checkNode, spec.having, descriptor);
    for (const auto& projection : spec.projections)
        checkSource(projection.source, descriptor);
    for (const auto& group : spec.groups)
        checkSource(group, descriptor);
    for (const auto& order : spec.orders)
        if (!order.isRaw)
            checkSource(order.source, descriptor);
    if (spec.shouldJoin && spec.projections.empty())
        for (const auto& column : descriptor->columns)
            if (column.kind == model::FieldKind::ToOne)
            {
                const auto related = detail::requireSupportedRelatedTarget(descriptor, column, backendType, operation);
                for (const auto& field : related->columns)
                    if (field.type)
                        requireCapability(detail::supportsPhysicalColumn(capabilities, field, backendType), operation,
                                          "A joined column type is not supported by the backend");
            }
}

auto Database::ensureQuerySupported(model::ModelView descriptor, db::detail::SqlQueryView spec) const -> void
{
    ensureModelSupported(descriptor, "select");
    const auto& capabilities = getBackendCapabilities();
    const auto& dialect = getBackend().dialect();
    ensureQueryTypesSupported(descriptor, spec, "select");
    try
    {
        for (const auto& projection : spec.projections)
            (void)dialect.quoteIdentifier(projection.alias);
    }
    catch (const std::invalid_argument&)
    {
        throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, "select projection",
                            "A projection alias is not supported by the selected backend"};
    }
    const bool hasHaving = spec.having != db::detail::noSqlNode;
    if (spec.projections.empty() && (!spec.groups.empty() || hasHaving))
        requireCapability(capabilities.query.fullModelGrouping, "select",
                          "GROUP BY and HAVING for full-model queries are not supported");
    if (spec.hasLimit)
        requireCapability(capabilities.query.limit, "select", "LIMIT is not supported");
    if (spec.hasOffset)
    {
        requireCapability(capabilities.query.offset, "select", "OFFSET is not supported");
        if (!spec.hasLimit)
            requireCapability(capabilities.query.offsetWithoutLimit, "select", "OFFSET without LIMIT is not supported");
        if (capabilities.query.offsetRequiresOrderBy && spec.orders.empty())
            throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, "select",
                                "This backend requires ORDER BY when OFFSET is used"};
    }
    if ((spec.hasLimit || spec.hasOffset) && !spec.boundPagination)
    {
        const db::PaginationSpec pagination{.limit = spec.hasLimit ? std::optional{spec.literalLimit} : std::nullopt,
                                            .offset = spec.hasOffset ? std::optional{spec.literalOffset} : std::nullopt,
                                            .hasOrderBy = !spec.orders.empty()};
        requireCapability(dialect.supportsPagination(pagination), "select",
                          "The pagination values exceed the backend limits");
    }
    if (!spec.projections.empty())
        requireCapability(capabilities.query.projections, "select projection", "projections are not supported");
    auto columnIdentity = [&](const db::detail::SqlSource& source)
    {
        const auto info = db::detail::resolveSqlColumn(source, descriptor);
        if (!spec.shouldJoin && info.relation != nullptr && !info.column->isPrimaryKey)
            throw std::invalid_argument{"Cannot filter by non-id related field when joining is disabled: " +
                                        db::detail::sqlPath(source)};
        return std::pair{info.relation, info.column};
    };
    if (capabilities.query.maxOrderedStringLength)
        for (const auto& order : spec.orders)
            if (!order.isRaw)
            {
                const auto* column = columnIdentity(order.source).second;
                if (column->type == model::ColumnType::String)
                    requireCapability(column->maxStringLength &&
                                          *column->maxStringLength <= *capabilities.query.maxOrderedStringLength,
                                      "select",
                                      "String ordering requires an explicit length within the backend sort limit");
            }
    if (spec.isDistinct && !spec.projections.empty() && capabilities.query.distinctOrderByRequiresProjectedColumn)
    {
        for (const auto& ordering : spec.orders)
        {
            bool projected = false;
            if (!ordering.isRaw)
            {
                const auto identity = columnIdentity(ordering.source);
                projected = std::ranges::any_of(
                    spec.projections, [&](const auto& projection)
                    { return !projection.source.isAggregate && columnIdentity(projection.source) == identity; });
            }
            requireCapability(projected, "select projection",
                              "DISTINCT projection queries may order only by projected columns");
        }
    }
    if (!spec.groups.empty())
        requireCapability(capabilities.query.groupBy, "select", "GROUP BY is not supported");
    if (hasHaving)
        requireCapability(capabilities.query.having, "select", "HAVING is not supported");
    const bool isAggregateProjection =
        std::ranges::any_of(spec.projections, [](const auto& projection) { return projection.source.isAggregate; });
    if (capabilities.query.strictProjectionGrouping && !spec.projections.empty() &&
        (!spec.groups.empty() || hasHaving || isAggregateProjection))
    {
        auto isGrouped = [&](const db::detail::SqlSource& column)
        {
            const auto identity = columnIdentity(column);
            return std::ranges::any_of(spec.groups,
                                       [&](const auto& group) { return columnIdentity(group) == identity; });
        };
        for (const auto& projection : spec.projections)
            if (!projection.source.isAggregate)
                requireCapability(isGrouped(projection.source), "select projection",
                                  "Non-aggregate projected columns must appear in GROUP BY");
        for (const auto& order : spec.orders)
            if (!order.isRaw)
                requireCapability(isGrouped(order.source), "select projection",
                                  "Typed ORDER BY columns in aggregate queries must appear in GROUP BY");
    }
    ensurePredicateSupported(std::ranges::any_of(spec.nodes, [](const auto& node)
                                                 { return node.kind == db::detail::SqlNodeKind::Collection; }),
                             "select");
    if (!spec.includes.empty())
    {
        requireCapability(capabilities.relations.collectionIncludes, "include collection",
                          "collection includes are not supported");
        for (const auto include : spec.includes)
        {
            const auto* relation = detail::requireCollectionRelation(descriptor, include);
            const auto target = detail::requireIncludedRelationTarget(descriptor, *relation, backendType);
            ensureModelSupported(*target, "include collection");
            if (relation->kind == model::RelationKind::OneToMany)
                requireCapability(capabilities.relations.oneToMany, "include collection",
                                  "one-to-many relations are not supported");
            else if (relation->kind == model::RelationKind::ManyToMany)
                requireCapability(capabilities.relations.manyToMany, "include collection",
                                  "many-to-many relations are not supported");
        }
    }
}

auto Database::ensureAffectedRowsAvailable(std::string_view operation) const -> void
{
    if (getBackendCapabilities().mutations.affectedRows != db::AffectedRowsSupport::Reliable)
    {
        throw DatabaseError{DatabaseErrorCode::AffectedRowsUnavailable, backendType, std::string{operation},
                            "The backend cannot report exact affected-row counts"};
    }
}

auto Database::ensureBoundValueSupported(const db::BoundValue& value, std::string_view operation) -> void
{
    if (value.uuidStorage != model::UuidStorage::Native)
    {
        requireCapability(value.logicalType == model::ColumnType::Uuid &&
                              (backendType == db::BackendType::Mysql || backendType == db::BackendType::Sqlite),
                          operation, "The selected UUID representation is not supported for this backend");
        if (value.uuidStorage != model::UuidStorage::Binary16 && value.uuidStorage != model::UuidStorage::Text36)
            throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                                "Invalid UUID storage representation"};
        if (value.value && !query::QueryValue::isCompatibleStorage(value.logicalType, *value.value))
            throw DatabaseError{DatabaseErrorCode::Conversion, backendType, std::string{operation},
                                "An explicitly represented UUID has incompatible storage"};
        return;
    }
    requireCapability(value.uuidStorage == model::UuidStorage::Native, operation,
                      "Invalid UUID storage representation");
    const auto& capabilities = getBackendCapabilities();
    requireCapability(capabilities.supportsColumnType(value.logicalType), operation,
                      "A bound value type is not supported by the backend");
    if (!db::binding::isWithinValueLimits(value, capabilities.valueLimits, getBackendRuntimeLimits()))
        throw DatabaseError{DatabaseErrorCode::Conversion, backendType, std::string{operation},
                            "A bound value exceeds the backend value limits"};
}

auto Database::requireCapability(bool supported, std::string_view operation, std::string_view message) const -> void
{
    if (not supported)
    {
        throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                            std::string{message}};
    }
}

auto Database::throwTranslatedError(const soci::soci_error& error, DatabaseErrorCode fallback,
                                    std::string_view operation) -> void
{
    if (backend == nullptr)
    {
        throw DatabaseError{DatabaseErrorCode::NotConnected, db::BackendType::Empty, "database operation",
                            "No database backend is available to translate the driver error"};
    }

    if (hasApplicationTransaction() and backend->runtime().statementErrorInvalidatesTransaction(error))
    {
        transactionFailed = true;
    }

    throw backend->runtime().translateError(error, fallback, operation);
}

auto Database::ensureStatementWithinBindLimit(std::size_t parameterCount, std::string_view operation) -> void
{
    if (parameterCount == 0)
    {
        return;
    }

    const auto maximum = getBackendRuntimeLimits().maxBindParameters;

    if (maximum.has_value() and parameterCount > maximum.value())
    {
        throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, backendType, std::string{operation},
                            "The statement exceeds the backend bind-parameter limit"};
    }
}
} // namespace orm
