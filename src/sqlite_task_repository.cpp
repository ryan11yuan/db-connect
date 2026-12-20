#include "sqlite_task_repository.hpp"

#include <cstdint>
#include <limits>
#include <string_view>

namespace {

// ---------------------------------------------------------------------------
// SQL. Every statement is a fixed string; values are always bound with
// bind_*(), never pasted into the SQL text.
// ---------------------------------------------------------------------------

constexpr const char* kCreateTable = R"SQL(
CREATE TABLE IF NOT EXISTS tasks (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  title TEXT NOT NULL,
  done INTEGER NOT NULL DEFAULT 0,
  created_at TEXT NOT NULL DEFAULT (datetime('now')),
  updated_at TEXT NOT NULL DEFAULT (datetime('now'))
);
)SQL";

// The columns of a Task, in Task field order. Timestamps are stored as SQLite's
// datetime('now') ("2026-12-18 13:05:42", UTC) and returned as ISO 8601
// ("2026-12-18T13:05:42Z"). A value SQLite can't parse (e.g. typed in by hand
// in DB Browser) is returned unchanged.
#define TASK_COLUMNS                                                       \
    "id, title, done, "                                                    \
    "COALESCE(strftime('%Y-%m-%dT%H:%M:%SZ', created_at), created_at), "  \
    "COALESCE(strftime('%Y-%m-%dT%H:%M:%SZ', updated_at), updated_at)"

constexpr const char* kSelectById = "SELECT " TASK_COLUMNS " FROM tasks WHERE id = ?1";

constexpr const char* kInsert = "INSERT INTO tasks (title) VALUES (?1) RETURNING " TASK_COLUMNS;

constexpr const char* kInsertExample = "INSERT INTO tasks (title, done) VALUES (?1, ?2)";

// NULL for ?1 or ?2 means "keep the current value".
constexpr const char* kUpdate =
    "UPDATE tasks SET title = COALESCE(?1, title), done = COALESCE(?2, done), updated_at = datetime('now') "
    "WHERE id = ?3 RETURNING " TASK_COLUMNS;

constexpr const char* kDelete = "DELETE FROM tasks WHERE id = ?1";

constexpr const char* kStats =
    "SELECT COUNT(*), COUNT(*) FILTER (WHERE done <> 0), COUNT(*) FILTER (WHERE done = 0) FROM tasks";

constexpr const char* kCount = "SELECT COUNT(*) FROM tasks";

// Shared WHERE clause for GET /tasks. A NULL parameter disables its filter.
//   ?1 done (0/1)   ?2 LIKE pattern
#define LIST_WHERE " WHERE (?1 IS NULL OR done = ?1) AND (?2 IS NULL OR title LIKE ?2 ESCAPE '\\')"

constexpr const char* kListCount = "SELECT COUNT(*) FROM tasks" LIST_WHERE;

//   ?3 LIMIT (-1 = no limit)   ?4 OFFSET
constexpr const char* kListPrefix = "SELECT " TASK_COLUMNS " FROM tasks" LIST_WHERE " ORDER BY ";
constexpr const char* kListSuffix = " LIMIT ?3 OFFSET ?4";

#undef LIST_WHERE
#undef TASK_COLUMNS

// ORDER BY whitelist. Column names can't be bound as parameters, so the sort
// field is an enum (validated by the HTTP layer) mapped to one of these fixed
// fragments. `id` breaks ties so the order is always deterministic.
std::string_view order_by(const TaskSort& sort) {
    switch (sort.field) {
        case SortField::Id:        return sort.descending ? "id DESC" : "id ASC";
        case SortField::Title:     return sort.descending ? "title COLLATE NOCASE DESC, id DESC"
                                                          : "title COLLATE NOCASE ASC, id ASC";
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

std::int64_t clamp_to_int64(std::size_t value) {
    constexpr auto max = static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max());
    return static_cast<std::int64_t>(value > max ? max : value);
}

Task read_task(const sqlite::Statement& stmt) {
    return Task{
        stmt.column_int64(0),
        stmt.column_text(1),
        stmt.column_int64(2) != 0,
        stmt.column_text(3),
        stmt.column_text(4),
    };
}

}  // namespace

SqliteTaskRepository::SqliteTaskRepository(const std::string& path) : db_(path) {
    db_.set_busy_timeout(kBusyTimeoutMs);
    db_.exec("PRAGMA journal_mode = WAL");
    db_.exec("PRAGMA synchronous = NORMAL");  // safe with WAL: a power cut can lose the last commit, never corrupt
    db_.exec(kCreateTable);

    // IMMEDIATE takes the write lock before counting, so two servers starting
    // at the same time can't both see an empty table and both insert.
    sqlite::Transaction tx(db_, sqlite::Transaction::Mode::Immediate);
    auto count = db_.prepare(kCount);
    count.step();
    if (count.column_int64(0) == 0) insert_example_tasks();
    tx.commit();
}

