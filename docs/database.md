# Database

1. [Connect](#connect)
2. [Capabilities and errors](#capabilities-and-errors)
3. [Create table](#create-table)
4. [Delete table](#delete-table)
5. [Create and delete relation tables](#create-and-delete-relation-tables)
6. [Insert objects](#insert-objects)
7. [Insert objects in batches](#insert-objects-in-batches)
8. [Link and unlink relations](#link-and-unlink-relations)
9. [Query objects](#query-objects)
10. [Update objects](#update-objects)
11. [Remove objects](#remove-objects)
12. [Transactions](#transactions)
13. [Use from multiple threads](#use-from-multiple-threads)

## Connect

Create a database connection independently of model schemas. Obtain a borrowed
ORM context for each closed compile-time schema:

```cpp
struct User
{
    int id;
};

using AppSchema = orm::Schema<User>;
orm::Database database{orm::SqliteConfig{.database = std::filesystem::path{"test.db"}}};
auto context = database.orm<AppSchema>();

```

Every model used by `select`, `insert`, schema operations, or relation
operations must belong to `AppSchema`. All relation targets must be listed as
well. Missing models and invalid mappings fail during compilation.

`Database` owns the connection and transaction. `OrmContext<Schema>` borrows
that database; it does not own a connection or cache a backend. Creating or
copying a context requires no allocation. A context can be copied, moved, or assigned to another database's context of the same
schema. Model operations require a connected database.

The database must outlive every context that refers to it. Contexts cannot be
default constructed or obtained from a temporary or const database. Destroying
a context leaves the connection and transaction open. Disconnecting rolls back
the transaction; existing contexts work again after reconnecting, using the
current backend. The session is shared, so contexts do not enable concurrent
access to a database.

`orm::Schema<...>` describes a closed set of C++ models and their relations. It
does not select a PostgreSQL namespace or verify the physical database layout.

The remaining fragments are independent examples. In each case, the
`context` object's schema must contain every model named by that operation.

Constructing `Database{config}` synchronously opens and initializes the session,
or throws `DatabaseError` with operation `connect`. There is no empty constructor.
The four owned configuration values are available even in core-only builds:

| Configuration | Backend | Source |
| --- | --- | --- |
| `SqliteConfig` | SQLite | `std::filesystem::path` or explicit `SqliteMemory{}` |
| `PostgresConfig` | PostgreSQL | Optional libpq connection fields |
| `MysqlConfig` | MySQL | Optional Oracle MySQL client connection fields |
| `MariadbConfig` | MariaDB | Optional Oracle MySQL client connection fields |

All adapters default to disabled at build time. Using a configuration whose
adapter is not registered throws `UnsupportedBackend`. Selection uses
`db::ConnectionTraits<Config>::backendType`; it does not inspect parameter text.

```cpp
orm::Database server{orm::PostgresConfig{
    .host = "localhost", .port = 5432, .database = "application",
    .user = "application", .password = password,
}};
server.disconnect();
server.connect(orm::PostgresConfig{.database = "application"});
```

Server strings, port and connection timeout are optional. Omitted fields are not
sent, preserving client and environment defaults. An explicitly empty string is
preserved as a distinct value; the native client decides its meaning. Omitting
credentials does not imply anonymous login. PostgreSQL still authenticates a role;
MySQL/MariaDB may match an anonymous account according to server rules. There is
no anonymous flag, authentication fallback, automatic retry, or reconnect.

SQLite requires a nonempty path or explicit memory tag. Paths use UTF-8.
`openMode` optionally selects `ReadWriteCreate`, `ReadWrite`, or `ReadOnly`;
`busyTimeout` is milliseconds. Server `connectTimeout` is seconds (PostgreSQL 0..INT_MAX; MySQL/MariaDB 1..UINT_MAX). Invalid ranges
are rejected before opening without silent truncation; these timeouts do not
promise a common bound on the whole startup operation. Embedded NUL is rejected.
Whitespace, quotes, backslashes, equals signs and Unicode remain parameter data.

`PostgresTls` provides optional `PostgresSslMode` and CA, client certificate and
key paths. `MysqlTls` provides corresponding `MysqlSslMode` and paths for both
MySQL-family configurations. Empty TLS fields preserve native policy; specifying
a CA does not implicitly choose a verification mode. PostgreSQL also exposes
`passfile`; MySQL-family configurations expose `socket`. See [Backends](backends.md).

`connect(config)` on an active owner throws `AlreadyConnected`. Call
`disconnect()` first; it rolls back an active transaction and reports rollback
errors after closing. Failed construction releases opened resources; failed
reconnect leaves the owner disconnected and ready for another explicit attempt.
Cleanup depends on resource ownership, including when a health check fails.
The destructor never propagates exceptions.

`Database` is neither copyable nor movable. Existing contexts use the current
session after reconnect; transactions and migration locks are not restored.
The owner does not retain configurations for a parameterless reconnect. SOCI and
native clients may retain internal copies of connection parameters. Diagnostics
exclude configuration values and passwords. No URI parser is provided.

All four supported backends enforce generated foreign keys. SQLite connections
automatically enable `PRAGMA foreign_keys=ON`; PostgreSQL requires no equivalent
session setup. Foreign-key violations therefore fail immediately, and deleting
a many-to-many endpoint removes its junction rows through the generated
`ON DELETE CASCADE` rules. PostgreSQL uses the session's active `search_path`;
schema-qualified model names are not a public API in this release.

## Capabilities and errors

`getBackendCapabilities()` returns the selected backend's centralized schema,
query, mutation, relation, type, value-limit, and transaction feature profile.
Unsupported optional behavior is rejected before SQL execution with
`DatabaseErrorCode::UnsupportedFeature`.

Operations crossing the backend boundary throw `orm::DatabaseError`. Inspect
`getCode()`, `getBackendType()`, `getOperation()`, and the optional
`getNativeCode()` instead of parsing vendor message text. Diagnostics are
sanitized and do not contain connection strings or bound values.

Native [date/time and UUID values](value-types.md) share the CRUD, nullable,
projection, manual/composite-key and relation paths. `supportedColumnTypes`
reports availability, and `valueLimits` reports static temporal bounds.
Execution also applies connection-specific limits, including the actual
MariaDB server's timestamp range. Unsupported native types give
`UnsupportedFeature`; invalid calendars, storage representations and ranges
give `Conversion` before binding or when decoding a result.

PostgreSQL sessions establish ISO/YMD date formatting and UTC. MySQL/MariaDB
establish UTC, strict mode and explicit timestamp defaults. Reconnect repeats
this initialization. Applications must preserve these settings; in particular,
changing the MySQL-family session zone changes native `TIMESTAMP` interpretation.
`LocalDateTime` and `UtcTimestamp` remain distinct even when the host uses a
different time zone. The ORM does not add automatic timestamp defaults or UUID
generation.

## Create table

To create a table in the database, use `createTable` method and pass model as template argument:

```cpp
struct ObjectModel
{
    int id;
    std::string name;
    std::optional<std::string> email;
    std::string password;
    std::string created_at;
    std::string updated_at;
};

context.createTable<ObjectModel>();
```

## Delete table

To delete a table from the database, use `deleteTable` method and pass model as template argument:

```cpp
context.deleteTable<ObjectModel>();
```

## Create and delete relation tables

Base model tables and many-to-many junction tables have an explicit lifecycle.
Create both endpoint tables first, then create junction tables from the owning
model:

```cpp
context.createTable<User>();
context.createTable<Role>();
context.createRelationTables<User>();
```

`createRelationTables<T>()` creates only junction tables owned by `T`. It is a
no-op for one-to-many mappings and inverse many-to-many mappings. Repeated calls
are safe. Endpoint tables must already exist.

Drop junction tables before either endpoint table:

```cpp
context.deleteRelationTables<User>();
context.deleteTable<Role>();
context.deleteTable<User>();
```

`deleteRelationTables<T>()` is also idempotent and affects only junction tables
owned by `T`. `createTable`, `deleteTable`, `insert`, and row deletion never
recursively create, drop, or synchronize relation tables.

## Insert objects

To insert objects into the database, use `insert` method and pass vector of objects as argument:

```cpp
std::vector<ObjectModel> objects{
    {1, "name", "email", "password", "created_at", "updated_at"}, 
    {2, "name2", "email2", "password2", "created_at2", "updated_at2"}
};

context.insert(objects);
```

You can also insert single object:

```cpp
ObjectModel object{1, "name", "email", "password", "created_at", "updated_at"};

context.insert(object);
```

For models with an auto-increment primary key, the generated `INSERT` statement omits that primary-key column and
the selected database assigns the value:

```cpp
struct User
{
    int id;
    std::string name;

    inline static constexpr auto auto_increment_columns =
        orm::autoIncrement<&User::id>();
};

context.createTable<User>();
context.insert(User{0, "Ann"});
```

`insert` does not mutate the passed object. Select the row after insertion if you need the generated id.

Optional fields and optional one-to-one relations store `std::nullopt` as SQL `NULL`:

```cpp
struct Profile
{
    int id;
    std::string city;
};

struct User
{
    int id;
    std::optional<Profile> profile;
};

context.insert(User{1, std::nullopt});
```

`OneToMany` and `ManyToMany` wrapper fields are ignored by `insert`. Endpoint
objects must be inserted separately, followed by explicit `link` calls where a
stored relation is needed. There is no cascade-save.

## Insert objects in batches

`insertMany` inserts a borrowed sequence of objects atomically on backends that
advertise the capability. The primary overload accepts `std::span<const T>`; a
narrow forwarding overload accepts `const std::vector<T>&`:

```cpp
std::vector<ObjectModel> objects{
    {1, "name", "email", "password", "created_at", "updated_at"},
    {2, "name2", "email2", "password2", "created_at2", "updated_at2"}
};

context.insertMany(objects);
context.insertMany(std::span<const ObjectModel>{objects});
```

`std::array` and other contiguous ranges participate through an explicit
`std::span`. The input is borrowed for the duration of the call and is not
retained. An empty input returns before any backend work, capability check, or
SQL on every backend.

Batching is PostgreSQL-only in v1. PostgreSQL reports
`getBackendCapabilities().mutations.insertMany == true`; SQLite, MySQL and
MariaDB report `false`, and a non-empty call is rejected with
`DatabaseErrorCode::UnsupportedFeature` before the first write. Empty input is
still a no-op there.

Each row is mapped like a single `insert`: model and column names follow the
existing qualification rules, auto-increment primary-key columns are omitted so
the database generates them, to-one foreign-key columns are bound from the
related model's primary key, and `std::nullopt` is stored as SQL `NULL`,
distinct from an empty string. Generated SQL contains only quoted identifiers
and bind placeholders; values are never formatted into SQL text. The operation
returns `void` and exposes no generated keys, inserted-row count, physical row
order, upsert, chunk control, or `RETURNING`.

Without an active caller transaction, `insertMany` owns one transaction and
sends a single `COMMIT` after the last chunk; any failure rolls the whole batch
back. Inside a healthy caller transaction it uses one internal savepoint,
releases it on success, and never commits the caller's transaction. A caller
transaction that already contains a failed statement rejects the batch before
the first write instead of being reset. Because deferred constraints may fail
at commit time, a successful `insertMany` inside a caller transaction does not
guarantee that the caller's later `COMMIT` succeeds.

The legacy `insert(const std::vector<T>&)` remains unchanged: it executes one
`INSERT` per element, is not atomic, stops at the first failure, and keeps rows
written before that failure.

## Link and unlink relations

Many-to-many mutations add or remove one junction row:

```cpp
User user{1, "Ada"};
Role admin{10, "admin"};

std::size_t linked = context.link<&User::roles>(user, admin);
std::size_t unlinked = context.unlink<&User::roles>(user, admin);
```

Each operation is idempotent: it returns `1` when the relation changed and `0`
when the database was already in the requested state. The same operations can
be called through an inverse many-to-many field.

For one-to-many, select the collection member in the template argument and pass the parent and child:

```cpp
std::size_t assigned = context.link<&Author::books>(author, book);
std::size_t detached = context.unlink<&Author::books>(author, book);
```

`link` updates the child's mapped foreign key, including moving it from another
parent. `unlink` writes SQL `NULL`; it throws `std::invalid_argument` when the
child's mapped to-one field is not optional. They return `1` only when the
stored foreign key changed and `0` when it was already in the requested state.

`link` and `unlink` read only endpoint primary keys. They do not persist either
object, and all components of a simple or composite key must be present and
non-null. A model with a database-generated key must be selected after insert
before it is used as an endpoint. Missing endpoint rows are rejected by
foreign-key enforcement on all four supported backends.

See [Collection relations](relations.md) for mapping declarations, generated
junction schemas, delete behavior, and self-referencing mappings.

## Query objects

To select objects from database use `select` method and pass [query](query.md) as argument:

```cpp
using namespace orm::query;

orm::Query<ObjectModel> query;
query.where(col<&ObjectModel::name>().like("name%"))
     .orderBy(asc(col<&ObjectModel::id>()))
     .limit(10);

auto queriedObjects = context.select(query);
```

PostgreSQL rejects full-model `GROUP BY`/`HAVING` queries before SQL execution,
because selecting arbitrary non-grouped model fields has no portable meaning.
Use `ProjectionQuery` and explicitly project grouped columns and aggregates.

## Update objects

To update rows, build an `orm::Update<Model>` with one or more assignments and a required predicate:

```cpp
using namespace orm::query;

orm::Update<ObjectModel> update;
update.set(col<&ObjectModel::email>(), "new-email@example.com")
      .set(col<&ObjectModel::updated_at>(), "updated_at")
      .where(col<&ObjectModel::id>() == 1);

std::size_t updatedRows = context.update(update);
```

Use `std::nullopt` to store `NULL` in nullable columns:

```cpp
orm::Update<ObjectModel> clearEmail;
clearEmail.set(col<&ObjectModel::email>(), std::nullopt)
          .where(col<&ObjectModel::id>() == 1);
```

`update` returns the number of affected rows. Calling it without a `where` predicate, or without assignments throws
`std::invalid_argument`. Assigning `NULL` or an optional value to a non-nullable column fails to compile.
Assignments accept only type-compatible values with safe numeric widening.
Nullable assignments also accept `std::optional<T>` when `T` satisfies the same
value rule; an empty optional stores SQL `NULL`. Filter values do not accept
optionals: test nullability explicitly in the predicate.

## Remove objects

To delete rows, call `remove` with the model type and a required predicate:

```cpp
using namespace orm::query;

std::size_t removedRows = context.remove<ObjectModel>(col<&ObjectModel::id>() == 1);
```

`remove` returns the number of affected rows. There is no unfiltered public delete-row API.

## Transactions

All contexts on one `Database` use its current transaction. While the
transaction is healthy, you can query, insert, update, remove, and use
`link` and `unlink` through those contexts. On PostgreSQL, `insertMany` uses
an internal savepoint in a caller transaction. Model and relation table DDL
requires `getBackendCapabilities().schema.transactionalDdl`. SQLite and
PostgreSQL support it, while MySQL and MariaDB reject it with
`DatabaseErrorCode::UnsupportedFeature`. Run migrations on an idle session.
Migration operations that access the session reject an active application
transaction with `orm::migrations::ErrorCode::ActiveTransaction`.

Start a transaction with `beginTransaction`, then call `commitTransaction` or
`rollbackTransaction` on the database.

```cpp
struct AuditEntry
{
    int id;
    std::string action;
};

using AuditSchema = orm::Schema<AuditEntry>;
auto audit = database.orm<AuditSchema>();
context.createTable<User>();
audit.createTable<AuditEntry>();

database.beginTransaction();
context.insert(User{1});
audit.insert(AuditEntry{1, "created user"});
database.commitTransaction();
```

For a single context:

```cpp
database.beginTransaction();

context.insert(objects);

database.commitTransaction();
```

or:

```cpp
database.beginTransaction();

context.insert(objects);

database.rollbackTransaction();
```

PostgreSQL marks a transaction failed after a statement error. `commitTransaction()`
then throws `orm::DatabaseError` with `getCode() == DatabaseErrorCode::Transaction`
without sending a misleading commit; catch the exception and call
`rollbackTransaction()` before starting another transaction. The function returns
`void` on success.

### Scoped transactions

`database.scopedTransaction()` starts one application transaction and returns a
noncopyable, nonmovable RAII guard. The method is `[[nodiscard]]`, so keep the
result in a named local variable. The database must outlive the guard.

```cpp
{
    auto transaction = database.scopedTransaction();
    context.insert(User{1, "Ada"});
    transaction.commit(); // or transaction.rollback()
}
```

Leaving the scope without an explicit call attempts to roll back. The guard
commits or rolls back only its own transaction. Its destructor never throws:
it attempts rollback when the guard is still the owner and does nothing when
it is already finished or retired. If rollback fails, the session is closed;
call `rollback()` explicitly if the caller needs to observe that error.
Calling `commit()` or `rollback()` on a completed or retired guard throws
`DatabaseErrorCode::Transaction` before any session check.

The database still permits only one application transaction at a time. Every
context obtained from that database participates in the scoped transaction.
Scoped guards cannot be nested. `beginTransaction()` is rejected while a scoped
guard is active, and `commitTransaction()` or `rollbackTransaction()` are
rejected while the guard owns the transaction. A scoped transaction cannot start
while a manual transaction or a migration is active. `disconnect()` rolls back an active scoped
transaction, closes the session, reports the first error, and retires the guard;
the retired guard's destructor is a no-op. After reconnecting, a new scoped
transaction can start.

A driver error during scoped `BEGIN` closes the session and propagates the
sanitized translated error. A known failed statement, such as the PostgreSQL
aborted-transaction state, is rejected by scoped `commit()` with
`DatabaseErrorCode::Transaction` before the driver commit; the guard stays active
so it can still be rolled back. If the driver rejects `COMMIT` itself, the error
code is `DatabaseErrorCode::CommitUncertain`: the commit outcome is unknown, the
local session is closed, and the guard is retired without retrying the commit.
A `NotConnected` error while committing or rolling back retires the guard and
closes local session state; the ORM does not reconnect or retry.

### Batched inserts and transactions

Without a caller transaction, `insertMany` starts and commits its own. If rolling
back that private transaction fails, it closes the session. Inside a
healthy manual or scoped transaction, it creates one internal savepoint named
`orm_insert_many_<n>` for the whole call and releases it after the last chunk.
On a chunk failure it issues `ROLLBACK TO SAVEPOINT`, then `RELEASE SAVEPOINT`,
and restores the healthy state only after both succeed. The original
`DatabaseError` category, operation and native SQLSTATE are preserved. A cleanup
failure appends `; savepoint cleanup failed: <cause>` and requires the caller to
roll back the transaction rather than reuse it. A caller transaction that is
already marked failed or whose session state is unknown is rejected before the
first chunk.

Relation-table operations, `link`, `unlink`, and included selects participate
in the current explicit transaction and never start a private transaction.
Because an included select uses the parent query plus one or more batched
queries per included collection, a consistent snapshot requires both an explicit
transaction and a backend isolation level that preserves that snapshot across
statements. `beginTransaction()` does not select or strengthen the isolation
level. In PostgreSQL's default `READ COMMITTED`, consecutive queries can still
observe commits from other connections. Configure the required isolation through
the database's connection defaults before connecting; this API has no isolation
setter. See [transactions and consistency](relations.md#transactions-and-consistency).

## Use from multiple threads

Use a separate `Database` per worker for concurrent database work. Open, use,
and close the connection on that worker with a thread-capable build of the
backend client. Workers can share an immutable connection configuration and the
same `Schema` type. Each worker can reuse a local `OrmContext` or obtain one
per request. Keep the `Database` alive until its contexts and scoped transaction
guards have been destroyed.

Each `Database` owns a single session. Copying an `OrmContext` or obtaining a
context for a different schema on that `Database` still uses the same session
and transaction. The ORM provides no synchronization for concurrent access to
one `Database`, including calls through its contexts, status checks, and
connection lifecycle operations. If your backend client permits access to one
connection from different threads, the application must enforce exclusive
access. Hold that exclusivity from transaction start through completion and
guard destruction. A lock per statement lets other requests enter the same
transaction. [SOCI multithreading](https://github.com/SOCI/soci/blob/3b09d4e8b544a35774d4779eeb805a8e589f3c05/docs/multithreading.md)

Keep the scoped transaction guard local to the worker or request that owns the
connection for that unit of work. Finish it through `commit()` or `rollback()`
on the guard, or let scope exit roll it back. A second transaction can run at
the same time on a separate `Database`. Isolation and locking between sessions
follow the backend's rules. See [Transactions](#transactions).

### Tested SQLite example

The [threading example](../examples/quickstart/threading.cpp) starts a writer
and a reader with separate connections to the same temporary SQLite file. The
reader completes its own transaction before the writer commits and sees no
uncommitted event. A fresh connection then sees the committed event. To share
data with SQLite, use the same file path for both connections. `SqliteMemory{}`
creates a private database per connection, and file-backed SQLite permits one
writer at a time. [SQLite in-memory databases](https://www.sqlite.org/inmemorydb.html) · [SQLite isolation](https://www.sqlite.org/isolation.html)

Build the [SQLite quickstart](quickstart.md#build-and-run), then run its
threading test:

```sh
ctest --test-dir build/quickstart --output-on-failure -R '^threading-example$'
```
