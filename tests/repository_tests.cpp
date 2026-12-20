// Storage-layer tests: SqliteTaskRepository against a real, temporary database file.

#include <optional>
#include <regex>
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

bool is_iso_timestamp(const std::string& s) {
    static const std::regex iso(R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z)");
    return std::regex_match(s, iso);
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
    TaskPage page = repo.list();
    ASSERT_EQ(page.total, 3u);
    EXPECT_EQ(ids_of(page.items), (std::vector<long long>{1, 2, 3}));
    EXPECT_EQ(titles_of(page.items),
              (std::vector<std::string>{"Buy groceries", "Write the project README", "Walk the dog"}));
    EXPECT_FALSE(page.items[0].done);
    EXPECT_TRUE(page.items[1].done);
    EXPECT_FALSE(page.items[2].done);
}

TEST_F(RepositoryTest, SeedsOnlyOnceAcrossTwoStartups) {
    { SqliteTaskRepository first_startup(db.path()); }
    SqliteTaskRepository second_startup(db.path());
    EXPECT_EQ(second_startup.list().total, 3u);
    EXPECT_EQ(query_int(db.path(), "SELECT COUNT(*) FROM tasks"), 3);
}

TEST_F(RepositoryTest, DoesNotReseedATableThatStillHasTasks) {
    {
        SqliteTaskRepository repo(db.path());
        ASSERT_TRUE(repo.remove(1));
        ASSERT_TRUE(repo.remove(2));
    }
    SqliteTaskRepository reopened(db.path());
    EXPECT_EQ(ids_of(reopened.list().items), (std::vector<long long>{3}));
}

// ---------------------------------------------------------------------------
// CRUD
// ---------------------------------------------------------------------------

TEST_F(RepositoryTest, FullCrudCycle) {
    SqliteTaskRepository repo(db.path());

    // Create
    Task created = repo.create("Learn SQLite");
    EXPECT_EQ(created.id, 4);
    EXPECT_EQ(created.title, "Learn SQLite");
    EXPECT_FALSE(created.done);
    EXPECT_TRUE(is_iso_timestamp(created.created_at)) << created.created_at;
    EXPECT_EQ(created.created_at, created.updated_at);

    // Read
    auto fetched = repo.get(created.id);
    ASSERT_TRUE(fetched.has_value());
    EXPECT_EQ(fetched->title, "Learn SQLite");
    EXPECT_EQ(fetched->created_at, created.created_at);
    EXPECT_EQ(repo.list().total, 4u);

    // Update: title only, then done only, then both
    auto renamed = repo.update(created.id, "Learn SQLite well", std::nullopt);
    ASSERT_TRUE(renamed.has_value());
    EXPECT_EQ(renamed->title, "Learn SQLite well");
    EXPECT_FALSE(renamed->done);

    auto finished = repo.update(created.id, std::nullopt, true);
    ASSERT_TRUE(finished.has_value());
    EXPECT_EQ(finished->title, "Learn SQLite well");
    EXPECT_TRUE(finished->done);

    auto both = repo.update(created.id, "Done learning", false);
    ASSERT_TRUE(both.has_value());
    EXPECT_EQ(both->title, "Done learning");
    EXPECT_FALSE(both->done);
    EXPECT_EQ(both->created_at, created.created_at);
    EXPECT_TRUE(is_iso_timestamp(both->updated_at));
    EXPECT_GE(both->updated_at, created.updated_at);

    // Delete
    EXPECT_TRUE(repo.remove(created.id));
    EXPECT_FALSE(repo.get(created.id).has_value());
    EXPECT_EQ(repo.list().total, 3u);
}

TEST_F(RepositoryTest, UnknownIdIsReportedAsMissing) {
    SqliteTaskRepository repo(db.path());
    EXPECT_FALSE(repo.get(999).has_value());
    EXPECT_FALSE(repo.update(999, "x", true).has_value());
    EXPECT_FALSE(repo.remove(999));
    EXPECT_EQ(repo.list().total, 3u);  // nothing was created by the failed update
}

