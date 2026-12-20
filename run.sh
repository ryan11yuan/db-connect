#!/usr/bin/env bash
# Configure, build and start the Task API on http://localhost:8000
set -euo pipefail
cd "$(dirname "$0")"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
exec ./build/task_api
