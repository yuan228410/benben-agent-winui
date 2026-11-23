#include <atomic>
#include <iostream>
#include <string>

#include "agent/ssh.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

int testConfiguration() {
    agent::SshHostConfig config;
    config.host.id = "test-host";
    config.host.name = "Test";
    config.host.host = "127.0.0.1";
    config.host.port = 2222;
    config.host.user = "tester";
    config.host.auth = "password";
    config.password = "secret";

    agent::SshManager manager;
    manager.configure({config});
    const auto hosts = manager.hosts();
    CHECK(hosts.size() == 1);
    CHECK(hosts[0].id == "test-host");
    CHECK(hosts[0].port == 2222);
    CHECK(hosts[0].auth == "password");
    CHECK(hosts[0].authOrder.size() == 4);
    CHECK(hosts[0].authOrder[0] == "password");
    CHECK(manager.connections().empty());
    CHECK(manager.keyboardCache("test-host").empty());
    manager.setKeyboardCache("test-host", {{"verification code", "123456"}});
    CHECK(manager.keyboardCache("test-host").size() == 1);

    agent::SshHostConfig jumpTarget = config;
    jumpTarget.host.id = "jump-target";
    jumpTarget.host.jumpHostIds = {"missing-jump"};
    manager.configure({config, jumpTarget});
    std::string jumpError;
    CHECK(!manager.connect("jump-target", jumpError));
    CHECK(jumpError.find("unknown jump host") != std::string::npos);

    int notifications = 0;
    manager.setConnectionObserver([&notifications]() { ++notifications; });
    std::string disconnectError;
    CHECK(manager.disconnectHost("missing-host", disconnectError));
    CHECK(disconnectError.empty());
    manager.disconnect();
    CHECK(notifications > 0);
    manager.setConnectionObserver({});

    std::string error;
    int exitCode = -1;
    std::atomic<bool> cancelled{false};
    std::string output;
    CHECK(!manager.exec("missing-host", "echo test", 1, cancelled, {}, output, exitCode,
                        error));
    CHECK(error == "unknown SSH host");
    CHECK(exitCode == -1);

    std::string connectError;
    CHECK(!manager.connect("missing-host", connectError));
    CHECK(!manager.connected());
    manager.disconnect();

    const agent::SshTestResult missing = manager.test("missing-host");
    CHECK(!missing.connected);
    CHECK(missing.error == "unknown SSH host");

    manager.shutdown();
    CHECK(manager.hosts().empty());
    return 0;
}

}  // namespace

int main() {
    if (testConfiguration() != 0) return 1;
    std::cout << "ssh tests passed\n";
    return 0;
}
