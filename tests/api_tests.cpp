// HTTP-layer tests: the real server, started in-process on a random port and
// driven over HTTP with cpp-httplib's client. These are the Assignment 1 API
// tests, ported to GoogleTest, plus the behaviour added with SQLite.
//
// Every test runs twice, once per storage backend: ApiTest/Sqlite.* on a
// temporary SQLite file and ApiTest/Postgres.* on the TEST_DATABASE_URL
// database (skipped if that isn't set). The routes are the same code in both
// runs; only the TaskRepository behind them changes.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdint>
#include <memory>
#include <regex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "api.hpp"
#include "postgres_task_repository.hpp"
#include "sqlite_task_repository.hpp"
#include "temp_database.hpp"
#include "test_postgres.hpp"

using json = nlohmann::json;

namespace {

constexpr const char* kJson = "application/json";

json body_of(const httplib::Result& res) { return json::parse(res->body, nullptr, false); }

// The task without its timestamps, after checking both are ISO 8601 strings.
json without_timestamps(json task) {
    static const std::regex iso(R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z)");
    for (const char* key : {"created_at", "updated_at"}) {
        EXPECT_TRUE(task.contains(key) && task[key].is_string() &&
                    std::regex_match(task[key].get<std::string>(), iso))
            << key << " missing or not ISO 8601 in " << task.dump();
        task.erase(key);
    }
    return task;
}

std::vector<long long> ids_of(const json& tasks) {
    std::vector<long long> ids;
    for (const auto& t : tasks) ids.push_back(t["id"].get<long long>());
    return ids;
}

using Ids = std::vector<long long>;

// Every error must be JSON with a non-empty string "error" field.
::testing::AssertionResult is_error(const httplib::Result& res, int status, const std::string& contains = "") {
    if (!res) return ::testing::AssertionFailure() << "request failed: " << httplib::to_string(res.error());
    if (res->status != status) {
        return ::testing::AssertionFailure() << "expected status " << status << ", got " << res->status
                                             << " body=" << res->body;
    }
    json body = body_of(res);
    if (!body.is_object() || !body.contains("error") || !body["error"].is_string() ||
        body["error"].get<std::string>().empty()) {
        return ::testing::AssertionFailure() << "expected JSON {\"error\": ...}, got: " << res->body;
    }
    if (res->get_header_value("Content-Type").find("application/json") == std::string::npos) {
        return ::testing::AssertionFailure() << "error response is not application/json";
    }
    if (!contains.empty() && body["error"].get<std::string>().find(contains) == std::string::npos) {
        return ::testing::AssertionFailure() << "error message '" << body["error"].get<std::string>()
                                             << "' does not contain '" << contains << "'";
    }
    return ::testing::AssertionSuccess();
}

enum class Backend { Sqlite, Postgres };

void PrintTo(Backend backend, std::ostream* os) { *os << (backend == Backend::Sqlite ? "Sqlite" : "Postgres"); }

// `location` is a SQLite file path or a PostgreSQL connection string.
std::unique_ptr<TaskRepository> open_repository(Backend backend, const std::string& location) {
    if (backend == Backend::Sqlite) return std::make_unique<SqliteTaskRepository>(location);
    return std::make_unique<PostgresTaskRepository>(location);
}

// Starts the API on a random port in front of the given repository.
class RunningServer {
public:
    explicit RunningServer(std::unique_ptr<TaskRepository> repo) : repo_(std::move(repo)) {
        register_routes(server_, *repo_);
        port_ = server_.bind_to_any_port("127.0.0.1");
        if (port_ <= 0) throw std::runtime_error("could not bind a test port");
        thread_ = std::thread([this] { server_.listen_after_bind(); });
        server_.wait_until_ready();
        client_ = std::make_unique<httplib::Client>("127.0.0.1", port_);
        client_->set_connection_timeout(5);
        client_->set_read_timeout(5);
    }
    ~RunningServer() {
        server_.stop();
        thread_.join();
    }

