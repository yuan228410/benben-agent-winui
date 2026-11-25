#include "app/approval.hpp"

#include <chrono>
#include <utility>

namespace app {

ApprovalBroker::ApprovalBroker(Notify notify) : notify_(std::move(notify)) {}

ApprovalDecision ApprovalBroker::request(const std::string& tool, const std::string& detail,
                                         std::atomic<bool>& cancelled) {
    return request(tool, detail, {}, {}, cancelled);
}

ApprovalDecision ApprovalBroker::request(const std::string& tool, const std::string& detail,
                                         const std::string& scope,
                                         const std::string& scopeLabel,
                                         std::atomic<bool>& cancelled) {
    Notify notify;
    ApprovalRequest request;
    std::string grantKey;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        grantKey = scope.empty() ? tool : tool + "\n" + scope;
        if (approvedForSession_.count(grantKey) != 0) return ApprovalDecision::AllowOnce;
        pendingId_ = nextId_++;
        pending_ = true;
        decision_ = ApprovalDecision::Deny;
        notify = notify_;
        request = ApprovalRequest{pendingId_, tool, detail, scope, scopeLabel};
    }
    if (notify) notify(request);

    std::unique_lock<std::mutex> lock(mutex_);
    condition_.wait_for(lock, std::chrono::minutes(15), [&] {
        return !pending_ || cancelled.load();
    });
    if (cancelled.load() || pending_) {
        pending_ = false;
        pendingId_ = 0;
        return ApprovalDecision::Deny;
    }
    const ApprovalDecision decision = decision_;
    if (decision == ApprovalDecision::AllowSession) {
        approvedForSession_.insert(grantKey);
    }
    pendingId_ = 0;
    return decision;
}

bool ApprovalBroker::respond(uint64_t id, ApprovalDecision decision) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_ || pendingId_ != id) return false;
    decision_ = decision;
    pending_ = false;
    condition_.notify_all();
    return true;
}

void ApprovalBroker::cancelPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_) return;
    pending_ = false;
    pendingId_ = 0;
    condition_.notify_all();
}

void ApprovalBroker::clearSessionApprovals() {
    std::lock_guard<std::mutex> lock(mutex_);
    approvedForSession_.clear();
}

}  // namespace app
