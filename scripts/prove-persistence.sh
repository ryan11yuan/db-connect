#!/usr/bin/env bash
# Proves that tasks survive (1) restarting the app and database containers and
# (2) removing the containers altogether (docker compose down, volume kept).
#
#   ./scripts/prove-persistence.sh
#
# Starts the stack if it isn't running. Exits non-zero if any check fails.
set -euo pipefail
cd "$(dirname "$0")/.."

[[ -f .env ]] || { echo "No .env: run  cp .env.example .env  first" >&2; exit 1; }
set -a; source .env; set +a

API=http://localhost:8000
TITLE="Persistence check $(date -u +%Y-%m-%dT%H:%M:%SZ)"

step() { printf '\n\033[1m== %s\033[0m\n' "$*"; }

# The app container is "running" a moment before it accepts requests.
wait_for_api() {
  for _ in $(seq 1 60); do
    curl -fsS "$API/health" >/dev/null 2>&1 && return 0
    sleep 0.5
  done
  echo "API did not come up on $API" >&2
  docker compose logs --tail 20 app >&2
  exit 1
}

check_task() {
  local body
  body=$(curl -fsS "$API/tasks/$ID")
  echo "$body"
  if ! grep -qF "\"title\":\"$TITLE\"" <<<"$body"; then
    echo "FAIL: task $ID is missing or changed" >&2
    exit 1
  fi
}

step "Start the stack (docker compose up -d --build --wait)"
docker compose up -d --build --wait
wait_for_api

step "Create a task"
CREATED=$(curl -fsS -X POST "$API/tasks" -H 'Content-Type: application/json' -d "{\"title\": \"$TITLE\"}")
echo "$CREATED"
ID=$(sed -E 's/.*"id":([0-9]+).*/\1/' <<<"$CREATED")

step "Restart the app and database containers (docker compose restart app db)"
docker compose restart app db
wait_for_api

step "Read task $ID back"
check_task

step "Remove the containers, keep the volume (docker compose down), then start again"
docker compose down
docker compose up -d --wait
wait_for_api

step "Read task $ID back"
check_task

step "The same row, straight from PostgreSQL"
docker compose exec -T db psql -U "$POSTGRES_USER" -d "$POSTGRES_DB" \
  -c "SELECT id, title, done, created_at FROM tasks WHERE id = $ID"

step "Volume holding the data"
docker volume ls --filter name=pgdata

printf '\n\033[1;32mPASS: task %s survived a container restart and docker compose down/up.\033[0m\n' "$ID"
