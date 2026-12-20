#include "task_repository.hpp"

void to_json(nlohmann::ordered_json& j, const Task& task) {
    j = nlohmann::ordered_json{
        {"id", task.id},
        {"title", task.title},
        {"done", task.done},
        {"created_at", task.created_at},
        {"updated_at", task.updated_at},
    };
}
