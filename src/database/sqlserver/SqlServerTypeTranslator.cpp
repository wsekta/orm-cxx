module;

#include <cstddef>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>

module orm;

import :internal;

namespace orm::db::sqlserver
{
auto SqlServerTypeTranslator::toSqlType(model::ColumnType type,
                                        std::optional<std::size_t> maxStringLength) const -> std::string
{
    using enum model::ColumnType;
    switch (type)
    {
    case Bool:
        return "BIT";
    case UnsignedChar:
        return "TINYINT";
    case Char:
    case Short:
        return "SMALLINT";
    case UnsignedShort:
    case Int:
        return "INT";
    case UnsignedInt:
    case LongLong:
    case UnsignedLongLong:
        return "BIGINT";
    case Float:
        return "REAL";
    case Double:
        return "FLOAT(53)";
    case String:
        // A Unicode code point can use two UTF-16 code units in SQL Server.
        if (maxStringLength && *maxStringLength <= 2000)
            return std::format("NVARCHAR({})", *maxStringLength * 2);
        return "NVARCHAR(MAX)";
    default:
        throw std::invalid_argument{"The column type is not supported by SQL Server"};
    }
}
} // namespace orm::db::sqlserver
