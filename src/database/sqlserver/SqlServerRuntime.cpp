module;

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <soci/odbc/soci-odbc.h>
#include <soci/soci-unicode.h>
#include <soci/soci.h>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

module orm;

import :internal;
import :connection_config;

namespace orm::db::sqlserver
{
namespace
{
using Value = query::QueryValue::Value;
using ColumnType = model::ColumnType;
using binding::ConversionError;

static_assert(sizeof(SQLWCHAR) == sizeof(char16_t), "SQL Server ODBC requires 16-bit SQLWCHAR");

constexpr std::size_t maxBindParameters = 2000;
constexpr std::size_t maxPrimaryKeyBytes = 900;
constexpr std::size_t maxPrimaryKeyColumns = 32;
constexpr std::string_view affectedRowsAlias = "orm_cxx_affected_rows";

auto sqlState(const soci::soci_error& error) -> std::string
{
    const auto value = error.get_sqlstate();
    if (value.size() == 5 &&
        std::ranges::all_of(value, [](char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9'); }))
        return value;
    return {};
}

auto utf16(std::string_view value) -> std::vector<SQLWCHAR>
{
    binding::validateStringLength(value, (std::numeric_limits<std::size_t>::max)());
    try
    {
        const auto text = soci::details::utf8_to_utf16(value.data(), value.size());
        return {text.begin(), text.end()};
    }
    catch (const soci::soci_error&)
    {
        throw ConversionError{"A SQL Server value contains invalid UTF-8"};
    }
}

auto utf8(const std::u16string& value) -> std::string
{
    try
    {
        soci::details::ensure_valid_utf16(value);
        return soci::details::utf16_to_utf8(value);
    }
    catch (const soci::soci_error&)
    {
        throw ConversionError{"A SQL Server result contains invalid UTF-16"};
    }
}

auto connectionHandle(soci::session& session) -> SQLHDBC
{
    auto* backend = dynamic_cast<soci::odbc_session_backend*>(session.get_backend());
    if (backend == nullptr)
        throw DatabaseError{DatabaseErrorCode::Connection, BackendType::SqlServer, "connect",
                            "SQL Server requires a SOCI ODBC connection"};
    return backend->hdbc_;
}

class StatementHandle
{
    SQLHSTMT handle{};

public:
    explicit StatementHandle(soci::session& session)
    {
        const auto connection = connectionHandle(session);
        if (!SQL_SUCCEEDED(SQLAllocHandle(SQL_HANDLE_STMT, connection, &handle)))
            throw soci::odbc_soci_error{SQL_HANDLE_DBC, connection, "allocating SQL Server statement"};
    }

    StatementHandle(const StatementHandle&) = delete;
    auto operator=(const StatementHandle&) -> StatementHandle& = delete;

    ~StatementHandle()
    {
        SQLFreeHandle(SQL_HANDLE_STMT, handle);
    }

    operator SQLHSTMT() const noexcept
    {
        return handle;
    }
};

auto markerCharacter(char ch) noexcept -> bool
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
}

auto quotedEnd(std::string_view sql, std::size_t begin, char delimiter) -> std::size_t
{
    for (auto index = begin + 1; index < sql.size(); ++index)
    {
        if (sql[index] != delimiter)
            continue;
        if (index + 1 == sql.size() || sql[index + 1] != delimiter)
            return index + 1;
        ++index;
    }
    return sql.size();
}

auto commentEnd(std::string_view sql, std::size_t begin) -> std::size_t
{
    std::size_t depth = 1;
    for (auto index = begin + 2; index + 1 < sql.size(); ++index)
    {
        const auto pair = sql.substr(index, 2);
        if (pair == "/*")
        {
            ++depth;
            ++index;
        }
        else if (pair == "*/")
        {
            if (--depth == 0)
                return index + 2;
            ++index;
        }
    }
    return sql.size();
}

struct ParsedStatement
{
    std::string sql;
    std::vector<std::string> names;
};

auto parseStatement(std::string_view sql) -> ParsedStatement
{
    if (sql.find('\0') != std::string_view::npos)
        throw ConversionError{"SQL Server statement text contains a NUL"};
    ParsedStatement result;
    result.sql.reserve(sql.size());
    for (std::size_t index = 0; index < sql.size();)
    {
        const char ch = sql[index];
        const auto next = sql.substr(index, 2);
        auto end = index + 1;
        if (ch == '[' || ch == '\'' || ch == '"')
            end = quotedEnd(sql, index, ch == '[' ? ']' : ch);
        else if (next == "/*")
            end = commentEnd(sql, index);
        else if (next == "--")
            end = (std::min)(sql.find_first_of("\r\n", index + 2), sql.size());
        else if (next == "::")
            end = index + 2;
        else if (ch == ':' && end < sql.size() && markerCharacter(sql[end]))
        {
            while (end < sql.size() && markerCharacter(sql[end]))
                ++end;
            result.names.emplace_back(sql.substr(index + 1, end - index - 1));
            result.sql += '?';
            index = end;
            continue;
        }
        result.sql += sql.substr(index, end - index);
        index = end;
    }
    return result;
}

struct Parameter
{
    using Storage = std::variant<SQLINTEGER, SQLBIGINT, SQLDOUBLE, std::vector<SQLWCHAR>>;
    Storage data;
    SQLSMALLINT cType;
    SQLSMALLINT sqlType;
    SQLULEN columnSize;
    SQLLEN bufferLength;
    SQLLEN indicator;
};

auto makeParameter(const BoundValue& value) -> Parameter
{
    if (value.logicalType == ColumnType::String)
    {
        auto text = value.value ? utf16(std::get<std::string>(*value.value)) : std::vector<SQLWCHAR>{};
        const auto size = text.size();
        constexpr auto maxValueBytes = static_cast<std::size_t>((std::numeric_limits<std::int32_t>::max)());
        constexpr auto maxBufferBytes = static_cast<std::size_t>((std::numeric_limits<SQLLEN>::max)());
        if (size > maxValueBytes / sizeof(SQLWCHAR) || size >= maxBufferBytes / sizeof(SQLWCHAR))
            throw ConversionError{"The SQL Server text value is too long"};
        text.push_back(0);
        // SQL_WVARCHAR takes UTF-16 units. Zero selects nvarchar(max).
        const auto columnSize = static_cast<SQLULEN>(size > 4000 ? 0 : (std::max)(std::size_t{1}, size));
        return {std::move(text),
                SQL_C_WCHAR,
                SQL_WVARCHAR,
                columnSize,
                static_cast<SQLLEN>((size + 1) * sizeof(SQLWCHAR)),
                value.isNull() ? SQL_NULL_DATA : static_cast<SQLLEN>(size * sizeof(SQLWCHAR))};
    }

    if (value.logicalType == ColumnType::Float || value.logicalType == ColumnType::Double)
    {
        const auto n = value.value ? std::get<double>(*value.value) : 0.0;
        return {n, SQL_C_DOUBLE, SQL_DOUBLE, 0, sizeof(n), value.isNull() ? SQL_NULL_DATA : 0};
    }

    if (value.logicalType == ColumnType::LongLong || value.logicalType == ColumnType::UnsignedInt ||
        value.logicalType == ColumnType::UnsignedLongLong)
    {
        long long n{};
        if (value.value)
        {
            if (value.logicalType == ColumnType::LongLong)
                n = std::get<long long>(*value.value);
            else
            {
                const auto unsignedValue = std::get<unsigned long long>(*value.value);
                if (unsignedValue > static_cast<unsigned long long>((std::numeric_limits<long long>::max)()))
                    throw ConversionError{"The SQL Server unsigned value exceeds BIGINT"};
                n = static_cast<long long>(unsignedValue);
            }
        }
        return {static_cast<SQLBIGINT>(n),         SQL_C_SBIGINT, SQL_BIGINT, 19, sizeof(SQLBIGINT),
                value.isNull() ? SQL_NULL_DATA : 0};
    }

    SQLSMALLINT sqlType{};
    using enum ColumnType;
    switch (value.logicalType)
    {
    case Bool:
        sqlType = SQL_BIT;
        break;
    case UnsignedChar:
        sqlType = SQL_TINYINT;
        break;
    case Char:
    case Short:
        sqlType = SQL_SMALLINT;
        break;
    case UnsignedShort:
    case Int:
        sqlType = SQL_INTEGER;
        break;
    default:
        throw ConversionError{"SQL Server cannot exchange the requested logical type"};
    }
    const auto n = value.value ? std::get<int>(*value.value) : 0;
    return {static_cast<SQLINTEGER>(n),        SQL_C_SLONG, sqlType, 0, sizeof(SQLINTEGER),
            value.isNull() ? SQL_NULL_DATA : 0};
}

class SqlServerStatement final : public BackendStatement
{
    std::vector<std::string> names;
    std::vector<bool> bound;
    std::vector<std::unique_ptr<Parameter>> parameters;
    StatementHandle handle;

    auto check(SQLRETURN status, const char* operation) const -> void
    {
        if (!SQL_SUCCEEDED(status))
            throw soci::odbc_soci_error{SQL_HANDLE_STMT, handle, operation};
    }

    auto nextResult() -> bool
    {
        const auto status = SQLMoreResults(handle);
        if (status == SQL_NO_DATA)
            return false;
        check(status, "reading SQL Server results");
        return true;
    }

    template <typename T>
    auto readScalar(SQLUSMALLINT column, SQLSMALLINT type) -> std::optional<T>
    {
        T value{};
        SQLLEN size{};
        const auto status = SQLGetData(handle, column, type, &value, sizeof(value), &size);
        check(status, "reading SQL Server scalar value");
        if (size == SQL_NULL_DATA)
            return std::nullopt;
        if (status != SQL_SUCCESS || size != static_cast<SQLLEN>(sizeof(value)))
            throw ConversionError{"A SQL Server scalar result was truncated"};
        return value;
    }

    auto readText(SQLUSMALLINT column) -> std::optional<Value>
    {
        std::u16string result;
        std::array<SQLWCHAR, 4096> chunk{};
        constexpr auto payloadUnits = chunk.size() - 1;
        constexpr auto payloadBytes = static_cast<SQLLEN>(payloadUnits * sizeof(SQLWCHAR));
        constexpr SQLWCHAR unwritten = 0xFFFF;
        for (;;)
        {
            chunk.fill(unwritten);
            SQLLEN size{};
            const auto status = SQLGetData(handle, column, SQL_C_WCHAR, chunk.data(), sizeof(chunk), &size);
            check(status, "reading SQL Server text value");
            if (size == SQL_NULL_DATA)
                return std::nullopt;
            if (status == SQL_SUCCESS)
            {
                if (size < 0 || size > payloadBytes || size % static_cast<SQLLEN>(sizeof(SQLWCHAR)) != 0)
                    throw ConversionError{"SQL Server returned an invalid UTF-16 result length"};
                const auto units = size / static_cast<SQLLEN>(sizeof(SQLWCHAR));
                result.append(chunk.begin(), chunk.begin() + units);
                return Value{utf8(result)};
            }
            const soci::odbc_soci_error error{SQL_HANDLE_STMT, handle, "reading another SQL Server text chunk"};
            if (sqlState(error) != "01004" || (size != SQL_NO_TOTAL && size <= payloadBytes))
                throw error;
            // Look for the trailing terminator from the end of the written prefix. A driver may
            // stop before a surrogate pair, and an earlier NUL can belong to the value itself.
            const auto end =
                std::find_if(chunk.rbegin(), chunk.rend(), [](SQLWCHAR ch) { return ch != unwritten; }).base();
            if (end == chunk.begin() || end == chunk.begin() + 1 || *(end - 1) != 0)
                throw ConversionError{"SQL Server returned an incomplete UTF-16 text chunk"};
            result.append(chunk.begin(), end - 1);
        }
    }

public:
    SqlServerStatement(soci::session& session, std::string_view sql, bool countRows) : handle{session}
    {
        auto parsed = parseStatement(sql);
        if (parsed.names.size() > maxBindParameters)
            throw DatabaseError{DatabaseErrorCode::UnsupportedFeature, BackendType::SqlServer, "bind parameter",
                                "The statement exceeds the SQL Server bind-parameter limit"};
        if (countRows)
            parsed.sql += "\n; SELECT ROWCOUNT_BIG() AS " + std::string{affectedRowsAlias};
        names = std::move(parsed.names);
        bound.resize(names.size());
        auto text = utf16(parsed.sql);
        if (text.size() > static_cast<std::size_t>((std::numeric_limits<SQLINTEGER>::max)()))
            throw ConversionError{"The SQL Server statement is too long"};
        const auto length = static_cast<SQLINTEGER>(text.size());
        text.push_back(0);
        check(SQLPrepareW(handle, text.data(), length), "preparing SQL Server statement");
    }

    auto bind(std::string_view name, const BoundValue& value) -> void override
    {
        if (std::ranges::find(names, name) == names.end())
            return;
        parameters.push_back(std::make_unique<Parameter>(makeParameter(value)));
        auto& parameter = *parameters.back();
        auto* data = std::visit(
            [](auto& value) -> SQLPOINTER
            {
                if constexpr (requires { value.data(); })
                    return value.data();
                else
                    return &value;
            },
            parameter.data);
        for (std::size_t index = 0; index < names.size(); ++index)
        {
            if (names[index] != name)
                continue;
            if (bound[index])
                throw ConversionError{"A SQL Server statement parameter has multiple values"};
            check(SQLBindParameter(handle, static_cast<SQLUSMALLINT>(index + 1), SQL_PARAM_INPUT, parameter.cType,
                                   parameter.sqlType, parameter.columnSize, 0, data, parameter.bufferLength,
                                   &parameter.indicator),
                  "binding SQL Server statement parameter");
            bound[index] = true;
        }
    }

    auto execute() -> void override
    {
        if (std::ranges::find(bound, false) != bound.end())
            throw ConversionError{"A SQL Server statement parameter is missing a value"};
        const auto status = SQLExecute(handle);
        if (status != SQL_NO_DATA)
            check(status, "executing SQL Server statement");
    }

    auto fetch() -> bool override
    {
        const auto status = SQLFetch(handle);
        if (status == SQL_NO_DATA)
            return false;
        check(status, "fetching SQL Server row");
        return true;
    }

    auto readColumn(std::size_t index, ColumnType type) -> std::optional<Value> override
    {
        const auto column = static_cast<SQLUSMALLINT>(index + 1);
        const auto read = [&]<typename CppType, typename OdbcType>(SQLSMALLINT cType) -> std::optional<Value>
        {
            const auto value = readScalar<OdbcType>(column, cType);
            if (!value)
                return std::nullopt;
            return Value{static_cast<CppType>(*value)};
        };
        using enum ColumnType;
        switch (type)
        {
        case String:
            return readText(column);
        case Float:
        case Double:
            return read.template operator()<double, SQLDOUBLE>(SQL_C_DOUBLE);
        case LongLong:
        case UnsignedInt:
        case UnsignedLongLong:
            return read.template operator()<long long, SQLBIGINT>(SQL_C_SBIGINT);
        case Bool:
        case Char:
        case UnsignedChar:
        case Short:
        case UnsignedShort:
        case Int:
            return read.template operator()<int, SQLINTEGER>(SQL_C_SLONG);
        default:
            throw ConversionError{"SQL Server cannot read the requested logical type"};
        }
    }

    auto finish() -> void override
    {
        while (nextResult())
        {
            // Discard ancillary result sets but propagate driver errors.
        }
    }

    auto affectedRows() -> std::size_t override
    {
        std::optional<SQLBIGINT> count;
        do
        {
            SQLSMALLINT columns{};
            check(SQLNumResultCols(handle, &columns), "reading SQL Server mutation result columns");
            if (columns != 1)
                continue;
            std::array<SQLCHAR, 64> name{};
            SQLSMALLINT length{};
            check(SQLDescribeColA(handle, 1, name.data(), static_cast<SQLSMALLINT>(name.size()), &length, nullptr,
                                  nullptr, nullptr, nullptr),
                  "identifying SQL Server mutation result");
            if (length != static_cast<SQLSMALLINT>(affectedRowsAlias.size()) ||
                std::string_view{reinterpret_cast<const char*>(name.data()), affectedRowsAlias.size()} !=
                    affectedRowsAlias)
                continue;
            if (count || !fetch())
                return unavailableCount();
            count = readScalar<SQLBIGINT>(1, SQL_C_SBIGINT);
            if (!count || fetch())
                return unavailableCount();
        } while (nextResult());
        if (!count || *count < 0 || !std::in_range<std::size_t>(*count))
            return unavailableCount();
        return static_cast<std::size_t>(*count);
    }

private:
    [[noreturn]] static auto unavailableCount() -> std::size_t
    {
        throw DatabaseError{DatabaseErrorCode::AffectedRowsUnavailable, BackendType::SqlServer, "read affected rows",
                            "SQL Server did not return a usable affected-row count"};
    }
};

auto quoteConnectionValue(std::string_view value) -> std::string
{
    if (value.empty() || !std::ranges::all_of(value, [](unsigned char ch) { return ch >= 32 && ch < 127; }))
        throw DatabaseError{DatabaseErrorCode::Connection, BackendType::SqlServer, "connect",
                            "SQL Server connection values must be nonempty printable ASCII"};
    std::string result{"{"};
    for (const char ch : value)
    {
        if (ch == '}')
            result += '}';
        result += ch;
    }
    result += '}';
    return result;
}

auto connectionInfo(SQLHDBC handle, SQLUSMALLINT item) -> std::string
{
    std::array<char, 256> value{};
    SQLSMALLINT length{};
    const auto status = SQLGetInfoA(handle, item, value.data(), static_cast<SQLSMALLINT>(value.size()), &length);
    if (!SQL_SUCCEEDED(status))
        throw soci::odbc_soci_error{SQL_HANDLE_DBC, handle, "reading SQL Server connection information"};
    if (length <= 0 || static_cast<std::size_t>(length) >= value.size())
        throw DatabaseError{DatabaseErrorCode::Connection, BackendType::SqlServer, "connect",
                            "SQL Server driver or server version is unavailable"};
    return {value.data(), static_cast<std::size_t>(length)};
}

class SqlServerRuntime final : public BackendRuntime
{
public:
    auto open(soci::session& session, ConnectionConfigView view) const -> void override
    {
        const auto& config = view.get<SqlServerConfig>();
        if (config.host.empty() || config.port == 0)
            throw DatabaseError{DatabaseErrorCode::Connection, BackendType::SqlServer, "connect",
                                "SQL Server requires a TCP host and port"};
        auto connection = "Driver={ODBC Driver 18 for SQL Server};Server=" +
                          quoteConnectionValue("tcp:" + config.host + "," + std::to_string(config.port));
        connection += ";Database=" + quoteConnectionValue(config.database);
        connection += ";UID=" + quoteConnectionValue(config.user);
        connection += ";PWD=" + quoteConnectionValue(config.password);
        connection += ";Authentication=SqlPassword;Encrypt=yes;ConnectRetryCount=0;MARS_Connection=no;";
        connection += config.trustServerCertificate ? "TrustServerCertificate=yes;" : "TrustServerCertificate=no;";
        if (connection.size() > static_cast<std::size_t>((std::numeric_limits<SQLSMALLINT>::max)()))
            throw DatabaseError{DatabaseErrorCode::Connection, BackendType::SqlServer, "connect",
                                "The SQL Server connection information is too long"};
        soci::connection_parameters parameters{soci::odbc, connection};
        parameters.set_option(soci::odbc_option_driver_complete, std::to_string(SQL_DRIVER_NOPROMPT));
        session.open(parameters);
    }

    auto onConnect(soci::session& session) const -> void override
    {
        const auto handle = connectionHandle(session);
        if (connectionInfo(handle, SQL_DBMS_NAME) != "Microsoft SQL Server" ||
            !connectionInfo(handle, SQL_DBMS_VER).starts_with("16.") ||
            !connectionInfo(handle, SQL_DRIVER_VER).starts_with("18."))
            throw DatabaseError{DatabaseErrorCode::UnsupportedBackend, BackendType::SqlServer, "connect",
                                "The backend requires SQL Server 2022 and Microsoft ODBC Driver 18"};
        int defaultSchemaIsDbo{};
        session << "SELECT CASE WHEN SCHEMA_NAME() = N'dbo' THEN 1 ELSE 0 END", soci::into(defaultSchemaIsDbo);
        if (defaultSchemaIsDbo != 1)
            throw DatabaseError{DatabaseErrorCode::Connection, BackendType::SqlServer, "connect",
                                "The SQL Server login must use the dbo default schema"};
        SqlServerStatement settings{session,
                                    "SET ANSI_NULL_DFLT_ON ON; SET ANSI_WARNINGS ON; SET QUOTED_IDENTIFIER ON; "
                                    "SET XACT_ABORT ON; SET NOCOUNT OFF",
                                    false};
        settings.execute();
        settings.finish();
    }

    auto tableExists(soci::session& session, std::string_view name) const -> bool override
    {
        SqlServerStatement statement{session,
                                     "SELECT COUNT_BIG(*) FROM sys.tables AS t JOIN sys.schemas AS s "
                                     "ON s.schema_id = t.schema_id WHERE s.name = N'dbo' AND t.name = :table_name",
                                     false};
        statement.bind("table_name", {.logicalType = ColumnType::String, .value = Value{std::string{name}}});
        statement.execute();
        const auto count = statement.fetch() ? statement.readColumn(0, ColumnType::LongLong) : std::nullopt;
        statement.finish();
        return count && std::get<long long>(*count) > 0;
    }

    auto limits(soci::session&) const -> BackendRuntimeLimits override
    {
        return {.maxBindParameters = maxBindParameters,
                .maxIndexBytes = maxPrimaryKeyBytes,
                .maxIndexColumns = maxPrimaryKeyColumns};
    }

    auto normalizeAffectedRows(long long affectedRows) const -> std::size_t override
    {
        if (!std::in_range<std::size_t>(affectedRows))
            throw DatabaseError{DatabaseErrorCode::AffectedRowsUnavailable, BackendType::SqlServer,
                                "read affected rows", "SQL Server did not return a usable affected-row count"};
        return static_cast<std::size_t>(affectedRows);
    }

    auto statementErrorInvalidatesTransaction(const soci::soci_error&) const noexcept -> bool override
    {
        // SET XACT_ABORT ON can roll back the transaction at the server.
        return true;
    }

    auto bind(soci::values& values, std::string_view name, const BoundValue& value) const -> void override
    {
        // Native statements take the value before the ordinary SOCI exchange path. This remains
        // the canonical SOCI representation for code assembling model values for export.
        binding::bindBoundValue(values, name, value);
    }

    auto usesNativeStatements() const noexcept -> bool override
    {
        return true;
    }

    auto prepareNativeStatement(soci::session& session, std::string_view sql,
                                bool countRows) const -> std::unique_ptr<BackendStatement> override
    {
        return std::make_unique<SqlServerStatement>(session, sql, countRows);
    }

    auto translateError(const soci::soci_error& error, DatabaseErrorCode fallback,
                        std::string_view operation) const -> DatabaseError override
    {
        const auto state = sqlState(error);
        const auto native = error.get_backend_error_code();
        auto code = fallback;
        if (state.starts_with("08") || state == "28000")
            code = DatabaseErrorCode::Connection;
        else if (state.starts_with("23"))
            code = DatabaseErrorCode::Constraint;
        else if (state.starts_with("22") || state == "01004" || state == "01S07")
            code = DatabaseErrorCode::Conversion;
        else if (state.starts_with("25") || state.starts_with("40") || native == 1205 || native == 1222)
            code = DatabaseErrorCode::Transaction;

        std::optional<std::string> reported;
        if (!state.empty())
            reported = state;
        if (native != 0)
            reported = (reported ? *reported + ":" : std::string{}) + std::to_string(native);
        std::string message{"SQL Server operation failed"};
        if (reported)
            message += " (" + *reported + ")";
        return {code, BackendType::SqlServer, std::string{operation}, std::move(message), std::move(reported)};
    }
};
} // namespace

auto sqlServerRuntime() noexcept -> const BackendRuntime&
{
    static const SqlServerRuntime runtime;
    return runtime;
}
} // namespace orm::db::sqlserver
