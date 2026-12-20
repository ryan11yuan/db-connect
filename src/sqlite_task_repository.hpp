#pragma once

#include <string>

#include "sqlite.hpp"
#include "task_repository.hpp"

// TaskRepository backed by a single SQLite database file.
class SqliteTaskRepository final : public TaskRepository {
public:
    static constexpr int kBusyTimeoutMs = 5000;

    // Opens or creates the database at `path`, creates the tasks table if it
    // doesn't exist, and inserts the example tasks if the table is empty.
    explicit SqliteTaskRepository(const std::string& path);

private:
    void insert_example_tasks();

    sqlite::Database db_;
};
