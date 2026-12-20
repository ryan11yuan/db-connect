#include <pthread.h>

#include <csignal>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

#include <httplib.h>

#include "api.hpp"
#include "sqlite_task_repository.hpp"

namespace {

std::string env_or(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return (value && *value) ? value : fallback;
}

}  // namespace

int main() {
    // Block SIGINT/SIGTERM in every thread; one dedicated thread waits for them
    // and stops the server cleanly (so Ctrl+C and `docker stop` both work).
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    const std::string host = env_or("HOST", "0.0.0.0");
    int port = 8000;
    try {
        port = std::stoi(env_or("PORT", "8000"));
    } catch (const std::exception&) {
        std::cerr << "PORT must be a number\n";
        return 1;
    }

    // Where the SQLite database lives. Missing parent folders and the file itself are created.
    const std::string db_path = env_or("DB_PATH", "./tasks.db");
    std::unique_ptr<TaskRepository> repository;
    try {
        const auto parent = std::filesystem::path(db_path).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent);
        repository = std::make_unique<SqliteTaskRepository>(db_path);
    } catch (const std::exception& e) {
        std::cerr << "Could not open database " << db_path << ": " << e.what() << '\n';
        return 1;
    }
    TaskRepository& store = *repository;
    std::cout << "Using database " << std::filesystem::absolute(db_path).lexically_normal().string() << std::endl;

    httplib::Server server;
    register_routes(server, store);
    server.set_logger([](const httplib::Request& req, const httplib::Response& res) {
        std::cout << req.method << ' ' << req.path << " -> " << res.status << std::endl;
    });

    if (!server.bind_to_port(host, port)) {
        std::cerr << "Could not bind to " << host << ':' << port << " (is the port already in use?)\n";
        return 1;
    }

    std::thread([&server, signals] {
        int sig = 0;
        sigwait(&signals, &sig);
        std::cout << "Shutting down..." << std::endl;
        server.stop();
    }).detach();

    std::cout << "Task API listening on http://localhost:" << port << "  (Swagger UI: http://localhost:" << port
              << "/docs)" << std::endl;
    server.listen_after_bind();
    return 0;
}
