module;

#include <algorithm>
#include <cstddef>
#include <format>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

module orm;

import :internal;

namespace orm::db::sqlserver
{
namespace
{
auto appendSeparated(std::string& list, std::string_view item, std::string_view separator) -> void
{
    if (!list.empty())
        list += separator;
    list += item;
}

auto asciiLower(char value) noexcept -> char
{
    if (value >= 'A' && value <= 'Z')
        return static_cast<char>(value + ('a' - 'A'));
    return value;
}

auto pagingCount(std::size_t count) -> std::string
{
    if (std::cmp_greater(count, std::numeric_limits<int>::max()))
        return std::format("CONVERT(bigint, {})", count);
    return std::to_string(count);
}
} // namespace

auto SqlServerDialect::quoteIdentifier(std::string_view identifier) const -> std::string
{
    constexpr std::size_t maximumLength = 128;
    if (identifier.starts_with('#'))
        throw std::invalid_argument{"SQL Server identifiers starting with '#' are reserved for temporary tables"};
    const auto supplementary = static_cast<std::size_t>(
        std::ranges::count_if(identifier, [](unsigned char ch) { return ch >= 0xf0 && ch <= 0xf4; }));
    if (identifier.empty() || supplementary > maximumLength ||
        std::ranges::any_of(identifier, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; }))
        throw std::invalid_argument{"Invalid SQL Server identifier"};
    try
    {
        binding::validateStringLength(identifier, maximumLength - supplementary);
    }
    catch (const binding::ConversionError&)
    {
        throw std::invalid_argument{"A SQL Server identifier must fit in 128 UTF-16 code units"};
    }

    std::string result{"["};
    for (const char ch : identifier)
    {
        result += ch;
        if (ch == ']')
            result += ch;
    }
    result += ']';
    return result;
}

auto SqlServerDialect::bindMarker(std::string_view logicalName) const -> std::string
{
    if (!detail::isPortableBindName(logicalName))
        throw std::invalid_argument{"SQL Server bind parameter names may contain only ASCII letters, digits, and '_'"};
    return ":" + std::string{logicalName};
}

auto SqlServerDialect::toSqlType(model::ColumnType type,
                                 std::optional<std::size_t> maxStringLength) const -> std::string
{
    return SqlServerTypeTranslator{}.toSqlType(type, maxStringLength);
}

auto SqlServerDialect::renderStringLengthConstraint(std::string_view columnName,
                                                    std::optional<std::size_t> maxStringLength) const -> std::string
{
    if (!maxStringLength)
        return {};
    // The sentinel makes LEN count trailing spaces. SC counts surrogate pairs as one character.
    return std::format(" CHECK (LEN((CONVERT(nvarchar(max), {}) + N'!') COLLATE "
                       "Latin1_General_100_CI_AS_SC) - 1 <= {})",
                       quoteIdentifier(columnName), *maxStringLength);
}

auto SqlServerDialect::renderCreateTablePrefix(std::string_view tableName, bool ifNotExists) const -> std::string
{
    const auto qualified = "[dbo]." + quoteIdentifier(tableName);
    if (!ifNotExists)
        return "CREATE TABLE " + qualified + " (";

    std::string nameLiteral;
    for (const char ch : qualified)
    {
        nameLiteral += ch;
        if (ch == '\'')
            nameLiteral += ch;
    }
    return std::format("IF OBJECT_ID(N'{}', N'U') IS NULL CREATE TABLE {} (", nameLiteral, qualified);
}

auto SqlServerDialect::renderDropTable(std::string_view tableName, bool ifExists) const -> std::string
{
    return std::format("DROP TABLE {}[dbo].{};", ifExists ? "IF EXISTS " : "", quoteIdentifier(tableName));
}

auto SqlServerDialect::renderAutoIncrementPrimaryKey(std::string_view columnName) const -> std::string
{
    return quoteIdentifier(columnName) + " INT IDENTITY(1,1) PRIMARY KEY";
}

auto SqlServerDialect::supportsPagination(const PaginationSpec& pagination) const noexcept -> bool
{
    constexpr auto maximum = std::numeric_limits<long long>::max();
    return std::cmp_less_equal(pagination.limit.value_or(0), maximum) &&
           std::cmp_less_equal(pagination.offset.value_or(0), maximum);
}

