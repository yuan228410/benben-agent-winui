#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "api/http.hpp"
#include "domain/approval.hpp"
#include "domain/chat.hpp"
#include "domain/persona.hpp"

namespace app {

struct ScheduledResult {
    std::string taskId;
    std::string title;
    std::string sessionUuid;
    std::string summary;
    std::string error;
    std::vector<std::string> usedTools;
    bool ok = false;
};

class ScheduledRunner {
public:
    using Callback = std::function<void(const ScheduledResult&)>;

    ScheduledRunner(api::HttpTransportFactory& transportFactory, Callback callback);
    ~ScheduledRunner();
    ScheduledRunner(const ScheduledRunner&) = delete;
    ScheduledRunner& operator=(const ScheduledRunner&) = delete;

    bool start(const std::string& taskId, const std::string& title,
               const std::string& prompt, domain::Connection connection,
               std::string workspace, bool stream, std::string systemPrompt,
               domain::PersonaToolPolicy toolPolicy, domain::ApprovalMode approvalMode,
               std::string personaId, std::string workspaceId, std::string& error);
    void cancel();
    void shutdown();
    bool running() const { return running_.load(); }

private:
    struct Job {
        std::string taskId;
        std::string title;
        std::string prompt;
        domain::Connection connection;
        std::string workspace;
        bool stream = true;
        std::string systemPrompt;
        domain::PersonaToolPolicy toolPolicy;
        domain::ApprovalMode approvalMode = domain::ApprovalMode::Standard;
        std::string personaId;
        std::string workspaceId;
    };

    void workerLoop();
    void run(Job job);

    api::HttpTransportFactory& transportFactory_;
    std::unique_ptr<api::HttpTransport> transport_;
    Callback callback_;
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<Job> queue_;
    bool stopping_ = false;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancelled_{false};
};

}  // namespace app
