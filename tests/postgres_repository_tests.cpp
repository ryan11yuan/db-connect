// Storage-layer tests: PostgresTaskRepository against a real PostgreSQL server.
// Skipped unless TEST_DATABASE_URL is set (see test_postgres.hpp).
//
// The behaviour tests mirror repository_tests.cpp (SqliteTaskRepository): both
// classes implement the same TaskRepository interface and must behave the same.

#include <chrono>
#include <cstdlib>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "postgres.hpp"
#include "postgres_task_repository.hpp"
#include "test_postgres.hpp"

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

class PostgresRepositoryTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto url = test_database_url();
        if (!url) GTEST_SKIP() << SKIP_MESSAGE_NO_TEST_DATABASE;
        url_ = *url;
        recreate_tasks_table(url_);
    }

    // Reads a single integer with a fixed SQL query, bypassing the repository.
    long long query_int(const char* sql) const {
        pg::Connection raw(url_);
        return raw.query(sql).int64(0, 0);
    }

    void exec(const char* sql) const {
        pg::Connection raw(url_);
        raw.exec(sql);
    }

    std::string url_;
};

}  // namespace

// ---------------------------------------------------------------------------
// Startup: connection, table, seeding
// ---------------------------------------------------------------------------

TEST_F(PostgresRepositoryTest, TableMatchesInitSql) {
    pg::Connection raw(url_);
    auto columns = raw.query(
        "SELECT column_name, data_type, is_nullable FROM information_schema.columns "
        "WHERE table_name = 'tasks' AND table_schema = current_schema() ORDER BY ordinal_position");
    ASSERT_EQ(columns.rows(), 5);
    const char* expected[][2] = {{"id", "bigint"},
                                 {"title", "text"},
                                 {"done", "boolean"},
                                 {"created_at", "timestamp with time zone"},
                                 {"updated_at", "timestamp with time zone"}};
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(columns.text(i, 0), expected[i][0]);
        EXPECT_EQ(columns.text(i, 1), expected[i][1]);
        EXPECT_EQ(columns.text(i, 2), "NO");
    }
}

TEST_F(PostgresRepositoryTest, MissingTableGivesAHelpfulError) {
    drop_tasks_table(url_);
    try {
        PostgresTaskRepository repo(url_);
        FAIL() << "expected pg::Error";
    } catch (const pg::Error& e) {
        EXPECT_EQ(e.sqlstate(), "42P01");
        EXPECT_NE(std::string(e.what()).find("db/init.sql"), std::string::npos) << e.what();
    }
}

TEST_F(PostgresRepositoryTest, UnreachableServerIsReportedAsUnavailable) {
    // Port 1 on localhost: nothing listens there, so the connection is refused at once.
    try {
        PostgresTaskRepository repo("postgresql://nobody:s3cret-pw@127.0.0.1:1/nothing");
        FAIL() << "expected pg::Error";
    } catch (const pg::Error& e) {
        EXPECT_EQ(e.sqlstate(), pg::kServerUnavailable);  // main.cpp retries only these
        EXPECT_NE(std::string(e.what()).find("cannot connect"), std::string::npos) << e.what();
        EXPECT_EQ(std::string(e.what()).find("s3cret-pw"), std::string::npos) << "password leaked: " << e.what();
    }
}

TEST_F(PostgresRepositoryTest, WrongPasswordIsReportedAsRejected) {
    // Same server and user as TEST_DATABASE_URL, wrong password. Waiting won't fix this, so no retry.
    pg::Connection raw(url_);
    const std::string user = raw.query("SELECT current_user").text(0, 0);
    const std::string bad_url = std::regex_replace(url_, std::regex("://[^@]*@"), "://" + user + ":definitely-wrong@");
    try {
        PostgresTaskRepository repo(bad_url);
        GTEST_SKIP() << "the test server accepted a wrong password (trust authentication?)";
    } catch (const pg::Error& e) {
        EXPECT_EQ(e.sqlstate(), pg::kConnectionRejected) << e.what();
    }
}

TEST_F(PostgresRepositoryTest, DescribeNamesTheServerButNotThePassword) {
    PostgresTaskRepository repo(url_);
    static const std::regex user_host_port_db(R"([^:@/]+@[^@/]+:\d+/\w+_test)");
    EXPECT_TRUE(std::regex_match(repo.describe(), user_host_port_db)) << repo.describe();
}

