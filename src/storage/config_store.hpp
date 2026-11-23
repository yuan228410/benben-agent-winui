#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "domain/approval.hpp"
#include "domain/plan.hpp"
#include "domain/ssh.hpp"

namespace storage {

enum class CloseBehavior { Ask = 0, Tray = 1, Exit = 2 };

struct WindowState {
    int x = -1;
    int y = -1;
    int width = 1200;
    int height = 800;
    bool maximized = false;
    int sidebarWidth = 272;
    bool sidebarCollapsed = false;
    int inspectorWidth = 320;
    bool inspectorCollapsed = false;
};

struct ConnectionSettings {
    std::string name = "default";
    std::string baseUrl = "https://api.deepseek.com/v1";
    std::string model = "deepseek-chat";
    std::string apiFormat = "openai-chat-completions";
    std::string reasoningLevel;
    int64_t contextWindow = 0;
};

struct ProviderModel {
    std::string id;
    std::string name;
    int64_t contextWindow = 0;
    int64_t maxOutputTokens = 0;
    int supportsReasoning = -1;
};

struct ProviderProfile {
    std::string id = "default";
    std::string name = "默认供应商";
    std::string baseUrl = "https://api.deepseek.com/v1";
    std::string model = "deepseek-chat";
    std::string apiFormat = "openai-chat-completions";
    std::string reasoningLevel;
    int64_t contextWindow = 0;
    std::vector<ProviderModel> models;
};

struct ToolSetting {
    bool enabled = true;
    bool needsApproval = true;
};

struct AppSettings {
    int schemaVersion = 3;
    CloseBehavior closeBehavior = CloseBehavior::Ask;
    WindowState window;
    ConnectionSettings connection;
    bool showThinking = true;
    bool sftpShowHidden = false;
    std::string themeId = "light-mist";
    domain::ApprovalMode approvalMode = domain::ApprovalMode::Standard;
    domain::ChatMode chatMode = domain::ChatMode::Execute;
    std::string activePersonaId;
    std::vector<std::string> collapsedWorkspaces;
    std::vector<std::string> collapsedPersonas;
    std::map<std::string, ToolSetting> toolSettings;
    std::vector<ProviderProfile> providers;
    std::string activeProvider = "default";
    std::vector<domain::SshHost> sshHosts;
};

class ConfigStore {
public:
    explicit ConfigStore(std::wstring directory = {});

    const std::wstring& directory() const { return directory_; }
    const std::wstring& path() const { return path_; }

    bool load(AppSettings& settings) const;
    bool save(const AppSettings& settings) const;

private:
    std::wstring directory_;
    std::wstring path_;
};

}  // namespace storage
