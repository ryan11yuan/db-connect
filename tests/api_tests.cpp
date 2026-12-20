// HTTP-layer tests: the real server with a SqliteTaskRepository on a temporary
// database file, started in-process on a random port and driven over HTTP with
// cpp-httplib's client.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdint>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "api.hpp"
#include "sqlite_task_repository.hpp"
#include "temp_database.hpp"

using json = nlohmann::json;

namespace {

constexpr const char* kJson = "application/json";

json body_of(const httplib::Result& res) { return json::parse(res->body, nullptr, false); }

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

// Starts the API on a random port against the given database file.
class RunningServer {
public:
    explicit RunningServer(const std::string& db_path) : repo_(db_path) {
        register_routes(server_, repo_);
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
    SqliteTaskRepository repo_;
    httplib::Server server_;
    std::thread thread_;
    std::unique_ptr<httplib::Client> client_;
    int port_ = 0;
};

class ApiTest : public ::testing::Test {
protected:
    void SetUp() override { server_ = std::make_unique<RunningServer>(db_.path()); }
    void TearDown() override { server_.reset(); }

    httplib::Client& cli() { return server_->client(); }

    // Stops the server and closes the database, then starts a fresh server on the same file.
    void restart_server() {
        server_.reset();
        server_ = std::make_unique<RunningServer>(db_.path());
    }

    TempDatabase db_;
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

TEST_F(ApiTest, RootAndHealth) {
    auto root = cli().Get("/");
    ASSERT_TRUE(root);
    EXPECT_EQ(root->status, 200);
    EXPECT_EQ(body_of(root), json::parse(R"({"name":"Task API","version":"1.0","endpoints":["/tasks"]})"));

    auto health = cli().Get("/health");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);
    EXPECT_EQ(body_of(health), json::parse(R"({"status":"ok"})"));
}

TEST_F(ApiTest, StartingTheServerCreatesTheDatabase) {
    // SetUp() already started a server on db_.path().
    EXPECT_TRUE(db_.exists());
}

TEST_F(ApiTest, UnknownRoutes) {
    EXPECT_TRUE(is_error(cli().Get("/nope"), 404, "No route"));
    EXPECT_TRUE(is_error(cli().Get("/tasks/1/extra"), 404, "No route"));
}

// ---------------------------------------------------------------------------
// Read
// ---------------------------------------------------------------------------

TEST_F(ApiTest, ListTasks) {
    auto res = cli().Get("/tasks");
    ASSERT_TRUE(res);
    ASSERT_EQ(res->status, 200);
    EXPECT_NE(res->get_header_value("Content-Type").find("application/json"), std::string::npos);
    json tasks = body_of(res);
    ASSERT_TRUE(tasks.is_array());
    EXPECT_EQ(tasks, json::parse(R"([
        {"id":1,"title":"Buy groceries","done":false},
        {"id":2,"title":"Write the project README","done":true},
        {"id":3,"title":"Walk the dog","done":false}])"));
    for (const auto& t : tasks) EXPECT_TRUE(t["done"].is_boolean());  // a JSON boolean, not SQLite's 0/1
}

TEST_F(ApiTest, GetTask) {
    auto res = cli().Get("/tasks/1");
    ASSERT_TRUE(res);
    EXPECT_EQ(res->status, 200);
    EXPECT_EQ(body_of(res), json::parse(R"({"id":1,"title":"Buy groceries","done":false})"));

    EXPECT_TRUE(is_error(cli().Get("/tasks/999"), 404, "Task 999 not found"));
    EXPECT_TRUE(is_error(cli().Get("/tasks/99999999999999999999999"), 404, "not found"));
    EXPECT_TRUE(is_error(cli().Get("/tasks/abc"), 400, "integer"));
}

// ---------------------------------------------------------------------------
// Create
// ---------------------------------------------------------------------------

TEST_F(ApiTest, CreateTask) {
    auto res = cli().Post("/tasks", R"({"title": "Read a book"})", kJson);
    ASSERT_TRUE(res);
    ASSERT_EQ(res->status, 201);
    json task = body_of(res);
    EXPECT_EQ(task, json::parse(R"({"id":4,"title":"Read a book","done":false})"));
    EXPECT_EQ(res->get_header_value("Location"), "/tasks/4");

    auto fetched = cli().Get("/tasks/4");
    ASSERT_TRUE(fetched);
    EXPECT_EQ(fetched->status, 200);
    EXPECT_EQ(body_of(fetched), task);

    // Extra fields (including "done") are ignored on create: new tasks start open.
    auto res2 = cli().Post("/tasks", R"({"title": "  Trimmed  ", "done": true})", kJson);
    ASSERT_TRUE(res2);
    EXPECT_EQ(res2->status, 201);
    EXPECT_EQ(body_of(res2), json::parse(R"({"id":5,"title":"Trimmed","done":false})"));

    // AUTOINCREMENT: a deleted id is never handed out again.
    cli().Delete("/tasks/5");
    auto res3 = cli().Post("/tasks", R"({"title": "Again"})", kJson);
    ASSERT_TRUE(res3);
    EXPECT_EQ(res3->status, 201);
    EXPECT_EQ(body_of(res3)["id"], 6);
}

TEST_F(ApiTest, CreateTaskValidation) {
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

TEST_F(ApiTest, BodylessPostAndPutAnswerImmediately) {
    const int port = server_->port();
    EXPECT_EQ(raw_request_status_line(port, "POST /tasks HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
              "HTTP/1.1 400 Bad Request");
    EXPECT_EQ(raw_request_status_line(port, "PUT /tasks/1 HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
              "HTTP/1.1 400 Bad Request");
}

// ---------------------------------------------------------------------------
// Update
// ---------------------------------------------------------------------------

TEST_F(ApiTest, UpdateTask) {
    auto title_only = cli().Put("/tasks/1", R"({"title": "Buy groceries and bread"})", kJson);
    ASSERT_TRUE(title_only);
    EXPECT_EQ(title_only->status, 200);
    EXPECT_EQ(body_of(title_only),
              json::parse(R"({"id":1,"title":"Buy groceries and bread","done":false})"));

    auto done_only = cli().Put("/tasks/1", R"({"done": true})", kJson);
    ASSERT_TRUE(done_only);
    EXPECT_EQ(done_only->status, 200);
    EXPECT_EQ(body_of(done_only),
              json::parse(R"({"id":1,"title":"Buy groceries and bread","done":true})"));

    auto both = cli().Put("/tasks/3", R"({"title": "Walk the cat", "done": true})", kJson);
    ASSERT_TRUE(both);
    EXPECT_EQ(both->status, 200);
    EXPECT_EQ(body_of(both), json::parse(R"({"id":3,"title":"Walk the cat","done":true})"));

    auto persisted = cli().Get("/tasks/3");
    ASSERT_TRUE(persisted);
    EXPECT_EQ(body_of(persisted), body_of(both));
}

TEST_F(ApiTest, UpdateTaskValidation) {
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
    EXPECT_EQ(body_of(unchanged), body_of(before));  // no write happened
}

// ---------------------------------------------------------------------------
// Delete
// ---------------------------------------------------------------------------

TEST_F(ApiTest, DeleteTask) {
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

TEST_F(ApiTest, FullCrudCycle) {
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

TEST_F(ApiTest, TasksSurviveServerRestart) {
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
