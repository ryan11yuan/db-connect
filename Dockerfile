# ---- Build stage: compile and run the test suite ----
FROM debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends gcc g++ make cmake ca-certificates libpq-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt openapi.json ./
COPY src ./src
COPY tests ./tests
COPY db ./db
# No database exists while the image builds, so the PostgreSQL tests are
# skipped here (TEST_DATABASE_URL is unset). The SQLite and API tests run.
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DTASK_API_BUILD_SQLITE_SHELL=OFF \
 && cmake --build build -j \
 && ctest --test-dir build --output-on-failure

# ---- Runtime stage: just the server binary and libpq ----
FROM debian:bookworm-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends libpq5 \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --no-create-home taskapi
COPY --from=build /src/build/task_api /usr/local/bin/task_api
USER taskapi
# The data lives in PostgreSQL, not in this container, so it has no volume.
# DATABASE_URL must be set at run time (docker-compose.yml does that).
ENV HOST=0.0.0.0 PORT=8000
EXPOSE 8000
CMD ["task_api"]
