#pragma once

#include <string>
#include <vector>

#include "domain/workspace.hpp"

namespace domain {

enum class PersonaKind { Default, Custom };

struct PersonaToolPolicy {
    bool subagentsEnabled = false;
    std::vector<std::string> enabledToolPacks;
    std::vector<std::string> planModeTools;
    std::vector<std::string> allowedTools;
    std::vector<std::string> blockedTools;
    std::vector<std::string> allowedSkills;
    std::vector<std::string> allowedMcpServers;
};

struct Persona {
    std::string id;
    PersonaKind kind = PersonaKind::Custom;
    std::string name;
    std::string tagline;
    std::string avatar;
    std::string color = "#4C8DFF";
    std::string greeting;
    std::string systemPrompt;
    std::string behaviorRules;
    bool streamOutput = true;
    PersonaToolPolicy toolPolicy;
    std::vector<Workspace> workspaces;
    std::vector<std::string> pinnedSessionIds;
    std::string lastWorkspaceId;
    std::string lastSessionId;
};

struct PersonaCatalog {
    std::string schemaVersion = "4";
    std::string activePersonaId;
    std::vector<Persona> personas;
};

}  // namespace domain
