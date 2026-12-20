cmake_minimum_required(VERSION 3.20)
project(task_api VERSION 1.0 LANGUAGES C CXX)  # C: the SQLite amalgamation

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(TASK_API_BUILD_TESTS "Build the GoogleTest test suite" ON)
option(TASK_API_BUILD_SQLITE_SHELL "Also build the sqlite3 command-line shell" ON)

# ---------------------------------------------------------------------------
# Dependencies (downloaded at configure time, pinned by version + SHA-256)
# ---------------------------------------------------------------------------
include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()

# Plain HTTP only: keep cpp-httplib from picking up optional system libraries.
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_INSTALL OFF CACHE BOOL "" FORCE)

# v0.68+ treats a POST/PUT with no Content-Length as having no body (RFC 9112),
# so `curl -X POST` without -d gets an immediate response instead of a 5 s
# read timeout.
FetchContent_Declare(httplib
  URL      https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.68.0.tar.gz
  URL_HASH SHA256=637eb1e976c613b035bfa36f158bb4710eb48127da6947c20cda24c19d43f4d8)
FetchContent_Declare(json
  URL      https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d)
# SQLite: the official amalgamation (one sqlite3.c + sqlite3.h), so no system
# SQLite is needed. Checked against the SHA3-256 published on sqlite.org/download.html.
FetchContent_Declare(sqlite
  URL      https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
  URL_HASH SHA3_256=d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214)
FetchContent_MakeAvailable(httplib json sqlite)

# ---------------------------------------------------------------------------
# SQLite library (+ optional sqlite3 shell from the same amalgamation)
# ---------------------------------------------------------------------------
find_package(Threads REQUIRED)
add_library(sqlite3 STATIC ${sqlite_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite3 SYSTEM PUBLIC ${sqlite_SOURCE_DIR})
target_compile_definitions(sqlite3
  PUBLIC  SQLITE_THREADSAFE=1   # safe to use from several threads (the default; stated explicitly)
  PRIVATE SQLITE_DQS=0)         # reject "double-quoted" string literals
target_link_libraries(sqlite3 PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)

if(TASK_API_BUILD_SQLITE_SHELL)
  # Lets you inspect the database without installing anything:
  #   ./build/sqlite3 tasks.db "SELECT * FROM tasks;"
  add_executable(sqlite3_shell ${sqlite_SOURCE_DIR}/shell.c)
  set_target_properties(sqlite3_shell PROPERTIES OUTPUT_NAME sqlite3)
  target_link_libraries(sqlite3_shell PRIVATE sqlite3)
endif()

# ---------------------------------------------------------------------------
# Targets
# ---------------------------------------------------------------------------
add_library(task_core STATIC
  src/api.cpp
  src/sqlite.cpp
  src/sqlite_task_repository.cpp
  src/task_repository.cpp)
target_include_directories(task_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(task_core
  PUBLIC  httplib::httplib nlohmann_json::nlohmann_json
  PRIVATE sqlite3)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(task_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(task_api src/main.cpp)
target_link_libraries(task_api PRIVATE task_core)

if(TASK_API_BUILD_TESTS)
  FetchContent_Declare(googletest
    URL      https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)

  enable_testing()
  include(GoogleTest)
  add_executable(task_api_tests
    tests/repository_tests.cpp
    tests/api_tests.cpp)
  target_link_libraries(task_api_tests PRIVATE task_core sqlite3 GTest::gtest_main)
  gtest_discover_tests(task_api_tests DISCOVERY_TIMEOUT 30)
endif()
