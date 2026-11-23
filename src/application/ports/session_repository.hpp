#pragma once

#include <string>
#include <vector>

#include "domain/chat.hpp"
#include "domain/session.hpp"

namespace application {

class SessionRepository {
public:
    virtual ~SessionRepository() = default;

    virtual bool create(const std::string& model, const std::string& personaId,
                        const std::string& workspaceId, const std::string& workspace,
                        domain::Session& session, std::string& error) = 0;
    virtual bool appendMessage(const domain::Session& session,
                               const domain::Message& message, std::string& error) = 0;
    virtual bool appendCompact(const domain::Session& session, const std::string& summary,
                               const std::vector<domain::Message>& tail,
                               const domain::CompactInfo& info, std::string& error) = 0;
    virtual bool setTitle(const domain::Session& session, const std::string& title,
                          std::string& error) = 0;
    virtual bool saveState(const domain::Session& session, std::string& error) = 0;
    virtual std::vector<domain::Session> list(
        const std::string& personaId = std::string()) const = 0;
    virtual std::vector<domain::Session> search(const std::string& query,
                                                size_t limit = 100) const = 0;
    virtual bool load(const domain::Session& session,
                      std::vector<domain::Message>& messages,
                      std::string& error) const = 0;
    virtual bool remove(const domain::Session& session) const = 0;
    virtual bool removeWorkspace(const std::string& personaId,
                                 const std::string& workspaceId) const = 0;
    virtual bool removePersona(const std::string& personaId) const = 0;
    virtual bool reset(std::string& error) const = 0;
};

}  // namespace application
