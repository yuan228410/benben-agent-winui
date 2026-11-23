#pragma once

#include <string>
#include <vector>

#include "application/ports/session_repository.hpp"
#include "domain/chat.hpp"
#include "domain/session.hpp"

namespace storage {

using SessionMeta = domain::Session;

class SessionStore : public application::SessionRepository {
public:
    explicit SessionStore(std::wstring directory = {});

    const std::wstring& directory() const { return directory_; }

    bool create(const std::string& model, const std::string& personaId,
                const std::string& workspaceId, const std::string& workspace,
                SessionMeta& meta, std::string& error) override;
    bool appendMessage(const SessionMeta& meta, const domain::Message& message,
                       std::string& error) override;
    bool appendCompact(const SessionMeta& meta, const std::string& summary,
                       const std::vector<domain::Message>& tail,
                       const domain::CompactInfo& info, std::string& error) override;
    bool setTitle(const SessionMeta& meta, const std::string& title,
                  std::string& error) override;
    bool saveState(const SessionMeta& meta, std::string& error) override;
    std::vector<SessionMeta> list(
        const std::string& personaId = std::string()) const override;
    std::vector<SessionMeta> search(const std::string& query,
                                    size_t limit = 100) const override;
    bool load(const SessionMeta& meta, std::vector<domain::Message>& messages,
              std::string& error) const override;
    bool remove(const SessionMeta& meta) const override;
    bool removeWorkspace(const std::string& personaId,
                         const std::string& workspaceId) const override;
    bool removePersona(const std::string& personaId) const override;
    bool reset(std::string& error) const override;

private:
    std::wstring directory_;
};

}  // namespace storage