    httplib::Client& client() { return *client_; }
    int port() const { return port_; }

private:
    std::unique_ptr<TaskRepository> repo_;  // declared first, so it outlives the server
    httplib::Server server_;
    std::thread thread_;
    std::unique_ptr<httplib::Client> client_;
    int port_ = 0;
};

class ApiTest : public ::testing::TestWithParam<Backend> {
protected:
    void SetUp() override {
        if (GetParam() == Backend::Postgres) {
            auto url = test_database_url();
            if (!url) GTEST_SKIP() << SKIP_MESSAGE_NO_TEST_DATABASE;
            location_ = *url;
            recreate_tasks_table(location_);
        } else {
            location_ = db_.path();
        }
        start_server();
    }
    void TearDown() override { server_.reset(); }

    httplib::Client& cli() { return server_->client(); }

    // Stops the server and closes the database connection, then starts a fresh
    // server on the same database.
    void restart_server() {
        server_.reset();
        start_server();
    }

    void start_server() { server_ = std::make_unique<RunningServer>(open_repository(GetParam(), location_)); }

    TempDatabase db_;
    std::string location_;
    std::unique_ptr<RunningServer> server_;
};

// Sends a raw HTTP request (no Content-Length, like `curl -X POST` without -d)
// and returns the status line, or "" if no reply arrived within 2 seconds.
std::string raw_request_status_line(int port, const std::string& request) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return "";
    timeval timeout{2, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    std::string reply;
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
        ::send(fd, request.data(), request.size(), 0) == static_cast<ssize_t>(request.size())) {
        char buf[512];
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) reply.assign(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return reply.substr(0, reply.find("\r\n"));
}

}  // namespace

// ---------------------------------------------------------------------------
// Meta
// ---------------------------------------------------------------------------

TEST_P(ApiTest, RootAndHealth) {
    auto root = cli().Get("/");
    ASSERT_TRUE(root);
    EXPECT_EQ(root->status, 200);
    EXPECT_EQ(body_of(root), json::parse(R"({"name":"Task API","version":"1.0","endpoints":["/tasks"]})"));

    auto health = cli().Get("/health");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);
    EXPECT_EQ(body_of(health), json::parse(R"({"status":"ok"})"));
}

TEST_P(ApiTest, OpenApiSpecAndSwaggerUi) {
    auto spec_res = cli().Get("/openapi.json");
    ASSERT_TRUE(spec_res);
    ASSERT_EQ(spec_res->status, 200);
    json spec = body_of(spec_res);
    ASSERT_FALSE(spec.is_discarded());
    EXPECT_EQ(spec.value("openapi", "").rfind("3.0", 0), 0u);

    const std::vector<std::pair<std::string, std::string>> operations = {
        {"/", "get"},           {"/health", "get"},     {"/tasks", "get"},         {"/tasks", "post"},
        {"/tasks/{id}", "get"}, {"/tasks/{id}", "put"}, {"/tasks/{id}", "delete"}, {"/stats", "get"},
        {"/reset", "post"},
    };
    for (const auto& [path, method] : operations) {
        EXPECT_TRUE(spec["paths"].contains(path) && spec["paths"][path].contains(method))
            << "openapi.json is missing " << method << ' ' << path;
    }
    const json& task_props = spec["components"]["schemas"]["Task"]["properties"];
    EXPECT_TRUE(task_props.contains("created_at"));
    EXPECT_TRUE(task_props.contains("updated_at"));
    bool has_sort = false;
    for (const auto& p : spec["paths"]["/tasks"]["get"]["parameters"]) has_sort |= p["name"] == "sort";
    EXPECT_TRUE(has_sort) << "openapi.json does not document ?sort=";

    auto docs = cli().Get("/docs");
    ASSERT_TRUE(docs);
    EXPECT_EQ(docs->status, 200);
    EXPECT_NE(docs->get_header_value("Content-Type").find("text/html"), std::string::npos);
    EXPECT_NE(docs->body.find("swagger-ui"), std::string::npos);
    EXPECT_NE(docs->body.find("/openapi.json"), std::string::npos);
}

