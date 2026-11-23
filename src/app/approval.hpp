#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>

namespace app {

enum class ApprovalDecision { AllowOnce, AllowSession, Deny };

struct ApprovalRequest {
    uint64_t id = 0;
    std::string tool;
    std::string detail;
};

class ApprovalBroker {
public:
    using Notify = std::function<void(const ApprovalRequest&)>;

    explicit ApprovalBroker(Notify notify);
    ApprovalBroker(const ApprovalBroker&) = delete;
    ApprovalBroker& operator=(const ApprovalBroker&) = delete;

    ApprovalDecision request(const std::string& tool, const std::string& detail,
                             std::atomic<bool>& cancelled);
    bool respond(uint64_t id, ApprovalDecision decision);
    void cancelPending();
    void clearSessionApprovals();

private:
    std::mutex mutex_;
    std::condition_variable condition_;
    Notify notify_;
    uint64_t nextId_ = 1;
    uint64_t pendingId_ = 0;
    bool pending_ = false;
    ApprovalDecision decision_ = ApprovalDecision::Deny;
    std::set<std::string> approvedForSession_;
};

}  // namespace app
