#include "storage/subagent_store.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "core/json.hpp"
#include "core/utf8.hpp"

namespace storage {
namespace {

std::string stringValue(const core::Json& object, const char* key,
                        const std::string& fallback = {}) {
    if (const core::Json* value = object.find(key);
        value != nullptr && value->isString()) {
        return value->string();
    }
    return fallback;
}

bool boolValue(const core::Json& object, const char* key, bool fallback) {
    if (const core::Json* value = object.find(key);
        value != nullptr && value->isBool()) {
        return value->boolean(fallback);
    }
    return fallback;
}

int intValue(const core::Json& object, const char* key, int fallback) {
    if (const core::Json* value = object.find(key);
        value != nullptr && value->isNumber()) {
        return static_cast<int>(value->integer(fallback));
    }
    return fallback;
}

core::Json stringList(const std::vector<std::string>& values) {
    core::Json list = core::Json::makeArray();
    for (const auto& value : values) list.push(core::Json(value));
    return list;
}

}  // namespace

SubagentStore::SubagentStore(std::wstring directory) {
    if (directory.empty()) return;
    std::filesystem::path path(directory);
    path /= L"subagents.json";
    path_ = path.wstring();
}

bool SubagentStore::load(domain::SubagentConfig& config, std::string& error) const {
    config = domain::defaultSubagentConfig();
    if (path_.empty()) return true;
    std::ifstream input(std::filesystem::path(path_), std::ios::binary);
    if (!input) return true;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return parse(buffer.str(), config, error);
}

bool SubagentStore::save(const domain::SubagentConfig& config,
                         std::string& error) const {
    if (path_.empty()) {
        error = "subagent settings path is empty";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path_).parent_path(), ec);
    const std::filesystem::path target(path_);
    const std::filesystem::path temporary = target.wstring() + L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "cannot open subagent settings";
            return false;
        }
        const std::string text = json(config);
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        output.put('\n');
        output.flush();
        if (!output) {
            error = "cannot write subagent settings";
            return false;
        }
    }
    std::filesystem::remove(target, ec);
    ec.clear();
    std::filesystem::rename(temporary, target, ec);
    if (ec) {
        std::filesystem::remove(temporary, ec);
        error = "cannot replace subagent settings";
        return false;
    }
    return true;
}

std::string SubagentStore::json(const domain::SubagentConfig& config) const {
    core::Json root = core::Json::makeObject();
    root.set("schema_version", core::Json(config.schemaVersion));

    core::Json settings = core::Json::makeObject();
    settings.set("max_concurrent", core::Json(config.settings.maxConcurrent));
    settings.set("queue_limit", core::Json(config.settings.queueLimit));
    settings.set("timeout_seconds", core::Json(config.settings.timeoutSeconds));
    settings.set("max_steps", core::Json(config.settings.maxSteps));
    settings.set("auto_delegate", core::Json(config.settings.autoDelegate));
    settings.set("max_fanout_per_turn", core::Json(config.settings.maxFanoutPerTurn));
    settings.set("inherit_parent_model", core::Json(config.settings.inheritParentModel));
    settings.set("context_mode", core::Json(config.settings.contextMode));
    settings.set("inherit_persona_tools",
                 core::Json(config.settings.inheritPersonaTools));
    settings.set("allow_http", core::Json(config.settings.allowHttp));
    settings.set("allow_ssh_read", core::Json(config.settings.allowSshRead));
    settings.set("auto_approve_readonly",
                 core::Json(config.settings.autoApproveReadonly));
    settings.set("require_wait_before_final",
                 core::Json(config.settings.requireWaitBeforeFinal));
    settings.set("persist_reports", core::Json(config.settings.persistReports));
    settings.set("report_max_chars", core::Json(config.settings.reportMaxChars));
    settings.set("cleanup_on_exit", core::Json(config.settings.cleanupOnExit));
    settings.set("communication_mode", core::Json(config.settings.communicationMode));
    settings.set("max_context_from_subagent_chars",
                 core::Json(config.settings.maxContextFromSubagentChars));
    root.set("settings", std::move(settings));

    core::Json profiles = core::Json::makeArray();
    for (const auto& profile : config.profiles) {
        core::Json item = core::Json::makeObject();
        item.set("id", core::Json(profile.id));
        item.set("name", core::Json(profile.name));
        item.set("enabled", core::Json(profile.enabled));
        item.set("system_prompt", core::Json(profile.systemPrompt));
        item.set("allowed_tools", stringList(profile.allowedTools));
        item.set("model", core::Json(profile.model));
        item.set("timeout_seconds", core::Json(profile.timeoutSeconds));
        item.set("max_steps", core::Json(profile.maxSteps));
        item.set("auto_delegate", core::Json(profile.autoDelegate));
        item.set("show_in_menu", core::Json(profile.showInMenu));
        profiles.push(std::move(item));
    }
    root.set("profiles", std::move(profiles));
    return root.dump(2);
}

