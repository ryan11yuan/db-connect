#include <pthread.h>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

#include <httplib.h>

#include "api.hpp"
#include "postgres_task_repository.hpp"

namespace {

std::string env_or(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return (value && *value) ? value : fallback;
}

// Connects to PostgreSQL, retrying for a few seconds while the server is not
// reachable yet (e.g. still starting). Errors that waiting won't fix (wrong
// password, missing tasks table) are thrown at once.
std::unique_ptr<PostgresTaskRepository> connect_with_retry(const std::string& database_url) {
    constexpr int kAttempts = 10;
    for (int attempt = 1;; ++attempt) {
        try {
            return std::make_unique<PostgresTaskRepository>(database_url);
        } catch (const pg::Error& e) {
            if (e.sqlstate() != pg::kServerUnavailable || attempt == kAttempts) throw;
            std::cerr << "Database not reachable yet (attempt " << attempt << '/' << kAttempts
                      << "), retrying in 1 s: " << e.what() << std::endl;
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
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

    // libpq connection string, e.g. postgresql://tasks:secret@localhost:5432/tasks.
    // Comes from .env: docker compose passes it in, ./run.sh loads it.
    const std::string database_url = env_or("DATABASE_URL", "");
    if (database_url.empty()) {
        std::cerr << "DATABASE_URL is not set. Copy .env.example to .env (cp .env.example .env) and start the "
                     "stack with `docker compose up`, or see the README to run the app on its own.\n";
        return 1;
    }
    std::unique_ptr<PostgresTaskRepository> repository;
    try {
        repository = connect_with_retry(database_url);
    } catch (const std::exception& e) {
        std::cerr << "Could not open the database: " << e.what() << '\n';
        return 1;
    }
    TaskRepository& store = *repository;
    std::cout << "Using PostgreSQL " << repository->describe() << std::endl;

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
