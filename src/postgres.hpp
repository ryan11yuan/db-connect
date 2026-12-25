#pragma once

// Minimal RAII wrapper around libpq, PostgreSQL's C client library. Same shape
// as sqlite.hpp:
//
//   Connection   owns a PGconn*      (closed in the destructor)
//   Result       owns a PGresult*    (cleared in the destructor)
//   Transaction  BEGIN ... COMMIT    (rolled back in the destructor unless committed)
//
// Every failing call throws pg::Error. Values only reach SQL as $1, $2, ...
// parameters sent separately from the SQL text (PQexecParams): there is no API
// here for splicing values into SQL.

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>

struct pg_conn;
struct pg_result;

namespace pg {

// SQLSTATEs for a failed connect (libpq doesn't report one itself).
inline constexpr const char* kServerUnavailable = "08001";   // not reachable or still starting: worth retrying
inline constexpr const char* kConnectionRejected = "08004";  // server is up but refused us: wrong password, no such database

class Error : public std::runtime_error {
public:
    explicit Error(const std::string& message, std::string sqlstate = "");
    // Five-character SQLSTATE code, e.g. "42P01" (undefined table); "" if none.
    const std::string& sqlstate() const noexcept { return sqlstate_; }

private:
    std::string sqlstate_;
};

// One query parameter, sent as text. std::nullopt is SQL NULL. Cast in the SQL
// when the type matters: `$2::boolean` with "true"/"false".
using Param = std::optional<std::string>;

class Result {
public:
    explicit Result(pg_result* result) noexcept : result_(result) {}
    ~Result();

    Result(Result&& other) noexcept;
    Result& operator=(Result&& other) noexcept;
    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;

    int rows() const;
    // Rows changed by an INSERT/UPDATE/DELETE (PQcmdTuples).
    std::int64_t affected_rows() const;

    bool is_null(int row, int column) const;
    std::string text(int row, int column) const;  // "" for NULL
    std::int64_t int64(int row, int column) const;
    bool boolean(int row, int column) const;      // Postgres sends booleans as "t"/"f"

private:
    pg_result* result_ = nullptr;
};

class Connection {
public:
    // `conninfo` is a libpq connection string, either a URL
    // (postgresql://user:password@host:5432/dbname) or key=value pairs.
    // Throws pg::Error if the server can't be reached or rejects the login.
    explicit Connection(const std::string& conninfo);
    ~Connection();

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Runs fixed SQL with no parameters; may hold several statements
    // (schema files, BEGIN/COMMIT, LOCK). Never pass user input here.
    void exec(const std::string& sql);

    // Runs one statement with $1, $2, ... bound to `params`.
    Result query(const std::string& sql, std::initializer_list<Param> params = {});

    // If the server closed the connection (database restarted, idle timeout,
    // pg_terminate_backend), reconnects. Call before each operation, so a
    // `docker compose restart db` doesn't leave the app broken until it is
    // restarted as well. Throws pg::Error if reconnecting fails.
    void ensure_connected();

    // "user@host:port/dbname", for logs. Never includes the password.
    std::string describe() const;

private:
    pg_conn* conn_ = nullptr;
};

class Transaction {
public:
    explicit Transaction(Connection& conn);
    ~Transaction();

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit();

private:
    Connection& conn_;
    bool active_ = true;
};

}  // namespace pg
