#include "app/approval.hpp"

#include <chrono>
#include <utility>

namespace app {

ApprovalBroker::ApprovalBroker(Notify notify) : notify_(std::move(notify)) {}

ApprovalDecision ApprovalBroker::request(const std::string& tool, const std::string& detail,
                                         std::atomic<bool>& cancelled) {
    Notify notify;
    ApprovalRequest request;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (approvedForSession_.count(tool) != 0) return ApprovalDecision::AllowOnce;
        pendingId_ = nextId_++;
        pending_ = true;
        decision_ = ApprovalDecision::Deny;
        notify = notify_;
        request = ApprovalRequest{pendingId_, tool, detail};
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
        approvedForSession_.insert(tool);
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
