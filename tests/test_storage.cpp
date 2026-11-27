#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <atomic>
#include <thread>
#include <vector>

#include "core/path.hpp"
#include "core/utf8.hpp"
#include "domain/chat.hpp"
#include "platform/win/dpapi.hpp"
#include "storage/config_store.hpp"
#include "storage/secret_store.hpp"
#include "storage/session_store.hpp"
#include "storage/subagent_store.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::wstring tempDirectory(const wchar_t* prefix) {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path = std::wstring(buffer) + prefix +
                              std::to_wstring(::GetCurrentProcessId());
    std::error_code cleanup; std::filesystem::remove_all(std::filesystem::path(path), cleanup);
    std::filesystem::create_directories(std::filesystem::path(path));
    return path;
}

int testDpapi() {
    const std::string plain = "sk-test-secret-\xE4\xB8\xAD\xE6\x96\x87";
    std::vector<uint8_t> encrypted;
    std::string error;
    CHECK(platform::protectData(plain, encrypted, error));
    CHECK(!encrypted.empty());
    CHECK(std::string(encrypted.begin(), encrypted.end()) != plain);

    std::string decrypted;
    CHECK(platform::unprotectData(encrypted, decrypted, error));
    CHECK(decrypted == plain);

    std::vector<uint8_t> broken = encrypted;
    broken[broken.size() / 2] ^= 0xFF;
    std::string ignored;
    CHECK(!platform::unprotectData(broken, ignored, error));
    return 0;
}

