#include <chrono>
#include <exception>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

import orm;

struct Event
{
    int id;
};

using AppSchema = orm::Schema<Event>;

struct TemporaryDirectory
{
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("orm-cxx-threading-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    TemporaryDirectory()
    {
        if (!std::filesystem::create_directory(path))
            throw std::runtime_error{"Temporary directory already exists"};
    }

    ~TemporaryDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

auto readEvents(const orm::SqliteConfig& config) -> std::vector<Event>
{
    orm::Database database{config};
    auto context = database.orm<AppSchema>();
    auto transaction = database.scopedTransaction();
    orm::Query<Event> query;
    auto events = context.select(query);
    transaction.commit();
    return events;
}

int main()
try
{
    const TemporaryDirectory directory;
    const orm::SqliteConfig config{.database = directory.path / "events.sqlite"};
    {
        orm::Database database{config};
        database.orm<AppSchema>().createTable<Event>();
    }

    auto writer = std::async(std::launch::async,
                             [&config]
                             {
                                 orm::Database database{config};
                                 auto context = database.orm<AppSchema>();
                                 auto transaction = database.scopedTransaction();
                                 context.insert(Event{1});

                                 // The reader completes its own transaction before the writer commits.
                                 auto reader = std::async(std::launch::async, [&config] { return readEvents(config); });
                                 if (!reader.get().empty())
                                     throw std::runtime_error{"Reader saw an uncommitted event"};

                                 transaction.commit();
                             });
    writer.get();

    const auto events = readEvents(config);
    if (events.size() != 1 || events.front().id != 1)
        throw std::runtime_error{"Expected one committed event"};
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
