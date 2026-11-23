#include "agent/subagent_tools.hpp"

#include "agent/subagent_gateway.hpp"
#include "agent/tools.hpp"
#include "core/json.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace agent {
namespace {

std::string stringArg(const core::Json& args, const char* key,
                      const std::string& fallback = {}) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isString()) {
        return value->string();
    }
    return fallback;
}

int intArg(const core::Json& args, const char* key, int fallback) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isNumber()) {
        return static_cast<int>(value->integer(fallback));
    }
    return fallback;
}

std::string statusText(const domain::SubagentSnapshot& snapshot) {
    std::string text = snapshot.id + "  " + snapshot.name + "  [" +
                       domain::subagentStatusName(snapshot.status) + "]";
    if (!snapshot.error.empty()) text += "  error: " + snapshot.error;
    if (!snapshot.report.empty()) text += "\n" + snapshot.report;
    return text;
}

void addTool(ToolRegistry& registry, const std::string& name,
             const std::string& description, const char* parameters,
             Tool::Handler handler, Tool::DetailBuilder detail) {
    Tool tool{name, description, core::Json::parse(parameters), false,
              std::move(handler), std::move(detail), "subagent", "", "core"};
    tool.category = "子代理";
    registry.add(std::move(tool));
}

}  // namespace

void registerSubagentTools(ToolRegistry& registry, SubagentGateway* gateway) {
    if (gateway == nullptr) return;
    const bool delegateTools = gateway->delegateAvailable();
    const bool visionTools = gateway->visionAvailable();
    if (!delegateTools && !visionTools) return;

    if (delegateTools) {
    addTool(
        registry, "delegate",
        "Delegate an independent read-only research task to a background subagent. Returns immediately.",
        R"({"type":"object","properties":{"kind":{"type":"string","enum":["explore","review","compare","summarize"],"description":"Subagent profile kind."},"name":{"type":"string","description":"Short task name."},"task":{"type":"string","description":"Independent research task."},"context":{"type":"string","description":"Optional focused context from the parent agent."}},"required":["kind","task"]})",
        [gateway](const core::Json& args, ToolContext& context) -> ToolResult {
            if (context.subagentParent == nullptr || context.subagents == nullptr) {
                return {false, "error: subagent is unavailable in this context"};
            }
            domain::SubagentRequest request;
            request.kind = domain::parseSubagentKind(stringArg(args, "kind", "explore"));
            request.name = stringArg(args, "name");
            request.task = stringArg(args, "task");
            request.context = stringArg(args, "context");
            if (request.task.empty()) return {false, "error: task is required"};
            std::string error;
            const std::string id = context.subagents->delegate(
                request, *context.subagentParent, error);
            if (id.empty()) return {false, "error: " + error};
            return {true, "subagent queued: " + id};
        },
        [](const core::Json& args) {
            return "kind: " + stringArg(args, "kind", "explore") +
                   "\ntask: " + stringArg(args, "task");
        });

    addTool(
        registry, "subagent_status",
        "List background subagents for the current session.",
        R"({"type":"object","properties":{}})",
        [gateway](const core::Json&, ToolContext& context) -> ToolResult {
            if (context.subagentParent == nullptr) {
                return {false, "error: subagent is unavailable in this context"};
            }
            const auto snapshots = gateway->list(context.subagentParent->sessionId);
            if (snapshots.empty()) return {true, "no subagents"};
            std::string text;
            for (const auto& snapshot : snapshots) {
                if (!text.empty()) text += "\n";
                text += statusText(snapshot);
            }
            return {true, text};
        },
        [](const core::Json&) { return std::string("list subagents"); });

    addTool(
        registry, "subagent_wait",
        "Wait for background subagents and return their reports.",
        R"({"type":"object","properties":{"ids":{"type":"array","items":{"type":"string"}},"timeout_seconds":{"type":"integer","description":"Maximum wait, 1-600. Default 120."}}})",
        [gateway](const core::Json& args, ToolContext& context) -> ToolResult {
            if (context.subagentParent == nullptr) {
                return {false, "error: subagent is unavailable in this context"};
            }
            std::vector<std::string> ids;
            if (const core::Json* list = args.find("ids");
                list != nullptr && list->isArray()) {
                for (const auto& item : list->array()) {
                    if (item.isString()) ids.push_back(item.string());
                }
            }
            const int timeout = std::max(1, std::min(intArg(args, "timeout_seconds", 120), 600));
            std::vector<domain::SubagentSnapshot> snapshots;
            std::string error;
            if (!gateway->wait(context.subagentParent->sessionId, ids, timeout,
                               snapshots, error)) {
                return {false, "error: " + error};
            }
            if (snapshots.empty()) return {true, "no subagents"};
            std::string text;
            for (const auto& snapshot : snapshots) {
                if (!text.empty()) text += "\n\n";
                text += statusText(snapshot);
            }
            return {true, text};
        },
        [](const core::Json& args) {
            return "timeout: " + std::to_string(intArg(args, "timeout_seconds", 120));
        });

    addTool(
        registry, "subagent_cancel",
        "Cancel a queued or running background subagent.",
        R"({"type":"object","properties":{"id":{"type":"string"}},"required":["id"]})",
        [gateway](const core::Json& args, ToolContext&) -> ToolResult {
            const std::string id = stringArg(args, "id");
            if (id.empty()) return {false, "error: id is required"};
            std::string error;
            if (!gateway->cancel(id, error)) return {false, "error: " + error};
            return {true, "cancelled " + id};
        },
        [](const core::Json& args) { return "id: " + stringArg(args, "id"); });
    }

    if (visionTools) {
        addTool(
            registry, "inspect_image",
            "Inspect local screenshots or images with the vision subagent and return a text report.",
            R"({"type":"object","properties":{"paths":{"type":"array","items":{"type":"string"},"description":"Local image paths under the workspace or session scratch directory, max 4."},"question":{"type":"string","description":"What to inspect or extract from the images."}},"required":["paths","question"]})",
            [gateway](const core::Json& args, ToolContext& context) -> ToolResult {
                if (context.subagentParent == nullptr || context.subagents == nullptr) {
                    return {false, "error: subagent is unavailable in this context"};
                }
                std::vector<std::string> paths;
                if (const core::Json* list = args.find("paths");
                    list != nullptr && list->isArray()) {
                    for (const auto& item : list->array()) {
                        if (item.isString() && !item.string().empty()) {
                            paths.push_back(item.string());
                        }
                    }
                }
                const std::string question = stringArg(args, "question");
                if (paths.empty()) return {false, "error: paths is required"};
                if (static_cast<int>(paths.size()) > 4) {
                    return {false, "error: at most 4 images are supported"};
                }
                if (question.empty()) return {false, "error: question is required"};
                domain::ImageInspectRequest request;
                request.paths = std::move(paths);
                request.question = question;
                if (!context.scratchRoot.empty()) {
                    request.scratchPath = core::toUtf8(context.scratchRoot.wstring());
                }
                std::string report;
                std::string error;
                if (!gateway->inspectImage(request, *context.subagentParent,
                                           &context.cancelled, report, error)) {
                    return {false, "error: " + error};
                }
                return {true, report};
            },
            [](const core::Json& args) {
                const core::Json* list = args.find("paths");
                const size_t count =
                    list != nullptr && list->isArray() ? list->array().size() : 0;
                return "paths: " + std::to_string(count) +
                       "\nquestion: " + stringArg(args, "question");
            });
    }
}

}  // namespace agent