int testSecretStore() {
    const std::wstring dir = tempDirectory(L"benben-secret-test-");
    storage::SecretStore store(dir);
    std::string error;
    CHECK(store.save("default", "sk-123", error));
    CHECK(store.load("default") == "sk-123");
    CHECK(store.save("default", "sk-456", error));
    CHECK(store.load("default") == "sk-456");
    CHECK(!store.save("../bad", "x", error));
    store.remove("default");
    CHECK(store.load("default").empty());
    std::error_code cleanup; std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

int testConfigWorkspaces() {
    const std::wstring dir = tempDirectory(L"benben-config-test-");
    storage::ConfigStore store(dir);
    storage::AppSettings settings;
    settings.activePersonaId = "default";
    settings.themeId = "dark-space";
    settings.approvalMode = domain::ApprovalMode::FullAccess;
    settings.chatMode = domain::ChatMode::Plan;
    settings.sftpShowHidden = true;
    settings.computerUse.enabled = true;
    settings.computerUse.fullAuto = false;
    settings.computerUse.visionSource = domain::ComputerVisionSource::Subagent;
    settings.computerUse.screenshotWidth = 1600;
    settings.computerUse.maxSteps = 80;
    settings.computerUse.uiAutomation = false;
    settings.computerUse.includeSelf = true;
    settings.toolSettings["run_command"] = storage::ToolSetting{true, true};
    settings.collapsedWorkspaces = {"default|w1", "p2|w3"};
    settings.window.sidebarWidth = 333;
    settings.window.sidebarCollapsed = true;
    settings.window.inspectorWidth = 456;
    settings.window.inspectorCollapsed = true;
    storage::ProviderProfile first;
    first.id = "p1";
    first.name = "One";
    first.baseUrl = "https://one.example/v1";
    first.model = "model-a";
    storage::ProviderModel firstModel;
    firstModel.id = "model-a";
    firstModel.name = "Model A";
    firstModel.contextWindow = 64000;
    firstModel.maxOutputTokens = 4096;
    firstModel.supportsReasoning = 0;
    firstModel.supportsVision = 0;
    first.models.push_back(firstModel);
    storage::ProviderProfile second;
    second.id = "p2";
    second.name = "Two";
    second.baseUrl = "https://two.example/v1";
    second.model = "model-b";
    settings.providers = {first, second};
    settings.activeProvider = "p2";
    domain::SshHost sshHost;
    sshHost.id = "ssh1";
    sshHost.name = "Remote";
    sshHost.host = "example.com";
    sshHost.port = 2222;
    sshHost.user = "tester";
    sshHost.auth = "privatekey";
    sshHost.privateKeyPath = "C:\\keys\\id_ed25519";
    sshHost.strictHostKey = false;
    settings.sshHosts = {sshHost};
    settings.connection.name = "Two";
    settings.connection.baseUrl = second.baseUrl;
    settings.connection.model = "model-b";
    settings.connection.supportsVision = 1;
    CHECK(store.save(settings));
    storage::AppSettings loaded;
    CHECK(store.load(loaded));
    CHECK(loaded.activePersonaId == "default");
    CHECK(loaded.themeId == "dark-space");
    CHECK(loaded.approvalMode == domain::ApprovalMode::FullAccess);
    CHECK(loaded.chatMode == domain::ChatMode::Plan);
    CHECK(loaded.sftpShowHidden);
    CHECK(loaded.connection.supportsVision == 1);
    CHECK(loaded.providers.size() == 2);
    CHECK(loaded.providers[0].models.size() == 1);
    CHECK(loaded.providers[0].models[0].supportsVision == 0);
    CHECK(loaded.computerUse.enabled);
    CHECK(!loaded.computerUse.fullAuto);
    CHECK(loaded.computerUse.visionSource ==
          domain::ComputerVisionSource::Subagent);
    CHECK(loaded.computerUse.screenshotWidth == 1600);
    CHECK(loaded.computerUse.maxSteps == 80);
    CHECK(!loaded.computerUse.uiAutomation);
    CHECK(loaded.computerUse.includeSelf);
    CHECK(loaded.toolSettings["run_command"].enabled);
    CHECK(loaded.toolSettings["run_command"].needsApproval);
    CHECK(loaded.collapsedWorkspaces.size() == 2);
    CHECK(loaded.collapsedWorkspaces[1] == "p2|w3");
    CHECK(loaded.window.sidebarWidth == 333);
    CHECK(loaded.window.sidebarCollapsed);
    CHECK(loaded.window.inspectorWidth == 456);
    CHECK(loaded.window.inspectorCollapsed);
    CHECK(loaded.providers.size() == 2);
    CHECK(loaded.activeProvider == "p2");
    CHECK(loaded.connection.baseUrl == "https://two.example/v1");
    CHECK(loaded.providers[0].models.size() == 1);
    CHECK(loaded.providers[0].models[0].contextWindow == 64000);
    CHECK(loaded.providers[0].models[0].maxOutputTokens == 4096);
    CHECK(loaded.providers[0].models[0].supportsReasoning == 0);
    CHECK(loaded.sshHosts.size() == 1);
    CHECK(loaded.sshHosts[0].host == "example.com");
    CHECK(loaded.sshHosts[0].port == 2222);
    CHECK(loaded.sshHosts[0].auth == "privatekey");
    CHECK(!loaded.sshHosts[0].strictHostKey);
    std::error_code cleanup; std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

int testSessionStore() {
    const std::wstring dir = tempDirectory(L"benben-session-test-");
    storage::SessionStore store(dir);
    storage::SessionMeta meta;
    std::string error;
    CHECK(store.create("test-model", "persona-id", "workspace-id", "workspace", meta, error));
    CHECK(!meta.uuid.empty());
    CHECK(!meta.path.empty());
    CHECK(meta.sequence >= 1);
    CHECK(meta.personaId == "persona-id");
    CHECK(meta.path.find("persona-id") != std::string::npos);

    domain::Message user;
    user.role = "user";
    user.content = "第一个问题：帮我看看项目";
    CHECK(store.appendMessage(meta, user, error));
    CHECK(store.setTitle(meta, "项目检查", error));
    const std::filesystem::path sidecar(core::toWide(meta.path + ".meta"));
    CHECK(std::filesystem::exists(sidecar));

    meta.mode = domain::ChatMode::Plan;
    meta.todos.summary = "plan summary";
    domain::TodoItem todo;
    todo.id = "1";
    todo.content = "inspect";
    todo.status = "pending";
    meta.todos.items.push_back(todo);
    CHECK(store.saveState(meta, error));
    const auto stateList = store.list("persona-id");
    const auto stateFound = std::find_if(
        stateList.begin(), stateList.end(), [&](const storage::SessionMeta& entry) {
            return entry.uuid == meta.uuid;
        });
    CHECK(stateFound != stateList.end());
    CHECK(stateFound->mode == domain::ChatMode::Plan);
    CHECK(stateFound->todos.summary == "plan summary");
    CHECK(stateFound->todos.items.size() == 1);

    domain::Message assistant;
    assistant.role = "assistant";
    assistant.content = "这是回答";
    assistant.reasoning = "思考过程";
    CHECK(store.appendMessage(meta, assistant, error));

    storage::SessionMeta second;
    CHECK(store.create("test-model", "persona-id", "workspace-id", "workspace", second, error));
    CHECK(second.sequence == meta.sequence + 1);

    const std::vector<storage::SessionMeta> list = store.list();
    CHECK(list.size() == 2);
    CHECK(store.list("persona-id").size() == 2);
    CHECK(store.list("other-persona").empty());
    CHECK(list[0].sequence == second.sequence);
    CHECK(list[1].title == "项目检查");

    const std::vector<storage::SessionMeta> bodyMatches = store.search("回答");
    CHECK(bodyMatches.size() == 1);
    CHECK(bodyMatches[0].title == "项目检查");
    CHECK(bodyMatches[0].snippet.find("回答") != std::string::npos);

    std::vector<domain::Message> loaded;
    CHECK(store.load(meta, loaded, error));
    CHECK(loaded.size() == 2);
    CHECK(loaded[0].role == "user");
    CHECK(loaded[0].content == "第一个问题：帮我看看项目");
    CHECK(loaded[1].role == "assistant");
    CHECK(loaded[1].content == "这是回答");
    CHECK(loaded[1].reasoning == "思考过程");

    domain::Message preserved;
    preserved.role = "user";
    preserved.content = "__old_transcript_marker__";
    CHECK(store.appendMessage(meta, preserved, error));

    domain::Message tail;
    tail.role = "user";
    tail.content = "保留的尾部消息";
    domain::CompactInfo info;
    info.beforeMessages = 8;
    info.afterMessages = 2;
    info.keptMessages = 1;
    info.beforeTokens = 12000;
    info.afterTokens = 3000;
    info.trigger = "manual";
    CHECK(store.appendCompact(meta, "压缩后的摘要", {tail}, info, error));
    loaded.clear();
    CHECK(store.load(meta, loaded, error));
    CHECK(loaded.size() == 2);
    CHECK(loaded[0].compact);
    CHECK(loaded[0].content.find("[历史对话摘要]") == 0);
    CHECK(loaded[0].content.find("压缩后的摘要") != std::string::npos);
    CHECK(loaded[0].compactInfo.beforeMessages == 8);
    CHECK(loaded[0].compactInfo.afterMessages == 2);
    CHECK(loaded[0].compactInfo.keptMessages == 1);
    CHECK(loaded[0].compactInfo.beforeTokens == 12000);
    CHECK(loaded[0].compactInfo.afterTokens == 3000);
    CHECK(loaded[0].compactInfo.trigger == "manual");
    CHECK(loaded[1].content == "保留的尾部消息");

    std::ifstream raw(std::filesystem::path(core::toWide(meta.path)), std::ios::binary);
    CHECK(raw.good());
    std::string rawText;
    std::string rawLine;
    while (std::getline(raw, rawLine)) {
        rawText += rawLine;
        rawText.push_back('\n');
    }
    CHECK(rawText.find("__old_transcript_marker__") != std::string::npos);
    CHECK(rawText.find("压缩后的摘要") != std::string::npos);
    raw.close();

    CHECK(store.remove(meta));
    CHECK(!std::filesystem::exists(sidecar));
    CHECK(store.removeWorkspace("persona-id", "workspace-id"));
    CHECK(store.list("persona-id").empty());
    CHECK(store.removePersona("persona-id"));
    std::error_code cleanup; std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

int testSessionSidecarIndex() {
    const std::wstring dir = tempDirectory(L"benben-session-index-test-");
    storage::SessionStore store(dir);
    storage::SessionMeta meta;
    std::string error;
    CHECK(store.create("test-model", "persona-id", "workspace-id", "workspace", meta,
                       error));
    domain::Message user;
    user.role = "user";
    user.content = "hello";
    CHECK(store.appendMessage(meta, user, error));
    CHECK(store.setTitle(meta, "Indexed title", error));
    const std::filesystem::path sidecar(core::toWide(meta.path + ".meta"));
    CHECK(std::filesystem::exists(sidecar));

    {
        std::ofstream out(std::filesystem::path(core::toWide(meta.path)),
                          std::ios::binary | std::ios::trunc);
        out << "not valid json\n";
    }
    const auto list = store.list("persona-id");
    CHECK(list.size() == 1);
    CHECK(list[0].title == "Indexed title");
    CHECK(list[0].uuid == meta.uuid);

    CHECK(store.remove(meta));
    CHECK(!std::filesystem::exists(sidecar));
    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

int testSubagentStore() {
    const std::wstring dir = tempDirectory(L"benben-subagent-test-");
    storage::SubagentStore store(dir);
    domain::SubagentConfig config;
    std::string error;
    CHECK(store.load(config, error));
    CHECK(config.profiles.size() == 5);
    CHECK(std::none_of(config.profiles.begin(), config.profiles.end(),
                       [](const domain::SubagentProfile& profile) {
                           return profile.enabled;
                       }));
    const auto vision = std::find_if(
        config.profiles.begin(), config.profiles.end(),
        [](const domain::SubagentProfile& profile) {
            return profile.id == "vision";
        });
    CHECK(vision != config.profiles.end());
    CHECK(vision->model.empty());
    domain::SubagentConfig legacy;
    CHECK(store.parse(
        R"({"schema_version":1,"profiles":[{"id":"explore","enabled":false}]})",
        legacy, error));
    CHECK(legacy.schemaVersion == 2);
    CHECK(std::any_of(legacy.profiles.begin(), legacy.profiles.end(),
                      [](const domain::SubagentProfile& profile) {
                          return profile.id == "vision";
                      }));
    config.profiles[0].enabled = true;
    CHECK(store.save(config, error));
    domain::SubagentConfig loaded;
    CHECK(store.load(loaded, error));
    CHECK(loaded.profiles[0].enabled);
    CHECK(!loaded.profiles[1].enabled);
    CHECK(store.parse(store.json(loaded), loaded, error));
    CHECK(loaded.profiles[0].enabled);
    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

int testSessionConcurrentIO() {
    const std::wstring dir = tempDirectory(L"benben-session-concurrent-");
    std::error_code ec;
    const auto workspaceDir =
        std::filesystem::path(dir) / L"persona-id" / L"workspace-id";
    std::filesystem::create_directories(workspaceDir, ec);
    {
        std::ofstream odd(std::filesystem::path(workspaceDir / L"abcde"),
                          std::ios::binary | std::ios::trunc);
        odd << "x";
    }
    storage::SessionStore store(dir);
    storage::SessionMeta meta;
    std::string error;
    CHECK(store.create("model", "persona-id", "workspace-id", "workspace", meta, error));

    std::atomic<bool> ok{true};
    std::vector<std::thread> workers;
    for (int thread = 0; thread < 4; ++thread) {
        workers.emplace_back([&, thread] {
            std::string localError;
            for (int i = 0; i < 20; ++i) {
                domain::Message message;
                message.role = "user";
                message.content = "thread " + std::to_string(thread) + " message " +
                                  std::to_string(i);
                if (!store.appendMessage(meta, message, localError)) ok.store(false);
                if (i % 5 == 0 && store.list("persona-id").empty()) ok.store(false);
                if (i % 7 == 0 && !store.saveState(meta, localError)) ok.store(false);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    CHECK(ok.load());
    std::vector<domain::Message> messages;
    CHECK(store.load(meta, messages, error));
    CHECK(messages.size() == 80);
    std::filesystem::remove_all(std::filesystem::path(dir), ec);
    return 0;
}
}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testDpapi() != 0) return 1;
    if (testSecretStore() != 0) return 1;
    if (testConfigWorkspaces() != 0) return 1;
    if (testSessionStore() != 0) return 1;
    if (testSessionConcurrentIO() != 0) return 1;
    if (testSessionSidecarIndex() != 0) return 1;
    if (testSubagentStore() != 0) return 1;
    std::cout << "storage tests passed\n";
    return 0;
}
