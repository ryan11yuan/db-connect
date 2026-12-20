#pragma once

// Minimal RAII wrapper around the SQLite C API.
//
//   Database     owns a sqlite3* connection      (closed in the destructor)
//   Statement    owns a sqlite3_stmt*            (finalized in the destructor)
//   Transaction  BEGIN ... COMMIT                 (rolled back in the destructor unless committed)
//
// Every failing SQLite call throws sqlite::Error. Values only ever reach SQL
// through bind_*(): there is no API here for splicing values into SQL text.

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

struct sqlite3;
struct sqlite3_stmt;

namespace sqlite {

class Error : public std::runtime_error {
public:
    Error(int code, const std::string& message);
    int code() const noexcept { return code_; }

private:
    int code_;
};

class Statement;

class Database {
public:
    // Opens (and creates, if missing) the database file at `path`.
    explicit Database(const std::string& path);
    ~Database();

    Database(Database&& other) noexcept;
    Database& operator=(Database&& other) noexcept;
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    // Runs one or more fixed SQL statements that take no parameters
    // (schema, PRAGMAs, BEGIN/COMMIT). Never pass user input here.
    void exec(const std::string& sql);

    Statement prepare(std::string_view sql);

    // How long a statement waits for another connection's lock before failing with SQLITE_BUSY.
    void set_busy_timeout(int milliseconds);

    // Rows changed by the most recent INSERT/UPDATE/DELETE on this connection.
    std::int64_t changes() const;

    sqlite3* handle() const noexcept { return db_; }

private:
    sqlite3* db_ = nullptr;
};

class Statement {
public:
    Statement(Database& db, std::string_view sql);
    ~Statement();

    Statement(Statement&& other) noexcept;
    Statement& operator=(Statement&& other) noexcept;
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    // Parameters are 1-based, matching ?1, ?2, ... in the SQL.
    Statement& bind_int64(int index, std::int64_t value);
    Statement& bind_text(int index, std::string_view value);
    Statement& bind_null(int index);

    // Advances to the next row. Returns true if a row is available, false once
    // the statement is done.
    bool step();

    // Runs the statement to completion, ignoring any rows.
    void run();

    std::int64_t column_int64(int index) const;
    std::string column_text(int index) const;  // "" for NULL

private:
    [[noreturn]] void throw_error(int code) const;

    sqlite3* db_ = nullptr;
    sqlite3_stmt* stmt_ = nullptr;
};

class Transaction {
public:
    enum class Mode {
        Deferred,   // takes locks lazily; fine for read-only work
        Immediate,  // takes the write lock up front; use for read-then-write
    };

    explicit Transaction(Database& db, Mode mode = Mode::Deferred);
    ~Transaction();

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit();

private:
    Database& db_;
    bool active_ = true;
};

}  // namespace sqlite
