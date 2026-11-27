#pragma once

namespace agent {

class ToolRegistry;

void registerComputerTools(ToolRegistry& registry);

bool isComputerToolName(const char* name);

}  // namespace agent
