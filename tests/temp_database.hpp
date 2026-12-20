#pragma once

#include <atomic>
#include <filesystem>
#include <string>
#include <system_error>

#include <unistd.h>

// A unique database path in the system temp folder. The file (and its WAL/SHM
// side files) is deleted when the object goes out of scope.
class TempDatabase {
public:
    TempDatabase() {
        static std::atomic<int> counter{0};
        path_ = std::filesystem::temp_directory_path() /
                ("task_api_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".db");
        remove_files();
    }
    ~TempDatabase() { remove_files(); }

    TempDatabase(const TempDatabase&) = delete;
    TempDatabase& operator=(const TempDatabase&) = delete;

    std::string path() const { return path_.string(); }
    bool exists() const { return std::filesystem::exists(path_); }

private:
    void remove_files() const {
        std::error_code ec;
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::filesystem::remove(path_.string() + suffix, ec);
        }
    }

    std::filesystem::path path_;
};