TEST_F(PostgresRepositoryTest, SeedsThreeExampleTasksIntoEmptyTable) {
    PostgresTaskRepository repo(url_);
    TaskPage page = repo.list();
    ASSERT_EQ(page.total, 3u);
    EXPECT_EQ(ids_of(page.items), (std::vector<long long>{1, 2, 3}));
    EXPECT_EQ(titles_of(page.items),
              (std::vector<std::string>{"Buy groceries", "Write the project README", "Walk the dog"}));
    EXPECT_FALSE(page.items[0].done);
    EXPECT_TRUE(page.items[1].done);
    EXPECT_FALSE(page.items[2].done);
}

TEST_F(PostgresRepositoryTest, SeedsOnlyOnceAcrossTwoStartups) {
    { PostgresTaskRepository first_startup(url_); }
    PostgresTaskRepository second_startup(url_);
    EXPECT_EQ(second_startup.list().total, 3u);
    EXPECT_EQ(query_int("SELECT COUNT(*) FROM tasks"), 3);
}

TEST_F(PostgresRepositoryTest, DoesNotReseedATableThatStillHasTasks) {
    {
        PostgresTaskRepository repo(url_);
        ASSERT_TRUE(repo.remove(1));
        ASSERT_TRUE(repo.remove(2));
    }
    PostgresTaskRepository reopened(url_);
    EXPECT_EQ(ids_of(reopened.list().items), (std::vector<long long>{3}));
}

TEST_F(PostgresRepositoryTest, TwoServersStartingTogetherSeedOnce) {
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([this] { PostgresTaskRepository repo(url_); });
    }
    for (auto& t : threads) t.join();
    EXPECT_EQ(query_int("SELECT COUNT(*) FROM tasks"), 3);
}

// ---------------------------------------------------------------------------
// CRUD
// ---------------------------------------------------------------------------

TEST_F(PostgresRepositoryTest, FullCrudCycle) {
    PostgresTaskRepository repo(url_);

    Task created = repo.create("Learn PostgreSQL");
    EXPECT_EQ(created.id, 4);
    EXPECT_EQ(created.title, "Learn PostgreSQL");
    EXPECT_FALSE(created.done);
    EXPECT_TRUE(is_iso_timestamp(created.created_at)) << created.created_at;
    EXPECT_EQ(created.created_at, created.updated_at);

    auto fetched = repo.get(created.id);
    ASSERT_TRUE(fetched.has_value());
    EXPECT_EQ(fetched->title, "Learn PostgreSQL");
    EXPECT_EQ(fetched->created_at, created.created_at);
    EXPECT_EQ(repo.list().total, 4u);

    auto renamed = repo.update(created.id, "Learn PostgreSQL well", std::nullopt);
    ASSERT_TRUE(renamed.has_value());
    EXPECT_EQ(renamed->title, "Learn PostgreSQL well");
    EXPECT_FALSE(renamed->done);

    auto finished = repo.update(created.id, std::nullopt, true);
    ASSERT_TRUE(finished.has_value());
    EXPECT_EQ(finished->title, "Learn PostgreSQL well");
    EXPECT_TRUE(finished->done);

    auto both = repo.update(created.id, "Done learning", false);
    ASSERT_TRUE(both.has_value());
    EXPECT_EQ(both->title, "Done learning");
    EXPECT_FALSE(both->done);
    EXPECT_EQ(both->created_at, created.created_at);
    EXPECT_TRUE(is_iso_timestamp(both->updated_at));
    EXPECT_GE(both->updated_at, created.updated_at);

    EXPECT_TRUE(repo.remove(created.id));
    EXPECT_FALSE(repo.get(created.id).has_value());
    EXPECT_EQ(repo.list().total, 3u);
}

TEST_F(PostgresRepositoryTest, UnknownIdIsReportedAsMissing) {
    PostgresTaskRepository repo(url_);
    EXPECT_FALSE(repo.get(999).has_value());
    EXPECT_FALSE(repo.update(999, "x", true).has_value());
    EXPECT_FALSE(repo.remove(999));
    EXPECT_EQ(repo.list().total, 3u);
}