void SqliteTaskRepository::insert_example_tasks() {
    for (const auto& example : kExampleTasks) {
        auto stmt = db_.prepare(kInsertExample);
        stmt.bind_text(1, example.title).bind_int64(2, example.done ? 1 : 0).run();
    }
}

TaskPage SqliteTaskRepository::list(const TaskQuery& query) const {
    std::lock_guard lock(mutex_);

    const auto bind_filters = [&query](sqlite::Statement& stmt) {
        if (query.done) {
            stmt.bind_int64(1, *query.done ? 1 : 0);
        } else {
            stmt.bind_null(1);
        }
        if (query.search) {
            stmt.bind_text(2, like_contains_pattern(*query.search));
        } else {
            stmt.bind_null(2);
        }
    };

    // One read transaction, so the count and the page come from the same snapshot.
    sqlite::Transaction tx(db_);
    TaskPage page;

    auto count = db_.prepare(kListCount);
    bind_filters(count);
    count.step();
    page.total = static_cast<std::size_t>(count.column_int64(0));

    std::string sql = kListPrefix;
    sql += order_by(query.sort);
    sql += kListSuffix;
    auto select = db_.prepare(sql);
    bind_filters(select);
    select.bind_int64(3, query.limit ? clamp_to_int64(*query.limit) : -1);
    select.bind_int64(4, clamp_to_int64(query.offset));
    while (select.step()) page.items.push_back(read_task(select));

    tx.commit();
    return page;
}

std::optional<Task> SqliteTaskRepository::get(long long id) const {
    std::lock_guard lock(mutex_);
    auto stmt = db_.prepare(kSelectById);
    stmt.bind_int64(1, id);
    if (!stmt.step()) return std::nullopt;
    return read_task(stmt);
}

Task SqliteTaskRepository::create(const std::string& title) {
    std::lock_guard lock(mutex_);
    auto stmt = db_.prepare(kInsert);
    stmt.bind_text(1, title);
    stmt.step();  // RETURNING always yields the inserted row
    Task task = read_task(stmt);
    stmt.run();
    return task;
}

std::optional<Task> SqliteTaskRepository::update(long long id, const std::optional<std::string>& title,
                                                 std::optional<bool> done) {
    std::lock_guard lock(mutex_);
    auto stmt = db_.prepare(kUpdate);
    if (title) {
        stmt.bind_text(1, *title);
    } else {
        stmt.bind_null(1);
    }
    if (done) {
        stmt.bind_int64(2, *done ? 1 : 0);
    } else {
        stmt.bind_null(2);
    }
    stmt.bind_int64(3, id);
    if (!stmt.step()) return std::nullopt;  // no row with this id
    Task task = read_task(stmt);
    stmt.run();
    return task;
}

bool SqliteTaskRepository::remove(long long id) {
    std::lock_guard lock(mutex_);
    auto stmt = db_.prepare(kDelete);
    stmt.bind_int64(1, id);
    stmt.run();
    return db_.changes() > 0;
}

TaskStats SqliteTaskRepository::stats() const {
    std::lock_guard lock(mutex_);
    auto stmt = db_.prepare(kStats);
    stmt.step();
    return TaskStats{
        static_cast<std::size_t>(stmt.column_int64(0)),
        static_cast<std::size_t>(stmt.column_int64(1)),
        static_cast<std::size_t>(stmt.column_int64(2)),
    };
}

std::vector<Task> SqliteTaskRepository::reset() {
    std::lock_guard lock(mutex_);
    sqlite::Transaction tx(db_, sqlite::Transaction::Mode::Immediate);
    db_.exec("DELETE FROM tasks");
    // Restart AUTOINCREMENT so the example tasks get ids 1, 2, 3 again.
    db_.exec("DELETE FROM sqlite_sequence WHERE name = 'tasks'");
    insert_example_tasks();
    std::vector<Task> tasks = list_all_unlocked();
    tx.commit();
    return tasks;
}

std::vector<Task> SqliteTaskRepository::list_all_unlocked() const {
    std::string sql = kListPrefix;
    sql += order_by({});
    sql += kListSuffix;
    auto stmt = db_.prepare(sql);
    stmt.bind_null(1).bind_null(2).bind_int64(3, -1).bind_int64(4, 0);
    std::vector<Task> tasks;
    while (stmt.step()) tasks.push_back(read_task(stmt));
    return tasks;
}
