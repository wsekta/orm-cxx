#pragma once

#include "tests/database/postgresql/PostgresqlTestSchema.hpp"

namespace orm::test::fixtures
{
class SqlServerTestDatabase
{
public:
    explicit SqlServerTestDatabase(SqlServerConfig config)
        : name{postgresql_test::generateSchemaName()}, selected{config}
    {
        if (not postgresql_test::isSafeSchemaName(name))
            throw std::logic_error{"Unsafe SQL Server test database name"};
        selected.database = name;
        config.database = "master";
        open(adminSession, config);
        adminSession << "CREATE DATABASE [" + name + "] COLLATE Latin1_General_100_CI_AS_SC";
        active = true;
    }

    SqlServerTestDatabase(const SqlServerTestDatabase&) = delete;
    auto operator=(const SqlServerTestDatabase&) -> SqlServerTestDatabase& = delete;

    ~SqlServerTestDatabase()
    {
        try
        {
            drop();
        }
        catch (...)
        {
        }
    }

    [[nodiscard]] auto connectionConfig() const -> const SqlServerConfig&
    {
        return selected;
    }

    static auto open(soci::session& session, const SqlServerConfig& config) -> void
    {
        const db::CommandGeneratorFactory factory;
        factory.getBackend(db::BackendType::SqlServer).runtime().open(session, db::ConnectionConfigView{config});
    }

    auto drop() -> void
    {
        if (active)
        {
            adminSession << "DROP DATABASE [" + name + "]";
            active = false;
            adminSession.close();
        }
    }

private:
    std::string name;
    SqlServerConfig selected;
    soci::session adminSession;
    bool active = false;
};
}