TEST_P(ApiTest, UnknownRoutes) {
    EXPECT_TRUE(is_error(cli().Get("/nope"), 404, "No route"));
    EXPECT_TRUE(is_error(cli().Get("/tasks/1/extra"), 404, "No route"));
}

// ---------------------------------------------------------------------------
// Read
// ---------------------------------------------------------------------------

TEST_P(ApiTest, ListTasks) {
    auto res = cli().Get("/tasks");
    ASSERT_TRUE(res);
    ASSERT_EQ(res->status, 200);
    json tasks = body_of(res);
    ASSERT_TRUE(tasks.is_array());
    EXPECT_EQ(ids_of(tasks), (Ids{1, 2, 3}));
    EXPECT_EQ(res->get_header_value("X-Total-Count"), "3");
    for (const auto& t : tasks) {
        EXPECT_TRUE(t["id"].is_number_integer());
        EXPECT_TRUE(t["title"].is_string());
        EXPECT_TRUE(t["done"].is_boolean());  // a JSON boolean, not SQLite's 0/1
        without_timestamps(t);
    }
}

TEST_P(ApiTest, GetTask) {
    auto res = cli().Get("/tasks/1");
    ASSERT_TRUE(res);
    EXPECT_EQ(res->status, 200);
    EXPECT_EQ(without_timestamps(body_of(res)), json::parse(R"({"id":1,"title":"Buy groceries","done":false})"));

    EXPECT_TRUE(is_error(cli().Get("/tasks/999"), 404, "Task 999 not found"));
    EXPECT_TRUE(is_error(cli().Get("/tasks/99999999999999999999999"), 404, "not found"));
    EXPECT_TRUE(is_error(cli().Get("/tasks/abc"), 400, "integer"));
}

// ---------------------------------------------------------------------------
// Create
// ---------------------------------------------------------------------------

TEST_P(ApiTest, CreateTask) {
    auto res = cli().Post("/tasks", R"({"title": "Read a book"})", kJson);
    ASSERT_TRUE(res);
    ASSERT_EQ(res->status, 201);
    json task = body_of(res);
    EXPECT_EQ(without_timestamps(task), json::parse(R"({"id":4,"title":"Read a book","done":false})"));
    EXPECT_EQ(task["created_at"], task["updated_at"]);
    EXPECT_EQ(res->get_header_value("Location"), "/tasks/4");

    auto fetched = cli().Get("/tasks/4");
    ASSERT_TRUE(fetched);
    EXPECT_EQ(fetched->status, 200);
    EXPECT_EQ(body_of(fetched), task);

    // Extra fields (including "done") are ignored on create: new tasks start open.
    auto res2 = cli().Post("/tasks", R"({"title": "  Trimmed  ", "done": true})", kJson);
    ASSERT_TRUE(res2);
    EXPECT_EQ(res2->status, 201);
    EXPECT_EQ(without_timestamps(body_of(res2)), json::parse(R"({"id":5,"title":"Trimmed","done":false})"));

    // AUTOINCREMENT: a deleted id is never handed out again.
    cli().Delete("/tasks/5");
    auto res3 = cli().Post("/tasks", R"({"title": "Again"})", kJson);
    ASSERT_TRUE(res3);
    EXPECT_EQ(res3->status, 201);
    EXPECT_EQ(body_of(res3)["id"], 6);
}

TEST_P(ApiTest, CreateTaskValidation) {
    EXPECT_TRUE(is_error(cli().Post("/tasks", "", kJson), 400, "required"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", "{not json", kJson), 400, "valid JSON"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", R"(["title"])", kJson), 400, "object"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", "{}", kJson), 400, "'title' is required"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", R"({"name": "x"})", kJson), 400, "'title' is required"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", R"({"title": ""})", kJson), 400, "empty"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", R"({"title": "   "})", kJson), 400, "empty"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", R"({"title": 42})", kJson), 400, "string"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", R"({"title": null})", kJson), 400, "string"));
    EXPECT_TRUE(is_error(cli().Post("/tasks", R"({"title": ["a"]})", kJson), 400, "string"));

    auto list = cli().Get("/tasks");
    ASSERT_TRUE(list);
    EXPECT_EQ(body_of(list).size(), 3u);  // nothing was inserted
}

