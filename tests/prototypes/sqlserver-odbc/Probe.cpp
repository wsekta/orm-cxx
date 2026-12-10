#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <soci/odbc/soci-odbc.h>
#include <soci/soci-unicode.h>
#include <soci/soci.h>
#include <soci/version.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
static_assert(SOCI_VERSION == 400104, "The probe verifies SOCI 4.1.4.");

class ProbeFailure : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

auto require(bool condition, std::string_view message) -> void
{
    if (!condition)
        throw ProbeFailure{std::string{message}};
}

auto requiredEnvironment(const char* name) -> std::string
{
    const auto* value = std::getenv(name);
    if (value == nullptr || *value == '\0')
        throw ProbeFailure{std::string{"Missing environment variable "} + name};
    return value;
}

auto readPort() -> unsigned int
{
    const auto* value = std::getenv("ORM_CXX_SQLSERVER_PORT");
    if (value == nullptr)
        return 1433;
    const std::string_view text{value};
    unsigned int port{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), port);
    require(error == std::errc{} && end == text.data() + text.size() && port > 0 && port <= 65535,
            "ORM_CXX_SQLSERVER_PORT must contain a TCP port from 1 through 65535");
    return port;
}

auto quoteConnectionValue(std::string_view value) -> std::string
{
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

class ProbeConnection
{
public:
    ProbeConnection()
    {
        const auto host = requiredEnvironment("ORM_CXX_SQLSERVER_HOST");
        const auto database = requiredEnvironment("ORM_CXX_SQLSERVER_DATABASE");
        const auto user = requiredEnvironment("ORM_CXX_SQLSERVER_USER");
        const auto password = requiredEnvironment("ORM_CXX_SQLSERVER_PASSWORD");
        connection = "Driver={ODBC Driver 18 for SQL Server};Server=";
        connection += quoteConnectionValue("tcp:" + host + "," + std::to_string(readPort()));
        connection += ";Database=" + quoteConnectionValue(database);
        connection += ";UID=" + quoteConnectionValue(user);
        connection += ";PWD=" + quoteConnectionValue(password);
        connection += ";Authentication=SqlPassword;Encrypt=yes;ConnectRetryCount=0;MARS_Connection=no;";
    }

    // The test service uses its generated certificate on loopback. The second probe checks certificate validation.
    auto open(soci::session& session, bool trustTestCertificate = true) const -> void
    {
        auto text = connection;
        text += trustTestCertificate ? "TrustServerCertificate=yes;" : "TrustServerCertificate=no;";
        require(text.size() <= static_cast<std::size_t>((std::numeric_limits<SQLSMALLINT>::max)()),
                "The ODBC connection string exceeds its representable length");
        soci::connection_parameters parameters{soci::odbc, text};
        parameters.set_option(soci::odbc_option_driver_complete, std::to_string(SQL_DRIVER_NOPROMPT));
        session.open(parameters);
    }

private:
    std::string connection;
};

auto sqlState(const soci::soci_error& error) -> std::string
{
    const auto value = error.get_sqlstate();
    if (value.size() == 5 &&
        std::ranges::all_of(value, [](char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9'); }))
    {
        return value;
    }
    return "unavailable";
}

class ProbeRunner
{
public:
    template <typename Fn>
    auto run(std::string_view name, Fn body) -> void
    {
        try
        {
            body();
            std::cout << "PASS " << name << '\n';
        }
        catch (const ProbeFailure& error)
        {
            ++failures;
            std::cout << "FAIL " << name << " (" << error.what() << ")\n";
        }
        catch (const soci::soci_error& error)
        {
            ++failures;
            // SOCI diagnostics may contain SQL text, data values or connection details.
            std::cout << "FAIL " << name << " (SQLSTATE " << sqlState(error) << ", native code "
                      << error.get_backend_error_code() << ")\n";
        }
        catch (const std::exception&)
        {
            ++failures;
            std::cout << "FAIL " << name << " (unexpected exception)\n";
        }
    }

    [[nodiscard]] auto exitCode() const -> int
    {
        return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }

private:
    unsigned int failures = 0;
};

auto serverInfo(soci::session& session, SQLUSMALLINT item) -> std::string
{
    auto* backend = dynamic_cast<soci::odbc_session_backend*>(session.get_backend());
    require(backend != nullptr, "SOCI did not select its ODBC backend");
    std::array<char, 256> buffer{};
    SQLSMALLINT length{};
    const auto status =
        SQLGetInfo(backend->hdbc_, item, buffer.data(), static_cast<SQLSMALLINT>(buffer.size()), &length);
    require(status == SQL_SUCCESS && length > 0 && static_cast<std::size_t>(length) < buffer.size(),
            "SQLGetInfo did not return a usable driver or server version");
    return {buffer.data(), static_cast<std::size_t>(length)};
}

auto verifyEncryptedConnection(const ProbeConnection& connection) -> void
{
    soci::session session;
    connection.open(session);
    const auto driverVersion = serverInfo(session, SQL_DRIVER_VER);
    const auto serverVersion = serverInfo(session, SQL_DBMS_VER);
    require(serverInfo(session, SQL_DBMS_NAME) == "Microsoft SQL Server", "Unexpected database engine");
    require(driverVersion.starts_with("18."), "Expected Microsoft ODBC Driver 18");
    require(serverVersion.starts_with("16."), "Expected SQL Server 2022");
    std::string encrypted;
    session << "SELECT encrypt_option FROM sys.dm_exec_connections WHERE session_id = @@SPID", soci::into(encrypted);
    require(encrypted == "TRUE", "The driver session is not encrypted");
    std::cout << "SOCI 4.1.4, ODBC driver " << driverVersion << ", SQL Server " << serverVersion << '\n';
}

auto verifyUntrustedCertificate(const ProbeConnection& connection) -> void
{
    soci::session session;
    try
    {
        connection.open(session, false);
    }
    catch (const soci::soci_error& error)
    {
        require(sqlState(error) == "08001", "The untrusted certificate did not cause an ODBC connection rejection");
        return;
    }
    throw ProbeFailure{"The driver accepted the untrusted test certificate"};
}

class ProbeTable
{
public:
    ProbeTable(soci::session& sessionInit, std::string_view columns)
        : session{sessionInit},
          name{"orm_odbc_probe_" +
               std::to_string(static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()))}
    {
        session << "CREATE TABLE " + qualifiedName() + " (" + std::string{columns} + ")";
    }

    ProbeTable(const ProbeTable&) = delete;
    auto operator=(const ProbeTable&) -> ProbeTable& = delete;

    ~ProbeTable()
    {
        try
        {
            session << "DROP TABLE " + qualifiedName();
        }
        catch (const std::exception&)
        {
            // A failed probe can leave its connection unusable. CI destroys the isolated database.
        }
    }

    [[nodiscard]] auto qualifiedName() const -> std::string
    {
        return "dbo." + name;
    }

private:
    soci::session& session;
    std::string name;
};

enum class WideBinding
{
    Soci,
    Odbc
};

auto insertWideText(soci::session& session, const std::string& sql, const std::wstring& text) -> void
{
    const auto utf16 = soci::details::wide_to_utf16(text);
    std::vector<SQLWCHAR> buffer(utf16.begin(), utf16.end());
    buffer.push_back(0);
    auto byteLength = static_cast<SQLLEN>(utf16.size() * sizeof(SQLWCHAR));
    const auto bufferLength = static_cast<SQLLEN>(buffer.size() * sizeof(SQLWCHAR));

    // SQL Server expects a UTF-16 code-unit count for SQL_WVARCHAR. The SOCI scalar path passes
    // bytes including the terminator, which crosses 4000 at a 2000-unit input. Zero denotes nvarchar(max).
    const auto columnSize = static_cast<SQLULEN>(utf16.size() > 4000 ? 0 : (std::max)(std::size_t{1}, utf16.size()));
    soci::statement statement = (session.prepare << sql);
    auto* backend = dynamic_cast<soci::odbc_statement_backend*>(statement.get_backend());
    require(backend != nullptr, "SOCI did not prepare an ODBC statement");
    const auto status = SQLBindParameter(backend->hstmt_, 1, SQL_PARAM_INPUT, SQL_C_WCHAR, SQL_WVARCHAR, columnSize, 0,
                                         buffer.data(), bufferLength, &byteLength);
    if (!SQL_SUCCEEDED(status))
        throw soci::odbc_soci_error{SQL_HANDLE_STMT, backend->hstmt_, "binding wide text"};
    statement.execute(true);
}

auto verifyText(const ProbeConnection& connection, std::string_view columnType, const std::wstring& text,
                WideBinding binding = WideBinding::Odbc) -> void
{
    soci::session session;
    connection.open(session);
    const ProbeTable table{session, std::string{"text_value "} + std::string{columnType} + " NOT NULL"};
    const auto sql = "INSERT INTO " + table.qualifiedName() + " (text_value) VALUES (:text_value)";
    if (binding == WideBinding::Odbc)
    {
        insertWideText(session, sql, text);
    }
    else
    {
        soci::values values;
        values.set("text_value", text);
        session << sql, soci::use(values);
    }
    std::wstring fetched;
    session << "SELECT text_value FROM " + table.qualifiedName(), soci::into(fetched);
    require(fetched == text, "The wide string did not round-trip exactly");
}

auto observeSociWideBoundary(const ProbeConnection& connection) -> void
{
    try
    {
        verifyText(connection, "NVARCHAR(4000)", std::wstring(2000, L'x'), WideBinding::Soci);
        std::cout << "SOCI wide binding accepted 2000 UTF-16 units\n";
    }
    catch (const soci::soci_error& error)
    {
        if (sqlState(error) != "HY104")
            throw;
        std::cout << "SOCI wide binding reports HY104 at 2000 UTF-16 units\n";
    }
}

auto verifyIntegersAndNull(const ProbeConnection& connection) -> void
{
    soci::session session;
    connection.open(session);
    const ProbeTable table{
        session, "integer_value BIGINT NOT NULL, nullable_integer BIGINT NULL, nullable_text NVARCHAR(32) NULL"};
    const auto insert =
        "INSERT INTO " + table.qualifiedName() + " VALUES (:integer_value, :nullable_integer, :nullable_text)";
    const auto select = "SELECT integer_value, nullable_integer, nullable_text FROM " + table.qualifiedName();
    for (const long long value : {(std::numeric_limits<long long>::min)(), (std::numeric_limits<long long>::max)()})
    {
        soci::values parameters;
        parameters.set("integer_value", value);
        parameters.set("nullable_integer", 0LL, soci::i_null);
        parameters.set("nullable_text", std::wstring{}, soci::i_null);
        session << insert, soci::use(parameters);

        long long stored{};
        long long nullableInteger{};
        std::wstring nullableText;
        soci::indicator integerState = soci::i_ok;
        soci::indicator textState = soci::i_ok;
        session << select, soci::into(stored), soci::into(nullableInteger, integerState),
            soci::into(nullableText, textState);
        require(stored == value, "A signed BIGINT endpoint was not preserved");
        require(integerState == soci::i_null && textState == soci::i_null, "Typed NULL was not preserved");
        session << "DELETE FROM " + table.qualifiedName();
    }
}

auto countMutationRows(soci::session& session, const std::string& sql) -> long long
{
    constexpr std::string_view countAlias{"orm_cxx_affected_rows"};
    soci::statement statement = (session.prepare << (sql + "; SELECT ROWCOUNT_BIG() AS " + std::string{countAlias}));
    auto* backend = dynamic_cast<soci::odbc_statement_backend*>(statement.get_backend());
    require(backend != nullptr, "SOCI did not select its ODBC statement backend");
    const auto handle = backend->hstmt_;
    statement.execute(false);

    std::optional<long long> count;
    for (SQLRETURN result = SQL_SUCCESS; result != SQL_NO_DATA; result = SQLMoreResults(handle))
    {
        if (!SQL_SUCCEEDED(result))
            throw soci::odbc_soci_error{SQL_HANDLE_STMT, handle, "reading mutation result"};

        SQLSMALLINT columns{};
        if (!SQL_SUCCEEDED(SQLNumResultCols(handle, &columns)))
            throw soci::odbc_soci_error{SQL_HANDLE_STMT, handle, "reading mutation result columns"};
        if (columns != 1)
            continue;

        std::array<SQLCHAR, 64> name{};
        SQLSMALLINT nameLength{};
        if (!SQL_SUCCEEDED(SQLDescribeColA(handle, 1, name.data(), static_cast<SQLSMALLINT>(name.size()), &nameLength,
                                           nullptr, nullptr, nullptr, nullptr)))
            throw soci::odbc_soci_error{SQL_HANDLE_STMT, handle, "identifying mutation result"};
        if (nameLength != static_cast<SQLSMALLINT>(countAlias.size()) ||
            std::string_view{reinterpret_cast<const char*>(name.data()), countAlias.size()} != countAlias)
            continue;

        require(!count.has_value(), "The mutation returned more than one count result set");
        require(SQL_SUCCEEDED(SQLFetch(handle)), "The mutation count result did not contain a row");
        SQLBIGINT value{};
        SQLLEN indicator{};
        const auto status = SQLGetData(handle, 1, SQL_C_SBIGINT, &value, sizeof(value), &indicator);
        require(status == SQL_SUCCESS && indicator == static_cast<SQLLEN>(sizeof(value)) && value >= 0,
                "The mutation count is missing or invalid");
        require(SQLFetch(handle) == SQL_NO_DATA, "The mutation count result did not contain exactly one row");
        count = static_cast<long long>(value);
    }
    require(count.has_value(), "The mutation did not return a count result set");
    return *count;
}

auto verifyAffectedRows(const ProbeConnection& connection, bool withTrigger) -> void
{
    soci::session session;
    connection.open(session);
    session << "SET NOCOUNT OFF";
    const ProbeTable audit{session, "id INT NOT NULL"};
    const ProbeTable table{session, "id INT NOT NULL PRIMARY KEY, payload INT NOT NULL"};
    const auto name = table.qualifiedName();
    if (withTrigger)
    {
        session << "CREATE TRIGGER " + name + "_audit ON " + name +
                       " AFTER UPDATE AS BEGIN SET NOCOUNT OFF; INSERT INTO " + audit.qualifiedName() +
                       " SELECT id FROM inserted UNION ALL SELECT id FROM inserted; END";
    }
    require(countMutationRows(session, "INSERT INTO " + name + " VALUES (1, 0), (2, 0)") == 2,
            "INSERT returned an incorrect row count");
    bool duplicateRejected = false;
    try
    {
        (void)countMutationRows(session, "INSERT INTO " + name + " VALUES (1, 1)");
    }
    catch (const soci::soci_error& error)
    {
        require(sqlState(error) == "23000" && error.get_backend_error_code() == 2627,
                "A duplicate primary key did not report the expected constraint error");
        duplicateRejected = true;
    }
    require(duplicateRejected, "A duplicate primary key returned a count instead of a constraint error");
    require(countMutationRows(session, "UPDATE " + name + " SET payload = 1 WHERE id > 2") == 0,
            "An UPDATE with no matching rows did not return zero");
    if (withTrigger)
    {
        // Record stock SOCI behavior alongside the count returned by SQL Server.
        soci::statement baseline = (session.prepare << ("UPDATE " + name + " SET payload = 0"));
        baseline.execute(true);
        std::cout << "SOCI SQLRowCount for UPDATE of 2 rows with a DML trigger: " << baseline.get_affected_rows()
                  << '\n';
    }
    require(countMutationRows(session, "UPDATE " + name + " SET payload = 1") == 2,
            "UPDATE returned an incorrect row count");
    require(countMutationRows(session, "UPDATE " + name + " SET payload = 1 WHERE id = 1") == 1,
            "An UPDATE that left the value unchanged did not count the matching row");
    require(countMutationRows(session, "DELETE FROM " + name + " WHERE id = 1") == 1,
            "DELETE returned an incorrect row count");
}

auto countRows(soci::session& session, const ProbeTable& table) -> int
{
    int rows{};
    session << "SELECT COUNT(*) FROM " + table.qualifiedName(), soci::into(rows);
    return rows;
}

auto verifyTransactions(const ProbeConnection& connection) -> void
{
    soci::session session;
    soci::session observer;
    connection.open(session);
    connection.open(observer);
    const ProbeTable table{observer, "id INT NOT NULL"};
    {
        soci::transaction transaction{session};
        session << "INSERT INTO " + table.qualifiedName() + " VALUES (1)";
        transaction.rollback();
    }
    require(countRows(observer, table) == 0, "A rolled back insertion remained visible");
    {
        soci::transaction transaction{session};
        session << "INSERT INTO " + table.qualifiedName() + " VALUES (2)";
        transaction.commit();
    }
    require(countRows(observer, table) == 1, "A committed insertion was not visible to a second session");
}

auto verifyLostSession(const ProbeConnection& connection) -> void
{
    soci::session observer;
    soci::session victim;
    connection.open(observer);
    connection.open(victim);
    const ProbeTable table{observer, "id INT NOT NULL"};
    int victimId{};
    int observerId{};
    victim << "SELECT CAST(@@SPID AS INT)", soci::into(victimId);
    observer << "SELECT CAST(@@SPID AS INT)", soci::into(observerId);
    require(victimId > 0 && victimId != observerId, "The probe did not open a separate victim session");
    victim.begin();
    victim << "INSERT INTO " + table.qualifiedName() + " VALUES (1)";
    observer << "KILL " + std::to_string(victimId);

    bool disconnected = false;
    try
    {
        int value{};
        victim << "SELECT 1", soci::into(value);
    }
    catch (const soci::soci_error&)
    {
        disconnected = true;
    }
    require(disconnected, "The terminated session did not report an error");
    require(countRows(observer, table) == 0, "An uncommitted insertion survived session termination");

    soci::session replacement;
    connection.open(replacement);
    require(countRows(replacement, table) == 0, "A fresh session did not see the rolled back table state");
}

auto runProbes(const ProbeConnection& connection) -> int
{
    ProbeRunner runner;
    runner.run("Driver 18 and encrypted SQL Server 2022 session", [&] { verifyEncryptedConnection(connection); });
    runner.run("Reject the untrusted server certificate", [&] { verifyUntrustedCertificate(connection); });
    runner.run("Observe the unmodified SOCI wide-binding boundary", [&] { observeSociWideBoundary(connection); });
    runner.run("Wide Unicode with a supplementary code point",
               [&] { verifyText(connection, "NVARCHAR(32)", L"za\u017C\u00F3\u0142\u0107 \u6F22\U0001F642"); });
    runner.run("Empty wide string", [&] { verifyText(connection, "NVARCHAR(32)", L""); });
    for (const auto size : {1999, 2000, 3999, 4000})
    {
        runner.run("NVARCHAR(4000) round-trip at " + std::to_string(size) + " UTF-16 units", [&]
                   { verifyText(connection, "NVARCHAR(4000)", std::wstring(static_cast<std::size_t>(size), L'x')); });
    }
    for (const auto size : {4001, 8192, 65536})
    {
        runner.run("NVARCHAR(MAX) round-trip at " + std::to_string(size) + " UTF-16 units", [&]
                   { verifyText(connection, "NVARCHAR(MAX)", std::wstring(static_cast<std::size_t>(size), L'x')); });
    }
    runner.run("Typed NULL and signed BIGINT limits", [&] { verifyIntegersAndNull(connection); });
    runner.run("Affected rows for ordinary mutations", [&] { verifyAffectedRows(connection, false); });
    runner.run("Affected rows with a DML trigger", [&] { verifyAffectedRows(connection, true); });
    runner.run("Commit and rollback", [&] { verifyTransactions(connection); });
    runner.run("Session termination and explicit new connection", [&] { verifyLostSession(connection); });
    return runner.exitCode();
}
} // namespace

auto main() -> int
{
    try
    {
        return runProbes(ProbeConnection{});
    }
    catch (const ProbeFailure& error)
    {
        std::cerr << "FAIL configuration (" << error.what() << ")\n";
    }
    catch (const std::exception&)
    {
        std::cerr << "FAIL configuration (unexpected exception)\n";
    }
    return EXIT_FAILURE;
}