auto SqlServerDialect::renderSelectPrefix(const PaginationSpec& pagination) const -> std::string
{
    if (!pagination.limit || (pagination.offset && *pagination.limit != 0))
        return {};
    return std::format("TOP ({}) ", *pagination.limit);
}

auto SqlServerDialect::renderPagination(const PaginationSpec& pagination) const -> std::string
{
    if (!pagination.offset)
        return {};
    if (!pagination.hasOrderBy)
        throw std::invalid_argument{"SQL Server OFFSET requires ORDER BY"};
    if (pagination.limit == 0)
        return {};

    auto result = std::format(" OFFSET {} ROWS", pagingCount(*pagination.offset));
    if (pagination.limit)
        result += std::format(" FETCH NEXT {} ROWS ONLY", pagingCount(*pagination.limit));
    return result;
}

auto SqlServerDialect::renderInsertIfAbsent(const InsertIfAbsentSpec& insert) const -> std::string
{
    if (insert.columns.empty() || insert.conflictColumns.empty() ||
        insert.columns.size() != insert.valueExpressions.size())
        throw std::invalid_argument{"Invalid SQL Server insert-if-absent column counts"};

    std::string columns;
    std::string selected;
    std::string values;
    std::string predicate;
    for (std::size_t index = 0; index < insert.columns.size(); ++index)
    {
        const auto column = quoteIdentifier(insert.columns[index]);
        appendSeparated(columns, column, ", ");
        appendSeparated(selected, "src." + column, ", ");
        appendSeparated(values, insert.valueExpressions[index], ", ");
    }
    for (const auto& conflict : insert.conflictColumns)
    {
        if (std::ranges::find(insert.columns, conflict) == insert.columns.end())
            throw std::invalid_argument{"Insert-if-absent conflict columns must be inserted"};
        const auto column = quoteIdentifier(conflict);
        appendSeparated(predicate, std::format("dst.{} = src.{}", column, column), " AND ");
    }
    const auto table = "[dbo]." + quoteIdentifier(insert.tableName);
    return std::format("INSERT INTO {} ({}) SELECT {} FROM (VALUES ({})) AS src ({}) "
                       "WHERE NOT EXISTS (SELECT 1 FROM {} AS dst WITH (UPDLOCK, HOLDLOCK) WHERE {});",
                       table, columns, selected, values, columns, table, predicate);
}

auto SqlServerDialect::renderAggregate(std::string_view function, std::string_view operand,
                                       std::optional<model::ColumnType> operandType,
                                       bool projection) const -> std::string
{
    if (function == "COUNT")
        return std::format("COUNT_BIG({})", operand);

    const bool integral =
        operandType && *operandType != model::ColumnType::Float && *operandType != model::ColumnType::Double;
    if (integral && (function == "SUM" || function == "AVG"))
    {
        auto sum = std::format("SUM(CAST({} AS DECIMAL(38,0)))", operand);
        if (function == "AVG")
            return std::format("(CAST({} AS FLOAT(53)) / NULLIF(COUNT_BIG({}), 0))", sum, operand);
        if (projection)
            return std::format("CAST({} AS VARCHAR(40))", sum);
        return sum;
    }
    return std::format("{}({})", function, operand);
}

auto SqlServerDialect::indexColumnBytes(model::ColumnType type, std::size_t defaultBytes) const noexcept -> std::size_t
{
    switch (type)
    {
    case model::ColumnType::UnsignedShort:
        return 4;
    case model::ColumnType::UnsignedInt:
        return 8;
    case model::ColumnType::Float:
        return 4;
    default:
        return defaultBytes;
    }
}

auto SqlServerDialect::supportsJunctionEndpoints(std::string_view owner, std::string_view target) const noexcept -> bool
{
    return !std::ranges::equal(owner, target,
                               [](char left, char right) { return asciiLower(left) == asciiLower(right); });
}

auto SqlServerDialect::requiresCanonicalCollectionKeys() const noexcept -> bool
{
    return true;
}
} // namespace orm::db::sqlserver