// ---------------------------------------------------------------------------
// Update
// ---------------------------------------------------------------------------

TEST_P(ApiTest, UpdateTask) {
    auto title_only = cli().Put("/tasks/1", R"({"title": "Buy groceries and bread"})", kJson);
    ASSERT_TRUE(title_only);
    EXPECT_EQ(title_only->status, 200);
    EXPECT_EQ(without_timestamps(body_of(title_only)),
              json::parse(R"({"id":1,"title":"Buy groceries and bread","done":false})"));

    auto done_only = cli().Put("/tasks/1", R"({"done": true})", kJson);
    ASSERT_TRUE(done_only);
    EXPECT_EQ(done_only->status, 200);
    EXPECT_EQ(without_timestamps(body_of(done_only)),
              json::parse(R"({"id":1,"title":"Buy groceries and bread","done":true})"));

    auto both = cli().Put("/tasks/3", R"({"title": "Walk the cat", "done": true})", kJson);
    ASSERT_TRUE(both);
    EXPECT_EQ(both->status, 200);
    EXPECT_EQ(without_timestamps(body_of(both)), json::parse(R"({"id":3,"title":"Walk the cat","done":true})"));

    auto persisted = cli().Get("/tasks/3");
    ASSERT_TRUE(persisted);
    EXPECT_EQ(body_of(persisted), body_of(both));
}

TEST_P(ApiTest, UpdateTaskValidation) {
    auto before = cli().Get("/tasks/1");
    ASSERT_TRUE(before);

    EXPECT_TRUE(is_error(cli().Put("/tasks/999", R"({"done": true})", kJson), 404, "Task 999 not found"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/abc", R"({"done": true})", kJson), 400, "integer"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", "", kJson), 400, "required"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", "{}", kJson), 400, "at least one"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", "nope", kJson), 400, "valid JSON"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", "true", kJson), 400, "object"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", R"({"title": ""})", kJson), 400, "empty"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", R"({"title": 7})", kJson), 400, "string"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", R"({"done": "yes"})", kJson), 400, "boolean"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", R"({"done": 1})", kJson), 400, "boolean"));
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", R"({"priority": "high"})", kJson), 400, "Unknown field"));
    // A valid field next to an invalid one must not partially apply.
    EXPECT_TRUE(is_error(cli().Put("/tasks/1", R"({"title": "Changed", "done": "x"})", kJson), 400, "boolean"));

    auto unchanged = cli().Get("/tasks/1");
    ASSERT_TRUE(unchanged);
    EXPECT_EQ(body_of(unchanged), body_of(before));  // timestamps included: no write happened
}

// ---------------------------------------------------------------------------
// Delete
// ---------------------------------------------------------------------------

TEST_P(ApiTest, DeleteTask) {
    auto res = cli().Delete("/tasks/2");
    ASSERT_TRUE(res);
    EXPECT_EQ(res->status, 204);
    EXPECT_TRUE(res->body.empty());

    EXPECT_TRUE(is_error(cli().Get("/tasks/2"), 404, "Task 2 not found"));
    EXPECT_TRUE(is_error(cli().Delete("/tasks/2"), 404, "Task 2 not found"));
    EXPECT_TRUE(is_error(cli().Delete("/tasks/abc"), 400, "integer"));

    auto list = cli().Get("/tasks");
    ASSERT_TRUE(list);
    EXPECT_EQ(ids_of(body_of(list)), (Ids{1, 3}));
}

