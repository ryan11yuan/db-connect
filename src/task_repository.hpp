#pragma once

// Storage-agnostic task model and the TaskRepository interface. The HTTP layer
// (api.cpp) only knows about this file, so the storage behind it can be swapped
// (SQLite today; PostgreSQL or a key-value store later) without touching the
// handlers.

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

struct Task {
    long long id = 0;
    std::string title;
    bool done = false;
    std::string created_at;  // ISO 8601 UTC, e.g. "2026-12-18T13:05:42Z"
    std::string updated_at;
};

void to_json(nlohmann::ordered_json& j, const Task& task);

// Columns GET /tasks may be sorted by. An enum, not a string, so no
// user-supplied text can ever reach an ORDER BY clause.
enum class SortField { Id, Title, Done, CreatedAt, UpdatedAt };

struct TaskSort {
    SortField field = SortField::Id;
    bool descending = false;
};

// Filters, sorting and pagination for GET /tasks. Filters are applied first,
// then the sort, then offset/limit.
struct TaskQuery {
    std::optional<bool> done;           // only tasks with this done value
    std::optional<std::string> search;  // case-insensitive substring of title
    TaskSort sort;
    std::size_t offset = 0;
    std::optional<std::size_t> limit;
};

struct TaskPage {
    std::vector<Task> items;  // the requested page
    std::size_t total = 0;    // number of tasks matching the filters, before pagination
};

struct TaskStats {
    std::size_t total = 0;
    std::size_t done = 0;
    std::size_t open = 0;
};

// Every implementation must be safe to call from several threads at once:
// cpp-httplib serves requests from a thread pool.
class TaskRepository {
public:
    virtual ~TaskRepository() = default;

    virtual TaskPage list(const TaskQuery& query = {}) const = 0;
    virtual std::optional<Task> get(long long id) const = 0;
    virtual Task create(const std::string& title) = 0;
    // Changes only the fields that are set. Returns std::nullopt if no task has this id.
    virtual std::optional<Task> update(long long id, const std::optional<std::string>& title,
                                       std::optional<bool> done) = 0;
    // Returns false if no task has this id.
    virtual bool remove(long long id) = 0;

    // Used by GET /stats and POST /reset (both kept from Assignment 1).
    virtual TaskStats stats() const = 0;
    virtual std::vector<Task> reset() = 0;  // replaces all tasks with the example tasks
};

struct ExampleTask {
    const char* title;
    bool done;
};

// The 3 tasks a new (empty) database starts with, in id order.
inline constexpr ExampleTask kExampleTasks[] = {
    {"Buy groceries", false},
    {"Write the project README", true},
    {"Walk the dog", false},
};
