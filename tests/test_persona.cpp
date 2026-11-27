#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>

#include "application/app_controller.hpp"
#include "application/persona_defaults.hpp"
#include "application/persona_service.hpp"
#include "application/prompt_builder.hpp"
#include "domain/plan.hpp"
#include "infrastructure/storage/persona_store.hpp"
#include "storage/config_store.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::wstring tempDirectory() {
    static int counter = 0;
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path =
        std::wstring(buffer) + L"benben-persona-test-" +
        std::to_wstring(::GetCurrentProcessId()) + L"-" +
        std::to_wstring(++counter);
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path), ec);
    std::filesystem::create_directories(std::filesystem::path(path));
    return path;
}

int testDefaults() {
    domain::Persona persona = application::makeDefaultPersona("C:\\Users\\test");
    CHECK(persona.id == "default");
    CHECK(persona.kind == domain::PersonaKind::Default);
    CHECK(persona.name == "Benben");
    CHECK(persona.avatar == "B");
    CHECK(persona.greeting.find("Benben") != std::string::npos);
    CHECK(persona.workspaces.size() == 1);
    CHECK(persona.workspaces[0].path == "C:\\Users\\test");
    CHECK(persona.systemPrompt.find("Windows") != std::string::npos);
    CHECK(persona.systemPrompt.find("工具") == std::string::npos);
    CHECK(persona.behaviorRules.find("禁止编造") != std::string::npos);
    CHECK(persona.toolPolicy.allowedTools.empty());
    CHECK(!persona.toolPolicy.subagentsEnabled);
    CHECK(persona.streamOutput);
    const auto& blocked = persona.toolPolicy.blockedTools;
    CHECK(std::find(blocked.begin(), blocked.end(), "ssh_exec") != blocked.end());
    CHECK(std::find(blocked.begin(), blocked.end(), "ssh_list_hosts") !=
          blocked.end());
    CHECK(std::find(blocked.begin(), blocked.end(), "sftp_list") != blocked.end());
    CHECK(std::find(blocked.begin(), blocked.end(), "sftp_upload") !=
          blocked.end());
    CHECK(std::find(blocked.begin(), blocked.end(), "read_file") == blocked.end());
    CHECK(persona.toolPolicy.enabledToolPacks.size() == 1);
    CHECK(persona.toolPolicy.enabledToolPacks[0] == "core");
    const auto defaultPlanTools = domain::defaultPlanModeTools();
    CHECK(std::find(defaultPlanTools.begin(), defaultPlanTools.end(), "read_file") !=
          defaultPlanTools.end());
    CHECK(std::find(defaultPlanTools.begin(), defaultPlanTools.end(), "scratch_file") !=
          defaultPlanTools.end());
    CHECK(std::find(defaultPlanTools.begin(), defaultPlanTools.end(), "todo_write") !=
          defaultPlanTools.end());
    CHECK(std::find(defaultPlanTools.begin(), defaultPlanTools.end(), "run_command") ==
          defaultPlanTools.end());
    const auto presets = application::builtinPersonaPresets();
    CHECK(presets.size() == 6);
    const auto linuxOps =
        std::find_if(presets.begin(), presets.end(),
                     [](const application::PersonaPreset& preset) {
                         return preset.key == "linux-ops";
                     });
    CHECK(linuxOps != presets.end());
    CHECK(linuxOps->name == "Linux 运维");
    CHECK(linuxOps->avatar == "运");
    CHECK(linuxOps->systemPrompt.find("Linux") != std::string::npos);
    CHECK(linuxOps->systemPrompt.find("开发脚本环境") != std::string::npos);
    CHECK(linuxOps->behaviorRules.find("回滚") != std::string::npos);
    const domain::Persona linuxPersona =
        application::makePersonaFromPreset(*linuxOps, "linux-ops-test", "C:\\work");
    CHECK(linuxPersona.toolPolicy.allowedTools.empty());
    CHECK(linuxPersona.toolPolicy.blockedTools.empty());
    CHECK(std::find(linuxPersona.toolPolicy.enabledToolPacks.begin(),
                    linuxPersona.toolPolicy.enabledToolPacks.end(),
                    "ops") != linuxPersona.toolPolicy.enabledToolPacks.end());
    CHECK(std::find(linuxPersona.toolPolicy.enabledToolPacks.begin(),
                    linuxPersona.toolPolicy.enabledToolPacks.end(),
                    "remote") != linuxPersona.toolPolicy.enabledToolPacks.end());
    const auto remoteDev =
        std::find_if(presets.begin(), presets.end(),
                     [](const application::PersonaPreset& preset) {
                         return preset.key == "remote-dev";
                     });
    CHECK(remoteDev != presets.end());
    CHECK(remoteDev->name == "远程开发");
    const domain::Persona remotePersona =
        application::makePersonaFromPreset(*remoteDev, "remote-dev-test", "C:\\work");
    CHECK(std::find(remotePersona.toolPolicy.enabledToolPacks.begin(),
                    remotePersona.toolPolicy.enabledToolPacks.end(),
                    "remote") != remotePersona.toolPolicy.enabledToolPacks.end());
    CHECK(std::find(remotePersona.toolPolicy.enabledToolPacks.begin(),
                    remotePersona.toolPolicy.enabledToolPacks.end(),
                    "coding") != remotePersona.toolPolicy.enabledToolPacks.end());
    return 0;
}

