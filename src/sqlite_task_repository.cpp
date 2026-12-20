#include "sqlite_task_repository.hpp"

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

// The columns of a Task, in Task field order.
#define TASK_COLUMNS "id, title, done"

constexpr const char* kSelectAll = "SELECT " TASK_COLUMNS " FROM tasks ORDER BY id";

constexpr const char* kSelectById = "SELECT " TASK_COLUMNS " FROM tasks WHERE id = ?1";

constexpr const char* kInsert = "INSERT INTO tasks (title) VALUES (?1) RETURNING " TASK_COLUMNS;

constexpr const char* kInsertExample = "INSERT INTO tasks (title, done) VALUES (?1, ?2)";

// NULL for ?1 or ?2 means "keep the current value".
constexpr const char* kUpdate =
    "UPDATE tasks SET title = COALESCE(?1, title), done = COALESCE(?2, done), updated_at = datetime('now') "
    "WHERE id = ?3 RETURNING " TASK_COLUMNS;

constexpr const char* kDelete = "DELETE FROM tasks WHERE id = ?1";

constexpr const char* kCount = "SELECT COUNT(*) FROM tasks";

#undef TASK_COLUMNS

Task read_task(const sqlite::Statement& stmt) {
    return Task{
        stmt.column_int64(0),
        stmt.column_text(1),
        stmt.column_int64(2) != 0,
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

std::vector<Task> SqliteTaskRepository::list() const {
    std::lock_guard lock(mutex_);
    auto stmt = db_.prepare(kSelectAll);
    std::vector<Task> tasks;
    while (stmt.step()) tasks.push_back(read_task(stmt));
    return tasks;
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
