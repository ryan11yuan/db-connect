#include "postgres_task_repository.hpp"

#include <cstdint>
#include <limits>
#include <string_view>

namespace {

// ---------------------------------------------------------------------------
// SQL. Every statement is a fixed string; values are always sent as $1, $2, ...
// parameters, never pasted into the SQL text. Parameters are sent as text, so
// `::boolean` / `::bigint` casts tell Postgres their type.
// ---------------------------------------------------------------------------

// The columns of a Task, in Task field order. Timestamps are stored as
// TIMESTAMPTZ (microsecond precision) and returned as ISO 8601 in UTC, to the
// second ("2026-12-18T13:05:42Z"), exactly like the SQLite version.
#define ISO_UTC(column) "to_char(" column " AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SS\"Z\"')"
#define TASK_COLUMNS "id, title, done, " ISO_UTC("created_at") ", " ISO_UTC("updated_at")

constexpr const char* kSelectById = "SELECT " TASK_COLUMNS " FROM tasks WHERE id = $1::bigint";

constexpr const char* kInsert = "INSERT INTO tasks (title) VALUES ($1) RETURNING " TASK_COLUMNS;

constexpr const char* kInsertExample = "INSERT INTO tasks (title, done) VALUES ($1, $2::boolean)";

// NULL for $1 or $2 means "keep the current value".
constexpr const char* kUpdate =
    "UPDATE tasks SET title = COALESCE($1, title), done = COALESCE($2::boolean, done), updated_at = now() "
    "WHERE id = $3::bigint RETURNING " TASK_COLUMNS;

constexpr const char* kDelete = "DELETE FROM tasks WHERE id = $1::bigint";

constexpr const char* kStats =
    "SELECT COUNT(*), COUNT(*) FILTER (WHERE done), COUNT(*) FILTER (WHERE NOT done) FROM tasks";

// Shared WHERE clause for GET /tasks. A NULL parameter disables its filter.
//   $1 done   $2 ILIKE pattern (ILIKE = case-insensitive LIKE)
#define LIST_WHERE \
    " WHERE ($1::boolean IS NULL OR done = $1::boolean) AND ($2::text IS NULL OR title ILIKE $2::text ESCAPE '\\')"

constexpr const char* kListCount = "SELECT COUNT(*) FROM tasks" LIST_WHERE;

//   $3 LIMIT (NULL = no limit)   $4 OFFSET
constexpr const char* kListPrefix = "SELECT " TASK_COLUMNS " FROM tasks" LIST_WHERE " ORDER BY ";
constexpr const char* kListSuffix = " LIMIT $3::bigint OFFSET $4::bigint";

#undef LIST_WHERE
#undef TASK_COLUMNS
#undef ISO_UTC

// ORDER BY whitelist. Column names can't be sent as parameters, so the sort
// field is an enum (validated by the HTTP layer) mapped to one of these fixed
// fragments. `id` breaks ties so the order is always deterministic.
// lower(title) COLLATE "C" is the Postgres version of SQLite's COLLATE NOCASE:
// case-insensitive, and the same order whatever locale the database uses.
std::string_view order_by(const TaskSort& sort) {
    switch (sort.field) {
        case SortField::Id:        return sort.descending ? "id DESC" : "id ASC";
        case SortField::Title:     return sort.descending ? "lower(title) COLLATE \"C\" DESC, id DESC"
                                                          : "lower(title) COLLATE \"C\" ASC, id ASC";
        case SortField::Done:      return sort.descending ? "done DESC, id DESC" : "done ASC, id ASC";
        case SortField::CreatedAt: return sort.descending ? "created_at DESC, id DESC" : "created_at ASC, id ASC";
        case SortField::UpdatedAt: return sort.descending ? "updated_at DESC, id DESC" : "updated_at ASC, id ASC";
    }
    return "id ASC";
}

// Escapes LIKE wildcards so a search for "100%" matches the literal text.
std::string like_contains_pattern(std::string_view needle) {
    std::string pattern = "%";
    for (char c : needle) {
        if (c == '%' || c == '_' || c == '\\') pattern += '\\';
        pattern += c;
    }
    pattern += '%';
    return pattern;
}

std::string to_param(bool value) { return value ? "true" : "false"; }

std::string to_param(long long value) { return std::to_string(value); }

// size_t -> bigint text, clamped so ?limit=huge means "everything" instead of an overflow error.
std::string to_param(std::size_t value) {
    constexpr auto max = static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max());
    return std::to_string(value > max ? max : value);
}

Task read_task(const pg::Result& result, int row) {
    return Task{
        result.int64(row, 0),
        result.text(row, 1),
        result.boolean(row, 2),
        result.text(row, 3),
        result.text(row, 4),
    };
}

std::vector<Task> read_tasks(const pg::Result& result) {
    std::vector<Task> tasks;
    tasks.reserve(static_cast<std::size_t>(result.rows()));
    for (int row = 0; row < result.rows(); ++row) tasks.push_back(read_task(result, row));
    return tasks;
}

}  // namespace