TEST_F(RepositoryTest, UpdateSetsUpdatedAt) {
    SqliteTaskRepository repo(db.path());
    {
        // Backdate task 1 so the change is visible within the same second.
        sqlite::Database raw(db.path());
        raw.exec("UPDATE tasks SET updated_at = '2000-01-01 00:00:00', created_at = '2000-01-01 00:00:00' WHERE id = 1");
    }
    auto updated = repo.update(1, std::nullopt, true);
    ASSERT_TRUE(updated.has_value());
    EXPECT_EQ(updated->created_at, "2000-01-01T00:00:00Z");
    EXPECT_GT(updated->updated_at, "2000-01-01T00:00:00Z");
}

TEST_F(RepositoryTest, IdsAreNeverReused) {
    SqliteTaskRepository repo(db.path());
    Task a = repo.create("a");
    ASSERT_TRUE(repo.remove(a.id));
    Task b = repo.create("b");
    EXPECT_EQ(b.id, a.id + 1);  // AUTOINCREMENT
}

TEST_F(RepositoryTest, ValuesAreBoundNotConcatenated) {
    SqliteTaskRepository repo(db.path());
    const std::string evil = "x'); DROP TABLE tasks; --";
    Task task = repo.create(evil);
    EXPECT_EQ(repo.get(task.id)->title, evil);
    EXPECT_EQ(repo.list().total, 4u);

    auto found = repo.list(TaskQuery{.search = "DROP TABLE"});
    EXPECT_EQ(ids_of(found.items), (std::vector<long long>{task.id}));
}

// ---------------------------------------------------------------------------
// Persistence
// ---------------------------------------------------------------------------

TEST_F(RepositoryTest, DataSurvivesCloseAndReopen) {
    long long kept_id = 0;
    {
        SqliteTaskRepository repo(db.path());
        kept_id = repo.create("Persist me").id;
        repo.create("Delete me");
        ASSERT_TRUE(repo.update(kept_id, std::nullopt, true).has_value());
        ASSERT_TRUE(repo.update(1, "Buy groceries and milk", std::nullopt).has_value());
        ASSERT_TRUE(repo.remove(kept_id + 1));
    }  // connection closed here

    SqliteTaskRepository reopened(db.path());
    EXPECT_EQ(ids_of(reopened.list().items), (std::vector<long long>{1, 2, 3, kept_id}));
    auto kept = reopened.get(kept_id);
    ASSERT_TRUE(kept.has_value());
    EXPECT_EQ(kept->title, "Persist me");
    EXPECT_TRUE(kept->done);
    EXPECT_EQ(reopened.get(1)->title, "Buy groceries and milk");
    EXPECT_FALSE(reopened.get(kept_id + 1).has_value());

    // AUTOINCREMENT state survives too: the deleted id is not handed out again.
    EXPECT_EQ(reopened.create("Next").id, kept_id + 2);
}

// ---------------------------------------------------------------------------
// Search, filter, sort, pagination, stats, reset
// ---------------------------------------------------------------------------

TEST_F(RepositoryTest, SearchIsCaseInsensitiveSubstring) {
    SqliteTaskRepository repo(db.path());
    repo.create("Buy MILK");
    EXPECT_EQ(titles_of(repo.list(TaskQuery{.search = "milk"}).items), (std::vector<std::string>{"Buy MILK"}));
    EXPECT_EQ(repo.list(TaskQuery{.search = "BUY"}).total, 2u);
    EXPECT_EQ(repo.list(TaskQuery{.search = "zebra"}).total, 0u);
}

TEST_F(RepositoryTest, SearchTreatsLikeWildcardsLiterally) {
    SqliteTaskRepository repo(db.path());
    Task percent = repo.create("Save 100% of it");
    Task underscore = repo.create("snake_case");
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.search = "%"}).items), (std::vector<long long>{percent.id}));
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.search = "_"}).items), (std::vector<long long>{underscore.id}));
    EXPECT_EQ(repo.list(TaskQuery{.search = "e_c"}).total, 1u);
}

