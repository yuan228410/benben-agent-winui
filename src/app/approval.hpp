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
    // Scope remembered by "allow for this session". Empty means the whole
    // tool; otherwise it narrows the grant (for example a host or a command).
    std::string scope;
    // Human readable description of what "allow for this session" covers.
    std::string scopeLabel;
};

class ApprovalBroker {
public:
    using Notify = std::function<void(const ApprovalRequest&)>;

    explicit ApprovalBroker(Notify notify);
    ApprovalBroker(const ApprovalBroker&) = delete;
    ApprovalBroker& operator=(const ApprovalBroker&) = delete;

    ApprovalDecision request(const std::string& tool, const std::string& detail,
                             std::atomic<bool>& cancelled);
    ApprovalDecision request(const std::string& tool, const std::string& detail,
                             const std::string& scope,
                             const std::string& scopeLabel,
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
