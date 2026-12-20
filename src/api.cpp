#include "api.hpp"

#include <exception>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

using json = nlohmann::ordered_json;

namespace {

// ---------------------------------------------------------------------------
// Response helpers
// ---------------------------------------------------------------------------

void send_json(httplib::Response& res, int status, const json& body) {
    res.status = status;
    res.set_content(body.dump(), "application/json");
}

void send_error(httplib::Response& res, int status, const std::string& message) {
    send_json(res, status, json{{"error", message}});
}

}  // namespace

void register_routes(httplib::Server& server, TaskRepository& /*store: used from Stage 1 on*/) {
    // --- Meta -------------------------------------------------------------

    server.Get("/", [](const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, json{{"name", "Task API"}, {"version", "1.0"}, {"endpoints", json::array({"/tasks"})}});
    });

    server.Get("/health", [](const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, json{{"status", "ok"}});
    });

    // --- Errors: every 4xx/5xx response carries a JSON {"error": ...} body ---

    server.set_error_handler([](const httplib::Request& req, httplib::Response& res) {
        if (!res.body.empty()) return;  // a handler already wrote a JSON error
        if (res.status == 404) {
            send_error(res, 404, "No route for " + req.method + " " + req.path);
        } else {
            send_error(res, res.status, httplib::status_message(res.status));
        }
    });

    server.set_exception_handler([](const httplib::Request& req, httplib::Response& res, std::exception_ptr ep) {
        // Log the real cause (e.g. a database error) but don't leak it to clients.
        try {
            if (ep) std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            std::cerr << "Error handling " << req.method << ' ' << req.path << ": " << e.what() << std::endl;
        } catch (...) {
            std::cerr << "Unknown error handling " << req.method << ' ' << req.path << std::endl;
        }
        send_error(res, 500, "Internal server error");
    });
}
