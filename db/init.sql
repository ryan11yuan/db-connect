-- Schema for the Task API (PostgreSQL).
--
-- docker compose mounts this folder at /docker-entrypoint-initdb.d, and the
-- postgres image runs every *.sql file there ONCE: when the data volume is
-- empty, on the very first start. After that the table lives in the volume and
-- this file is not run again. To apply it by hand:
--   docker compose exec -T db psql -U tasks -d tasks < db/init.sql
--
-- The 3 example tasks are not inserted here: the app inserts them on startup
-- if the table is empty (the same rule as the SQLite version), so their text
-- lives in one place (kExampleTasks in src/task_repository.hpp).

CREATE TABLE IF NOT EXISTS tasks (
  -- IDENTITY = a sequence owned by the column. Like SQLite's AUTOINCREMENT, a
  -- deleted id is never handed out again. ALWAYS: clients can't pick ids.
  id          BIGINT      GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  title       TEXT        NOT NULL CHECK (btrim(title) <> ''),
  done        BOOLEAN     NOT NULL DEFAULT FALSE,
  created_at  TIMESTAMPTZ NOT NULL DEFAULT now(),
  updated_at  TIMESTAMPTZ NOT NULL DEFAULT now()
);
