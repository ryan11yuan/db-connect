#pragma once

#include <mutex>
#include <string>

#include "postgres.hpp"
#include "task_repository.hpp"

// TaskRepository backed by a PostgreSQL database. The tasks table must already
// exist (db/init.sql); this class only reads and writes rows.
//
// Thread safety: one connection, guarded by a mutex, so requests from
// cpp-httplib's thread pool run one database operation at a time (a libpq
// connection must not be used by two threads at once). That is the same model
// as the SQLite version. A connection pool would let requests run in parallel,
// but this API doesn't need that yet.
class PostgresTaskRepository final : public TaskRepository {
public:
    // Connects using a libpq connection string (e.g. the DATABASE_URL from
    // .env) and inserts the example tasks if the table is empty. Throws
    // pg::Error if the server is unreachable or the tasks table is missing.
    explicit PostgresTaskRepository(const std::string& conninfo);

    TaskPage list(const TaskQuery& query = {}) const override;
    std::optional<Task> get(long long id) const override;
    Task create(const std::string& title) override;
    std::optional<Task> update(long long id, const std::optional<std::string>& title,
                               std::optional<bool> done) override;
    bool remove(long long id) override;
    TaskStats stats() const override;
    std::vector<Task> reset() override;

    // "user@host:port/dbname", for the startup log line. No password.
    std::string describe() const;

private:
    void insert_example_tasks();
    std::vector<Task> list_all_unlocked() const;

    mutable std::mutex mutex_;
    mutable pg::Connection conn_;
};
