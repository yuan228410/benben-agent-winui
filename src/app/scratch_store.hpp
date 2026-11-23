#pragma once

#include <set>
#include <string>
#include <vector>

namespace app {

class ScratchStore {
public:
    explicit ScratchStore(std::wstring root = {});

    const std::wstring& root() const { return root_; }
    std::string sessionDir(const std::string& sessionId) const;
    std::string scheduledDir(const std::string& taskId) const;

    bool removeSession(const std::string& sessionId, std::string& error) const;
    void removeSessions(const std::vector<std::string>& sessionIds) const;

    void cleanupOrphanSessions(const std::set<std::string>& knownSessionIds) const;
    void cleanupScheduled(const std::set<std::string>& knownTaskIds,
                          int maxAgeDays, bool removeUnknown) const;

    static bool validSessionId(const std::string& value);
    static bool validTaskId(const std::string& value);

private:
    bool removeDirectory(const std::wstring& path, std::string& error) const;
    std::wstring root_;
};

}  // namespace app
