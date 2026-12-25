# Assignment 2: the SQLite version

These are the notes from Assignment 2, kept as they were. Since Assignment 3 the server stores tasks
in PostgreSQL (see the [README](../README.md)). `SqliteTaskRepository` is still in `src/` and its
tests still run (`RepositoryTest.*` and `Storage/ApiTest.*/Sqlite`), but `main.cpp` no longer uses it,
so `DB_PATH` and `tasks.db` no longer apply to the running server. To run this version, check out
commit `cd3b12b` (Stage 5).

## Why SQLite

SQLite stores the whole database in one ordinary file and runs inside the server process, so
there is no database server to install, configure or keep running. CMake downloads the official
amalgamation (`sqlite3.c`) and builds it into the binary, so a fresh clone works without
installing anything. It is still a real SQL database: transactions, durability after a crash or
power cut, indexes and the full SQL language. That is more than a small single-server API like this
one needs. The storage code is behind a `TaskRepository` interface, so moving to PostgreSQL later
only means writing one new class.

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

![The tasks table in DB Browser for SQLite](db-browser.png)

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
