#pragma once

#include <mutex>
#include <string>

#include "sqlite.hpp"
#include "task_repository.hpp"

// TaskRepository backed by a single SQLite database file.
//
// Thread safety: one connection, guarded by a mutex, so requests from
// cpp-httplib's thread pool run one database operation at a time. WAL mode lets
// other processes (the sqlite3 CLI, DB Browser for SQLite) read while the
// server writes, and the busy timeout makes a statement wait for another
// process's lock instead of failing at once.
class SqliteTaskRepository final : public TaskRepository {
public:
    static constexpr int kBusyTimeoutMs = 5000;

    // Opens or creates the database at `path`, creates the tasks table if it
    // doesn't exist, and inserts the example tasks if the table is empty.
    explicit SqliteTaskRepository(const std::string& path);

    TaskPage list(const TaskQuery& query = {}) const override;
    std::optional<Task> get(long long id) const override;
    Task create(const std::string& title) override;
    std::optional<Task> update(long long id, const std::optional<std::string>& title,
                               std::optional<bool> done) override;
    bool remove(long long id) override;
    TaskStats stats() const override;
    std::vector<Task> reset() override;

private:
    void insert_example_tasks();
    std::vector<Task> list_all_unlocked() const;

    mutable std::mutex mutex_;
    mutable sqlite::Database db_;
};
