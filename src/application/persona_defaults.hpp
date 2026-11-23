#pragma once

#include <string>
#include <vector>

#include "domain/persona.hpp"

namespace application {

struct PersonaPreset {
    std::string key;
    std::string name;
    std::string tagline;
    std::string avatar;
    std::string color;
    std::string greeting;
    std::string systemPrompt;
    std::string behaviorRules;
    std::vector<std::string> toolPacks;
};

std::vector<std::string> allToolPacks();
std::vector<std::string> defaultPersonaBlockedTools();
domain::Persona makeDefaultPersona(const std::string& workspacePath);
std::vector<PersonaPreset> builtinPersonaPresets();
domain::Persona makePersonaFromPreset(const PersonaPreset& preset, const std::string& id,
                                      const std::string& workspacePath);

}  // namespace application
