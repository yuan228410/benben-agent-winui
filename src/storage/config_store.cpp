#include "storage/config_store.hpp"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include "core/json.hpp"
#include "core/log.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace storage {
namespace {

constexpr int kVersion = 3;

std::wstring closeBehaviorName(CloseBehavior behavior) {
    switch (behavior) {
        case CloseBehavior::Tray: return L"tray";
        case CloseBehavior::Exit: return L"exit";
        default: return L"ask";
    }
}

CloseBehavior parseCloseBehavior(const std::string& value) {
    if (value == "tray") return CloseBehavior::Tray;
    if (value == "exit") return CloseBehavior::Exit;
    return CloseBehavior::Ask;
}

}  // namespace

ConfigStore::ConfigStore(std::wstring directory) {
    directory_ = directory.empty() ? core::appDataDir() : std::move(directory);
    path_ = core::joinPath(directory_, L"config.json");
}

bool ConfigStore::load(AppSettings& settings) const {
    std::ifstream input(std::filesystem::path(path_), std::ios::binary);
    if (!input) return false;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string text = buffer.str();
    if (text.empty()) return false;

    std::string error;
    const core::Json root = core::Json::parse(text, &error);
    if (!error.empty()) {
        core::logWarn("config parse failed: " + error);
        return false;
    }
    settings.schemaVersion = 0;
    if (const core::Json* schema = root.find("schema_version");
        schema != nullptr && schema->isNumber()) {
        settings.schemaVersion = static_cast<int>(schema->integer(1));
    }
    const core::Json* ui = root.find("ui");
    if (ui == nullptr || !ui->isObject()) return false;

    if (const core::Json* close = ui->find("close_behavior")) {
        settings.closeBehavior = parseCloseBehavior(close->string());
    }
    if (const core::Json* window = ui->find("window"); window != nullptr && window->isObject()) {
        if (const auto* v = window->find("x")) settings.window.x = static_cast<int>(v->integer(-1));
        if (const auto* v = window->find("y")) settings.window.y = static_cast<int>(v->integer(-1));
        if (const auto* v = window->find("w")) {
            settings.window.width = static_cast<int>(v->integer(1200));
        }
        if (const auto* v = window->find("h")) {
            settings.window.height = static_cast<int>(v->integer(800));
        }
        if (const auto* v = window->find("maximized")) {
            settings.window.maximized = v->boolean(false);
        }
        if (const auto* v = window->find("sidebar_width")) {
            settings.window.sidebarWidth = static_cast<int>(v->integer(272));
        }
        if (const auto* v = window->find("sidebar_collapsed")) {
            settings.window.sidebarCollapsed = v->boolean(false);
        }
        if (const auto* v = window->find("inspector_width")) {
            settings.window.inspectorWidth = static_cast<int>(v->integer(320));
        }
        if (const auto* v = window->find("inspector_collapsed")) {
            settings.window.inspectorCollapsed = v->boolean(false);
        }
    }
    if (settings.window.width < 640) settings.window.width = 1200;
    if (settings.window.height < 480) settings.window.height = 800;
    settings.window.sidebarWidth = std::clamp(settings.window.sidebarWidth, 200, 420);
    settings.window.inspectorWidth =
        std::clamp(settings.window.inspectorWidth, 280, 600);

    if (const core::Json* connection = root.find("connection");
        connection != nullptr && connection->isObject()) {
        const auto readString = [&](const char* key, std::string& target) {
            if (const core::Json* value = connection->find(key);
                value != nullptr && value->isString()) {
                target = value->string();
            }
        };
        readString("name", settings.connection.name);
        readString("base_url", settings.connection.baseUrl);
        readString("model", settings.connection.model);
        readString("api_format", settings.connection.apiFormat);
        readString("reasoning_level", settings.connection.reasoningLevel);
        if (const core::Json* value = connection->find("context_window");
            value != nullptr && value->isNumber()) {
            settings.connection.contextWindow = value->integer(0);
        }
        if (const core::Json* value = connection->find("supports_vision")) {
            if (value->isNumber()) {
                settings.connection.supportsVision =
                    std::clamp(static_cast<int>(value->integer(-1)), -1, 1);
            } else if (value->isBool()) {
                settings.connection.supportsVision = value->boolean(false) ? 1 : 0;
            }
        }
    }
    if (const core::Json* providers = root.find("providers");
        providers != nullptr && providers->isArray()) {
        settings.providers.clear();
        for (const auto& entry : providers->array()) {
            if (!entry.isObject()) continue;
            ProviderProfile provider;
            const auto read = [&](const char* key, std::string& target) {
                if (const core::Json* value = entry.find(key);
                    value != nullptr && value->isString()) {
                    target = value->string();
                }
            };
            read("id", provider.id);
            read("name", provider.name);
            read("base_url", provider.baseUrl);
            read("model", provider.model);
            read("api_format", provider.apiFormat);
            read("reasoning_level", provider.reasoningLevel);
            if (const core::Json* value = entry.find("context_window");
                value != nullptr && value->isNumber()) {
                provider.contextWindow = value->integer(0);
            }
            if (const core::Json* value = entry.find("supports_vision")) {
                if (value->isNumber()) {
                    provider.supportsVision =
                        std::clamp(static_cast<int>(value->integer(-1)), -1, 1);
                } else if (value->isBool()) {
                    provider.supportsVision = value->boolean(false) ? 1 : 0;
                }
            }
            if (const core::Json* models = entry.find("models");
                models != nullptr && models->isArray()) {
                for (const auto& raw : models->array()) {
                    if (!raw.isObject()) continue;
                    ProviderModel model;
                    if (const core::Json* value = raw.find("id");
                        value != nullptr && value->isString()) {
                        model.id = value->string();
                    }
                    if (const core::Json* value = raw.find("name");
                        value != nullptr && value->isString()) {
                        model.name = value->string();
                    }
                    if (const core::Json* value = raw.find("context_window");
                        value != nullptr && value->isNumber()) {
                        model.contextWindow = value->integer(0);
                    }
                    if (const core::Json* value = raw.find("max_output_tokens");
                        value != nullptr && value->isNumber()) {
                        model.maxOutputTokens = value->integer(0);
                    }
                    if (const core::Json* value = raw.find("supports_reasoning");
                        value != nullptr && value->isBool()) {
                        model.supportsReasoning = value->boolean(true) ? 1 : 0;
                    }
                    if (const core::Json* value = raw.find("supports_vision")) {
                        if (value->isNumber()) {
                            model.supportsVision =
                                std::clamp(static_cast<int>(value->integer(-1)), -1, 1);
                        } else if (value->isBool()) {
                            model.supportsVision = value->boolean(false) ? 1 : 0;
                        }
                    }
                    if (!model.id.empty()) {
                        if (model.name.empty()) model.name = model.id;
                        provider.models.push_back(std::move(model));
                    }
                }
            }
            if (provider.id.empty()) {
                provider.id = "p" + std::to_string(settings.providers.size() + 1);
            }
            if (provider.name.empty()) provider.name = provider.id;
            settings.providers.push_back(std::move(provider));
        }
    }
    if (const core::Json* active = root.find("active_provider");
        active != nullptr && active->isString()) {
        settings.activeProvider = active->string();
    }
    if (settings.providers.empty()) {
        ProviderProfile provider;
        provider.id = "default";
        provider.name = settings.connection.name.empty() ||
                                settings.connection.name == "default"
                            ? "默认供应商"
                            : settings.connection.name;
        provider.baseUrl = settings.connection.baseUrl;
        provider.model = settings.connection.model;
        provider.apiFormat = settings.connection.apiFormat;
        provider.reasoningLevel = settings.connection.reasoningLevel;
        provider.contextWindow = settings.connection.contextWindow;
        settings.providers.push_back(std::move(provider));
        settings.activeProvider = "default";
    }
    auto activeProvider =
        std::find_if(settings.providers.begin(), settings.providers.end(),
                     [&](const ProviderProfile& provider) {
                         return provider.id == settings.activeProvider;
                     });
    if (activeProvider == settings.providers.end()) {
        activeProvider = settings.providers.begin();
        settings.activeProvider = activeProvider->id;
    }
    settings.connection.name = activeProvider->name;
    settings.connection.baseUrl = activeProvider->baseUrl;
    settings.connection.model = activeProvider->model;
    settings.connection.apiFormat = activeProvider->apiFormat;
    settings.connection.reasoningLevel = activeProvider->reasoningLevel;
    settings.connection.contextWindow = activeProvider->contextWindow;

    if (const core::Json* sshHosts = root.find("ssh_hosts");
        sshHosts != nullptr && sshHosts->isArray()) {
        settings.sshHosts.clear();
        for (const auto& entry : sshHosts->array()) {
            if (!entry.isObject()) continue;
            domain::SshHost host;
            const auto readHost = [&](const char* key, std::string& target) {
                if (const core::Json* value = entry.find(key);
                    value != nullptr && value->isString()) {
                    target = value->string();
                }
            };
            readHost("id", host.id);
            readHost("name", host.name);
            readHost("host", host.host);
            readHost("user", host.user);
            readHost("auth", host.auth);
            readHost("private_key_path", host.privateKeyPath);
            readHost("agent_identity_path", host.agentIdentityPath);
            const auto readList = [&](const char* key, std::vector<std::string>& target) {
                const core::Json* value = entry.find(key);
                if (value == nullptr || !value->isArray()) return;
                target.clear();
                for (const auto& item : value->array()) {
                    if (item.isString() && !item.string().empty()) {
                        target.push_back(item.string());
                    }
                }
            };
            readList("auth_order", host.authOrder);
            readList("jump_host_ids", host.jumpHostIds);
            if (const core::Json* cache = entry.find("keyboard_cache");
                cache != nullptr && cache->isArray()) {
                host.keyboardCache.clear();
                for (const auto& item : cache->array()) {
                    if (!item.isObject()) continue;
                    const core::Json* prompt = item.find("prompt");
                    const core::Json* response = item.find("response");
                    if (prompt != nullptr && prompt->isString() &&
                        response != nullptr && response->isString() &&
                        !prompt->string().empty()) {
                        host.keyboardCache.emplace_back(prompt->string(),
                                                        response->string());
                    }
                }
            }
            if (const core::Json* value = entry.find("port");
                value != nullptr && value->isNumber()) {
                host.port = static_cast<int>(value->integer(22));
            }
            if (const core::Json* value = entry.find("strict_host_key");
                value != nullptr && value->isBool()) {
                host.strictHostKey = value->boolean(true);
            }
            if (const core::Json* value = entry.find("enabled");
                value != nullptr && value->isBool()) {
                host.enabled = value->boolean(true);
            }
            if (host.id.empty() || host.host.empty()) continue;
            if (host.name.empty()) host.name = host.host;
            if (host.port <= 0 || host.port > 65535) host.port = 22;
            if (host.auth != "privatekey" && host.auth != "password" &&
                host.auth != "keyboard-interactive") {
                host.auth = "auto";
            }
            if (host.auth == "password" && host.authOrder.empty()) {
                host.auth = "auto";
            }
            if (host.authOrder.empty()) {
                host.authOrder = host.auth == "privatekey"
                                     ? std::vector<std::string>{"publickey", "agent",
                                                                "keyboard-interactive",
                                                                "password"}
                                     : std::vector<std::string>{"password", "publickey",
                                                                "agent",
                                                                "keyboard-interactive"};
            }
            settings.sshHosts.push_back(std::move(host));
        }
    }

    if (const core::Json* activePersona = root.find("active_persona_id");
        activePersona != nullptr && activePersona->isString()) {
        settings.activePersonaId = activePersona->string();
    }
    settings.collapsedWorkspaces.clear();
    if (const core::Json* collapsed = root.find("collapsed_workspaces");
        collapsed != nullptr && collapsed->isArray()) {
        for (const auto& value : collapsed->array()) {
            if (value.isString() && !value.string().empty()) {
                settings.collapsedWorkspaces.push_back(value.string());
            }
        }
    }
    settings.collapsedPersonas.clear();
    if (const core::Json* collapsed = root.find("collapsed_personas");
        collapsed != nullptr && collapsed->isArray()) {
        for (const auto& value : collapsed->array()) {
            if (value.isString() && !value.string().empty()) {
                settings.collapsedPersonas.push_back(value.string());
            }
        }
    }
    if (const core::Json* thinking = root.find("show_thinking");
        thinking != nullptr && thinking->isBool()) {
        settings.showThinking = thinking->boolean(true);
    }
    if (const core::Json* hidden = ui->find("sftp_show_hidden");
        hidden != nullptr && hidden->isBool()) {
        settings.sftpShowHidden = hidden->boolean(false);
    }
    if (const core::Json* appearance = root.find("appearance");
        appearance != nullptr && appearance->isObject()) {
        if (const core::Json* theme = appearance->find("theme");
            theme != nullptr && theme->isString() && !theme->string().empty()) {
            settings.themeId = theme->string();
        }
    }
    if (const core::Json* approval = root.find("approval_mode");
        approval != nullptr && approval->isString()) {
        settings.approvalMode = domain::parseApprovalMode(approval->string());
    }
    if (const core::Json* chatMode = root.find("chat_mode");
        chatMode != nullptr && chatMode->isString()) {
        settings.chatMode = domain::parseChatMode(chatMode->string());
    }
    if (const core::Json* computer = root.find("computer_use");
        computer != nullptr && computer->isObject()) {
        if (const core::Json* enabled = computer->find("enabled");
            enabled != nullptr && enabled->isBool()) {
            settings.computerUse.enabled = enabled->boolean(false);
        }
        if (const core::Json* fullAuto = computer->find("full_auto");
            fullAuto != nullptr && fullAuto->isBool()) {
            settings.computerUse.fullAuto = fullAuto->boolean(true);
        }
        if (const core::Json* vision = computer->find("vision_source");
            vision != nullptr && vision->isString()) {
            settings.computerUse.visionSource =
                domain::parseComputerVisionSource(vision->string());
        }
        if (const core::Json* width = computer->find("screenshot_width");
            width != nullptr && width->isNumber()) {
            settings.computerUse.screenshotWidth =
                std::clamp(static_cast<int>(width->integer(1280)), 320, 4096);
        }
        if (const core::Json* steps = computer->find("max_steps");
            steps != nullptr && steps->isNumber()) {
            settings.computerUse.maxSteps =
                std::clamp(static_cast<int>(steps->integer(100)), 1, 100);
        }
        if (const core::Json* ui = computer->find("ui_automation");
            ui != nullptr && ui->isBool()) {
            settings.computerUse.uiAutomation = ui->boolean(true);
        }
        if (const core::Json* self = computer->find("include_self");
            self != nullptr && self->isBool()) {
            settings.computerUse.includeSelf = self->boolean(false);
        }
    }
    settings.toolSettings.clear();
    if (const core::Json* tools = root.find("tool_settings");
        tools != nullptr && tools->isObject()) {
        for (const auto& [name, value] : tools->object()) {
            if (name.empty() || !value.isObject()) continue;
            ToolSetting setting;
            if (const core::Json* enabled = value.find("enabled");
                enabled != nullptr && enabled->isBool()) {
                setting.enabled = enabled->boolean(true);
            }
            if (const core::Json* approval = value.find("needs_approval");
                approval != nullptr && approval->isBool()) {
                setting.needsApproval = approval->boolean(true);
            }
            settings.toolSettings[name] = setting;
        }
    }
    return true;
}

