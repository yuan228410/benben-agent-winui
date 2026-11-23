#pragma once

#include <string>

#include "domain/plan.hpp"

namespace domain {

struct Session {
    std::string uuid;
    std::string path;
    int sequence = 0;
    std::string created;
    std::string model;
    std::string title;
    std::string personaId;
    std::string workspaceId;
    std::string workspace;
    std::string snippet;
    ChatMode mode = ChatMode::Execute;
    TodoList todos;
};

}  // namespace domain
