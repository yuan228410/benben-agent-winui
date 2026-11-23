#pragma once

#include <string>
#include <vector>

#include "domain/persona.hpp"

namespace application {

struct PersonaSnapshot {
    std::string id;
    std::string name;
    std::string tagline;
    std::string avatar;
    std::string color;
    bool active = false;
    bool busy = false;
};

struct WorkspaceSnapshot {
    std::string id;
    std::string name;
    std::string path;
    bool active = false;
};

struct SessionSnapshot {
    std::string uuid;
    std::string title;
    std::string personaId;
    std::string workspaceId;
    std::string workspacePath;
    std::string created;
};

struct AppSnapshot {
    std::string activePersonaId;
    std::string activeWorkspaceId;
    std::string activeWorkspacePath;
    std::vector<PersonaSnapshot> personas;
    std::vector<WorkspaceSnapshot> workspaces;
    std::vector<SessionSnapshot> sessions;
};

}  // namespace application
