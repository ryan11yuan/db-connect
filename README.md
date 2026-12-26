# Task API (PostgreSQL edition)

A small REST API for a to-do list, written in **C++20** with
[cpp-httplib](https://github.com/yhirose/cpp-httplib),
[nlohmann/json](https://github.com/nlohmann/json) and **PostgreSQL** (through libpq), built with CMake.

**Compared with Assignment 2:** tasks are now stored in PostgreSQL running in Docker instead of a
SQLite file, and `docker compose up` starts the app and the database together. The URLs, request
bodies, responses, status codes and error messages are the same. Only the storage class behind
them changed: see [Swapping SQLite for PostgreSQL](#swapping-sqlite-for-postgresql-what-changed).

- Full CRUD on tasks (`id`, `title`, `done`, `created_at`, `updated_at`)
- Stored in **PostgreSQL 17** in Docker, in a named volume, so data survives restarts
- Connection settings in **`.env`** (gitignored); **`.env.example`** is the committed template
- The table is created by one SQL file, [`db/init.sql`](db/init.sql)
- Search, filter, sort, pagination, `/stats` and `/reset`, all done in SQL with bound parameters
- Interactive **Swagger UI** at [`/docs`](http://localhost:8000/docs), backed by the OpenAPI 3.0 spec at [`/openapi.json`](http://localhost:8000/openapi.json)
- Every error is JSON: `{"error": "..."}`

## Quick start: the whole stack with one command

**Requirements:** Docker with Compose v2. On Windows/WSL that is Docker Desktop with
*Settings → Resources → WSL integration* turned on for your distro.

```bash
cp .env.example .env          # once; then change POSTGRES_PASSWORD in .env
docker compose up --build
```

This builds the app image (which also runs the test suite), starts PostgreSQL, waits until it
accepts connections, then starts the app on **http://localhost:8000**. Open
**http://localhost:8000/docs** for Swagger UI. Stop it with `Ctrl+C`, or with `docker compose down`
if you started it with `-d`.

| Command                         | What happens to the data                                   |
|---------------------------------|------------------------------------------------------------|
| `docker compose restart`        | Kept                                                       |
| `docker compose down` then `up` | Kept: containers are deleted, the `pgdata` volume is not   |
| `docker compose up --build`     | Kept: rebuilding the app image doesn't touch the database  |
| `docker compose down -v`        | **Deleted**: `-v` removes the volume. Use it to start over |

### What `docker-compose.yml` runs

| Service | Image                     | Notes |
|---------|---------------------------|-------|
| `db`    | `postgres:17`             | Data in the named volume `pgdata`. `./db` is mounted at `/docker-entrypoint-initdb.d`, so `init.sql` creates the table on the first start. Published on `127.0.0.1:5432` only. Healthcheck: `pg_isready`. |
| `app`   | built from `Dockerfile`   | Gets `DATABASE_URL=postgresql://…@db:5432/…` (inside the compose network the database host is `db`). Starts only once `db` is healthy. Port `8000`. |

Both have `restart: unless-stopped`.

## Configuration: `.env`

`.env` holds the real settings and is in `.gitignore`. [`.env.example`](.env.example) is the
committed template with every variable and a placeholder password. docker compose reads `.env` by
itself. `./run.sh` loads it too.

| Variable            | Used by                         | Example |
|---------------------|---------------------------------|---------|
| `POSTGRES_USER`, `POSTGRES_PASSWORD`, `POSTGRES_DB` | the `db` container (creates the user and database on first start), and the app's `DATABASE_URL` in compose | `tasks`, `change-me`, `tasks` |
| `POSTGRES_PORT`     | port published on your machine  | `5432` |
| `DATABASE_URL`      | the app when run **outside** docker (`./run.sh`) | `postgresql://tasks:change-me@localhost:5432/tasks` |
| `TEST_DATABASE_URL` | the PostgreSQL tests            | `postgresql://tasks:change-me@localhost:5432/tasks_test` |

The two URLs in `.env.example` are built from the `POSTGRES_*` values (`${POSTGRES_USER}` and so
on), so the password only has to be changed in one place. A password with `@ : / % #` must be
percent-encoded in a URL.

The app also reads `HOST` (default `0.0.0.0`) and `PORT` (default `8000`). On startup it logs where
it connected, without the password: `Using PostgreSQL tasks@db:5432/tasks`.

## The schema: `db/init.sql`

```sql
CREATE TABLE IF NOT EXISTS tasks (
  id          BIGINT      GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  title       TEXT        NOT NULL CHECK (btrim(title) <> ''),
  done        BOOLEAN     NOT NULL DEFAULT FALSE,
  created_at  TIMESTAMPTZ NOT NULL DEFAULT now(),
  updated_at  TIMESTAMPTZ NOT NULL DEFAULT now()
);
```

- The postgres image runs `init.sql` **once**, when the `pgdata` volume is new. After that the table
  is in the volume. To run it by hand (it is safe to repeat):
  `docker compose exec -T db psql -U tasks -d tasks < db/init.sql`.
- If the table is missing, the app refuses to start with a message that says so, instead of
  failing on the first request.
- The app inserts the 3 example tasks on startup **only if the table is empty**, as the SQLite
  version did. A table lock makes two apps that start at the same moment insert them only once.
- `done` is a real `BOOLEAN` now (SQLite stored `0`/`1`). Timestamps are `TIMESTAMPTZ`, stored to the
  microsecond and returned in the same ISO 8601 UTC format as before (`2026-12-18T10:00:00Z`).

## Swapping SQLite for PostgreSQL: what changed

In Assignment 2 the HTTP layer (`api.cpp`) only knew the `TaskRepository` interface, never SQL. A3
tests that design: I wrote one new class that implements the interface, and passed it to
`register_routes` in place of the old one.

**Unchanged:** `src/api.cpp`, `src/api.hpp`, `src/task_repository.hpp`, `src/task_repository.cpp`.
That covers every route, all validation, the JSON output and the interface itself. You can check:

```bash
git diff cd3b12b --stat -- src/api.cpp src/api.hpp src/task_repository.hpp src/task_repository.cpp
# (no output: none of them changed since the Assignment 2 commit)
```

**New:**

| File | What it is |
|------|------------|
| `src/postgres_task_repository.*` | `PostgresTaskRepository`: the same 7 methods as `SqliteTaskRepository`, with the SQL written for PostgreSQL |
| `src/postgres.*` | A small RAII wrapper around libpq (`Connection`, `Result`, `Transaction`), the PostgreSQL version of `sqlite.hpp` |
| `db/init.sql` | The schema |
| `docker-compose.yml`, `.env.example`, `scripts/prove-persistence.sh` | The stack, its settings, the persistence check |

**Changed, to be honest about it:**

- **`src/main.cpp`.** It now builds a `PostgresTaskRepository` from `DATABASE_URL` instead of a
  `SqliteTaskRepository` from `DB_PATH`. This is the one place in the program that chooses the
  storage, so it has to change. It also retries the connection for a few seconds while the
  database starts.
- **Build and packaging:** `CMakeLists.txt` (link libpq), `Dockerfile` (install libpq, no more
  `/data` volume), `run.sh` (load `.env`), `.gitignore` (`.env`).
- **`openapi.json`:** two descriptions mentioned SQLite. Only the text changed.
- **`tests/api_tests.cpp`:** the test fixture now starts the server with either repository, so every
  API test runs against both SQLite and PostgreSQL. The test bodies did not change.
- `SqliteTaskRepository` is still in `src/` and still tested, but the server no longer uses it. My
  Assignment 2 notes about it are in [docs/sqlite.md](docs/sqlite.md).

**SQL that had to be translated** (all inside `postgres_task_repository.cpp`):

| What | SQLite | PostgreSQL |
|------|--------|------------|
| Parameters | `?1`, `?2` | `$1`, `$2` (sent separately from the SQL by `PQexecParams`) |
| New ids, never reused | `INTEGER PRIMARY KEY AUTOINCREMENT` | `BIGINT GENERATED ALWAYS AS IDENTITY` |
| Case-insensitive search | `title LIKE ? ESCAPE '\'` | `title ILIKE $2 ESCAPE '\'` |
| Case-insensitive title sort | `title COLLATE NOCASE` | `lower(title) COLLATE "C"` |
| "No limit" | `LIMIT -1` | `LIMIT NULL` |
| Reset ids to 1 | `DELETE FROM sqlite_sequence …` | `TRUNCATE tasks RESTART IDENTITY` |
| Timestamp format | `strftime('%Y-%m-%dT%H:%M:%SZ', …)` | `to_char(… AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"')` |
| Count and page from one snapshot | a read transaction | a `REPEATABLE READ, READ ONLY` transaction |

There are two small differences you can see from outside. `?search=` and `?sort=title` now ignore
case for non-ASCII letters too (SQLite only did that for A–Z). Sorting by `created_at` now orders tasks
created within the same second by when they were really created, not by id.

## Proving persistence

`./scripts/prove-persistence.sh` runs the whole check and fails loudly if anything is lost:

1. `docker compose up -d --build --wait` starts the stack.
2. `POST /tasks` creates a task with a unique, timestamped title.
3. `docker compose restart app db` restarts **both** containers. Then `GET /tasks/{id}` must return the same task.
4. `docker compose down` **deletes both containers**, keeping the volume, and `docker compose up -d` creates new ones. Then `GET /tasks/{id}` must still return it.
5. The row is also read straight from PostgreSQL with `psql`, and the script shows the `pgdata` volume that holds it.

**My run** (26 Dec 2026, Docker Desktop on WSL 2; the image build output is left out):

```text
== Start the stack (docker compose up -d --build --wait)
 Container a2db-db-1  Running
 Container a2db-app-1  Recreate
 Container a2db-app-1  Recreated
 Container a2db-db-1  Waiting
 Container a2db-db-1  Healthy
 Container a2db-app-1  Starting
 Container a2db-app-1  Started
 Container a2db-db-1  Waiting
 Container a2db-app-1  Waiting
 Container a2db-app-1  Healthy
 Container a2db-db-1  Healthy
== Create a task
{"id":5,"title":"Persistence check 2026-12-26T02:45:26Z","done":false,"created_at":"2026-12-26T02:45:30Z","updated_at":"2026-12-26T02:45:30Z"}
== Restart the app and database containers (docker compose restart app db)
 Container a2db-app-1  Restarting
 Container a2db-db-1  Restarting
 Container a2db-app-1  Started
 Container a2db-db-1  Started
== Read task 5 back
{"id":5,"title":"Persistence check 2026-12-26T02:45:26Z","done":false,"created_at":"2026-12-26T02:45:30Z","updated_at":"2026-12-26T02:45:30Z"}
== Remove the containers, keep the volume (docker compose down), then start again
 Container a2db-app-1  Stopping
 Container a2db-app-1  Stopped
 Container a2db-app-1  Removing
 Container a2db-app-1  Removed
 Container a2db-db-1  Stopping
 Container a2db-db-1  Stopped
 Container a2db-db-1  Removing
 Container a2db-db-1  Removed
 Network a2db_default  Removing
 Network a2db_default  Removed
 Network a2db_default  Creating
 Network a2db_default  Created
 Container a2db-db-1  Creating
 Container a2db-db-1  Created
 Container a2db-app-1  Creating
 Container a2db-app-1  Created
 Container a2db-db-1  Starting
 Container a2db-db-1  Started
 Container a2db-db-1  Waiting
 Container a2db-db-1  Healthy
 Container a2db-app-1  Starting
 Container a2db-app-1  Started
 Container a2db-db-1  Waiting
 Container a2db-app-1  Waiting
 Container a2db-db-1  Healthy
 Container a2db-app-1  Healthy
== Read task 5 back
{"id":5,"title":"Persistence check 2026-12-26T02:45:26Z","done":false,"created_at":"2026-12-26T02:45:30Z","updated_at":"2026-12-26T02:45:30Z"}
== The same row, straight from PostgreSQL
 id |                 title                  | done |          created_at
----+----------------------------------------+------+-------------------------------
  5 | Persistence check 2026-12-26T02:45:26Z | f    | 2026-12-26 02:45:30.279467+00
(1 row)
== Volume holding the data
DRIVER    VOLUME NAME
local     a2db_pgdata
PASS: task 5 survived a container restart and docker compose down/up.
```

The automated tests check the same thing without Docker: `PostgresRepositoryTest.DataSurvivesCloseAndReopen`
(close and reopen the connection, including the id sequence) and `Storage/ApiTest.TasksSurviveServerRestart/Postgres`
(stop the HTTP server and start a new one on the same database).

**Restarting only the database** (`docker compose restart db`) does not break the running app. Before
each query the repository checks whether PostgreSQL closed the connection, and reconnects if it did.
`PostgresRepositoryTest.ReconnectsAfterTheServerDropsTheConnection` tests this.

## Looking at the data

```bash
docker compose exec db psql -U tasks -d tasks
```

```console
tasks=# SELECT * FROM tasks;
 id |          title           | done |          created_at           |          updated_at
----+--------------------------+------+-------------------------------+-------------------------------
  1 | Buy groceries            | f    | 2026-12-20 04:30:12.766906+00 | 2026-12-20 04:30:12.766906+00
  2 | Write the project README | t    | 2026-12-20 04:30:12.766906+00 | 2026-12-20 04:30:12.766906+00
  3 | Walk the dog             | f    | 2026-12-20 04:30:12.766906+00 | 2026-12-20 04:30:12.766906+00
  4 | Buy milk                 | t    | 2026-12-20 04:30:12.781533+00 | 2026-12-20 04:30:12.78696+00
(4 rows)
```

Other useful commands inside `psql`: `\d tasks` shows the table, and `\q` quits. A GUI client (DBeaver,
pgAdmin, TablePlus) can connect to `localhost:5432` with the user and password from `.env`.

## Running PostgreSQL or the app on their own

**Just PostgreSQL, with `docker run`:** this is what the `db` service does, by hand.

```bash
docker run -d --name task-db \
  -e POSTGRES_USER=tasks -e POSTGRES_PASSWORD=change-me -e POSTGRES_DB=tasks \
  -p 127.0.0.1:5432:5432 \
  -v task-pgdata:/var/lib/postgresql/data \
  postgres:17
docker exec -i task-db psql -U tasks -d tasks < db/init.sql   # create the table
```

**The app outside docker** (for development, against the compose database or the one above):

```bash
sudo apt install -y build-essential cmake libpq-dev   # once
docker compose up -d db                               # if you use the compose database
./run.sh                                              # loads .env, builds, starts on :8000
```

CMake downloads every other dependency itself (cpp-httplib, nlohmann/json, SQLite, GoogleTest),
each pinned to a version and checked by hash. libpq comes from the system (`libpq-dev`).

## Endpoints

| Method | Path          | Description                                                    | SQL                                  | Status codes            |
|--------|---------------|----------------------------------------------------------------|--------------------------------------|-------------------------|
| GET    | `/`           | API name, version and endpoints                                | –                                    | 200                     |
| GET    | `/health`     | Health check: `{"status": "ok"}`                               | –                                    | 200                     |
| GET    | `/tasks`      | List tasks. Optional `done`, `search`, `sort`, `limit`, `offset` | `SELECT … WHERE … ORDER BY … LIMIT … OFFSET …` | 200, 400 (bad query param) |
| GET    | `/tasks/{id}` | Get one task                                                   | `SELECT … WHERE id = $1`             | 200, 400 (non-integer id), 404 |
| POST   | `/tasks`      | Create a task from `{"title": "..."}` (`done=false`)           | `INSERT … RETURNING …`               | 201, 400                |
| PUT    | `/tasks/{id}` | Update `title` and/or `done`; sets `updated_at`                | `UPDATE … WHERE id = $3 RETURNING …` | 200, 400, 404           |
| DELETE | `/tasks/{id}` | Delete a task (empty response body)                            | `DELETE … WHERE id = $1`             | 204, 400 (non-integer id), 404 |
| GET    | `/stats`      | Counts: `{"total": n, "done": n, "open": n}`                   | one `SELECT COUNT(*) …`              | 200                     |
| POST   | `/reset`      | Delete everything and restore the 3 example tasks (ids 1–3)    | `TRUNCATE … RESTART IDENTITY` + `INSERT` in one transaction | 200 |
| GET    | `/openapi.json` | OpenAPI 3.0 spec                                             | –                                    | 200                     |
| GET    | `/docs`       | Swagger UI                                                     | –                                    | 200                     |

If the database is unreachable, a request gets a JSON **500**, and the error goes to the server log.

**Validation rules** (unchanged since Assignment 1)

- `POST /tasks` returns **400** if the body is missing or isn't a JSON object, or if `title` is missing, not a string, or empty (whitespace only also counts as empty). Titles are trimmed.
- `PUT /tasks/{id}` returns **400** if the body is missing, `{}`, or not a JSON object; if `title` is empty or not a string; if `done` is not a boolean; or if the body has any field other than `title`/`done`. Nothing is changed when validation fails.
- An unknown id returns **404** `{"error": "Task <id> not found"}`.

**Ids** come from an `IDENTITY` column: the id of a deleted task is never reused. `POST /reset`
starts the numbering at 1 again.

**Query parameters for `GET /tasks`.** Filters are applied first, then sorting, then pagination.
All of it happens in SQL, with every value passed as a bound parameter. The `X-Total-Count`
response header holds the number of matching tasks before pagination.

| Param    | Example           | Meaning                                                    | SQL |
|----------|-------------------|------------------------------------------------------------|-----|
| `done`   | `?done=true`      | Only done (`true`) or open (`false`) tasks                 | `WHERE done = $1` |
| `search` | `?search=milk`    | Case-insensitive title substring (`%` and `_` match literally) | `WHERE title ILIKE $2 ESCAPE '\'` |
| `sort`   | `?sort=title`, `?sort=-created_at` | Sort column: `id` (default), `title`, `done`, `created_at`, `updated_at`; prefix `-` for descending | `ORDER BY lower(title) COLLATE "C", id` |
| `limit`  | `?limit=2`        | Return at most this many tasks                             | `LIMIT $3` |
| `offset` | `?offset=2`       | Skip this many matching tasks                              | `OFFSET $4` |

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

{"id":4,"title":"Buy milk","done":false,"created_at":"2026-12-20T04:30:12Z","updated_at":"2026-12-20T04:30:12Z"}
```

```console
$ curl -i localhost:8000/tasks/42
HTTP/1.1 404 Not Found
Content-Type: application/json
Connection: close
Content-Length: 29

{"error":"Task 42 not found"}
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
HTTP (api.cpp) ──► TaskRepository (interface) ──► PostgresTaskRepository ──► postgres.hpp (RAII) ──► libpq ──► PostgreSQL
                                              └─► SqliteTaskRepository   ──► sqlite.hpp   (RAII) ──► SQLite    (A2, tests only)
```

- **`api.cpp`** parses and validates requests and builds the JSON responses. It only knows the
  `TaskRepository` interface, never SQL. It turns any exception from the storage layer into a JSON 500.
- **`TaskRepository`** has `list`, `get`, `create`, `update` and `remove`, plus `stats` and `reset`.
- **`PostgresTaskRepository`** holds all the PostgreSQL SQL. Each statement is a fixed string with
  `$1`, `$2`, … placeholders. The values are sent separately from the SQL text, so user input can never
  change a query.
- **`postgres.hpp`** is a small RAII wrapper. `Connection` closes the connection, `Result` frees the
  result, and `Transaction` rolls back unless `commit()` was called, all in their destructors. Errors
  are thrown as `pg::Error`, with the PostgreSQL SQLSTATE code.
- **`main.cpp`** is the only file that picks an implementation.

**Thread safety:** cpp-httplib handles requests on a thread pool, and a libpq connection must not be
used by two threads at once. The repository uses one connection guarded by a `std::mutex`, the
same model as the SQLite version. That is simple and plenty for this API. A connection pool would let
requests run in parallel, and is the obvious next step if this ever needs to scale.

**Connection handling:** at startup the app retries for up to 10 seconds if PostgreSQL isn't
reachable yet. A wrong password or a missing table fails at once with a clear message, because
waiting won't fix those. While running, it reconnects if the database closed the connection.

## Tests

```bash
cmake -S . -B build && cmake --build build -j
ctest --test-dir build --output-on-failure            # SQLite + API tests; PostgreSQL tests are skipped
```

The PostgreSQL tests run when `TEST_DATABASE_URL` is set. Its database name must end in `_test`,
because each test drops and recreates the `tasks` table from `db/init.sql`:

```bash
docker compose up -d db
docker compose exec db createdb -U tasks tasks_test    # once
set -a; source .env; set +a                            # exports TEST_DATABASE_URL
ctest --test-dir build --output-on-failure             # 83 tests, none skipped
```

Or without installing anything locally: build the Dockerfile's build stage and run the tests in it,
on the compose network (the database host is then `db`):

```bash
set -a; source .env; set +a
docker build --target build -t task-api-build .
docker run --rm --network a2db_default \
  -e TEST_DATABASE_URL="postgresql://${POSTGRES_USER}:${POSTGRES_PASSWORD}@db:5432/tasks_test" \
  task-api-build ctest --test-dir build --output-on-failure
```

That is how I ran them against the compose database (PostgreSQL 17.12): 83 passed, none skipped.

- `tests/postgres_repository_tests.cpp` tests `PostgresTaskRepository` directly:
  - the table matches `init.sql`; a missing table, a wrong password and an unreachable server each give a clear error, and only the last one is retried
  - the example tasks are inserted only once, even with 4 servers starting at the same moment
  - full CRUD, "not found" for unknown ids, ids never reused, `updated_at` changes on update
  - timestamps come out in UTC whatever the session's time zone
  - hostile titles are stored verbatim (bound parameters), and `%`, `_` and `\` in searches match literally
  - the `CHECK` constraint rejects blank titles written straight to the database
  - data and the id sequence survive closing and reopening the connection
  - the repository reconnects after the server ends its session
  - filtering, sorting, pagination, stats, reset, and concurrent writes from 8 threads
- `tests/api_tests.cpp`: every HTTP test runs twice, as `Storage/ApiTest.*/Sqlite` and
  `Storage/ApiTest.*/Postgres`, with the same routes in front of each repository. That covers every status code,
  all validation rules, filter, search, sort, pagination, `/stats`, `/reset`, `/docs`, and data surviving
  a server restart.
- `tests/repository_tests.cpp`: the Assignment 2 tests for `SqliteTaskRepository`, unchanged.

The tests share one database, so CMake gives them a `RESOURCE_LOCK`, and `ctest -j` still runs them
one at a time.

## Project layout

```
├── docker-compose.yml   # app + postgres; `docker compose up` runs the whole stack
├── .env.example         # template for .env (gitignored): passwords and connection strings
├── Dockerfile           # builds and tests the app, then a slim runtime image with libpq
├── db/
│   └── init.sql         # the schema; run by the postgres image on a new volume
├── scripts/
│   └── prove-persistence.sh   # restart / down+up check
├── CMakeLists.txt       # build + FetchContent dependencies; links libpq; embeds openapi.json
├── openapi.json         # OpenAPI 3.0 spec served at /openapi.json
├── run.sh               # build & run outside docker (loads .env)
├── src/
│   ├── main.cpp                       # reads DATABASE_URL/HOST/PORT, connects, starts the server
│   ├── api.cpp/.hpp                   # routes, validation, JSON errors, Swagger UI page (unchanged in A3)
│   ├── task_repository.hpp/.cpp       # Task model + TaskRepository interface (unchanged in A3)
│   ├── postgres_task_repository.*     # PostgreSQL implementation (all the SQL lives here)
│   ├── postgres.hpp/.cpp              # RAII wrapper for libpq: Connection, Result, Transaction
│   ├── sqlite_task_repository.*       # Assignment 2's SQLite implementation (tests only now)
│   └── sqlite.hpp/.cpp                # RAII wrapper for SQLite
├── tests/
│   ├── postgres_repository_tests.cpp  # PostgreSQL storage tests
│   ├── repository_tests.cpp           # SQLite storage tests
│   ├── api_tests.cpp                  # end-to-end HTTP tests, run against both backends
│   ├── test_postgres.hpp              # TEST_DATABASE_URL + schema reset helper
│   └── temp_database.hpp              # temporary SQLite file helper
└── docs/
    ├── sqlite.md        # Assignment 2 notes: SQLite, DB Browser, the SQL I ran
    └── *.png            # screenshots
```