PostgresTaskRepository::PostgresTaskRepository(const std::string& conninfo) : conn_(conninfo) {
    // A clear message for the most likely setup mistake, instead of a bare
    // 'relation "tasks" does not exist' on the first request.
    if (conn_.query("SELECT to_regclass('tasks') IS NULL").boolean(0, 0)) {
        throw pg::Error("table \"tasks\" does not exist in " + conn_.describe() +
                            ". Create it with db/init.sql (docker compose runs it on the first start of a new volume).",
                        "42P01");
    }

    // The lock makes a second server that starts at the same moment wait here,
    // so the two can't both see an empty table and both insert the examples.
    // SHARE ROW EXCLUSIVE conflicts with itself and with writes, not with reads.
    pg::Transaction tx(conn_);
    conn_.exec("LOCK TABLE tasks IN SHARE ROW EXCLUSIVE MODE");
    if (!conn_.query("SELECT EXISTS (SELECT 1 FROM tasks)").boolean(0, 0)) insert_example_tasks();
    tx.commit();
}

std::string PostgresTaskRepository::describe() const {
    std::lock_guard lock(mutex_);
    return conn_.describe();
}

void PostgresTaskRepository::insert_example_tasks() {
    for (const auto& example : kExampleTasks) {
        conn_.query(kInsertExample, {example.title, to_param(example.done)});
    }
}

TaskPage PostgresTaskRepository::list(const TaskQuery& query) const {
    std::lock_guard lock(mutex_);
    conn_.ensure_connected();

    const pg::Param done = query.done ? pg::Param(to_param(*query.done)) : std::nullopt;
    const pg::Param pattern = query.search ? pg::Param(like_contains_pattern(*query.search)) : std::nullopt;
    const pg::Param limit = query.limit ? pg::Param(to_param(*query.limit)) : std::nullopt;

    // REPEATABLE READ: the count and the page come from the same snapshot, even
    // if another request inserts a row between the two queries.
    pg::Transaction tx(conn_);
    conn_.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");

    TaskPage page;
    page.total = static_cast<std::size_t>(conn_.query(kListCount, {done, pattern}).int64(0, 0));

    std::string sql = kListPrefix;
    sql += order_by(query.sort);
    sql += kListSuffix;
    page.items = read_tasks(conn_.query(sql, {done, pattern, limit, to_param(query.offset)}));

    tx.commit();
    return page;
}

std::optional<Task> PostgresTaskRepository::get(long long id) const {
    std::lock_guard lock(mutex_);
    conn_.ensure_connected();
    pg::Result result = conn_.query(kSelectById, {to_param(id)});
    if (result.rows() == 0) return std::nullopt;
    return read_task(result, 0);
}

Task PostgresTaskRepository::create(const std::string& title) {
    std::lock_guard lock(mutex_);
    conn_.ensure_connected();
    return read_task(conn_.query(kInsert, {title}), 0);  // RETURNING always yields the inserted row
}

std::optional<Task> PostgresTaskRepository::update(long long id, const std::optional<std::string>& title,
                                                   std::optional<bool> done) {
    std::lock_guard lock(mutex_);
    conn_.ensure_connected();
    const pg::Param done_param = done ? pg::Param(to_param(*done)) : std::nullopt;
    pg::Result result = conn_.query(kUpdate, {title, done_param, to_param(id)});
    if (result.rows() == 0) return std::nullopt;  // no row with this id
    return read_task(result, 0);
}

bool PostgresTaskRepository::remove(long long id) {
    std::lock_guard lock(mutex_);
    conn_.ensure_connected();
    return conn_.query(kDelete, {to_param(id)}).affected_rows() > 0;
}

TaskStats PostgresTaskRepository::stats() const {
    std::lock_guard lock(mutex_);
    conn_.ensure_connected();
    pg::Result result = conn_.query(kStats);
    return TaskStats{
        static_cast<std::size_t>(result.int64(0, 0)),
        static_cast<std::size_t>(result.int64(0, 1)),
        static_cast<std::size_t>(result.int64(0, 2)),
    };
}

std::vector<Task> PostgresTaskRepository::reset() {
    std::lock_guard lock(mutex_);
    conn_.ensure_connected();
    pg::Transaction tx(conn_);
    // RESTART IDENTITY resets the id sequence, so the example tasks get ids 1, 2, 3 again.
    conn_.exec("TRUNCATE tasks RESTART IDENTITY");
    insert_example_tasks();
    std::vector<Task> tasks = list_all_unlocked();
    tx.commit();
    return tasks;
}

std::vector<Task> PostgresTaskRepository::list_all_unlocked() const {
    std::string sql = kListPrefix;
    sql += order_by({});
    sql += kListSuffix;
    return read_tasks(conn_.query(sql, {std::nullopt, std::nullopt, std::nullopt, "0"}));
}