TEST_F(PostgresRepositoryTest, UpdateSetsUpdatedAt) {
    PostgresTaskRepository repo(url_);
    exec("UPDATE tasks SET updated_at = '2000-01-01 00:00:00+00', created_at = '2000-01-01 00:00:00+00' WHERE id = 1");
    auto updated = repo.update(1, std::nullopt, true);
    ASSERT_TRUE(updated.has_value());
    EXPECT_EQ(updated->created_at, "2000-01-01T00:00:00Z");
    EXPECT_GT(updated->updated_at, "2000-01-01T00:00:00Z");
}

TEST_F(PostgresRepositoryTest, TimestampsAreUtcWhateverTheSessionTimeZone) {
    ::setenv("PGTZ", "America/New_York", 1);  // libpq sets this as the session time zone
    PostgresTaskRepository repo(url_);
    ::unsetenv("PGTZ");
    exec("UPDATE tasks SET created_at = '2026-06-01 12:00:00+00' WHERE id = 1");
    EXPECT_EQ(repo.get(1)->created_at, "2026-06-01T12:00:00Z");
}

TEST_F(PostgresRepositoryTest, IdsAreNeverReused) {
    PostgresTaskRepository repo(url_);
    Task a = repo.create("a");
    ASSERT_TRUE(repo.remove(a.id));
    Task b = repo.create("b");
    EXPECT_EQ(b.id, a.id + 1);  // IDENTITY sequence
}

TEST_F(PostgresRepositoryTest, ValuesAreBoundNotConcatenated) {
    PostgresTaskRepository repo(url_);
    const std::string evil = "x'); DROP TABLE tasks; --";
    Task task = repo.create(evil);
    EXPECT_EQ(repo.get(task.id)->title, evil);
    EXPECT_EQ(repo.list().total, 4u);

    auto found = repo.list(TaskQuery{.search = "DROP TABLE"});
    EXPECT_EQ(ids_of(found.items), (std::vector<long long>{task.id}));
}

TEST_F(PostgresRepositoryTest, DatabaseRejectsBlankTitles) {
    // The API already refuses blank titles; the CHECK constraint guards against
    // anything else that writes to the table.
    pg::Connection raw(url_);
    try {
        raw.exec("INSERT INTO tasks (title) VALUES ('   ')");
        FAIL() << "expected the CHECK constraint to reject a blank title";
    } catch (const pg::Error& e) {
        EXPECT_EQ(e.sqlstate(), "23514");  // check_violation
    }
}

// ---------------------------------------------------------------------------
// Persistence and connection handling
// ---------------------------------------------------------------------------

TEST_F(PostgresRepositoryTest, DataSurvivesCloseAndReopen) {
    long long kept_id = 0;
    {
        PostgresTaskRepository repo(url_);
        kept_id = repo.create("Persist me").id;
        repo.create("Delete me");
        ASSERT_TRUE(repo.update(kept_id, std::nullopt, true).has_value());
        ASSERT_TRUE(repo.update(1, "Buy groceries and milk", std::nullopt).has_value());
        ASSERT_TRUE(repo.remove(kept_id + 1));
    }  // connection closed here

    PostgresTaskRepository reopened(url_);
    EXPECT_EQ(ids_of(reopened.list().items), (std::vector<long long>{1, 2, 3, kept_id}));
    auto kept = reopened.get(kept_id);
    ASSERT_TRUE(kept.has_value());
    EXPECT_EQ(kept->title, "Persist me");
    EXPECT_TRUE(kept->done);
    EXPECT_EQ(reopened.get(1)->title, "Buy groceries and milk");
    EXPECT_FALSE(reopened.get(kept_id + 1).has_value());

    // The id sequence survives too: the deleted id is not handed out again.
    EXPECT_EQ(reopened.create("Next").id, kept_id + 2);
}

