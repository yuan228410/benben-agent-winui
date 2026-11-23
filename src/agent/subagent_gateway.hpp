#pragma once

#include <atomic>
#include <string>
#include <vector>

#include "domain/subagent.hpp"

namespace agent {

class SubagentGateway {
public:
    virtual ~SubagentGateway() = default;

    virtual bool available() const = 0;
    virtual bool delegateAvailable() const { return available(); }
    virtual bool visionAvailable() const { return false; }
    virtual bool inspectImage(const domain::ImageInspectRequest& request,
                              const domain::SubagentParentContext& parent,
                              std::atomic<bool>* cancelled, std::string& report,
                              std::string& error) {
        (void)request;
        (void)parent;
        (void)cancelled;
        report.clear();
        error = "vision is unavailable";
        return false;
    }
    virtual std::string delegate(const domain::SubagentRequest& request,
                                 const domain::SubagentParentContext& parent,
                                 std::string& error) = 0;
    virtual bool wait(const std::string& sessionId,
                      const std::vector<std::string>& ids, int timeoutSeconds,
                      std::vector<domain::SubagentSnapshot>& snapshots,
                      std::string& error) = 0;
    virtual std::vector<domain::SubagentSnapshot> list(
        const std::string& sessionId) const = 0;
    virtual bool hasUnconsumed(const std::string& sessionId) const = 0;
    virtual bool cancel(const std::string& id, std::string& error) = 0;
};

}  // namespace agent
