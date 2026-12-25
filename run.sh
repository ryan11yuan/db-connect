#!/usr/bin/env bash
# Configure, build and start the Task API on http://localhost:8000, outside
# docker. It needs a running PostgreSQL; the easiest is the compose one:
#   docker compose up -d db
# DATABASE_URL (and the rest of .env) is loaded from .env if it exists.
set -euo pipefail
cd "$(dirname "$0")"
if [[ -f .env ]]; then
  set -a
  source .env
  set +a
fi
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
exec ./build/task_api