int testPrompt() {
    domain::Persona persona = application::makeDefaultPersona("C:\\work");
    const std::string prompt = application::PromptBuilder::personaPrompt(persona);
    CHECK(prompt.find("Benben Agent") != std::string::npos);
    CHECK(prompt.find(persona.systemPrompt) != std::string::npos);
    CHECK(prompt.find("行为规则") != std::string::npos);
    CHECK(prompt.find(persona.greeting) == std::string::npos);
    const std::string composed = application::PromptBuilder::compose(
        persona, "Project instructions", "Available skills");
    CHECK(composed.find("Project instructions") != std::string::npos);
    CHECK(composed.find("Available skills") != std::string::npos);
    CHECK(composed.find("Project instructions") <
          composed.find("Available skills"));
    return 0;
}

int testStoreAndService() {
    const std::wstring dir = tempDirectory();
    storage::PersonaStore store(dir);
    application::PersonaService service(store);
    std::string error;
    CHECK(service.loadOrCreate("C:\\Users\\test", error));
    CHECK(service.personas().size() == 1);
    CHECK(service.activePersonaId() == "default");
    CHECK(service.activeWorkspacePath() == "C:\\Users\\test");

    const auto presets = application::builtinPersonaPresets();
    CHECK(!presets.empty());
    std::string id;
    CHECK(service.createFromPreset(presets.front(), "C:\\Users\\test", id, error));
    CHECK(service.activePersonaId() == id);
    CHECK(service.personas().size() == 2);
    CHECK(service.activePersona()->toolPolicy.allowedTools.empty());

    CHECK(service.addWorkspace("Extra", "C:\\Users\\test\\extra", error));
    CHECK(service.activePersona()->workspaces.size() == 2);
    CHECK(service.addWorkspace("Dup", "C:\\Users\\test\\extra", error));
    CHECK(service.activePersona()->workspaces.size() == 2);
    CHECK(service.addRemoteWorkspace("Remote", "ssh1", "/srv/app", error));
    CHECK(service.activePersona()->workspaces.size() == 3);
    const auto remoteWorkspace = std::find_if(
        service.activePersona()->workspaces.begin(),
        service.activePersona()->workspaces.end(),
        [](const domain::Workspace& workspace) { return workspace.isRemote(); });
    CHECK(remoteWorkspace != service.activePersona()->workspaces.end());
    CHECK(remoteWorkspace->hostId == "ssh1");
    CHECK(remoteWorkspace->remoteRoot == "/srv/app");
    CHECK(remoteWorkspace->path == "ssh://ssh1/srv/app");

    domain::Persona edited = *service.activePersona();
    edited.name = "Edited";
    edited.systemPrompt = "Custom prompt";
    edited.toolPolicy.allowedTools = {"read_file", "grep"};
    edited.toolPolicy.blockedTools = {"ssh_exec"};
    edited.toolPolicy.enabledToolPacks = {"core", "coding"};
    edited.toolPolicy.planModeTools = {"read_file", "todo_write"};
    edited.toolPolicy.subagentsEnabled = true;
    edited.streamOutput = false;
    edited.toolPolicy.allowedSkills = {"ess-attendance"};
    edited.toolPolicy.allowedMcpServers = {"filesystem"};
    CHECK(service.updateActivePersona(edited, error));
    CHECK(service.activePersona()->name == "Edited");
    CHECK(service.activePersona()->toolPolicy.allowedTools.size() == 2);

    CHECK(service.save(error));
    application::PersonaService reloaded(store);
    CHECK(reloaded.loadOrCreate("C:\\Users\\test", error));
    CHECK(reloaded.findPersona(id) != nullptr);
    const domain::Persona* loaded = reloaded.findPersona(id);
    CHECK(loaded->name == "Edited");
    CHECK(loaded->toolPolicy.allowedTools.size() == 2);
    CHECK(loaded->toolPolicy.blockedTools.size() == 1);
    CHECK(loaded->toolPolicy.blockedTools[0] == "ssh_exec");
    CHECK(loaded->toolPolicy.enabledToolPacks.size() == 2);
    CHECK(loaded->toolPolicy.enabledToolPacks[1] == "coding");
    CHECK(loaded->toolPolicy.planModeTools.size() == 2);
    CHECK(loaded->toolPolicy.planModeTools[1] == "todo_write");
    CHECK(loaded->toolPolicy.subagentsEnabled);
    CHECK(!loaded->streamOutput);
    CHECK(loaded->toolPolicy.allowedSkills.size() == 1);
    CHECK(loaded->toolPolicy.allowedMcpServers.size() == 1);

    CHECK(!reloaded.deletePersona("default", error));
    CHECK(reloaded.deletePersona(id, error));
    CHECK(reloaded.personas().size() == 1);
    CHECK(reloaded.activePersonaId() == "default");

    reloaded.touchSession(reloaded.activeWorkspace()->id, "session-1");
    CHECK(reloaded.activePersona()->lastSessionId == "session-1");
    CHECK(reloaded.resetDefaultPersona("C:\\Users\\test", error));
    CHECK(reloaded.activePersona()->name == "Benben");
    CHECK(reloaded.activePersona()->workspaces.size() == 1);
    CHECK(reloaded.pinSession("default", "pinned-1", error));
    CHECK(reloaded.isSessionPinned("pinned-1"));
    bool pinned = true;
    CHECK(reloaded.toggleSessionPin("pinned-1", pinned, error));
    CHECK(!pinned);
    CHECK(reloaded.unpinSession("pinned-1", error));
    CHECK(reloaded.addWorkspace("A", "C:\\a", error));
    CHECK(reloaded.addWorkspace("B", "C:\\b", error));
    const std::string firstWorkspace = reloaded.activePersona()->workspaces[0].id;
    const std::string secondWorkspace = reloaded.activePersona()->workspaces[1].id;
    CHECK(reloaded.moveWorkspace(secondWorkspace, -1, error));
    CHECK(reloaded.activePersona()->workspaces[0].id == secondWorkspace);
    CHECK(reloaded.moveWorkspace(firstWorkspace, 0, error) == false);

    std::string duplicateId;
    CHECK(reloaded.duplicatePersona("default", duplicateId, error));
    CHECK(reloaded.personas().size() == 2);
    CHECK(reloaded.activePersonaId() == duplicateId);
    CHECK(reloaded.activePersona()->name.find("Benben") == 0);

    domain::Persona imported = application::makeDefaultPersona("C:\\Users\\test");
    imported.name = "Imported";
    std::string importedId;
    CHECK(reloaded.importPersona(imported, importedId, error));
    CHECK(reloaded.personas().size() == 3);
    CHECK(reloaded.activePersonaId() == importedId);
    CHECK(reloaded.activePersona()->name == "Imported");
    CHECK(reloaded.activePersona()->kind == domain::PersonaKind::Custom);

    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

class FakeConfigRepository : public application::ConfigRepository {
public:
    const std::wstring& directory() const override { return directory_; }
    bool load(domain::AppSettings& settings) const override {
        settings = settings_;
        return loaded_;
    }
    bool save(const domain::AppSettings& settings) const override {
        auto* self = const_cast<FakeConfigRepository*>(this);
        self->settings_ = settings;
        self->loaded_ = true;
        return true;
    }

    std::wstring directory_ = L"fake-config";
    domain::AppSettings settings_;
    bool loaded_ = true;
};

class FakeSessionRepository : public application::SessionRepository {
public:
    bool create(const std::string& model, const std::string& personaId,
                const std::string& workspaceId, const std::string& workspace,
                domain::Session& session, std::string& error) override {
        (void)error;
        session = {};
        session.uuid = "s" + std::to_string(sessions.size() + 1);
        session.model = model;
        session.personaId = personaId;
        session.workspaceId = workspaceId;
        session.workspace = workspace;
        session.title = "Test";
        sessions.push_back(session);
        return true;
    }
    bool appendMessage(const domain::Session&, const domain::Message&,
                       std::string&) override {
        return true;
    }
    bool appendCompact(const domain::Session&, const std::string&,
                       const std::vector<domain::Message>&,
                       const domain::CompactInfo&, std::string&) override {
        return true;
    }
    bool setTitle(const domain::Session&, const std::string&, std::string&) override {
        return true;
    }
    bool saveState(const domain::Session&, std::string&) override { return true; }
    std::vector<domain::Session> list(const std::string& personaId) const override {
        if (personaId.empty()) return sessions;
        std::vector<domain::Session> result;
        for (const auto& session : sessions) {
            if (session.personaId == personaId) result.push_back(session);
        }
        return result;
    }
    std::vector<domain::Session> search(const std::string&, size_t) const override {
        return sessions;
    }
    bool load(const domain::Session&, std::vector<domain::Message>&,
              std::string&) const override {
        return true;
    }
    bool remove(const domain::Session&) const override { return true; }
    bool removeWorkspace(const std::string& personaId,
                         const std::string& workspaceId) const override {
        return removeWhere(personaId, workspaceId);
    }
    bool removePersona(const std::string& personaId) const override {
        return removeWhere(personaId, {});
    }
    bool reset(std::string&) const override {
        const_cast<FakeSessionRepository*>(this)->sessions.clear();
        return true;
    }

private:
    bool removeWhere(const std::string& personaId,
                     const std::string& workspaceId) const {
        auto* self = const_cast<FakeSessionRepository*>(this);
        const size_t before = self->sessions.size();
        self->sessions.erase(
            std::remove_if(self->sessions.begin(), self->sessions.end(),
                           [&](const domain::Session& session) {
                               return session.personaId == personaId &&
                                      (workspaceId.empty() ||
                                       session.workspaceId == workspaceId);
                           }),
            self->sessions.end());
        return self->sessions.size() != before;
    }

public:
    mutable std::vector<domain::Session> sessions;
};

int testController() {
    const std::wstring dir = tempDirectory();
    storage::PersonaStore store(dir);
    FakeConfigRepository config;
    FakeSessionRepository sessions;
    application::AppController controller(store, sessions, config);
    std::string error;
    CHECK(controller.settingsDirectory() == L"fake-config");
    domain::AppSettings savedSettings;
    savedSettings.themeId = "saved-theme";
    CHECK(controller.saveSettings(savedSettings));
    domain::AppSettings loadedSettings;
    CHECK(controller.loadSettings(loadedSettings));
    CHECK(loadedSettings.themeId == "saved-theme");
    CHECK(controller.loadOrCreate("C:\\Users\\test", error));
    CHECK(controller.personas().size() == 1);
    CHECK(controller.addWorkspace("Extra", "C:\\Users\\test\\extra", error));
    const std::string workspaceId = controller.activeWorkspace()->id;
    domain::Session session;
    CHECK(controller.createSession("model", workspaceId, "C:\\Users\\test\\extra",
                                   session, error));
    CHECK(sessions.sessions.size() == 1);
    application::AppSnapshot snapshot = controller.snapshot();
    CHECK(snapshot.personas.size() == 1);
    CHECK(snapshot.workspaces.size() == 2);
    CHECK(snapshot.sessions.size() == 1);
    CHECK(controller.pinSession(controller.activePersonaId(), session.uuid, error));
    CHECK(controller.isSessionPinned(session.uuid));
    CHECK(controller.unpinSession(session.uuid, error));
    CHECK(!controller.isSessionPinned(session.uuid));
    CHECK(controller.removeWorkspaceSessions(workspaceId));
    CHECK(controller.snapshot().sessions.empty());
    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

int testTaskToolPolicy() {
    domain::PersonaToolPolicy base;
    base.blockedTools = {"run_command"};
    const domain::PersonaToolPolicy narrowed =
        application::composeTaskToolPolicy(base, {"read_file", "search"});
    CHECK(narrowed.allowedTools.size() == 2);
    CHECK(narrowed.allowedTools[0] == "read_file");
    CHECK(narrowed.blockedTools.size() == 1);
    CHECK(narrowed.blockedTools[0] == "run_command");

    base.allowedTools = {"read_file", "search", "write_file"};
    const domain::PersonaToolPolicy intersection =
        application::composeTaskToolPolicy(base, {"search", "write_file", "ssh_exec"});
    CHECK(intersection.allowedTools.size() == 2);
    CHECK(intersection.allowedTools[0] == "search");
    CHECK(intersection.allowedTools[1] == "write_file");

    const domain::PersonaToolPolicy inherited =
        application::composeTaskToolPolicy(base, {});
    CHECK(inherited.allowedTools.size() == 3);
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testDefaults() != 0) return 1;
    if (testPrompt() != 0) return 1;
    if (testStoreAndService() != 0) return 1;
    if (testTaskToolPolicy() != 0) return 1;
    if (testController() != 0) return 1;
    std::cout << "persona tests passed\n";
    return 0;
}
