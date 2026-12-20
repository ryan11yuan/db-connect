// Storage-layer tests: SqliteTaskRepository against a real, temporary database file.

#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "sqlite.hpp"
#include "sqlite_task_repository.hpp"
#include "temp_database.hpp"

namespace {

std::vector<long long> ids_of(const std::vector<Task>& tasks) {
    std::vector<long long> ids;
    for (const auto& t : tasks) ids.push_back(t.id);
    return ids;
}

std::vector<std::string> titles_of(const std::vector<Task>& tasks) {
    std::vector<std::string> titles;
    for (const auto& t : tasks) titles.push_back(t.title);
    return titles;
}

// Reads a single integer with a fixed SQL query, bypassing the repository.
long long query_int(const std::string& db_path, const char* sql) {
    sqlite::Database db(db_path);
    auto stmt = db.prepare(sql);
    EXPECT_TRUE(stmt.step());
    return stmt.column_int64(0);
}

class RepositoryTest : public ::testing::Test {
protected:
    TempDatabase db;
};

}  // namespace

// ---------------------------------------------------------------------------
// Startup: file, table, pragmas, seeding
// ---------------------------------------------------------------------------

TEST_F(RepositoryTest, CreatesDatabaseFileIfMissing) {
    ASSERT_FALSE(db.exists());
    SqliteTaskRepository repo(db.path());
    EXPECT_TRUE(db.exists());
}

TEST_F(RepositoryTest, CreatesTasksTableWithExpectedColumns) {
    { SqliteTaskRepository repo(db.path()); }

    sqlite::Database raw(db.path());
    auto stmt = raw.prepare("SELECT name, type, \"notnull\", pk FROM pragma_table_info('tasks') ORDER BY cid");
    struct Column {
        std::string name, type;
        long long notnull, pk;
    };
    std::vector<Column> columns;
    while (stmt.step()) {
        columns.push_back({stmt.column_text(0), stmt.column_text(1), stmt.column_int64(2), stmt.column_int64(3)});
    }
    ASSERT_EQ(columns.size(), 5u);
    EXPECT_EQ(columns[0].name, "id");
    EXPECT_EQ(columns[0].type, "INTEGER");
    EXPECT_EQ(columns[0].pk, 1);
    EXPECT_EQ(columns[1].name, "title");
    EXPECT_EQ(columns[1].type, "TEXT");
    EXPECT_EQ(columns[1].notnull, 1);
    EXPECT_EQ(columns[2].name, "done");
    EXPECT_EQ(columns[2].type, "INTEGER");
    EXPECT_EQ(columns[2].notnull, 1);
    EXPECT_EQ(columns[3].name, "created_at");
    EXPECT_EQ(columns[4].name, "updated_at");

    // AUTOINCREMENT creates the sqlite_sequence bookkeeping table.
    EXPECT_EQ(query_int(db.path(), "SELECT COUNT(*) FROM sqlite_master WHERE name = 'sqlite_sequence'"), 1);
}

TEST_F(RepositoryTest, UsesWalJournalMode) {
    SqliteTaskRepository repo(db.path());
    sqlite::Database raw(db.path());
    auto stmt = raw.prepare("PRAGMA journal_mode");
    ASSERT_TRUE(stmt.step());
    EXPECT_EQ(stmt.column_text(0), "wal");
}

TEST_F(RepositoryTest, SeedsThreeExampleTasksIntoEmptyTable) {
    SqliteTaskRepository repo(db.path());
    std::vector<Task> tasks = repo.list();
    ASSERT_EQ(tasks.size(), 3u);
    EXPECT_EQ(ids_of(tasks), (std::vector<long long>{1, 2, 3}));
    EXPECT_EQ(titles_of(tasks),
              (std::vector<std::string>{"Buy groceries", "Write the project README", "Walk the dog"}));
    EXPECT_FALSE(tasks[0].done);
    EXPECT_TRUE(tasks[1].done);
    EXPECT_FALSE(tasks[2].done);
}

TEST_F(RepositoryTest, SeedsOnlyOnceAcrossTwoStartups) {
    { SqliteTaskRepository first_startup(db.path()); }
    SqliteTaskRepository second_startup(db.path());
    EXPECT_EQ(second_startup.list().size(), 3u);
    EXPECT_EQ(query_int(db.path(), "SELECT COUNT(*) FROM tasks"), 3);
}

