// HTTP-layer tests: the real server with a SqliteTaskRepository on a temporary
// database file, started in-process on a random port and driven over HTTP with
// cpp-httplib's client.

#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "api.hpp"
#include "sqlite_task_repository.hpp"
#include "temp_database.hpp"

using json = nlohmann::json;

namespace {

json body_of(const httplib::Result& res) { return json::parse(res->body, nullptr, false); }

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

    TempDatabase db_;
    std::unique_ptr<RunningServer> server_;
};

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
