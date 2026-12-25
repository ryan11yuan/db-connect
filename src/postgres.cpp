#include "postgres.hpp"

#include <libpq-fe.h>

#include <charconv>
#include <cstring>
#include <utility>
#include <vector>

namespace pg {

namespace {

// libpq messages end with a newline; drop it so log lines stay on one line.
std::string trimmed(const char* message) {
    std::string text = message ? message : "";
    while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
    return text.empty() ? "unknown PostgreSQL error" : text;
}

// Takes ownership of `raw` and throws if the command failed.
Result checked(PGconn* conn, PGresult* raw) {
    if (!raw) throw Error(trimmed(PQerrorMessage(conn)));  // connection lost or out of memory
    Result result(raw);
    const ExecStatusType status = PQresultStatus(raw);
    if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
        const char* sqlstate = PQresultErrorField(raw, PG_DIAG_SQLSTATE);
        throw Error(trimmed(PQresultErrorMessage(raw)), sqlstate ? sqlstate : "");
    }
    return result;
}

}  // namespace

Error::Error(const std::string& message, std::string sqlstate)
    : std::runtime_error(message), sqlstate_(std::move(sqlstate)) {}

// ---------------------------------------------------------------------------
// Result
// ---------------------------------------------------------------------------

Result::~Result() {
    if (result_) PQclear(result_);
}

Result::Result(Result&& other) noexcept : result_(std::exchange(other.result_, nullptr)) {}

Result& Result::operator=(Result&& other) noexcept {
    if (this != &other) {
        if (result_) PQclear(result_);
        result_ = std::exchange(other.result_, nullptr);
    }
    return *this;
}

int Result::rows() const { return PQntuples(result_); }

std::int64_t Result::affected_rows() const {
    const char* count = PQcmdTuples(result_);  // "" for commands that don't report a count
    std::int64_t value = 0;
    std::from_chars(count, count + std::strlen(count), value);
    return value;
}

bool Result::is_null(int row, int column) const { return PQgetisnull(result_, row, column) != 0; }

std::string Result::text(int row, int column) const {
    if (is_null(row, column)) return "";
    return std::string(PQgetvalue(result_, row, column), static_cast<std::size_t>(PQgetlength(result_, row, column)));
}

std::int64_t Result::int64(int row, int column) const {
    const char* begin = PQgetvalue(result_, row, column);
    const char* end = begin + PQgetlength(result_, row, column);
    std::int64_t value = 0;
    auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc() || ptr != end) {
        throw Error("column " + std::to_string(column) + " is not an integer: '" + std::string(begin, end) + "'");
    }
    return value;
}

bool Result::boolean(int row, int column) const { return text(row, column) == "t"; }

// ---------------------------------------------------------------------------
// Connection
// ---------------------------------------------------------------------------

Connection::Connection(const std::string& conninfo) {
    // expand_dbname=1: `dbname` may hold a whole URL or key=value string.
    // Settings inside it override the two defaults listed before it.
    const char* keywords[] = {"connect_timeout", "fallback_application_name", "dbname", nullptr};
    const char* values[] = {"5", "task_api", conninfo.c_str(), nullptr};
    conn_ = PQconnectdbParams(keywords, values, /*expand_dbname=*/1);
    if (!conn_) throw Error("out of memory while connecting to PostgreSQL");
    if (PQstatus(conn_) != CONNECTION_OK) {
        const std::string message = trimmed(PQerrorMessage(conn_));
        PQfinish(conn_);
        conn_ = nullptr;
        // libpq gives no SQLSTATE for a failed login, so ask the server whether
        // it is up at all. Up = it rejected us (wrong password, no such
        // database), and waiting won't help.
        const PGPing ping = PQpingParams(keywords, values, /*expand_dbname=*/1);
        const bool server_up = ping == PQPING_OK || ping == PQPING_NO_ATTEMPT;
        throw Error("cannot connect to PostgreSQL: " + message,
                    server_up ? kConnectionRejected : kServerUnavailable);
    }
}

Connection::~Connection() {
    if (conn_) PQfinish(conn_);
}

void Connection::exec(const std::string& sql) { checked(conn_, PQexec(conn_, sql.c_str())); }

Result Connection::query(const std::string& sql, std::initializer_list<Param> params) {
    std::vector<const char*> values;
    values.reserve(params.size());
    for (const Param& p : params) values.push_back(p ? p->c_str() : nullptr);  // nullptr = SQL NULL
    return checked(conn_, PQexecParams(conn_, sql.c_str(), static_cast<int>(values.size()),
                                       /*paramTypes=*/nullptr,  // let the server infer, guided by ::casts
                                       values.data(), /*paramLengths=*/nullptr, /*paramFormats=*/nullptr,
                                       /*resultFormat=text*/ 0));
}

void Connection::ensure_connected() {
    // libpq only notices a closed socket when it next reads from it. A server
    // that shuts down sends "terminating connection" and then closes the
    // socket. The first read returns that message; only the next read sees the
    // close and marks the connection bad. So read twice. libpq sockets are
    // non-blocking, so each call returns at once if there's nothing to read.
    for (int i = 0; i < 2 && PQstatus(conn_) == CONNECTION_OK; ++i) PQconsumeInput(conn_);
    if (PQstatus(conn_) == CONNECTION_OK) return;

    PQreset(conn_);  // reconnects with the same settings
    if (PQstatus(conn_) != CONNECTION_OK) {
        throw Error("lost the connection to PostgreSQL and could not reconnect: " + trimmed(PQerrorMessage(conn_)),
                    kServerUnavailable);
    }
}

std::string Connection::describe() const {
    return std::string(PQuser(conn_)) + "@" + PQhost(conn_) + ":" + PQport(conn_) + "/" + PQdb(conn_);
}

// ---------------------------------------------------------------------------
// Transaction
// ---------------------------------------------------------------------------

Transaction::Transaction(Connection& conn) : conn_(conn) { conn_.exec("BEGIN"); }

Transaction::~Transaction() {
    if (!active_) return;
    try {
        conn_.exec("ROLLBACK");
    } catch (...) {
        // Never throw from a destructor. If ROLLBACK fails the connection is
        // gone, and the server rolls back the transaction itself when that happens.
    }
}

void Transaction::commit() {
    conn_.exec("COMMIT");
    active_ = false;
}

}  // namespace pg
