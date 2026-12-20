#pragma once

// Storage-agnostic TaskRepository interface. The HTTP layer (api.cpp) only
// knows about this file, so the storage behind it can be swapped (SQLite
// today; PostgreSQL or a key-value store later) without touching the handlers.
//
// Stage 0 only creates and seeds the database; the task operations (list,
// get, create, update, remove) are added in the following stages.
class TaskRepository {
public:
    virtual ~TaskRepository() = default;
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