bool SubagentStore::parse(const std::string& text, domain::SubagentConfig& config,
                          std::string& error) const {
    std::string parseError;
    const core::Json root = core::Json::parse(text, &parseError);
    if (!parseError.empty() || !root.isObject()) {
        error = "invalid subagent settings JSON";
        return false;
    }
    config = domain::defaultSubagentConfig();
    config.schemaVersion = intValue(root, "schema_version", 1);
    if (const core::Json* settings = root.find("settings");
        settings != nullptr && settings->isObject()) {
        auto& out = config.settings;
        out.maxConcurrent = std::max(1, std::min(intValue(*settings, "max_concurrent", 3), 8));
        out.queueLimit = std::max(1, std::min(intValue(*settings, "queue_limit", 12), 64));
        out.timeoutSeconds =
            std::max(30, std::min(intValue(*settings, "timeout_seconds", 480), 3600));
        out.maxSteps = std::max(1, std::min(intValue(*settings, "max_steps", 12), 50));
        out.autoDelegate = boolValue(*settings, "auto_delegate", false);
        out.maxFanoutPerTurn =
            std::max(1, std::min(intValue(*settings, "max_fanout_per_turn", 3), 8));
        out.inheritParentModel =
            boolValue(*settings, "inherit_parent_model", true);
        out.contextMode = stringValue(*settings, "context_mode", "task_only");
        out.inheritPersonaTools =
            boolValue(*settings, "inherit_persona_tools", true);
        out.allowHttp = boolValue(*settings, "allow_http", true);
        out.allowSshRead = boolValue(*settings, "allow_ssh_read", true);
        out.autoApproveReadonly =
            boolValue(*settings, "auto_approve_readonly", true);
        out.requireWaitBeforeFinal =
            boolValue(*settings, "require_wait_before_final", true);
        out.persistReports = boolValue(*settings, "persist_reports", false);
        out.reportMaxChars =
            std::max(1000, std::min(intValue(*settings, "report_max_chars", 16000), 64000));
        out.cleanupOnExit = boolValue(*settings, "cleanup_on_exit", true);
        out.communicationMode =
            stringValue(*settings, "communication_mode", "parent_only");
        out.maxContextFromSubagentChars = std::max(
            0, std::min(intValue(*settings, "max_context_from_subagent_chars", 8000),
                        64000));
    }
    const core::Json* profiles = root.find("profiles");
    if (profiles == nullptr || !profiles->isArray()) {
        config.schemaVersion = std::max(config.schemaVersion, 2);
        return true;
    }
    config.profiles.clear();
    for (const auto& entry : profiles->array()) {
        if (!entry.isObject()) continue;
        domain::SubagentProfile profile;
        profile.id = stringValue(entry, "id");
        profile.name = stringValue(entry, "name");
        if (profile.id.empty()) continue;
        profile.enabled = boolValue(entry, "enabled", false);
        profile.systemPrompt = stringValue(entry, "system_prompt");
        if (const core::Json* tools = entry.find("allowed_tools");
            tools != nullptr && tools->isArray()) {
            for (const auto& tool : tools->array()) {
                if (tool.isString()) profile.allowedTools.push_back(tool.string());
            }
        }
        if (profile.allowedTools.empty() && profile.id != "vision") {
            profile.allowedTools = domain::defaultSubagentTools();
        }
        profile.model = stringValue(entry, "model");
        profile.timeoutSeconds =
            std::max(30, std::min(intValue(entry, "timeout_seconds", 480), 3600));
        profile.maxSteps = std::max(1, std::min(intValue(entry, "max_steps", 12), 50));
        profile.autoDelegate = boolValue(entry, "auto_delegate", false);
        profile.showInMenu = boolValue(entry, "show_in_menu", true);
        config.profiles.push_back(std::move(profile));
    }
    const bool hasVision =
        std::any_of(config.profiles.begin(), config.profiles.end(),
                    [](const domain::SubagentProfile& profile) {
                        return profile.id == "vision";
                    });
    if (!hasVision && config.schemaVersion < 2) {
        config.profiles.push_back(domain::defaultVisionProfile());
    }
    config.schemaVersion = std::max(config.schemaVersion, 2);
    return true;
}

}  // namespace storage
