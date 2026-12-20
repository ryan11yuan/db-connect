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
| GET    | `/stats`      | `{"total", "done", "open"}` from one `SELECT COUNT(*) …` query |
| POST   | `/reset`      | Delete everything and restore the 3 example tasks (ids 1–3) |
| GET    | `/openapi.json` | OpenAPI 3.0 spec |
| GET    | `/docs`       | Swagger UI |

### Extras

- `GET /tasks` takes `?search=` (`LIKE` with a bound parameter), `?done=true|false` (`WHERE`),
  `?sort=title` (`ORDER BY`; only `id`, `title`, `done`, `created_at` and `updated_at` are allowed,
  prefix `-` for descending), and `?limit=` / `?offset=` (`LIMIT` / `OFFSET`). The `X-Total-Count`
  header holds the number of matching tasks before pagination. All of it is done in SQL.
- Every task now includes `created_at` and `updated_at` (ISO 8601, UTC), set by the database.

## Exploring the database

Open `tasks.db` with [DB Browser for SQLite](https://sqlitebrowser.org/) and go to
**Browse Data → tasks**. The build also produces the `sqlite3` shell at `build/sqlite3`
(for example `./build/sqlite3 tasks.db "SELECT * FROM tasks;"`).

![The tasks table in DB Browser for SQLite](docs/db-browser.png)

## Stage 4: SQL I ran

I ran these in DB Browser's **Execute SQL** tab with the server running, and checked
`GET /tasks` and `GET /stats` after each one. The table held 4 tasks at the start, 2 of them done.

- `SELECT * FROM tasks;` returned the 4 rows. The API showed the same 4 tasks, unchanged, because a `SELECT` only reads.
- `SELECT * FROM tasks WHERE done = 1;` returned the 2 done tasks, the same ones `GET /tasks?done=true` returns. The API was unchanged.
- `SELECT COUNT(*) FROM tasks;` returned `4`, matching `"total": 4` in `GET /stats`. The API was unchanged.
- `UPDATE tasks SET done = 1;` (then **Write Changes**): every task now came back with `"done": true`, and `/stats` showed `{"total":4,"done":4,"open":0}`. `updated_at` did not change, because only the API's `PUT` sets it and raw SQL bypasses that.
- `DELETE FROM tasks WHERE done = 1;` (then **Write Changes**): `GET /tasks` returned `[]` and `/stats` showed `{"total":0,"done":0,"open":0}`.

The API picked up every change right away, without a restart, because it reads the same file. Afterwards
`POST /reset` put the 3 example tasks back, which is what the screenshot shows.
