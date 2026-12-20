#include "api.hpp"

#include <cctype>
#include <exception>
#include <iostream>
#include <optional>
#include <regex>
#include <string>
#include <string_view>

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

std::string not_found_message(const std::string& id) { return "Task " + id + " not found"; }

// ---------------------------------------------------------------------------
// Input parsing. Each helper writes the error response itself and returns
// std::nullopt on failure, so handlers can simply `if (!x) return;`.
// ---------------------------------------------------------------------------

std::string trim(std::string_view s) {
    const auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
    return std::string(s);
}

// The {id} path segment: 400 if it is not an integer, 404 if it is an integer
// too large to be any task's id.
std::optional<long long> parse_task_id(const httplib::Request& req, httplib::Response& res) {
    static const std::regex integer(R"(-?\d+)");
    const std::string raw = req.matches[1].str();
    if (!std::regex_match(raw, integer)) {
        send_error(res, 400, "Task id must be an integer, got '" + raw + "'");
        return std::nullopt;
    }
    try {
        return std::stoll(raw);
    } catch (const std::out_of_range&) {
        send_error(res, 404, not_found_message(raw));
        return std::nullopt;
    }
}

std::optional<json> parse_json_object(const httplib::Request& req, httplib::Response& res) {
    if (trim(req.body).empty()) {
        send_error(res, 400, "Request body is required");
        return std::nullopt;
    }
    json body = json::parse(req.body, nullptr, /*allow_exceptions=*/false);
    if (body.is_discarded()) {
        send_error(res, 400, "Request body must be valid JSON");
        return std::nullopt;
    }
    if (!body.is_object()) {
        send_error(res, 400, "Request body must be a JSON object");
        return std::nullopt;
    }
    return body;
}

std::optional<std::string> parse_title(const json& value, httplib::Response& res) {
    if (!value.is_string()) {
        send_error(res, 400, "Field 'title' must be a string");
        return std::nullopt;
    }
    std::string title = trim(value.get<std::string>());
    if (title.empty()) {
        send_error(res, 400, "Field 'title' must not be empty");
        return std::nullopt;
    }
    return title;
}

}  // namespace

void register_routes(httplib::Server& server, TaskRepository& store) {
    constexpr const char* kTaskPath = R"(/tasks/([^/]+))";

    // --- Meta -------------------------------------------------------------

    server.Get("/", [](const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, json{{"name", "Task API"}, {"version", "1.0"}, {"endpoints", json::array({"/tasks"})}});
    });

    server.Get("/health", [](const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, json{{"status", "ok"}});
    });

    // --- Tasks ------------------------------------------------------------

    server.Get("/tasks", [&store](const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, store.list());
    });

    server.Get(kTaskPath, [&store](const httplib::Request& req, httplib::Response& res) {
        auto id = parse_task_id(req, res);
        if (!id) return;
        auto task = store.get(*id);
        if (!task) return send_error(res, 404, not_found_message(std::to_string(*id)));
        send_json(res, 200, *task);
    });

    server.Post("/tasks", [&store](const httplib::Request& req, httplib::Response& res) {
        auto body = parse_json_object(req, res);
        if (!body) return;
        auto it = body->find("title");
        if (it == body->end()) return send_error(res, 400, "Field 'title' is required");
        auto title = parse_title(*it, res);
        if (!title) return;

        Task task = store.create(*title);
        res.set_header("Location", "/tasks/" + std::to_string(task.id));
        send_json(res, 201, task);
    });

    server.Put(kTaskPath, [&store](const httplib::Request& req, httplib::Response& res) {
        auto id = parse_task_id(req, res);
        if (!id) return;
        if (!store.get(*id)) return send_error(res, 404, not_found_message(std::to_string(*id)));

        auto body = parse_json_object(req, res);
        if (!body) return;
        if (body->empty()) {
            return send_error(res, 400, "Request body must contain at least one of 'title' or 'done'");
        }
        for (const auto& [key, value] : body->items()) {
            if (key != "title" && key != "done") {
                return send_error(res, 400, "Unknown field '" + key + "'; allowed fields are 'title' and 'done'");
            }
        }

        std::optional<std::string> title;
        if (body->contains("title")) {
            title = parse_title(body->at("title"), res);
            if (!title) return;
        }
        std::optional<bool> done;
        if (body->contains("done")) {
            if (!body->at("done").is_boolean()) return send_error(res, 400, "Field 'done' must be a boolean");
            done = body->at("done").get<bool>();
        }

        auto task = store.update(*id, title, done);
        if (!task) return send_error(res, 404, not_found_message(std::to_string(*id)));  // deleted concurrently
        send_json(res, 200, *task);
    });

    server.Delete(kTaskPath, [&store](const httplib::Request& req, httplib::Response& res) {
        auto id = parse_task_id(req, res);
        if (!id) return;
        if (!store.remove(*id)) return send_error(res, 404, not_found_message(std::to_string(*id)));
        res.status = 204;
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