TEST_F(RepositoryTest, FiltersByDone) {
    SqliteTaskRepository repo(db.path());
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.done = true}).items), (std::vector<long long>{2}));
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.done = false}).items), (std::vector<long long>{1, 3}));
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.done = false, .search = "dog"}).items), (std::vector<long long>{3}));
}

TEST_F(RepositoryTest, SortsByWhitelistedColumns) {
    SqliteTaskRepository repo(db.path());
    repo.create("apple");  // id 4; lower case sorts with the rest (NOCASE)

    TaskQuery by_title{.sort = {SortField::Title, false}};
    EXPECT_EQ(titles_of(repo.list(by_title).items),
              (std::vector<std::string>{"apple", "Buy groceries", "Walk the dog", "Write the project README"}));

    TaskQuery by_title_desc{.sort = {SortField::Title, true}};
    EXPECT_EQ(ids_of(repo.list(by_title_desc).items), (std::vector<long long>{2, 3, 1, 4}));

    TaskQuery by_id_desc{.sort = {SortField::Id, true}};
    EXPECT_EQ(ids_of(repo.list(by_id_desc).items), (std::vector<long long>{4, 3, 2, 1}));

    TaskQuery by_done{.sort = {SortField::Done, false}};
    EXPECT_EQ(ids_of(repo.list(by_done).items), (std::vector<long long>{1, 3, 4, 2}));
}

TEST_F(RepositoryTest, PaginatesAfterFiltering) {
    SqliteTaskRepository repo(db.path());
    repo.create("Fourth");
    repo.create("Fifth");

    TaskPage page = repo.list(TaskQuery{.offset = 2, .limit = 2});
    EXPECT_EQ(ids_of(page.items), (std::vector<long long>{3, 4}));
    EXPECT_EQ(page.total, 5u);

    TaskPage filtered = repo.list(TaskQuery{.done = false, .offset = 1, .limit = 1});
    EXPECT_EQ(ids_of(filtered.items), (std::vector<long long>{3}));
    EXPECT_EQ(filtered.total, 4u);

    EXPECT_TRUE(repo.list(TaskQuery{.offset = 100}).items.empty());
    EXPECT_TRUE(repo.list(TaskQuery{.limit = 0}).items.empty());
    EXPECT_EQ(repo.list(TaskQuery{.limit = static_cast<std::size_t>(-1)}).items.size(), 5u);
}

TEST_F(RepositoryTest, StatsCountsTotalDoneAndOpen) {
    SqliteTaskRepository repo(db.path());
    TaskStats before = repo.stats();
    EXPECT_EQ(before.total, 3u);
    EXPECT_EQ(before.done, 1u);
    EXPECT_EQ(before.open, 2u);

    repo.update(1, std::nullopt, true);
    repo.create("New");
    TaskStats after = repo.stats();
    EXPECT_EQ(after.total, 4u);
    EXPECT_EQ(after.done, 2u);
    EXPECT_EQ(after.open, 2u);
}

TEST_F(RepositoryTest, ResetRestoresExampleTasksWithIdsFromOne) {
    SqliteTaskRepository repo(db.path());
    repo.remove(1);
    repo.create("Extra");
    std::vector<Task> tasks = repo.reset();
    EXPECT_EQ(ids_of(tasks), (std::vector<long long>{1, 2, 3}));
    EXPECT_EQ(titles_of(tasks), titles_of(repo.list().items));
    EXPECT_EQ(repo.create("After reset").id, 4);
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
                repo.update(task.id, std::nullopt, i % 2 == 0);
                repo.list(TaskQuery{.search = "t"});
                repo.stats();
            }
        });
    }
    for (auto& thread : threads) thread.join();

    std::set<long long> unique;
    for (const auto& v : ids) unique.insert(v.begin(), v.end());
    EXPECT_EQ(unique.size(), static_cast<std::size_t>(kThreads * kPerThread));
    EXPECT_EQ(repo.stats().total, static_cast<std::size_t>(3 + kThreads * kPerThread));
}

TEST_F(RepositoryTest, OpeningAnUnwritablePathThrows) {
    EXPECT_THROW(SqliteTaskRepository("/nonexistent-dir/for/sure/tasks.db"), sqlite::Error);
}