TEST_F(RepositoryTest, DoesNotReseedATableThatStillHasTasks) {
    { SqliteTaskRepository repo(db.path()); }
    {
        sqlite::Database raw(db.path());
        raw.exec("DELETE FROM tasks WHERE id IN (1, 2)");
    }
    SqliteTaskRepository reopened(db.path());
    EXPECT_EQ(ids_of(reopened.list()), (std::vector<long long>{3}));
}

// ---------------------------------------------------------------------------
// Read
// ---------------------------------------------------------------------------

TEST_F(RepositoryTest, ListReturnsTasksInIdOrder) {
    {
        // Insert out of order straight into the table; list() must still sort by id.
        SqliteTaskRepository repo(db.path());
        sqlite::Database raw(db.path());
        raw.exec("INSERT INTO tasks (id, title) VALUES (10, 'Ten'), (5, 'Five')");
    }
    SqliteTaskRepository repo(db.path());
    EXPECT_EQ(ids_of(repo.list()), (std::vector<long long>{1, 2, 3, 5, 10}));
}

TEST_F(RepositoryTest, GetReturnsTheTaskOrNothing) {
    SqliteTaskRepository repo(db.path());
    std::optional<Task> task = repo.get(2);
    ASSERT_TRUE(task.has_value());
    EXPECT_EQ(task->id, 2);
    EXPECT_EQ(task->title, "Write the project README");
    EXPECT_TRUE(task->done);

    EXPECT_FALSE(repo.get(999).has_value());
    EXPECT_FALSE(repo.get(0).has_value());
    EXPECT_FALSE(repo.get(-1).has_value());
}

// ---------------------------------------------------------------------------
// Create
// ---------------------------------------------------------------------------

TEST_F(RepositoryTest, CreateInsertsAndReturnsTheNewRow) {
    SqliteTaskRepository repo(db.path());
    Task created = repo.create("Learn SQLite");
    EXPECT_EQ(created.id, 4);
    EXPECT_EQ(created.title, "Learn SQLite");
    EXPECT_FALSE(created.done);

    auto fetched = repo.get(created.id);
    ASSERT_TRUE(fetched.has_value());
    EXPECT_EQ(fetched->title, "Learn SQLite");
    EXPECT_EQ(repo.list().size(), 4u);
    EXPECT_EQ(repo.create("Another").id, 5);
}

TEST_F(RepositoryTest, ValuesAreBoundNotConcatenated) {
    SqliteTaskRepository repo(db.path());
    const std::string evil = "x'); DROP TABLE tasks; --";
    Task task = repo.create(evil);
    EXPECT_EQ(repo.get(task.id)->title, evil);
    EXPECT_EQ(repo.list().size(), 4u);
}

// ---------------------------------------------------------------------------
// Persistence
// ---------------------------------------------------------------------------

TEST_F(RepositoryTest, DataSurvivesCloseAndReopen) {
    {
        SqliteTaskRepository repo(db.path());
        repo.create("Persist me");
        repo.create("Me too");
    }  // connection closed here

    SqliteTaskRepository reopened(db.path());
    EXPECT_EQ(ids_of(reopened.list()), (std::vector<long long>{1, 2, 3, 4, 5}));
    EXPECT_EQ(reopened.get(4)->title, "Persist me");
    EXPECT_EQ(reopened.get(5)->title, "Me too");
}

// ---------------------------------------------------------------------------
// Thread safety
// ---------------------------------------------------------------------------

TEST_F(RepositoryTest, ConcurrentWritesFromManyThreads) {
    SqliteTaskRepository repo(db.path());
    constexpr int kThreads = 8;
    constexpr int kPerThread = 25;

    std::vector<std::thread> threads;
    std::vector<std::vector<long long>> ids(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < kPerThread; ++i) {
                Task task = repo.create("t" + std::to_string(t) + "-" + std::to_string(i));
                ids[t].push_back(task.id);
                repo.get(task.id);
                repo.list();
            }
        });
    }
    for (auto& thread : threads) thread.join();

    std::set<long long> unique;
    for (const auto& v : ids) unique.insert(v.begin(), v.end());
    EXPECT_EQ(unique.size(), static_cast<std::size_t>(kThreads * kPerThread));
    EXPECT_EQ(repo.list().size(), static_cast<std::size_t>(3 + kThreads * kPerThread));
}

TEST_F(RepositoryTest, OpeningAnUnwritablePathThrows) {
    EXPECT_THROW(SqliteTaskRepository("/nonexistent-dir/for/sure/tasks.db"), sqlite::Error);
}
