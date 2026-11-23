#pragma once

namespace agent {

class SubagentGateway;
class ToolRegistry;

void registerSubagentTools(ToolRegistry& registry, SubagentGateway* gateway);

}  // namespace agent
