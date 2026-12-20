#pragma once

// Storage-agnostic task model and the TaskRepository interface. The HTTP layer
// (api.cpp) only knows about this file, so the storage behind it can be swapped
// (SQLite today; PostgreSQL or a key-value store later) without touching the
// handlers.

#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

struct Task {
    long long id = 0;
    std::string title;
    bool done = false;
};

void to_json(nlohmann::ordered_json& j, const Task& task);

// Every implementation must be safe to call from several threads at once:
// cpp-httplib serves requests from a thread pool.
class TaskRepository {
public:
    virtual ~TaskRepository() = default;

    virtual std::vector<Task> list() const = 0;  // all tasks, by id
    virtual std::optional<Task> get(long long id) const = 0;
    virtual Task create(const std::string& title) = 0;
    // Changes only the fields that are set. Returns std::nullopt if no task has this id.
    virtual std::optional<Task> update(long long id, const std::optional<std::string>& title,
                                       std::optional<bool> done) = 0;
    // Returns false if no task has this id.
    virtual bool remove(long long id) = 0;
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
