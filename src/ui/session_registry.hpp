#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/agent_session_service.hpp"
#include "domain/chat.hpp"
#include "domain/session.hpp"
#include "ui/terminal.hpp"

namespace ui {

struct SessionRuntime {
    domain::Session meta;
    std::vector<domain::Message> messages;
    std::unique_ptr<app::AgentSessionService> service;
    bool waitingApproval = false;
    bool unread = false;
    bool failed = false;
    uint64_t approvalId = 0;
    std::string approvalTool;
    std::string approvalDetail;
    std::string streamingContent;
    std::string streamingThinking;
    std::unique_ptr<TerminalBuffer> remoteConsole;
    std::unordered_map<std::string, size_t> remoteToolBytes;
    std::unordered_map<std::string, int> remoteToolProgress;
    std::unordered_set<std::string> remoteStreamedTools;
    bool remoteConsoleFollow = true;
    bool remoteConsoleLastCr = false;
    bool remoteConsoleHasOutput = false;
    std::string lastError;
    int64_t totalTokens = 0;
    int64_t lastPromptTokens = 0;
    int64_t lastCompletionTokens = 0;
    int64_t lastCachedTokens = 0;
    int64_t contextTokens = 0;
    int64_t contextWindow = 0;
    int contextPercent = 0;
    int64_t basePromptTokens = -1;
    bool stickToBottom = true;
    int scrollY = 0;
    int maxScroll = 0;
    std::string draft;
    std::vector<std::string> pendingImages;
    std::vector<std::vector<uint8_t>> pendingImageBytes;
    std::vector<uint64_t> pendingImageKeys;
    int64_t messageTokens = -1;
};

class SessionRegistry {
public:
    using RuntimeMap =
        std::unordered_map<std::string, std::unique_ptr<SessionRuntime>>;
    using Initializer = std::function<void(SessionRuntime&)>;

    SessionRegistry() = default;
    SessionRegistry(const SessionRegistry&) = delete;
    SessionRegistry& operator=(const SessionRegistry&) = delete;

    SessionRuntime& ensure(const domain::Session& meta,
                           const Initializer& initializer = {}) {
        const auto found = runtimes_.find(meta.uuid);
        if (found != runtimes_.end()) {
            found->second->meta = meta;
            return *found->second;
        }
        auto runtime = std::make_unique<SessionRuntime>();
        runtime->meta = meta;
        if (initializer) initializer(*runtime);
        SessionRuntime& ref = *runtime;
        runtimes_[meta.uuid] = std::move(runtime);
        return ref;
    }

    SessionRuntime* find(const std::string& id) {
        const auto found = runtimes_.find(id);
        return found == runtimes_.end() ? nullptr : found->second.get();
    }

    SessionRuntime* active() {
        return activeId_.empty() ? nullptr : find(activeId_);
    }

    void setActive(const std::string& id) { activeId_ = id; }
    void clearActive() { activeId_.clear(); }
    const std::string& activeId() const { return activeId_; }

    void erase(const std::string& id) {
        if (activeId_ == id) activeId_.clear();
        runtimes_.erase(id);
    }

    void clear() {
        activeId_.clear();
        runtimes_.clear();
    }

    RuntimeMap& all() { return runtimes_; }
    const RuntimeMap& all() const { return runtimes_; }

    RuntimeMap::iterator begin() { return runtimes_.begin(); }
    RuntimeMap::iterator end() { return runtimes_.end(); }
    RuntimeMap::const_iterator begin() const { return runtimes_.begin(); }
    RuntimeMap::const_iterator end() const { return runtimes_.end(); }

private:
    RuntimeMap runtimes_;
    std::string activeId_;
};

}  // namespace ui