TEST_F(PostgresRepositoryTest, ReconnectsAfterTheServerDropsTheConnection) {
    PostgresTaskRepository repo(url_);
    ASSERT_EQ(repo.list().total, 3u);

    // What a database restart looks like from the app: the server ends every session.
    {
        pg::Connection admin(url_);
        auto killed = admin.query(
            "SELECT pg_terminate_backend(pid) FROM pg_stat_activity "
            "WHERE datname = current_database() AND pid <> pg_backend_pid() AND application_name = 'task_api'");
        ASSERT_GE(killed.rows(), 1);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));  // let the termination message arrive

    EXPECT_EQ(repo.list().total, 3u);  // reconnected; no request failed
    EXPECT_EQ(repo.create("After reconnect").id, 4);
}

// ---------------------------------------------------------------------------
// Search, filter, sort, pagination, stats, reset
// ---------------------------------------------------------------------------

TEST_F(PostgresRepositoryTest, SearchIsCaseInsensitiveSubstring) {
    PostgresTaskRepository repo(url_);
    repo.create("Buy MILK");
    EXPECT_EQ(titles_of(repo.list(TaskQuery{.search = "milk"}).items), (std::vector<std::string>{"Buy MILK"}));
    EXPECT_EQ(repo.list(TaskQuery{.search = "BUY"}).total, 2u);
    EXPECT_EQ(repo.list(TaskQuery{.search = "zebra"}).total, 0u);
}

TEST_F(PostgresRepositoryTest, SearchTreatsLikeWildcardsLiterally) {
    PostgresTaskRepository repo(url_);
    Task percent = repo.create("Save 100% of it");
    Task underscore = repo.create("snake_case");
    Task backslash = repo.create(R"(C:\temp)");
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.search = "%"}).items), (std::vector<long long>{percent.id}));
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.search = "_"}).items), (std::vector<long long>{underscore.id}));
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.search = "\\"}).items), (std::vector<long long>{backslash.id}));
    EXPECT_EQ(repo.list(TaskQuery{.search = "e_c"}).total, 1u);
}

TEST_F(PostgresRepositoryTest, FiltersByDone) {
    PostgresTaskRepository repo(url_);
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.done = true}).items), (std::vector<long long>{2}));
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.done = false}).items), (std::vector<long long>{1, 3}));
    EXPECT_EQ(ids_of(repo.list(TaskQuery{.done = false, .search = "dog"}).items), (std::vector<long long>{3}));
}

TEST_F(PostgresRepositoryTest, SortsByWhitelistedColumns) {
    PostgresTaskRepository repo(url_);
    repo.create("apple");  // id 4; lower case sorts with the rest

    TaskQuery by_title{.sort = {SortField::Title, false}};
    EXPECT_EQ(titles_of(repo.list(by_title).items),
              (std::vector<std::string>{"apple", "Buy groceries", "Walk the dog", "Write the project README"}));

    TaskQuery by_title_desc{.sort = {SortField::Title, true}};
    EXPECT_EQ(ids_of(repo.list(by_title_desc).items), (std::vector<long long>{2, 3, 1, 4}));

    TaskQuery by_id_desc{.sort = {SortField::Id, true}};
    EXPECT_EQ(ids_of(repo.list(by_id_desc).items), (std::vector<long long>{4, 3, 2, 1}));

    TaskQuery by_done{.sort = {SortField::Done, false}};
    EXPECT_EQ(ids_of(repo.list(by_done).items), (std::vector<long long>{1, 3, 4, 2}));

    exec("UPDATE tasks SET created_at = now() - make_interval(days => id::int)");  // newest id = oldest
    TaskQuery by_created{.sort = {SortField::CreatedAt, false}};
    EXPECT_EQ(ids_of(repo.list(by_created).items), (std::vector<long long>{4, 3, 2, 1}));
}

TEST_F(PostgresRepositoryTest, PaginatesAfterFiltering) {
    PostgresTaskRepository repo(url_);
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
    EXPECT_TRUE(repo.list(TaskQuery{.offset = static_cast<std::size_t>(-1)}).items.empty());
}

TEST_F(PostgresRepositoryTest, StatsCountsTotalDoneAndOpen) {
    PostgresTaskRepository repo(url_);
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

TEST_F(PostgresRepositoryTest, ResetRestoresExampleTasksWithIdsFromOne) {
    PostgresTaskRepository repo(url_);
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

TEST_F(PostgresRepositoryTest, ConcurrentWritesFromManyThreads) {
    PostgresTaskRepository repo(url_);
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
