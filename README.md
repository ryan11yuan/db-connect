# Task API (SQLite edition)

A small REST API for a to-do list, written in **C++20** with
[cpp-httplib](https://github.com/yhirose/cpp-httplib),
[nlohmann/json](https://github.com/nlohmann/json) and **SQLite**, built with CMake.
Tasks are stored in a SQLite database file, so they survive restarts.

> Work in progress: this project is built up stage by stage.

## Build, test and run

Requires `gcc`/`g++` (C++20), `cmake` ≥ 3.20 and `make`. CMake downloads every dependency itself,
including the official SQLite amalgamation, so nothing else needs to be installed.

```bash
cmake -S . -B build && cmake --build build -j
ctest --test-dir build --output-on-failure
./build/task_api          # http://localhost:8000
```

## The database

The database is `tasks.db` in the directory you start the server from. Set `DB_PATH` to put it
somewhere else, for example `DB_PATH=/tmp/tasks.db ./build/task_api`.

On startup the server creates the file if it is missing, turns on WAL journal mode and a 5-second
busy timeout, runs `CREATE TABLE IF NOT EXISTS tasks (...)`, and inserts 3 example tasks, but only
if the table is empty, so restarting never duplicates them.

## Endpoints so far

| Method | Path      | Description                      |
|--------|-----------|----------------------------------|
| GET    | `/`       | API name, version and endpoints  |
| GET    | `/health` | Health check: `{"status": "ok"}` |
| GET    | `/tasks`      | All tasks (`SELECT * FROM tasks`)                        |
| POST   | `/tasks`      | Create a task from `{"title": "..."}` (`INSERT`); 201 with the new task, 400 if `title` is missing, not a string or empty |
| PUT    | `/tasks/{id}` | Update `title` and/or `done` (`UPDATE`, also sets `updated_at`); 200 with the task, 400 for an invalid or empty body, 404 for an unknown id |
| DELETE | `/tasks/{id}` | Delete a task (`DELETE`); 204 with an empty body, 404 for an unknown id |
| GET    | `/tasks/{id}` | One task (`SELECT … WHERE id = ?`); 404 `{"error": "Task <id> not found"}`, 400 for a non-integer id |
