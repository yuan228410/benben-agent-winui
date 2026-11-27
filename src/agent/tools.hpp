#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "agent/shell.hpp"
#include "agent/subagent_gateway.hpp"
#include "agent/workspace.hpp"
#include "core/json.hpp"
#include "domain/chat.hpp"
#include "domain/plan.hpp"
#include "domain/settings.hpp"
#include "domain/subagent.hpp"

namespace api {
class HttpTransportFactory;
}

namespace agent {

class SkillCatalog;
class MemoryStore;
class SshManager;
class RemoteWorkspace;
class EditCheckpointStore;
class ComputerGateway;

struct ToolResult {
    bool ok = false;
    std::string content;
    std::vector<std::string> images;
};

struct ToolContext {
    Workspace& workspace;
    ShellService& shell;
    std::atomic<bool>& cancelled;
    std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::time_point::max();
    const SkillCatalog* skills = nullptr;
    MemoryStore* memory = nullptr;
    SshManager* ssh = nullptr;
    RemoteWorkspace* remote = nullptr;
    std::filesystem::path scratchRoot;
    domain::TodoList* todos = nullptr;
    SubagentGateway* subagents = nullptr;
    const domain::SubagentParentContext* subagentParent = nullptr;
    std::shared_ptr<std::mutex> workspaceMutex;
    std::function<void(const domain::TodoList&)> onTodosChanged;
    std::function<void(const std::string&, bool)> onOutput;
    std::function<void(int, const std::string&)> onProgress;
    EditCheckpointStore* checkpoints = nullptr;
    std::string sessionId;
    api::HttpTransportFactory* httpFactory = nullptr;
    ComputerGateway* computer = nullptr;
    domain::ComputerUseSettings computerUse;
    bool includeComputerImages = false;
    bool useVisionSubagent = false;
};

inline bool toolTimeExpired(const ToolContext& context) {
    return context.cancelled.load() ||
           std::chrono::steady_clock::now() >= context.deadline;
}

inline int remainingToolSeconds(const ToolContext& context, int fallback) {
    if (context.deadline == std::chrono::steady_clock::time_point::max()) return fallback;
    const auto remaining = std::chrono::duration_cast<std::chrono::seconds>(
                               context.deadline - std::chrono::steady_clock::now())
                               .count();
    if (remaining <= 0) return 0;
    return std::min(fallback, static_cast<int>(remaining));
}

struct Tool {
    using Handler = std::function<ToolResult(const core::Json&, ToolContext&)>;
    using DetailBuilder = std::function<std::string(const core::Json&)>;

    Tool() = default;
    Tool(std::string name, std::string description, core::Json parameters,
         bool needsApproval, Handler handler, DetailBuilder detailBuilder = {},
         std::string source = "builtin", std::string group = {},
         std::string pack = "core")
        : name(std::move(name)),
          description(std::move(description)),
          parameters(std::move(parameters)),
          needsApproval(needsApproval),
          defaultNeedsApproval(needsApproval),
          handler(std::move(handler)),
          detailBuilder(std::move(detailBuilder)),
          source(std::move(source)),
          group(std::move(group)),
          pack(std::move(pack)) {}

    std::string name;
    std::string description;
    core::Json parameters;
    bool needsApproval = false;
    bool defaultNeedsApproval = false;
    Handler handler;
    DetailBuilder detailBuilder;
    std::string source = "builtin";
    std::string group;
    std::string pack = "core";
    std::string category;
    bool enabled = true;
};

struct PluginLoadReport {
    int loaded = 0;
    std::vector<std::string> errors;
};

class ToolRegistry {
public:
    static ToolRegistry& instance();

    ToolRegistry(const ToolRegistry&) = delete;
    ToolRegistry& operator=(const ToolRegistry&) = delete;

    // Registers (or replaces) a tool. Intended for startup-time extension.
    void add(Tool tool);
    void removeSource(const std::string& source);

    // Reloads JSON-defined plugin tools from the given files. Later files override
    // earlier ones with the same tool name. Builtin tools cannot be overridden.
    PluginLoadReport loadPlugins(const std::vector<std::wstring>& paths);

    std::vector<domain::ToolSpec> schemas() const;
    std::vector<Tool> tools() const;
    std::optional<Tool> find(const std::string& name) const;

    ToolResult execute(const std::string& name, const std::string& arguments,
                       ToolContext& context) const;
    void setEnabled(const std::string& name, bool enabled);
    bool needsApproval(const std::string& name) const;
    void setNeedsApproval(const std::string& name, bool needsApproval);
    void resetSettingsToDefaults();
    std::string approvalDetail(const std::string& name,
                               const std::string& arguments) const;

private:
    ToolRegistry();
    void rebuildSchemas() const;
    void clearPlugins();
    mutable std::recursive_mutex mutex_;

    std::vector<Tool> tools_;
    mutable std::vector<domain::ToolSpec> schemas_;
    mutable bool schemasDirty_ = true;
    std::unordered_map<std::string, size_t> index_;
};

}  // namespace agent
