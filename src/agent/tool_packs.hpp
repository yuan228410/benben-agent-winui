#pragma once

#include <string>
#include <vector>

#include "agent/tools.hpp"
#include "domain/persona.hpp"
#include "domain/plan.hpp"

namespace agent {
namespace toolpacks {

inline constexpr const char* kCore = "core";
inline constexpr const char* kCoding = "coding";
inline constexpr const char* kOps = "ops";
inline constexpr const char* kRemote = "remote";
inline constexpr const char* kLife = "life";
inline constexpr const char* kComputer = "computer";

const std::vector<std::string>& all();
const std::vector<std::string>& professional();
std::string normalize(const std::string& pack);
std::string label(const std::string& pack);
bool valid(const std::string& pack);
std::string toolPackName(const std::string& toolName);

}  // namespace toolpacks

bool toolEnabledByPolicy(const Tool& tool, const domain::PersonaToolPolicy& policy);
domain::PersonaToolPolicy policyForChatMode(
    const domain::PersonaToolPolicy& policy, domain::ChatMode mode);
std::vector<Tool> toolsForPolicy(const domain::PersonaToolPolicy& policy);
std::vector<domain::ToolSpec> schemasForPolicy(const domain::PersonaToolPolicy& policy);

}  // namespace agent
