#include "agent/tool_packs.hpp"

#include <algorithm>
#include <cctype>

namespace agent {
namespace toolpacks {
namespace {

const std::vector<std::string> kAll = {kCore, kCoding, kOps, kRemote, kLife,
                                       kComputer};
const std::vector<std::string> kProfessional = {kCoding, kOps, kRemote, kLife,
                                                kComputer};

}  // namespace

const std::vector<std::string>& all() { return kAll; }

const std::vector<std::string>& professional() { return kProfessional; }

std::string normalize(const std::string& pack) {
    std::string value;
    value.reserve(pack.size());
    for (const unsigned char c : pack) {
        value.push_back(static_cast<char>(std::tolower(c)));
    }
    return value;
}

std::string label(const std::string& pack) {
    const std::string value = normalize(pack);
    if (value == kCore) return "核心";
    if (value == kCoding) return "编程";
    if (value == kOps) return "运维";
    if (value == kRemote) return "远程开发";
    if (value == kLife) return "生活办公";
    if (value == kComputer) return "桌面控制";
    return pack;
}

bool valid(const std::string& pack) {
    const std::string value = normalize(pack);
    return std::find(kAll.begin(), kAll.end(), value) != kAll.end();
}

std::string toolPackName(const std::string& toolName) {
    const auto tool = ToolRegistry::instance().find(toolName);
    if (!tool.has_value()) return kCore;
    return normalize(tool->pack);
}

}  // namespace toolpacks

bool toolEnabledByPolicy(const Tool& tool, const domain::PersonaToolPolicy& policy) {
    if (!tool.enabled) return false;
    if (std::find(policy.blockedTools.begin(), policy.blockedTools.end(), tool.name) !=
        policy.blockedTools.end()) {
        return false;
    }

    const auto allowed = [](const std::vector<std::string>& values,
                            const std::string& name) {
        return std::find(values.begin(), values.end(), name) != values.end();
    };

    if (tool.source == "subagent") return policy.subagentsEnabled;

    if (tool.source == "mcp") {
        return tool.group.empty() || policy.allowedMcpServers.empty() ||
               allowed(policy.allowedMcpServers, tool.group);
    }

    const bool explicitlyAllowed =
        !policy.allowedTools.empty() && allowed(policy.allowedTools, tool.name);
    if (!policy.allowedTools.empty() && !explicitlyAllowed) return false;

    const std::string pack = toolpacks::normalize(tool.pack);
    if (pack.empty() || pack == toolpacks::kCore) return true;
    if (explicitlyAllowed) return true;
    if (policy.enabledToolPacks.empty()) return true;

    for (const auto& enabled : policy.enabledToolPacks) {
        if (toolpacks::normalize(enabled) == pack) return true;
    }
    return false;
}

domain::PersonaToolPolicy policyForChatMode(
    const domain::PersonaToolPolicy& policy, domain::ChatMode mode) {
    if (mode != domain::ChatMode::Plan) return policy;
    domain::PersonaToolPolicy result = policy;
    const std::vector<std::string> selected =
        policy.planModeTools.empty() ? domain::defaultPlanModeTools()
                                     : policy.planModeTools;
    for (const auto& tool : ToolRegistry::instance().tools()) {
        if (std::find(selected.begin(), selected.end(), tool.name) != selected.end()) {
            continue;
        }
        if (std::find(result.blockedTools.begin(), result.blockedTools.end(),
                      tool.name) == result.blockedTools.end()) {
            result.blockedTools.push_back(tool.name);
        }
    }
    return result;
}

std::vector<Tool> toolsForPolicy(const domain::PersonaToolPolicy& policy) {
    std::vector<Tool> result;
    for (const auto& tool : ToolRegistry::instance().tools()) {
        if (toolEnabledByPolicy(tool, policy)) result.push_back(tool);
    }
    return result;
}

std::vector<domain::ToolSpec> schemasForPolicy(
    const domain::PersonaToolPolicy& policy) {
    std::vector<domain::ToolSpec> result;
    for (const auto& tool : toolsForPolicy(policy)) {
        result.push_back(domain::ToolSpec{tool.name, tool.description, tool.parameters});
    }
    return result;
}

}  // namespace agent