TEST_P(ApiTest, FullCrudCycle) {
    auto created = cli().Post("/tasks", R"({"title": "Learn C++20"})", kJson);
    ASSERT_TRUE(created);
    ASSERT_EQ(created->status, 201);
    const long long id = body_of(created)["id"].get<long long>();
    const std::string path = "/tasks/" + std::to_string(id);

    auto read = cli().Get(path);
    ASSERT_TRUE(read);
    EXPECT_EQ(read->status, 200);
    EXPECT_EQ(body_of(read)["title"], "Learn C++20");

    auto updated = cli().Put(path, R"({"done": true})", kJson);
    ASSERT_TRUE(updated);
    EXPECT_EQ(updated->status, 200);
    EXPECT_EQ(body_of(updated)["done"], true);

    auto list = cli().Get("/tasks");
    ASSERT_TRUE(list);
    auto ids = ids_of(body_of(list));
    EXPECT_EQ(std::set<long long>(ids.begin(), ids.end()).count(id), 1u);

    auto deleted = cli().Delete(path);
    ASSERT_TRUE(deleted);
    EXPECT_EQ(deleted->status, 204);
    EXPECT_TRUE(deleted->body.empty());
    EXPECT_TRUE(is_error(cli().Get(path), 404, "not found"));
    EXPECT_TRUE(is_error(cli().Put(path, R"({"done": false})", kJson), 404, "not found"));
    EXPECT_TRUE(is_error(cli().Delete(path), 404, "not found"));
}

// ---------------------------------------------------------------------------
// Persistence
// ---------------------------------------------------------------------------

TEST_P(ApiTest, TasksSurviveServerRestart) {
    auto a = cli().Post("/tasks", R"({"title": "Survives restarts"})", kJson);
    auto b = cli().Post("/tasks", R"({"title": "Gets deleted"})", kJson);
    ASSERT_TRUE(a && b);
    cli().Put("/tasks/4", R"({"done": true})", kJson);
    cli().Delete("/tasks/5");
    auto before = cli().Get("/tasks");
    ASSERT_TRUE(before);

    restart_server();

    auto after = cli().Get("/tasks");
    ASSERT_TRUE(after);
    EXPECT_EQ(body_of(after), body_of(before));
    EXPECT_EQ(ids_of(body_of(after)), (Ids{1, 2, 3, 4}));
    EXPECT_EQ(body_of(cli().Get("/tasks/4"))["done"], true);
    EXPECT_TRUE(is_error(cli().Get("/tasks/5"), 404, "Task 5 not found"));
}

// ---------------------------------------------------------------------------
// Query parameters
// ---------------------------------------------------------------------------

TEST_P(ApiTest, FilteringAndSearch) {
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?done=true"))), (Ids{2}));
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?done=false"))), (Ids{1, 3}));
    EXPECT_TRUE(is_error(cli().Get("/tasks?done=maybe"), 400, "'done'"));

    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?search=DOG"))), (Ids{3}));
    EXPECT_EQ(body_of(cli().Get("/tasks?search=zebra")), json::array());
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?done=false&search=buy"))), (Ids{1}));

    cli().Post("/tasks", R"({"title": "Buy milk"})", kJson);
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?search=milk"))), (Ids{4}));
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?search=%25"))), (Ids{}));  // '%' is literal, not a wildcard
}

TEST_P(ApiTest, Sorting) {
    cli().Post("/tasks", R"({"title": "apple"})", kJson);
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?sort=title"))), (Ids{4, 1, 3, 2}));
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?sort=-title"))), (Ids{2, 3, 1, 4}));
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?sort=-id"))), (Ids{4, 3, 2, 1}));
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?sort=done"))), (Ids{1, 3, 4, 2}));
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?sort=created_at"))).size(), 4u);
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?done=false&sort=-title&limit=2"))), (Ids{3, 1}));

    EXPECT_TRUE(is_error(cli().Get("/tasks?sort=priority"), 400, "'sort'"));
    EXPECT_TRUE(is_error(cli().Get("/tasks?sort=title;DROP%20TABLE%20tasks"), 400, "'sort'"));
    EXPECT_TRUE(is_error(cli().Get("/tasks?sort="), 400, "'sort'"));
    EXPECT_EQ(body_of(cli().Get("/tasks")).size(), 4u);
}

