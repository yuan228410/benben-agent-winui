#pragma once

#include <string>

namespace domain {

enum class ApprovalMode {
    Strict,
    Standard,
    FullAccess,
    Custom,
};

inline const char* approvalModeName(ApprovalMode mode) {
    switch (mode) {
        case ApprovalMode::Strict: return "strict";
        case ApprovalMode::FullAccess: return "full";
        case ApprovalMode::Custom: return "custom";
        default: return "standard";
    }
}

inline ApprovalMode parseApprovalMode(const std::string& value) {
    if (value == "strict") return ApprovalMode::Strict;
    if (value == "full" || value == "full_access" || value == "full-access") {
        return ApprovalMode::FullAccess;
    }
    if (value == "custom") return ApprovalMode::Custom;
    return ApprovalMode::Standard;
}

inline bool approvalRequired(ApprovalMode mode, bool toolNeedsApproval) {
    if (mode == ApprovalMode::Strict) return true;
    if (mode == ApprovalMode::FullAccess) return false;
    return toolNeedsApproval;
}

enum class TaskApprovalMode {
    Inherit,
    Strict,
    Standard,
    FullAccess,
};

inline const char* taskApprovalModeName(TaskApprovalMode mode) {
    switch (mode) {
        case TaskApprovalMode::Strict: return "strict";
        case TaskApprovalMode::Standard: return "standard";
        case TaskApprovalMode::FullAccess: return "full";
        default: return "inherit";
    }
}

inline TaskApprovalMode parseTaskApprovalMode(const std::string& value) {
    if (value == "strict") return TaskApprovalMode::Strict;
    if (value == "standard") return TaskApprovalMode::Standard;
    if (value == "full" || value == "full_access" || value == "full-access") {
        return TaskApprovalMode::FullAccess;
    }
    return TaskApprovalMode::Inherit;
}

inline ApprovalMode resolveTaskApprovalMode(TaskApprovalMode taskMode,
                                            ApprovalMode globalMode) {
    switch (taskMode) {
        case TaskApprovalMode::Strict: return ApprovalMode::Strict;
        case TaskApprovalMode::Standard: return ApprovalMode::Standard;
        case TaskApprovalMode::FullAccess: return ApprovalMode::FullAccess;
        default: return globalMode;
    }
}

}  // namespace domain
