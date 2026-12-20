#pragma once

#include <httplib.h>

#include "task_repository.hpp"

// Registers every route (API, /openapi.json, /docs) plus JSON error and
// exception handlers on `server`. The handlers only talk to the TaskRepository
// interface, never to a concrete database. `store` must outlive the server.
void register_routes(httplib::Server& server, TaskRepository& store);
