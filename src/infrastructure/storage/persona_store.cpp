#include "infrastructure/storage/persona_store.hpp"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <utility>

#include "core/json.hpp"
#include "core/log.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace storage {
namespace {

constexpr const char* kSchemaVersion = "4";

std::string kindName(domain::PersonaKind kind) {
    return kind == domain::PersonaKind::Default ? "default" : "custom";
}

domain::PersonaKind parseKind(const std::string& value) {
    return value == "default" ? domain::PersonaKind::Default : domain::PersonaKind::Custom;
}

}  // namespace

PersonaStore::PersonaStore(std::wstring directory) {
    directory_ = directory.empty() ? core::appDataDir() : std::move(directory);
    path_ = core::joinPath(directory_, L"personas.json");
}

bool PersonaStore::load(domain::PersonaCatalog& catalog, std::string& error) const {
    error.clear();
    std::ifstream input(std::filesystem::path(path_), std::ios::binary);
    if (!input) {
        error = "personas.json not found";
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string text = buffer.str();
    if (text.empty()) {
        error = "personas.json is empty";
        return false;
    }
    const core::Json root = core::Json::parse(text, &error);
    if (!error.empty() || !root.isObject()) {
        if (error.empty()) error = "personas.json is not an object";
        return false;
    }
    catalog = {};
    catalog.schemaVersion.clear();
    if (const core::Json* version = root.find("schema_version");
        version != nullptr && version->isString()) {
        catalog.schemaVersion = version->string();
    }
    if (catalog.schemaVersion != kSchemaVersion) {
        error = "unsupported personas schema";
        return false;
    }
    if (const core::Json* active = root.find("active_persona_id");
        active != nullptr && active->isString()) {
        catalog.activePersonaId = active->string();
    }
    const core::Json* personas = root.find("personas");
    if (personas == nullptr || !personas->isArray()) {
        error = "personas array missing";
        return false;
    }
    for (const auto& entry : personas->array()) {
        if (!entry.isObject()) continue;
        domain::Persona persona;
        const auto read = [&](const char* key, std::string& target) {
            if (const core::Json* value = entry.find(key);
                value != nullptr && value->isString()) {
                target = value->string();
            }
        };
        read("id", persona.id);
        read("name", persona.name);
        read("tagline", persona.tagline);
        read("avatar", persona.avatar);
        read("color", persona.color);
        read("greeting", persona.greeting);
        read("system_prompt", persona.systemPrompt);
        read("behavior_rules", persona.behaviorRules);
        if (const core::Json* stream = entry.find("stream_output");
            stream != nullptr && stream->isBool()) {
            persona.streamOutput = stream->boolean(true);
        }
        const auto readList = [&](const char* key, std::vector<std::string>& target) {
            if (const core::Json* value = entry.find(key);
                value != nullptr && value->isArray()) {
                target.clear();
                for (const auto& item : value->array()) {
                    if (item.isString() && !item.string().empty()) {
                        target.push_back(item.string());
                    }
                }
            }
        };
        if (const core::Json* subagents = entry.find("subagent_enabled");
            subagents != nullptr && subagents->isBool()) {
            persona.toolPolicy.subagentsEnabled = subagents->boolean(false);
        }
        readList("enabled_tool_packs", persona.toolPolicy.enabledToolPacks);
        readList("plan_mode_tools", persona.toolPolicy.planModeTools);
        readList("allowed_tools", persona.toolPolicy.allowedTools);
        readList("blocked_tools", persona.toolPolicy.blockedTools);
        readList("allowed_skills", persona.toolPolicy.allowedSkills);
        readList("allowed_mcp_servers", persona.toolPolicy.allowedMcpServers);
        readList("pinned_sessions", persona.pinnedSessionIds);
        read("last_workspace_id", persona.lastWorkspaceId);
        read("last_session_id", persona.lastSessionId);
        if (const core::Json* kind = entry.find("kind");
            kind != nullptr && kind->isString()) {
            persona.kind = parseKind(kind->string());
        }
        if (const core::Json* workspaces = entry.find("workspaces");
            workspaces != nullptr && workspaces->isArray()) {
            for (const auto& raw : workspaces->array()) {
                if (!raw.isObject()) continue;
                domain::Workspace workspace;
                if (const core::Json* value = raw.find("id");
                    value != nullptr && value->isString()) {
                    workspace.id = value->string();
                }
                if (const core::Json* value = raw.find("name");
                    value != nullptr && value->isString()) {
                    workspace.name = value->string();
                }
                if (const core::Json* value = raw.find("path");
                    value != nullptr && value->isString()) {
                    workspace.path = value->string();
                }
                if (const core::Json* value = raw.find("kind");
                    value != nullptr && value->isString()) {
                    workspace.kind = value->string() == "remote"
                                         ? domain::WorkspaceKind::Remote
                                         : domain::WorkspaceKind::Local;
                }
                if (const core::Json* value = raw.find("host_id");
                    value != nullptr && value->isString()) {
                    workspace.hostId = value->string();
                }
                if (const core::Json* value = raw.find("remote_path");
                    value != nullptr && value->isString()) {
                    workspace.remoteRoot = value->string();
                }
                if (const core::Json* value = raw.find("last_session_id");
                    value != nullptr && value->isString()) {
                    workspace.lastSessionId = value->string();
                }
                if (workspace.isRemote()) {
                    if (workspace.remoteRoot.empty()) continue;
                    if (workspace.path.empty()) {
                        workspace.path = domain::remoteWorkspaceKey(
                            workspace.hostId, workspace.remoteRoot);
                    }
                }
                if (!workspace.id.empty() &&
                    (workspace.isRemote() || !workspace.path.empty())) {
                    persona.workspaces.push_back(std::move(workspace));
                }
            }
        }
        if (persona.id.empty() || persona.name.empty()) continue;
        catalog.personas.push_back(std::move(persona));
    }
    if (catalog.personas.empty()) {
        error = "no personas found";
        return false;
    }
    return true;
}

bool PersonaStore::save(const domain::PersonaCatalog& catalog, std::string& error) const {
    error.clear();
    core::ensureDir(directory_);
    core::Json root = core::Json::makeObject();
    root.set("schema_version", core::Json(kSchemaVersion));
    root.set("active_persona_id", core::Json(catalog.activePersonaId));
    core::Json personas = core::Json::makeArray();
    for (const auto& persona : catalog.personas) {
        core::Json entry = core::Json::makeObject();
        entry.set("id", core::Json(persona.id));
        entry.set("kind", core::Json(kindName(persona.kind)));
        entry.set("name", core::Json(persona.name));
        entry.set("tagline", core::Json(persona.tagline));
        entry.set("avatar", core::Json(persona.avatar));
        entry.set("color", core::Json(persona.color));
        entry.set("greeting", core::Json(persona.greeting));
        entry.set("system_prompt", core::Json(persona.systemPrompt));
        entry.set("behavior_rules", core::Json(persona.behaviorRules));
        entry.set("stream_output", core::Json(persona.streamOutput));
        const auto writeList = [&](const char* key,
                                   const std::vector<std::string>& values) {
            core::Json list = core::Json::makeArray();
            for (const auto& value : values) list.push(core::Json(value));
            entry.set(key, std::move(list));
        };
        entry.set("subagent_enabled", core::Json(persona.toolPolicy.subagentsEnabled));
        writeList("enabled_tool_packs", persona.toolPolicy.enabledToolPacks);
        writeList("plan_mode_tools", persona.toolPolicy.planModeTools);
        writeList("allowed_tools", persona.toolPolicy.allowedTools);
        writeList("blocked_tools", persona.toolPolicy.blockedTools);
        writeList("allowed_skills", persona.toolPolicy.allowedSkills);
        writeList("allowed_mcp_servers", persona.toolPolicy.allowedMcpServers);
        writeList("pinned_sessions", persona.pinnedSessionIds);
        entry.set("last_workspace_id", core::Json(persona.lastWorkspaceId));
        entry.set("last_session_id", core::Json(persona.lastSessionId));
        core::Json workspaces = core::Json::makeArray();
        for (const auto& workspace : persona.workspaces) {
            core::Json item = core::Json::makeObject();
            item.set("id", core::Json(workspace.id));
            item.set("name", core::Json(workspace.name));
            item.set("path", core::Json(workspace.path));
            item.set("kind", core::Json(workspace.isRemote() ? "remote" : "local"));
            item.set("host_id", core::Json(workspace.hostId));
            item.set("remote_path", core::Json(workspace.remoteRoot));
            item.set("last_session_id", core::Json(workspace.lastSessionId));
            workspaces.push(std::move(item));
        }
        entry.set("workspaces", std::move(workspaces));
        personas.push(std::move(entry));
    }
    root.set("personas", std::move(personas));

    const std::string text = root.dump(2);
    const std::wstring temp = path_ + L".tmp";
    {
        std::ofstream out(std::filesystem::path(temp),
                          std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write personas.json";
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) {
            error = "cannot write personas.json";
            return false;
        }
    }
    bool replaced = false;
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (::MoveFileExW(temp.c_str(), path_.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            replaced = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20 + attempt * 10));
    }
    if (!replaced) {
        ::DeleteFileW(temp.c_str());
        error = "cannot replace personas.json";
        return false;
    }
    return true;
}

bool PersonaStore::reset(std::string& error) const {
    error.clear();
    std::error_code ec;
    std::filesystem::remove(std::filesystem::path(path_), ec);
    if (ec) {
        error = "cannot remove personas.json";
        return false;
    }
    return true;
}

}  // namespace storage
