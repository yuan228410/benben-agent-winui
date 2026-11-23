#pragma once

#include <string>
#include <vector>

#include "application/persona_defaults.hpp"
#include "application/ports/persona_repository.hpp"
#include "domain/persona.hpp"

namespace application {

domain::PersonaToolPolicy composeTaskToolPolicy(
    const domain::PersonaToolPolicy& base,
    const std::vector<std::string>& taskAllowedTools);

class PersonaService {
public:
    explicit PersonaService(PersonaRepository& repository);

    bool loadOrCreate(const std::string& defaultWorkspacePath, std::string& error);
    bool save(std::string& error) const;
    const std::wstring& personaPath() const { return repository_.path(); }
    bool resetStorage(std::string& error) const { return repository_.reset(error); }

    const std::vector<domain::Persona>& personas() const { return catalog_.personas; }
    const std::string& activePersonaId() const { return catalog_.activePersonaId; }
    const domain::Persona* activePersona() const;
    domain::Persona* activePersona();

    const domain::Persona* findPersona(const std::string& id) const;
    const domain::Workspace* activeWorkspace() const;
    domain::Workspace* activeWorkspace();
    std::string activeWorkspacePath() const;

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

private:
    domain::Persona& ensureDefault(const std::string& workspacePath);
    void normalize(domain::Persona& persona) const;

    PersonaRepository& repository_;
    domain::PersonaCatalog catalog_;
};

}  // namespace application
