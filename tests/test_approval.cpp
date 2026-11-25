#include <atomic>
#include <iostream>
#include <string>

#include "app/approval.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

}  // namespace

int main() {
    // A session grant for one scope must not cover another scope of the same
    // tool, and an empty scope keeps the whole-tool behaviour.
    app::ApprovalBroker* brokerPtr = nullptr;
    std::atomic<int> prompts{0};
    app::ApprovalBroker broker([&prompts, &brokerPtr](const app::ApprovalRequest& request) {
        ++prompts;
        if (brokerPtr != nullptr) {
            brokerPtr->respond(request.id, app::ApprovalDecision::AllowSession);
        }
    });
    brokerPtr = &broker;
    std::atomic<bool> cancelled{false};

    // First request for the git scope asks and is remembered.
    const app::ApprovalDecision first =
        broker.request("run_command", "detail", "run_command:git", "git 命令",
                       cancelled);
    CHECK(first == app::ApprovalDecision::AllowSession);
    CHECK(prompts.load() == 1);

    // Same scope: allowed without asking again.
    const app::ApprovalDecision second =
        broker.request("run_command", "detail", "run_command:git", "git 命令",
                       cancelled);
    CHECK(second == app::ApprovalDecision::AllowOnce);
    CHECK(prompts.load() == 1);

    // A different scope of the same tool must ask again.
    const app::ApprovalDecision third =
        broker.request("run_command", "detail", "run_command:rm", "rm 命令",
                       cancelled);
    CHECK(third == app::ApprovalDecision::AllowSession);
    CHECK(prompts.load() == 2);

    // The scope label reaches the notification so the UI can explain the grant.
    std::string scopeLabel;
    std::string seenTool;
    app::ApprovalBroker* labelPtr = nullptr;
    app::ApprovalBroker labelled(
        [&](const app::ApprovalRequest& request) {
            scopeLabel = request.scopeLabel;
            seenTool = request.tool;
            if (labelPtr != nullptr) {
                labelPtr->respond(request.id, app::ApprovalDecision::Deny);
            }
        });
    labelPtr = &labelled;
    labelled.request("run_command", "detail", "run_command:git", "git 命令", cancelled);
    CHECK(seenTool == "run_command");
    CHECK(scopeLabel == "git 命令");

    // Clearing the session grants forgets every scope.
    broker.clearSessionApprovals();
    broker.request("run_command", "detail", "run_command:git", "git 命令", cancelled);
    CHECK(prompts.load() == 3);

    // An empty scope behaves like the original whole-tool grant.
    app::ApprovalBroker* emptyPtr = nullptr;
    std::atomic<int> emptyPrompts{0};
    app::ApprovalBroker emptyBroker([&emptyPrompts, &emptyPtr](
                                         const app::ApprovalRequest& request) {
        ++emptyPrompts;
        if (emptyPtr != nullptr) {
            emptyPtr->respond(request.id, app::ApprovalDecision::AllowSession);
        }
    });
    emptyPtr = &emptyBroker;
    emptyBroker.request("write_file", "detail", "", "", cancelled);
    CHECK(emptyPrompts.load() == 1);
    emptyBroker.request("write_file", "detail", "", "", cancelled);
    CHECK(emptyPrompts.load() == 1);

    std::cout << "approval tests passed\n";
    return 0;
}
