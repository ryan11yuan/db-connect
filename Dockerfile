# ---- Build stage: compile and run the test suite ----
FROM debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends gcc g++ make cmake ca-certificates \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt openapi.json ./
COPY src ./src
COPY tests ./tests
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
 && cmake --build build -j \
 && ctest --test-dir build --output-on-failure

# ---- Runtime stage: the server binary (+ the sqlite3 shell for inspecting the data) ----
FROM debian:bookworm-slim
RUN useradd --system --no-create-home taskapi \
 && mkdir /data \
 && chown taskapi:taskapi /data
COPY --from=build /src/build/task_api /usr/local/bin/task_api
COPY --from=build /src/build/sqlite3 /usr/local/bin/sqlite3
USER taskapi
# The database lives in /data. Mount a volume there so it survives restarts
# and container re-creation:  docker run -v task-data:/data -p 8000:8000 task-api
ENV HOST=0.0.0.0 PORT=8000 DB_PATH=/data/tasks.db
VOLUME ["/data"]
EXPOSE 8000
CMD ["task_api"]
