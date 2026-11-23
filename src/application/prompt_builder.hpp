#pragma once

#include <string>

#include "domain/persona.hpp"

namespace application {

class PromptBuilder {
public:
    static std::string personaPrompt(const domain::Persona& persona);
    static std::string compose(const domain::Persona& persona,
                               const std::string& memoryPrompt,
                               const std::string& skillPrompt);
};

}  // namespace application
