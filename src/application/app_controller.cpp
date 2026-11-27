#include "application/app_controller.hpp"

#include <algorithm>

namespace application {

AppController::AppController(PersonaRepository& personaRepository,
                             SessionRepository& sessionRepository,
                             ConfigRepository& configRepository)
    : service_(personaRepository), sessions_(sessionRepository),
      configRepository_(configRepository) {}

bool AppController::loadSettings(domain::AppSettings& settings) const {
    return configRepository_.load(settings);
}

bool AppController::saveSettings(const domain::AppSettings& settings) const {
    return configRepository_.save(settings);
}

const std::wstring& AppController::settingsDirectory() const {
    return configRepository_.directory();
}

bool AppController::resetStorage(std::string& error) const {
    if (!sessions_.reset(error)) return false;
    return service_.resetStorage(error);
}

bool AppController::loadOrCreate(const std::string& defaultWorkspacePath,
                                 std::string& error) {
    const bool ok = service_.loadOrCreate(defaultWorkspacePath, error);
    if (ok) emit(AppEventType::PersonaListChanged);
    return ok;
}

bool AppController::save(std::string& error) const { return service_.save(error); }

bool AppController::setActivePersona(const std::string& id) {
    if (!service_.setActivePersona(id)) return false;
    emit(AppEventType::PersonaChanged);
    return true;
}

bool AppController::setActiveWorkspace(const std::string& id) {
    if (!service_.setActiveWorkspace(id)) return false;
    emit(AppEventType::WorkspaceChanged, id);
    return true;
}

bool AppController::addWorkspace(const std::string& name, const std::string& path,
                                 std::string& error) {
    if (!service_.addWorkspace(name, path, error)) return false;
    emit(AppEventType::WorkspaceListChanged);
    return true;
}

bool AppController::addRemoteWorkspace(const std::string& name,
                                       const std::string& hostId,
                                       const std::string& remoteRoot,
                                       std::string& error) {
    if (!service_.addRemoteWorkspace(name, hostId, remoteRoot, error)) return false;
    emit(AppEventType::WorkspaceListChanged);
    return true;
}

bool AppController::removeWorkspace(const std::string& id, std::string& error) {
    if (!service_.removeWorkspace(id, error)) return false;
    sessions_.removeWorkspace(service_.activePersonaId(), id);
    emit(AppEventType::WorkspaceListChanged, id);
    return true;
}

bool AppController::renameWorkspace(const std::string& id, const std::string& name,
                                    std::string& error) {
    if (!service_.renameWorkspace(id, name, error)) return false;
    emit(AppEventType::WorkspaceListChanged, id);
    return true;
}

bool AppController::createCustom(const std::string& name,
                                 const std::string& workspacePath,
                                 std::string& id, std::string& error) {
    if (!service_.createCustom(name, workspacePath, id, error)) return false;
    emit(AppEventType::PersonaListChanged);
    return true;
}

bool AppController::createFromPreset(const PersonaPreset& preset,
                                     const std::string& workspacePath,
                                     std::string& id, std::string& error) {
    if (!service_.createFromPreset(preset, workspacePath, id, error)) return false;
    emit(AppEventType::PersonaListChanged);
    return true;
}

bool AppController::movePersona(const std::string& id, int delta,
                                std::string& error) {
    if (!service_.movePersona(id, delta, error)) return false;
    emit(AppEventType::PersonaListChanged);
    return true;
}

bool AppController::moveWorkspace(const std::string& id, int delta,
                                  std::string& error) {
    if (!service_.moveWorkspace(id, delta, error)) return false;
    emit(AppEventType::WorkspaceListChanged, id);
    return true;
}

bool AppController::deletePersona(const std::string& id, std::string& error) {
    if (!service_.deletePersona(id, error)) return false;
    sessions_.removePersona(id);
    emit(AppEventType::PersonaListChanged);
    return true;
}

bool AppController::duplicatePersona(const std::string& id, std::string& newId,
                                     std::string& error) {
    if (!service_.duplicatePersona(id, newId, error)) return false;
    emit(AppEventType::PersonaListChanged);
    return true;
}

bool AppController::importPersona(const domain::Persona& persona, std::string& newId,
                                  std::string& error) {
    if (!service_.importPersona(persona, newId, error)) return false;
    emit(AppEventType::PersonaListChanged);
    return true;
}

bool AppController::resetDefaultPersona(const std::string& workspacePath,
                                        std::string& error) {
    if (!service_.resetDefaultPersona(workspacePath, error)) return false;
    emit(AppEventType::PersonaChanged);
    return true;
}

bool AppController::updateActivePersona(const domain::Persona& persona,
                                        std::string& error) {
    if (!service_.updateActivePersona(persona, error)) return false;
    emit(AppEventType::PersonaChanged);
    return true;
}

void AppController::touchSession(const std::string& workspaceId,
                                 const std::string& sessionId) {
    service_.touchSession(workspaceId, sessionId);
    emit(AppEventType::SessionChanged, workspaceId, sessionId);
}

bool AppController::isSessionPinned(const std::string& sessionId) const {
    return service_.isSessionPinned(sessionId);
}

bool AppController::toggleSessionPin(const std::string& sessionId, bool& pinned,
                                     std::string& error) {
    if (!service_.toggleSessionPin(sessionId, pinned, error)) return false;
    emit(AppEventType::SessionListChanged, {}, sessionId);
    return true;
}

bool AppController::pinSession(const std::string& personaId,
                               const std::string& sessionId, std::string& error) {
    if (!service_.pinSession(personaId, sessionId, error)) return false;
    emit(AppEventType::SessionListChanged, {}, sessionId);
    return true;
}

bool AppController::unpinSession(const std::string& sessionId,
                                 std::string& error) {
    if (!service_.unpinSession(sessionId, error)) return false;
    emit(AppEventType::SessionListChanged, {}, sessionId);
    return true;
}

bool AppController::createSession(const std::string& model,
                                  const std::string& workspaceId,
                                  const std::string& workspacePath,
                                  domain::Session& session, std::string& error) {
    if (!sessions_.create(model, service_.activePersonaId(), workspaceId,
                          workspacePath, session, error)) {
        return false;
    }
    service_.touchSession(workspaceId, session.uuid);
    std::string saveError;
    service_.save(saveError);
    emit(AppEventType::SessionListChanged, workspaceId, session.uuid);
    return true;
}

std::vector<domain::Session> AppController::listSessions() const {
    return sessions_.list(service_.activePersonaId());
}

std::vector<domain::Session> AppController::listAllSessions() const {
    return sessions_.list();
}

std::vector<domain::Session> AppController::searchSessions(const std::string& query,
                                                           size_t limit) const {
    std::vector<domain::Session> matches = sessions_.search(query, limit);
    const std::string personaId = service_.activePersonaId();
    matches.erase(std::remove_if(matches.begin(), matches.end(),
                                 [&](const domain::Session& session) {
                                     return session.personaId != personaId;
                                 }),
                  matches.end());
    return matches;
}

bool AppController::appendMessage(const domain::Session& session,
                                  const domain::Message& message, std::string& error) {
    return sessions_.appendMessage(session, message, error);
}

bool AppController::appendCompact(const domain::Session& session,
                                  const std::string& summary,
                                  const std::vector<domain::Message>& tail,
                                  const domain::CompactInfo& info, std::string& error) {
    return sessions_.appendCompact(session, summary, tail, info, error);
}

bool AppController::setTitle(const domain::Session& session,
                             const std::string& title, std::string& error) {
    return sessions_.setTitle(session, title, error);
}

bool AppController::saveSessionState(const domain::Session& session,
                                     std::string& error) {
    return sessions_.saveState(session, error);
}

bool AppController::loadSession(const domain::Session& session,
                                std::vector<domain::Message>& messages,
                                std::string& error) const {
    return sessions_.load(session, messages, error);
}

bool AppController::removeSession(const domain::Session& session) {
    const bool ok = sessions_.remove(session);
    if (ok) emit(AppEventType::SessionListChanged, session.workspaceId, session.uuid);
    return ok;
}

bool AppController::removeWorkspaceSessions(const std::string& workspaceId) {
    return sessions_.removeWorkspace(service_.activePersonaId(), workspaceId);
}

bool AppController::removePersonaSessions(const std::string& personaId) {
    return sessions_.removePersona(personaId);
}

AppSnapshot AppController::snapshot() const {
    AppSnapshot snapshot;
    snapshot.activePersonaId = service_.activePersonaId();
    const domain::Workspace* activeWorkspace = service_.activeWorkspace();
    if (activeWorkspace != nullptr) {
        snapshot.activeWorkspaceId = activeWorkspace->id;
        snapshot.activeWorkspacePath = activeWorkspace->path;
    }
    for (const auto& persona : service_.personas()) {
        PersonaSnapshot item;
        item.id = persona.id;
        item.name = persona.name;
        item.tagline = persona.tagline;
        item.avatar = persona.avatar;
        item.color = persona.color;
        item.active = persona.id == snapshot.activePersonaId;
        snapshot.personas.push_back(std::move(item));
    }
    if (const domain::Persona* persona = service_.activePersona();
        persona != nullptr) {
        for (const auto& workspace : persona->workspaces) {
            WorkspaceSnapshot item;
            item.id = workspace.id;
            item.name = workspace.name;
            item.path = workspace.path;
            item.active = workspace.id == snapshot.activeWorkspaceId;
            snapshot.workspaces.push_back(std::move(item));
        }
    }
    for (const auto& session : sessions_.list(snapshot.activePersonaId)) {
        SessionSnapshot item;
        item.uuid = session.uuid;
        item.title = session.title;
        item.personaId = session.personaId;
        item.workspaceId = session.workspaceId;
        item.workspacePath = session.workspace;
        item.created = session.created;
        snapshot.sessions.push_back(std::move(item));
    }
    return snapshot;
}

void AppController::emit(AppEventType type, const std::string& workspaceId,
                         const std::string& sessionId) const {
    if (!eventSink_) return;
    AppEvent event;
    event.type = type;
    event.personaId = service_.activePersonaId();
    event.workspaceId = workspaceId;
    event.sessionId = sessionId;
    eventSink_(event);
}

}  // namespace application