bool ConfigStore::save(const AppSettings& settings) const {
    core::ensureDir(directory_);
    std::vector<ProviderProfile> providers = settings.providers;
    if (providers.empty()) {
        ProviderProfile provider;
        provider.id = "default";
        provider.name = settings.connection.name.empty() ? "默认供应商"
                                                         : settings.connection.name;
        provider.baseUrl = settings.connection.baseUrl;
        provider.model = settings.connection.model;
        provider.apiFormat = settings.connection.apiFormat;
        provider.reasoningLevel = settings.connection.reasoningLevel;
        provider.contextWindow = settings.connection.contextWindow;
        provider.supportsVision = settings.connection.supportsVision;
        providers.push_back(std::move(provider));
    }
    std::string activeProvider = settings.activeProvider;
    auto active = std::find_if(providers.begin(), providers.end(),
                               [&](const ProviderProfile& provider) {
                                   return provider.id == activeProvider;
                               });
    if (active == providers.end()) activeProvider = providers.front().id;

    core::Json root = core::Json::makeObject();
    root.set("version", core::Json(kVersion));
    root.set("schema_version", core::Json(settings.schemaVersion));
    core::Json ui = core::Json::makeObject();
    ui.set("close_behavior", core::Json(core::toUtf8(closeBehaviorName(settings.closeBehavior))));
    core::Json window = core::Json::makeObject();
    window.set("x", core::Json(settings.window.x));
    window.set("y", core::Json(settings.window.y));
    window.set("w", core::Json(settings.window.width));
    window.set("h", core::Json(settings.window.height));
    window.set("maximized", core::Json(settings.window.maximized));
    window.set("sidebar_width", core::Json(settings.window.sidebarWidth));
    window.set("sidebar_collapsed", core::Json(settings.window.sidebarCollapsed));
    window.set("inspector_width", core::Json(settings.window.inspectorWidth));
    window.set("inspector_collapsed", core::Json(settings.window.inspectorCollapsed));
    ui.set("window", std::move(window));
    ui.set("sftp_show_hidden", core::Json(settings.sftpShowHidden));
    root.set("ui", std::move(ui));

    core::Json connection = core::Json::makeObject();
    connection.set("name", core::Json(settings.connection.name));
    connection.set("base_url", core::Json(settings.connection.baseUrl));
    connection.set("model", core::Json(settings.connection.model));
    connection.set("api_format", core::Json(settings.connection.apiFormat));
    connection.set("reasoning_level", core::Json(settings.connection.reasoningLevel));
    connection.set("context_window", core::Json(settings.connection.contextWindow));
    connection.set("supports_vision", core::Json(settings.connection.supportsVision));
    root.set("connection", std::move(connection));
    core::Json providerArray = core::Json::makeArray();
    for (const auto& provider : providers) {
        core::Json entry = core::Json::makeObject();
        entry.set("id", core::Json(provider.id));
        entry.set("name", core::Json(provider.name));
        entry.set("base_url", core::Json(provider.baseUrl));
        entry.set("model", core::Json(provider.model));
        entry.set("api_format", core::Json(provider.apiFormat));
        entry.set("reasoning_level", core::Json(provider.reasoningLevel));
        entry.set("context_window", core::Json(provider.contextWindow));
        entry.set("supports_vision", core::Json(provider.supportsVision));
        core::Json models = core::Json::makeArray();
        for (const auto& model : provider.models) {
            core::Json item = core::Json::makeObject();
            item.set("id", core::Json(model.id));
            item.set("name", core::Json(model.name));
            item.set("context_window", core::Json(model.contextWindow));
            item.set("max_output_tokens", core::Json(model.maxOutputTokens));
            if (model.supportsReasoning >= 0) {
                item.set("supports_reasoning",
                         core::Json(model.supportsReasoning != 0));
            }
            if (model.supportsVision >= 0) {
                item.set("supports_vision", core::Json(model.supportsVision));
            }
            models.push(std::move(item));
        }
        entry.set("models", std::move(models));
        providerArray.push(std::move(entry));
    }
    root.set("providers", std::move(providerArray));
    root.set("active_provider", core::Json(activeProvider));
    core::Json sshHosts = core::Json::makeArray();
    for (const auto& host : settings.sshHosts) {
        core::Json entry = core::Json::makeObject();
        entry.set("id", core::Json(host.id));
        entry.set("name", core::Json(host.name));
        entry.set("host", core::Json(host.host));
        entry.set("port", core::Json(host.port));
        entry.set("user", core::Json(host.user));
        entry.set("auth", core::Json(host.auth));
        entry.set("private_key_path", core::Json(host.privateKeyPath));
        entry.set("agent_identity_path", core::Json(host.agentIdentityPath));
        core::Json authOrder = core::Json::makeArray();
        for (const auto& method : host.authOrder) authOrder.push(core::Json(method));
        entry.set("auth_order", std::move(authOrder));
        core::Json jumps = core::Json::makeArray();
        for (const auto& jump : host.jumpHostIds) jumps.push(core::Json(jump));
        entry.set("jump_host_ids", std::move(jumps));
        core::Json keyboardCache = core::Json::makeArray();
        for (const auto& [prompt, response] : host.keyboardCache) {
            core::Json item = core::Json::makeObject();
            item.set("prompt", core::Json(prompt));
            item.set("response", core::Json(response));
            keyboardCache.push(std::move(item));
        }
        entry.set("keyboard_cache", std::move(keyboardCache));
        entry.set("strict_host_key", core::Json(host.strictHostKey));
        entry.set("enabled", core::Json(host.enabled));
        sshHosts.push(std::move(entry));
    }
    root.set("ssh_hosts", std::move(sshHosts));
    root.set("active_persona_id", core::Json(settings.activePersonaId));
    core::Json collapsedWorkspaces = core::Json::makeArray();
    for (const auto& key : settings.collapsedWorkspaces) {
        collapsedWorkspaces.push(core::Json(key));
    }
    root.set("collapsed_workspaces", std::move(collapsedWorkspaces));
    core::Json collapsedPersonas = core::Json::makeArray();
    for (const auto& id : settings.collapsedPersonas) {
        collapsedPersonas.push(core::Json(id));
    }
    root.set("collapsed_personas", std::move(collapsedPersonas));
    core::Json toolSettings = core::Json::makeObject();
    for (const auto& [name, setting] : settings.toolSettings) {
        if (name.empty()) continue;
        core::Json entry = core::Json::makeObject();
        entry.set("enabled", core::Json(setting.enabled));
        entry.set("needs_approval", core::Json(setting.needsApproval));
        toolSettings.set(name, std::move(entry));
    }
    root.set("tool_settings", std::move(toolSettings));
    root.set("approval_mode", core::Json(domain::approvalModeName(settings.approvalMode)));
    root.set("chat_mode", core::Json(domain::chatModeName(settings.chatMode)));
    core::Json computer = core::Json::makeObject();
    computer.set("enabled", core::Json(settings.computerUse.enabled));
    computer.set("full_auto", core::Json(settings.computerUse.fullAuto));
    computer.set("vision_source",
                 core::Json(domain::computerVisionSourceName(
                     settings.computerUse.visionSource)));
    computer.set("screenshot_width",
                 core::Json(settings.computerUse.screenshotWidth));
    computer.set("max_steps", core::Json(settings.computerUse.maxSteps));
    computer.set("ui_automation", core::Json(settings.computerUse.uiAutomation));
    computer.set("include_self", core::Json(settings.computerUse.includeSelf));
    root.set("computer_use", std::move(computer));
    root.set("show_thinking", core::Json(settings.showThinking));
    core::Json appearance = core::Json::makeObject();
    appearance.set("theme", core::Json(settings.themeId.empty() ? "light-mist"
                                                                : settings.themeId));
    root.set("appearance", std::move(appearance));

    const std::string text = root.dump(2);
    const std::wstring temp = path_ + L".tmp";
    {
        std::ofstream out(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) return false;
    }
    if (!::MoveFileExW(temp.c_str(), path_.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

}  // namespace storage
