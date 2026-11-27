#pragma once

#include <functional>
#include <string>
#include <vector>

#include "application/app_events.hpp"
#include "application/app_snapshot.hpp"
#include "application/persona_defaults.hpp"
#include "application/persona_service.hpp"
#include "application/ports/config_repository.hpp"
#include "application/ports/persona_repository.hpp"
#include "application/ports/session_repository.hpp"
#include "domain/session.hpp"

namespace application {

class AppController {
public:
    using EventSink = std::function<void(const AppEvent&)>;

    AppController(PersonaRepository& personaRepository,
                  SessionRepository& sessionRepository,
                  ConfigRepository& configRepository);

    bool loadSettings(domain::AppSettings& settings) const;
    bool saveSettings(const domain::AppSettings& settings) const;
    const std::wstring& settingsDirectory() const;
    const std::wstring& personaPath() const { return service_.personaPath(); }
    bool resetStorage(std::string& error) const;

    void setEventSink(EventSink sink) { eventSink_ = std::move(sink); }

    bool loadOrCreate(const std::string& defaultWorkspacePath, std::string& error);
    bool save(std::string& error) const;

    const std::vector<domain::Persona>& personas() const {
        return service_.personas();
    }
    const std::string& activePersonaId() const { return service_.activePersonaId(); }
    const domain::Persona* activePersona() const { return service_.activePersona(); }
    domain::Persona* activePersona() { return service_.activePersona(); }
    const domain::Persona* findPersona(const std::string& id) const {
        return service_.findPersona(id);
    }
    const domain::Workspace* activeWorkspace() const {
        return service_.activeWorkspace();
    }
    domain::Workspace* activeWorkspace() { return service_.activeWorkspace(); }
    std::string activeWorkspacePath() const { return service_.activeWorkspacePath(); }

    bool setActivePersona(const std::string& id);
    bool setActiveWorkspace(const std::string& id);
    bool addWorkspace(const std::string& name, const std::string& path,
                      std::string& error);
    bool addRemoteWorkspace(const std::string& name, const std::string& hostId,
                            const std::string& remoteRoot, std::string& error);
    bool removeWorkspace(const std::string& id, std::string& error);
    bool renameWorkspace(const std::string& id, const std::string& name,
                         std::string& error);
    bool createCustom(const std::string& name, const std::string& workspacePath,
                      std::string& id, std::string& error);
    bool createFromPreset(const PersonaPreset& preset, const std::string& workspacePath,
                          std::string& id, std::string& error);
    bool movePersona(const std::string& id, int delta, std::string& error);
    bool moveWorkspace(const std::string& id, int delta, std::string& error);
    bool deletePersona(const std::string& id, std::string& error);
    bool duplicatePersona(const std::string& id, std::string& newId,
                          std::string& error);
    bool importPersona(const domain::Persona& persona, std::string& newId,
                       std::string& error);
    bool resetDefaultPersona(const std::string& workspacePath, std::string& error);
    bool updateActivePersona(const domain::Persona& persona, std::string& error);
    void touchSession(const std::string& workspaceId, const std::string& sessionId);
    bool isSessionPinned(const std::string& sessionId) const;
    bool toggleSessionPin(const std::string& sessionId, bool& pinned,
                          std::string& error);
    bool pinSession(const std::string& personaId, const std::string& sessionId,
                    std::string& error);
    bool unpinSession(const std::string& sessionId, std::string& error);

    bool createSession(const std::string& model, const std::string& workspaceId,
                       const std::string& workspacePath, domain::Session& session,
                       std::string& error);
    std::vector<domain::Session> listSessions() const;
    std::vector<domain::Session> listAllSessions() const;
    std::vector<domain::Session> searchSessions(const std::string& query,
                                                size_t limit = 100) const;
    bool appendMessage(const domain::Session& session,
                       const domain::Message& message, std::string& error);
    bool appendCompact(const domain::Session& session, const std::string& summary,
                       const std::vector<domain::Message>& tail,
                       const domain::CompactInfo& info, std::string& error);
    bool setTitle(const domain::Session& session, const std::string& title,
                  std::string& error);
    bool saveSessionState(const domain::Session& session, std::string& error);
    bool loadSession(const domain::Session& session,
                     std::vector<domain::Message>& messages, std::string& error) const;
    bool removeSession(const domain::Session& session);
    bool removeWorkspaceSessions(const std::string& workspaceId);
    bool removePersonaSessions(const std::string& personaId);

    AppSnapshot snapshot() const;

private:
    void emit(AppEventType type, const std::string& workspaceId = {},
              const std::string& sessionId = {}) const;

    PersonaService service_;
    SessionRepository& sessions_;
    ConfigRepository& configRepository_;
    EventSink eventSink_;
};

}  // namespace application
