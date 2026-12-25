#pragma once

// Helpers for tests that need a real PostgreSQL server.
//
// They run only when TEST_DATABASE_URL is set, and are skipped otherwise, so
// `ctest` (and the Docker image build) still works without a database:
//
//   TEST_DATABASE_URL=postgresql://tasks:tasks@localhost:5432/tasks_test ctest --test-dir build
//
// Each test drops and recreates the tasks table from db/init.sql. To protect
// real data, the database name must end in "_test".

#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

#include "postgres.hpp"

inline std::optional<std::string> test_database_url() {
    const char* url = std::getenv("TEST_DATABASE_URL");
    if (!url || !*url) return std::nullopt;
    return std::string(url);
}

inline std::string read_init_sql() {
    std::ifstream file(TASK_API_INIT_SQL);  // absolute path, set by CMake
    if (!file) throw std::runtime_error(std::string("cannot read ") + TASK_API_INIT_SQL);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// Leaves an empty tasks table, created by db/init.sql (the same file docker
// compose runs), so every test starts from the same state.
inline void recreate_tasks_table(const std::string& url) {
    pg::Connection conn(url);
    const std::string name = conn.query("SELECT current_database()").text(0, 0);
    if (!name.ends_with("_test")) {
        throw std::runtime_error("refusing to drop tables in database '" + name +
                                 "': TEST_DATABASE_URL must point at a database whose name ends in _test");
    }
    conn.exec("SET client_min_messages = warning; DROP TABLE IF EXISTS tasks");
    conn.exec(read_init_sql());
}

inline void drop_tasks_table(const std::string& url) {
    pg::Connection conn(url);
    conn.exec("SET client_min_messages = warning; DROP TABLE IF EXISTS tasks");
}

#define SKIP_MESSAGE_NO_TEST_DATABASE \
    "TEST_DATABASE_URL is not set; set it to a *_test database to run the PostgreSQL tests"
