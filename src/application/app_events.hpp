#pragma once

#include <string>

namespace application {

enum class AppEventType {
    PersonaChanged,
    PersonaListChanged,
    WorkspaceChanged,
    WorkspaceListChanged,
    SessionChanged,
    SessionListChanged,
};

struct AppEvent {
    AppEventType type = AppEventType::PersonaChanged;
    std::string personaId;
    std::string workspaceId;
    std::string sessionId;
};

}  // namespace application