TEST_P(ApiTest, Pagination) {
    cli().Post("/tasks", R"({"title": "Fourth"})", kJson);
    cli().Post("/tasks", R"({"title": "Fifth"})", kJson);

    auto page1 = cli().Get("/tasks?limit=2");
    ASSERT_TRUE(page1);
    EXPECT_EQ(ids_of(body_of(page1)), (Ids{1, 2}));
    EXPECT_EQ(page1->get_header_value("X-Total-Count"), "5");
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?limit=2&offset=2"))), (Ids{3, 4}));
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?limit=2&offset=4"))), (Ids{5}));
    EXPECT_EQ(body_of(cli().Get("/tasks?offset=10")), json::array());
    EXPECT_EQ(body_of(cli().Get("/tasks?limit=0")), json::array());
    EXPECT_EQ(ids_of(body_of(cli().Get("/tasks?limit=99999999999999999999999"))).size(), 5u);

    auto filtered_page = cli().Get("/tasks?done=false&limit=1&offset=1");
    ASSERT_TRUE(filtered_page);
    EXPECT_EQ(ids_of(body_of(filtered_page)), (Ids{3}));
    EXPECT_EQ(filtered_page->get_header_value("X-Total-Count"), "4");

    EXPECT_TRUE(is_error(cli().Get("/tasks?limit=-1"), 400, "'limit'"));
    EXPECT_TRUE(is_error(cli().Get("/tasks?limit=abc"), 400, "'limit'"));
    EXPECT_TRUE(is_error(cli().Get("/tasks?offset=-5"), 400, "'offset'"));
}

// ---------------------------------------------------------------------------
// Extras
// ---------------------------------------------------------------------------

TEST_P(ApiTest, Stats) {
    EXPECT_EQ(body_of(cli().Get("/stats")), json::parse(R"({"total":3,"done":1,"open":2})"));
    cli().Put("/tasks/1", R"({"done": true})", kJson);
    cli().Post("/tasks", R"({"title": "New"})", kJson);
    EXPECT_EQ(body_of(cli().Get("/stats")), json::parse(R"({"total":4,"done":2,"open":2})"));
}

TEST_P(ApiTest, Reset) {
    cli().Delete("/tasks/1");
    cli().Put("/tasks/2", R"({"title": "Changed"})", kJson);
    cli().Post("/tasks", R"({"title": "Extra"})", kJson);

    auto reset = cli().Post("/reset");
    ASSERT_TRUE(reset);
    ASSERT_EQ(reset->status, 200);
    json stripped = json::array();
    for (const auto& t : body_of(reset)) stripped.push_back(without_timestamps(t));
    EXPECT_EQ(stripped, json::parse(R"([
        {"id":1,"title":"Buy groceries","done":false},
        {"id":2,"title":"Write the project README","done":true},
        {"id":3,"title":"Walk the dog","done":false}])"));
    EXPECT_EQ(body_of(cli().Get("/tasks")), body_of(reset));
}

TEST_P(ApiTest, BodylessPostAndPutAnswerImmediately) {
    const int port = server_->port();
    EXPECT_EQ(raw_request_status_line(port, "POST /tasks HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
              "HTTP/1.1 400 Bad Request");
    EXPECT_EQ(raw_request_status_line(port, "PUT /tasks/1 HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
              "HTTP/1.1 400 Bad Request");
    EXPECT_EQ(raw_request_status_line(port, "POST /reset HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
              "HTTP/1.1 200 OK");
}

INSTANTIATE_TEST_SUITE_P(Storage, ApiTest, ::testing::Values(Backend::Sqlite, Backend::Postgres),
                         [](const ::testing::TestParamInfo<Backend>& info) {
                             return info.param == Backend::Sqlite ? "Sqlite" : "Postgres";
                         });
