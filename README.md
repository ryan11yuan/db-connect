# Task API (SQLite edition)

A small REST API for a to-do list, written in **C++20** with
[cpp-httplib](https://github.com/yhirose/cpp-httplib),
[nlohmann/json](https://github.com/nlohmann/json) and **SQLite**, built with CMake.

**Compared with Assignment 1:** tasks are now stored in a SQLite database file instead of an
in-memory list, so they survive restarts. The URLs, request bodies, status codes and error messages
are the same as before. Each task now also has `created_at` and `updated_at` timestamps, and
`GET /tasks` gained `?sort=`.

- Full CRUD on tasks (`id`, `title`, `done`, `created_at`, `updated_at`)
- Stored in **SQLite** (`tasks.db`), with every query using a prepared statement and bound parameters
- Search (`?search=`), filter (`?done=`), sort (`?sort=`), pagination (`?limit=&offset=`), `/stats` and `/reset`, all done in SQL
- Interactive **Swagger UI** at [`/docs`](http://localhost:8000/docs), backed by the OpenAPI 3.0 spec at [`/openapi.json`](http://localhost:8000/openapi.json)
- Every error is JSON: `{"error": "..."}`

## Why SQLite

SQLite stores the whole database in one ordinary file and runs inside the server process, so
there is no database server to install, configure or keep running. CMake downloads the official
amalgamation (`sqlite3.c`) and builds it into the binary, so a fresh clone works without
installing anything. It is still a real SQL database: transactions, durability after a crash or
power cut, indexes and the full SQL language. That is more than a small single-server API like this
one needs. The storage code is behind a `TaskRepository` interface, so moving to PostgreSQL later
only means writing one new class.

## Install and run

**Requirements:** Linux or WSL with `gcc`/`g++` (C++20), `cmake` ≥ 3.20, `make`, and an internet
connection for the first build. CMake downloads every dependency itself (cpp-httplib, nlohmann/json,
SQLite, GoogleTest), each pinned to a version and checked by hash.

```bash
sudo apt install -y build-essential cmake   # once, if you don't have them
```

**Start it (one command):**

```bash
./run.sh
```

This configures, builds and starts the server on **http://localhost:8000**. On first start it
creates `tasks.db` with 3 example tasks. Open **http://localhost:8000/docs** for Swagger UI. Stop it with `Ctrl+C`.

### Or with Docker

```bash
docker build -t task-api .
docker run -p 8000:8000 -v task-data:/data task-api
```

The database is at `/data/tasks.db` inside the container. `/data` is the named volume `task-data`,
so the tasks survive `docker restart`, `docker rm` and rebuilding the image. To look at the data:
`docker exec -it <container> sqlite3 /data/tasks.db "SELECT * FROM tasks;"`.
Building the image also runs the test suite, so a broken build never produces an image.

### Configuration

| Env var   | Default      | Meaning                          |
|-----------|--------------|----------------------------------|
| `DB_PATH` | `./tasks.db` | SQLite database file             |
| `PORT`    | `8000`       | Port to listen on                |
| `HOST`    | `0.0.0.0`    | Address to bind                  |

## Where the data is stored

By default the database is **`tasks.db` in the directory you start the server from**. `./run.sh`
always starts from the project folder, so that means `tasks.db` in the project root. While the server is running you will
also see `tasks.db-wal` and `tasks.db-shm` next to it. These are SQLite's write-ahead log files.
Don't delete them while the server is running. All three files are in `.gitignore`.

To use another location, set `DB_PATH`. Missing folders are created:

```bash
DB_PATH=/tmp/my-tasks.db ./run.sh
DB_PATH=$HOME/data/tasks.db ./build/task_api
```

The server prints the full path at startup (`Using database /…/tasks.db`).

**On startup** the server:

1. Opens the file, creating it if it doesn't exist.
2. Turns on WAL journal mode and a 5-second busy timeout.
3. Runs `CREATE TABLE IF NOT EXISTS tasks (...)`.
4. Inserts the 3 example tasks, but **only if the table is empty**. Restarting never duplicates them.

```sql
CREATE TABLE IF NOT EXISTS tasks (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  title TEXT NOT NULL,
  done INTEGER NOT NULL DEFAULT 0,
  created_at TEXT NOT NULL DEFAULT (datetime('now')),
  updated_at TEXT NOT NULL DEFAULT (datetime('now'))
);
```

`done` is stored as `0`/`1` but returned as a JSON `true`/`false`. Timestamps are stored as SQLite
`datetime('now')` values in UTC (`2026-12-18 10:00:00`) and returned in ISO 8601 format (`2026-12-18T10:00:00Z`).

To start over from scratch, stop the server and delete `tasks.db*`. To restore the example
tasks while it is running, call `POST /reset`.

## Looking at the database

### DB Browser for SQLite

Open `tasks.db` with [DB Browser for SQLite](https://sqlitebrowser.org/) and go to
**Browse Data → tasks**. WAL mode means you can keep DB Browser open while the server runs. If you
edit data in DB Browser, click **Write Changes** before using the API. Until you do, DB Browser holds
the write lock: the API's writes wait for it, then fail after 5 seconds with a 500 error, and the
server can't start.

![The tasks table in DB Browser for SQLite](docs/db-browser.png)

### Stage 4: SQL I ran

I ran these in DB Browser's **Execute SQL** tab with the server running, and checked
`GET /tasks` and `GET /stats` after each one. The table held 4 tasks at the start, 2 of them done.

- `SELECT * FROM tasks;` returned the 4 rows. The API showed the same 4 tasks, unchanged, because a `SELECT` only reads.
- `SELECT * FROM tasks WHERE done = 1;` returned the 2 done tasks, the same ones `GET /tasks?done=true` returns. The API was unchanged.
- `SELECT COUNT(*) FROM tasks;` returned `4`, matching `"total": 4` in `GET /stats`. The API was unchanged.
- `UPDATE tasks SET done = 1;` (then **Write Changes**): every task now came back with `"done": true`, and `/stats` showed `{"total":4,"done":4,"open":0}`. `updated_at` did not change, because only the API's `PUT` sets it and raw SQL bypasses that.
- `DELETE FROM tasks WHERE done = 1;` (then **Write Changes**): `GET /tasks` returned `[]` and `/stats` showed `{"total":0,"done":0,"open":0}`.

The API picked up every change right away, without a restart, because it reads the same file. Afterwards
`POST /reset` put the 3 example tasks back, which is what the screenshot shows.

### Command line

The build also produces the official `sqlite3` shell at `./build/sqlite3`, so nothing needs to be
installed. A system `sqlite3` works the same way.

```bash
./build/sqlite3 tasks.db "SELECT * FROM tasks;"
```

Example queries:

```sql
SELECT * FROM tasks;                 -- every task
SELECT * FROM tasks WHERE done = 1;  -- finished tasks
SELECT COUNT(*) FROM tasks;          -- how many tasks there are
```

## Endpoints

| Method | Path          | Description                                                    | SQL                                  | Status codes            |
|--------|---------------|----------------------------------------------------------------|--------------------------------------|-------------------------|
| GET    | `/`           | API name, version and endpoints                                | –                                    | 200                     |
| GET    | `/health`     | Health check: `{"status": "ok"}`                               | –                                    | 200                     |
| GET    | `/tasks`      | List tasks. Optional `done`, `search`, `sort`, `limit`, `offset` | `SELECT … WHERE … ORDER BY … LIMIT … OFFSET …` | 200, 400 (bad query param) |
| GET    | `/tasks/{id}` | Get one task                                                   | `SELECT … WHERE id = ?`              | 200, 400 (non-integer id), 404 |
| POST   | `/tasks`      | Create a task from `{"title": "..."}` (`done=false`)           | `INSERT … RETURNING …`               | 201, 400                |
| PUT    | `/tasks/{id}` | Update `title` and/or `done`; sets `updated_at`                | `UPDATE … WHERE id = ? RETURNING …`  | 200, 400, 404           |
| DELETE | `/tasks/{id}` | Delete a task (empty response body)                            | `DELETE … WHERE id = ?`              | 204, 400 (non-integer id), 404 |
| GET    | `/stats`      | Counts: `{"total": n, "done": n, "open": n}`                   | one `SELECT COUNT(*) …`              | 200                     |
| POST   | `/reset`      | Delete everything and restore the 3 example tasks (ids 1–3)    | `DELETE` + `INSERT` in one transaction | 200                   |
| GET    | `/openapi.json` | OpenAPI 3.0 spec                                             | –                                    | 200                     |
| GET    | `/docs`       | Swagger UI                                                     | –                                    | 200                     |

**Validation rules** (unchanged from Assignment 1)

- `POST /tasks` returns **400** if the body is missing or isn't a JSON object, or if `title` is missing, not a string, or empty (whitespace only also counts as empty). Titles are trimmed.
- `PUT /tasks/{id}` returns **400** if the body is missing, `{}`, or not a JSON object; if `title` is empty or not a string; if `done` is not a boolean; or if the body has any field other than `title`/`done`. Nothing is changed when validation fails.
- An unknown id returns **404** `{"error": "Task <id> not found"}`.

**Ids** come from `AUTOINCREMENT`: the id of a deleted task is never reused. In Assignment 1,
deleting the newest task and creating a new one gave the new task the same id. `POST /reset`
starts the numbering at 1 again.

**Query parameters for `GET /tasks`.** Filters are applied first, then sorting, then pagination.
All of it happens in SQL, with every value passed as a bound parameter. The `X-Total-Count`
response header holds the number of matching tasks before pagination.

| Param    | Example           | Meaning                                                    | SQL |
|----------|-------------------|------------------------------------------------------------|-----|
| `done`   | `?done=true`      | Only done (`true`) or open (`false`) tasks                 | `WHERE done = ?` |
| `search` | `?search=milk`    | Case-insensitive title substring (`%` and `_` match literally) | `WHERE title LIKE ? ESCAPE '\'` |
| `sort`   | `?sort=title`, `?sort=-created_at` | Sort column: `id` (default), `title`, `done`, `created_at`, `updated_at`; prefix `-` for descending | `ORDER BY title COLLATE NOCASE, id` |
| `limit`  | `?limit=2`        | Return at most this many tasks                             | `LIMIT ?` |
| `offset` | `?offset=2`       | Skip this many matching tasks                              | `OFFSET ?` |

SQL can't take a column name as a bound parameter. So `sort` is checked against a whitelist and
mapped to a fixed `ORDER BY` string in the code. Any other value is a **400**, and user text never
reaches the SQL.

## Example

```console
$ curl -i -X POST localhost:8000/tasks -H 'Content-Type: application/json' -d '{"title": "Buy milk"}'
HTTP/1.1 201 Created
Location: /tasks/4
Content-Type: application/json
Keep-Alive: timeout=5, max=100
Content-Length: 112

{"id":4,"title":"Buy milk","done":false,"created_at":"2026-12-18T18:46:55Z","updated_at":"2026-12-18T18:46:55Z"}
```

```console
$ curl -i localhost:8000/tasks/42
HTTP/1.1 404 Not Found
Content-Type: application/json
Connection: close
Content-Length: 29

{"error":"Task 42 not found"}
```

After `PUT /tasks/4 {"done": true}`, the rows read straight from the file:

```console
$ ./build/sqlite3 tasks.db "SELECT * FROM tasks;"
1|Buy groceries|0|2026-12-18 18:46:51|2026-12-18 18:46:51
2|Write the project README|1|2026-12-18 18:46:51|2026-12-18 18:46:51
3|Walk the dog|0|2026-12-18 18:46:51|2026-12-18 18:46:51
4|Buy milk|1|2026-12-18 18:46:55|2026-12-18 18:47:02
```

More examples:

```bash
curl -i localhost:8000/tasks
curl -i localhost:8000/tasks/1
curl -i -X PUT localhost:8000/tasks/1 -H 'Content-Type: application/json' -d '{"done": true}'
curl -i -X DELETE localhost:8000/tasks/1
curl -i "localhost:8000/tasks?search=milk"
curl -i "localhost:8000/tasks?done=true"
curl -i "localhost:8000/tasks?sort=title"
curl -i "localhost:8000/tasks?done=false&sort=-created_at&limit=2"
curl -i localhost:8000/stats
curl -i -X POST localhost:8000/reset
```

## Swagger UI

Open **http://localhost:8000/docs** while the server is running. Every endpoint is listed, and
"Try it out" works for the whole create → read → update → delete cycle. The screenshot below is
from Assignment 1; the only visible difference now is the two timestamp fields in each task.

![Creating a task with "Try it out" in Swagger UI](docs/swagger-ui.png)

## Architecture

```
HTTP (api.cpp) ──► TaskRepository (interface) ──► SqliteTaskRepository ──► sqlite.hpp (RAII) ──► SQLite C API
```

- **`api.cpp`** parses and validates requests and builds the JSON responses. It only knows the
  `TaskRepository` interface, never SQL.
- **`TaskRepository`** has `list`, `get`, `create`, `update` and `remove`, plus `stats` and `reset`
  for the two extra endpoints. To switch storage (PostgreSQL, a key-value store), write another
  implementation and pass it to `register_routes` in `main.cpp`.
- **`SqliteTaskRepository`** holds all the SQL. Each statement is a fixed string with `?1`, `?2`, …
  placeholders that are filled with `bind_*()`.
- **`sqlite.hpp`** is a small RAII wrapper. `Database` closes the connection, `Statement` finalizes
  the prepared statement, and `Transaction` rolls back unless `commit()` was called, all in their
  destructors. Errors are thrown as `sqlite::Error` and turned into a JSON 500 by the HTTP layer.

**Thread safety:** cpp-httplib handles requests on a thread pool. The repository uses one
connection guarded by a `std::mutex`, so only one database call runs at a time inside the server.
For a SQLite file on one machine this is fast enough, and it is easy to reason about. WAL mode lets
other processes (the `sqlite3` shell, DB Browser) read while the server writes. The 5-second busy
timeout makes a write wait while another process holds the lock, instead of failing straight away.

## Tests

```bash
cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure
```

The tests use GoogleTest. Each test gets its own temporary database file, which is deleted afterwards.

- `tests/repository_tests.cpp` tests `SqliteTaskRepository` directly:
  - the database file and table are created, with the expected columns, and WAL mode is on
  - the example tasks are inserted only once across two startups, and never into a table that still has rows
  - full CRUD, and the "not found" result for unknown ids
  - data survives closing and reopening the repository, including the AUTOINCREMENT counter
  - `updated_at` changes on update
  - search treats `%` and `_` literally, and hostile titles are stored verbatim (bound parameters)
  - filtering, sorting, pagination, stats and reset
  - concurrent writes from 8 threads
- `tests/api_tests.cpp` covers the HTTP API end to end, on a real server with a temporary database.
  It includes every Assignment 1 API test: every status code (200, 201, 204, 400, 404), all
  validation rules, filter, search, pagination, `/stats`, `/reset`, `/openapi.json` and `/docs`.
  It also tests sorting and that tasks survive a server restart.

## Project layout

```
├── CMakeLists.txt       # build + FetchContent dependencies (incl. SQLite amalgamation); embeds openapi.json
├── openapi.json         # OpenAPI 3.0 spec served at /openapi.json
├── run.sh               # one-command build & run
├── Dockerfile           # database in the /data volume (DB_PATH=/data/tasks.db)
├── src/
│   ├── main.cpp                    # reads DB_PATH/HOST/PORT, opens the DB, starts the server
│   ├── api.cpp/.hpp                # routes, validation, JSON errors, Swagger UI page
│   ├── task_repository.hpp/.cpp    # Task model + TaskRepository interface
│   ├── sqlite_task_repository.*    # SQLite implementation (all the SQL lives here)
│   └── sqlite.hpp/.cpp             # RAII wrapper: Database, Statement, Transaction
└── tests/
    ├── repository_tests.cpp        # storage-layer tests (GoogleTest)
    ├── api_tests.cpp               # end-to-end HTTP tests (GoogleTest)
    └── temp_database.hpp           # temporary database file helper
```
