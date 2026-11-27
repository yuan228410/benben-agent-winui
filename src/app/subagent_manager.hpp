#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "agent/ssh.hpp"
#include "agent/subagent_gateway.hpp"
#include "api/http.hpp"
#include "domain/subagent.hpp"
#include "storage/subagent_store.hpp"

namespace app {

class SubagentManager final : public agent::SubagentGateway {
public:
    using UpdateCallback = std::function<void(const domain::SubagentSnapshot&)>;

    SubagentManager(std::wstring settingsDirectory, agent::SshManager* ssh,
                    api::HttpTransportFactory& transportFactory,
                    UpdateCallback callback);
    ~SubagentManager() override;
    SubagentManager(const SubagentManager&) = delete;
    SubagentManager& operator=(const SubagentManager&) = delete;

    const domain::SubagentConfig& config() const { return config_; }
    std::string configPath() const;
    std::string configJson() const;
    bool setConfig(const domain::SubagentConfig& config, std::string& error);
    bool applyConfigJson(const std::string& text, std::string& error);
    bool enableRecommended(std::string& error);
    bool reload(std::string& error);
    bool clearCompleted(const std::string& sessionId);
    void cancelSession(const std::string& sessionId);
    void shutdown();

    bool available() const override;
    bool delegateAvailable() const override;
    bool visionAvailable() const override;
    bool inspectImage(const domain::ImageInspectRequest& request,
                      const domain::SubagentParentContext& parent,
                      std::atomic<bool>* cancelled, std::string& report,
                      std::string& error) override;
    std::string delegate(const domain::SubagentRequest& request,
                         const domain::SubagentParentContext& parent,
                         std::string& error) override;
    bool wait(const std::string& sessionId, const std::vector<std::string>& ids,
              int timeoutSeconds, std::vector<domain::SubagentSnapshot>& snapshots,
              std::string& error) override;
    std::vector<domain::SubagentSnapshot> list(
        const std::string& sessionId) const override;
    bool hasUnconsumed(const std::string& sessionId) const override;
    bool cancel(const std::string& id, std::string& error) override;

private:
    struct Task;
    using TaskPtr = std::shared_ptr<Task>;

    void refreshTools();
    void startQueuedLocked();
    void worker(TaskPtr task);
    void publish(const TaskPtr& task);
    void finishLocked(const TaskPtr& task, domain::SubagentStatus status,
                      const std::string& error);
    void cancelAllAndJoin();
    void trimConsumedLocked();
    bool loadConfig(std::string& error);

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    storage::SubagentStore store_;
    domain::SubagentConfig config_;
    agent::SshManager* ssh_ = nullptr;
    api::HttpTransportFactory& transportFactory_;
    UpdateCallback callback_;
    std::vector<TaskPtr> tasks_;
    int active_ = 0;
    int nextId_ = 1;
    bool shuttingDown_ = false;
    bool reconfiguring_ = false;
};

}  // namespace app
