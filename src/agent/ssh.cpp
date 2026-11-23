#include "agent/ssh.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <libssh2.h>
#include <libssh2_sftp.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

#include "core/log.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace agent {
namespace {

struct WinsockInit {
    WSADATA data{};
    bool ok = false;
    WinsockInit() { ok = ::WSAStartup(MAKEWORD(2, 2), &data) == 0; }
    ~WinsockInit() {
        if (ok) ::WSACleanup();
    }
};

WinsockInit& winsock() {
    static WinsockInit init;
    return init;
}

std::string base64(const unsigned char* data, size_t size) {
    static const char* alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    for (size_t i = 0; i < size; i += 3) {
        const unsigned value = static_cast<unsigned>(data[i]) << 16 |
                               (i + 1 < size ? static_cast<unsigned>(data[i + 1]) << 8
                                             : 0) |
                               (i + 2 < size ? static_cast<unsigned>(data[i + 2]) : 0);
        out.push_back(alphabet[(value >> 18) & 0x3F]);
        out.push_back(alphabet[(value >> 12) & 0x3F]);
        out.push_back(i + 1 < size ? alphabet[(value >> 6) & 0x3F] : '=');
        out.push_back(i + 2 < size ? alphabet[value & 0x3F] : '=');
    }
    return out;
}

int knownHostKeyType(int type) {
    switch (type) {
        case LIBSSH2_HOSTKEY_TYPE_RSA: return LIBSSH2_KNOWNHOST_KEY_SSHRSA;
        case LIBSSH2_HOSTKEY_TYPE_DSS: return LIBSSH2_KNOWNHOST_KEY_SSHDSS;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_256: return LIBSSH2_KNOWNHOST_KEY_ECDSA_256;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_384: return LIBSSH2_KNOWNHOST_KEY_ECDSA_384;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_521: return LIBSSH2_KNOWNHOST_KEY_ECDSA_521;
        case LIBSSH2_HOSTKEY_TYPE_ED25519: return LIBSSH2_KNOWNHOST_KEY_ED25519;
        default: return LIBSSH2_KNOWNHOST_KEY_UNKNOWN;
    }
}

std::string libssh2Error(LIBSSH2_SESSION* session, const char* fallback) {
    if (session == nullptr) return fallback;
    char* message = nullptr;
    int length = 0;
    const int code = ::libssh2_session_last_error(session, &message, &length, 0);
    if (message != nullptr && length > 0) {
        return std::string(message, static_cast<size_t>(length)) + " (" +
               std::to_string(code) + ")";
    }
    return fallback;
}

std::string fingerprintOf(LIBSSH2_SESSION* session, int& keyType, std::string& key,
                          std::string& error) {
    size_t keyLength = 0;
    keyType = 0;
    const char* hostKey = ::libssh2_session_hostkey(session, &keyLength, &keyType);
    if (hostKey == nullptr || keyLength == 0) {
        error = libssh2Error(session, "cannot read host key");
        return {};
    }
    key.assign(hostKey, keyLength);
    const char* digest = ::libssh2_hostkey_hash(session, LIBSSH2_HOSTKEY_HASH_SHA256);
    if (digest == nullptr) {
        error = libssh2Error(session, "cannot hash host key");
        return {};
    }
    return "SHA256:" + base64(reinterpret_cast<const unsigned char*>(digest), 32);
}

struct AuthPromptState {
    std::string hostId;
    std::string hostName;
    SshPromptHandler handler;
    std::vector<std::pair<std::string, std::string>> cache;
    std::vector<std::pair<std::string, std::string>> pending;
};

struct Connection {
    SOCKET socket = INVALID_SOCKET;
    LIBSSH2_SESSION* session = nullptr;
    std::shared_ptr<AuthPromptState> auth;

    ~Connection() {
        if (session != nullptr) {
            ::libssh2_session_disconnect(session, "bye");
            ::libssh2_session_free(session);
            session = nullptr;
        }
        if (socket != INVALID_SOCKET) {
            ::closesocket(socket);
            socket = INVALID_SOCKET;
        }
    }
};

struct SftpGuard {
    LIBSSH2_SFTP* sftp = nullptr;
    ~SftpGuard() {
        if (sftp != nullptr) {
            ::libssh2_sftp_shutdown(sftp);
            sftp = nullptr;
        }
    }
};

bool connectTcp(const std::string& host, int port, SOCKET& out, std::string& error) {
    if (!winsock().ok) {
        error = "Winsock initialization failed";
        return false;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* result = nullptr;
    const std::string service = std::to_string(port);
    const int lookup = ::getaddrinfo(host.c_str(), service.c_str(), &hints, &result);
    if (lookup != 0) {
        error = "cannot resolve host: " + std::to_string(lookup);
        return false;
    }
    SOCKET connected = INVALID_SOCKET;
    for (addrinfo* entry = result; entry != nullptr; entry = entry->ai_next) {
        SOCKET socket = ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (socket == INVALID_SOCKET) continue;
        u_long nonBlocking = 1;
        ::ioctlsocket(socket, FIONBIO, &nonBlocking);
        const int rc = ::connect(socket, entry->ai_addr, static_cast<int>(entry->ai_addrlen));
        bool ok = rc == 0;
        if (!ok && ::WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(socket, &writable);
            timeval timeout{10, 0};
            const int selected = ::select(0, nullptr, &writable, nullptr, &timeout);
            if (selected > 0) {
                int socketError = 0;
                int length = sizeof(socketError);
                if (::getsockopt(socket, SOL_SOCKET, SO_ERROR,
                                 reinterpret_cast<char*>(&socketError), &length) == 0 &&
                    socketError == 0) {
                    ok = true;
                }
            }
        }
        u_long blocking = 0;
        ::ioctlsocket(socket, FIONBIO, &blocking);
        if (ok) {
            connected = socket;
            break;
        }
        ::closesocket(socket);
    }
    ::freeaddrinfo(result);
    if (connected == INVALID_SOCKET) {
        error = "cannot connect to " + host + ":" + std::to_string(port);
        return false;
    }
    out = connected;
    return true;
}

bool readFileBytes(const std::string& path, std::string& bytes, std::string& error) {
    std::ifstream input(std::filesystem::path(core::toWide(path)), std::ios::binary);
    if (!input) {
        error = "cannot open private key";
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    bytes = buffer.str();
    if (bytes.empty()) {
        error = "private key is empty";
        return false;
    }
    return true;
}

int waitSocket(LIBSSH2_SESSION* session, SOCKET socket, int milliseconds) {
    int directions = ::libssh2_session_block_directions(session);
    fd_set readSet;
    fd_set writeSet;
    FD_ZERO(&readSet);
    FD_ZERO(&writeSet);
    if ((directions & LIBSSH2_SESSION_BLOCK_INBOUND) != 0) FD_SET(socket, &readSet);
    if ((directions & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0) FD_SET(socket, &writeSet);
    timeval timeout{milliseconds / 1000, (milliseconds % 1000) * 1000};
    return ::select(0, &readSet, &writeSet, nullptr, &timeout);
}

struct Tunnel {
    std::shared_ptr<Connection> jump;
    LIBSSH2_CHANNEL* channel = nullptr;
    SOCKET listener = INVALID_SOCKET;
    SOCKET accepted = INVALID_SOCKET;
    int localPort = 0;
    std::thread worker;
    std::atomic<bool> stop{false};

    ~Tunnel() { stopTunnel(); }

    void stopTunnel() {
        stop.store(true);
        if (worker.joinable()) worker.join();
        if (listener != INVALID_SOCKET) {
            ::closesocket(listener);
            listener = INVALID_SOCKET;
        }
        if (accepted != INVALID_SOCKET) {
            ::closesocket(accepted);
            accepted = INVALID_SOCKET;
        }
        if (channel != nullptr && jump != nullptr && jump->session != nullptr) {
            ::libssh2_channel_close(channel);
            ::libssh2_channel_free(channel);
            channel = nullptr;
        }
    }
};

std::string knownHostsPath() {
    return core::toUtf8(core::joinPath(core::appDataDir(), L"known_hosts"));
}

std::vector<std::string> defaultAuthOrder(const domain::SshHost& host) {
    if (host.auth == "privatekey") {
        return {"publickey", "agent", "keyboard-interactive", "password"};
    }
    return {"password", "publickey", "agent", "keyboard-interactive"};
}

bool containsMethod(const std::string& list, const std::string& method) {
    if (list.empty()) return true;
    return list.find(method) != std::string::npos;
}

bool parseStatSize(const std::string& stat, uint64_t& size) {
    const std::string key = "size: ";
    const size_t position = stat.find(key);
    if (position == std::string::npos) return false;
    const size_t start = position + key.size();
    const size_t end = stat.find_first_of("\r\n", start);
    try {
        size = std::stoull(stat.substr(start, end == std::string::npos
                                                 ? std::string::npos
                                                 : end - start));
    } catch (...) {
        return false;
    }
    return true;
}

std::string joinRemotePath(const std::string& base, const std::string& name) {
    if (base.empty() || base == ".") return name;
    if (base.back() == '/') return base + name;
    return base + "/" + name;
}

std::vector<std::string> defaultPrivateKeyPaths() {
    std::string home;
    if (const char* value = std::getenv("USERPROFILE")) home = value;
    if (home.empty()) {
        if (const char* value = std::getenv("HOME")) home = value;
    }
    if (home.empty()) return {};
    const std::filesystem::path base =
        std::filesystem::path(core::toWide(home)) / L".ssh";
    std::vector<std::string> paths;
    for (const wchar_t* name : {L"id_ed25519", L"id_ecdsa", L"id_rsa"}) {
        const std::filesystem::path candidate = base / name;
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            paths.push_back(core::toUtf8(candidate.wstring()));
        }
    }
    return paths;
}

void keyboardResponse(const char* name, int nameLen, const char* instruction,
                      int instructionLen, int promptCount,
                      const LIBSSH2_USERAUTH_KBDINT_PROMPT* prompts,
                      LIBSSH2_USERAUTH_KBDINT_RESPONSE* responses, void** abstract) {
    (void)name;
    (void)nameLen;
    (void)instructionLen;
    if (abstract == nullptr || *abstract == nullptr || responses == nullptr) return;
    auto* state = static_cast<AuthPromptState*>(*abstract);
    if (state == nullptr || promptCount <= 0) return;

    std::vector<std::string> texts;
    std::vector<std::string> collected;
    std::vector<bool> echo;
    texts.reserve(static_cast<size_t>(promptCount));
    collected.reserve(static_cast<size_t>(promptCount));
    echo.reserve(static_cast<size_t>(promptCount));
    bool allCached = true;
    for (int i = 0; i < promptCount; ++i) {
        const std::string text =
            prompts[i].text == nullptr
                ? std::string()
                : std::string(reinterpret_cast<const char*>(prompts[i].text),
                              prompts[i].length);
        texts.push_back(text);
        echo.push_back(prompts[i].echo != 0);
        std::string cached;
        for (const auto& item : state->cache) {
            if (item.first == text) {
                cached = item.second;
                break;
            }
        }
        if (cached.empty()) allCached = false;
        collected.push_back(std::move(cached));
    }

    if (!allCached) {
        if (!state->handler) return;
        SshPrompt prompt;
        prompt.kind = SshPromptKind::Keyboard;
        prompt.hostId = state->hostId;
        prompt.hostName = state->hostName;
        prompt.instruction = instruction == nullptr
                                 ? std::string()
                                 : std::string(instruction,
                                               static_cast<size_t>(instructionLen));
        prompt.prompts = texts;
        prompt.echo = echo;
        std::vector<std::string> entered;
        if (!state->handler(prompt, entered)) return;
        for (size_t i = 0; i < collected.size(); ++i) {
            if (!collected[i].empty()) continue;
            collected[i] = i < entered.size() ? entered[i] : std::string();
        }
    }

    for (int i = 0; i < promptCount; ++i) {
        if (!collected[static_cast<size_t>(i)].empty()) {
            state->pending.emplace_back(texts[static_cast<size_t>(i)],
                                        collected[static_cast<size_t>(i)]);
        }
        const std::string& value = collected[static_cast<size_t>(i)];
        responses[i].text = static_cast<char*>(std::malloc(value.size() + 1));
        if (responses[i].text == nullptr) {
            responses[i].length = 0;
            continue;
        }
        if (!value.empty()) std::memcpy(responses[i].text, value.data(), value.size());
        responses[i].text[value.size()] = '\0';
        responses[i].length = static_cast<unsigned int>(value.size());
    }
}

}  // namespace

struct SshManager::Impl {
    struct RemoteSession {
        Connection connection;
        std::vector<std::shared_ptr<Tunnel>> tunnels;
        std::vector<std::shared_ptr<Connection>> jumps;
        std::mutex ioMutex;
        std::string hostId;
        LIBSSH2_SFTP* sftp = nullptr;
        std::atomic<bool> broken{false};
        std::atomic<bool> manualUsed{false};
        std::atomic<bool> modelUsed{false};
        std::atomic<int> activeOps{0};
        std::atomic<int64_t> lastUsedAt{0};
        std::atomic<bool> keepaliveStop{false};
        std::thread keepalive;
        int64_t createdAt = 0;

        ~RemoteSession() {
            keepaliveStop.store(true);
            if (keepalive.joinable()) keepalive.join();
            if (sftp != nullptr) {
                ::libssh2_sftp_shutdown(sftp);
                sftp = nullptr;
            }
            for (auto& tunnel : tunnels) {
                if (tunnel) tunnel->stopTunnel();
            }
            tunnels.clear();
            jumps.clear();
        }
    };

    struct AccessScope {
        Impl* owner = nullptr;
        std::shared_ptr<RemoteSession> remote;

        AccessScope(Impl& impl, std::shared_ptr<RemoteSession> session,
                    SshAccessOrigin origin)
            : owner(&impl), remote(std::move(session)) {
            remote->activeOps.fetch_add(1);
            impl.touchConnection(remote, origin);
            impl.notifyConnectionChanged();
        }

        ~AccessScope() {
            if (remote != nullptr) {
                remote->activeOps.fetch_sub(1);
                if (owner != nullptr) owner->notifyConnectionChanged();
            }
        }
    };

    struct ShellState {
        std::shared_ptr<RemoteSession> session;
        LIBSSH2_CHANNEL* channel = nullptr;
        std::thread reader;
        std::atomic<bool> stop{false};
        SshStreamCallback callback;
    };

    mutable std::mutex mutex;
    std::map<std::string, SshHostConfig> hosts;
    mutable std::mutex shellMutex;
    std::shared_ptr<ShellState> shell;
    mutable std::mutex sessionMutex;
    std::map<std::string, std::shared_ptr<RemoteSession>> sessions;
    struct ForwardRecord {
        SshPortForwardInfo info;
        std::shared_ptr<Tunnel> tunnel;
        std::shared_ptr<RemoteSession> owner;
    };
    mutable std::mutex forwardMutex;
    std::map<std::string, ForwardRecord> forwards;
    std::mutex connectMutex;
    mutable std::mutex observerMutex;
    SshConnectionObserver observer;
    mutable std::mutex promptMutex;
    SshPromptHandler promptHandler;

    static int64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    void notifyConnectionChanged() const {
        SshConnectionObserver callback;
        {
            std::lock_guard<std::mutex> lock(observerMutex);
            callback = observer;
        }
        if (callback) callback();
    }

    static void touchConnection(const std::shared_ptr<RemoteSession>& remote,
                                SshAccessOrigin origin) {
        if (remote == nullptr) return;
        if (origin == SshAccessOrigin::Model) {
            remote->modelUsed.store(true);
        } else {
            remote->manualUsed.store(true);
        }
        remote->lastUsedAt.store(nowMs());
    }

    bool lookup(const std::string& id, SshHostConfig& host) const {
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = hosts.find(id);
        if (found == hosts.end() || !found->second.host.enabled) return false;
        host = found->second;
        return true;
    }

    bool connectChain(const SshHostConfig& config, bool allowUnknown,
                      RemoteSession& remote, SshTestResult* result,
                      std::string& error, bool authenticateTarget = true) {
        if (config.host.jumpHostIds.empty()) {
            return open(config, true, allowUnknown, remote.connection, result, error);
        }
        if (config.host.jumpHostIds.size() > 8) {
            error = "too many jump hosts";
            return false;
        }
        std::string chainError;
        std::shared_ptr<Connection> previous;
        std::vector<std::string> seen;
        for (const auto& jumpId : config.host.jumpHostIds) {
            if (jumpId.empty() || jumpId == config.host.id ||
                std::find(seen.begin(), seen.end(), jumpId) != seen.end()) {
                error = "invalid jump host chain";
                return false;
            }
            seen.push_back(jumpId);
            SshHostConfig jumpConfig;
            if (!lookup(jumpId, jumpConfig)) {
                error = "unknown jump host: " + jumpId;
                return false;
            }
            if (!jumpConfig.host.jumpHostIds.empty()) {
                error = "nested jump host config is not supported: " + jumpId;
                return false;
            }
            auto jumpConnection = std::make_shared<Connection>();
            if (previous == nullptr) {
                if (!open(jumpConfig, true, allowUnknown, *jumpConnection, nullptr,
                          chainError)) {
                    error = "jump " + jumpId + ": " + chainError;
                    return false;
                }
            } else {
                std::shared_ptr<Tunnel> tunnel;
                if (!startTunnel(previous, jumpConfig.host.host,
                                 jumpConfig.host.port <= 0 ? 22 : jumpConfig.host.port,
                                 tunnel, chainError)) {
                    error = "jump " + jumpId + ": " + chainError;
                    return false;
                }
                remote.tunnels.push_back(tunnel);
                if (!connectTcp("127.0.0.1", tunnel->localPort,
                                jumpConnection->socket, chainError)) {
                    error = "jump " + jumpId + ": " + chainError;
                    return false;
                }
                if (!openSocket(jumpConfig, true, allowUnknown, *jumpConnection,
                                nullptr, chainError)) {
                    error = "jump " + jumpId + ": " + chainError;
                    return false;
                }
            }
            ::libssh2_session_set_blocking(jumpConnection->session, 0);
            remote.jumps.push_back(jumpConnection);
            previous = jumpConnection;
        }
        std::shared_ptr<Tunnel> targetTunnel;
        if (!startTunnel(previous, config.host.host,
                         config.host.port <= 0 ? 22 : config.host.port,
                         targetTunnel, chainError)) {
            error = "target tunnel: " + chainError;
            return false;
        }
        remote.tunnels.push_back(targetTunnel);
        if (!connectTcp("127.0.0.1", targetTunnel->localPort, remote.connection.socket,
                        chainError)) {
            error = "target tunnel: " + chainError;
            return false;
        }
        if (!openSocket(config, authenticateTarget, allowUnknown, remote.connection,
                        result, chainError)) {
            error = "target: " + chainError;
            return false;
        }
        return true;
    }

    bool ensureSession(const std::string& id, const SshHostConfig& config,
                       std::shared_ptr<RemoteSession>& out, std::string& error) {
        {
            std::lock_guard<std::mutex> lock(sessionMutex);
            const auto found = sessions.find(id);
            if (found != sessions.end()) {
                if (found->second->broken.load()) {
                    sessions.erase(found);
                } else {
                    out = found->second;
                    return true;
                }
            }
        }

        std::lock_guard<std::mutex> connectLock(connectMutex);
        {
            std::lock_guard<std::mutex> lock(sessionMutex);
            const auto found = sessions.find(id);
            if (found != sessions.end()) {
                if (found->second->broken.load()) {
                    sessions.erase(found);
                } else {
                    out = found->second;
                    return true;
                }
            }
        }

        auto created = std::make_shared<RemoteSession>();
        created->hostId = id;
        created->createdAt = nowMs();
        if (!connectChain(config, false, *created, nullptr, error)) {
            return false;
        }
        ::libssh2_session_set_blocking(created->connection.session, 0);
        ::libssh2_keepalive_config(created->connection.session, 1, 20);
        RemoteSession* keepaliveSession = created.get();
        created->keepalive = std::thread([keepaliveSession]() {
            while (!keepaliveSession->keepaliveStop.load()) {
                for (int i = 0; i < 80 && !keepaliveSession->keepaliveStop.load();
                     ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                }
                if (keepaliveSession->keepaliveStop.load() ||
                    keepaliveSession->broken.load() ||
                    keepaliveSession->connection.session == nullptr) {
                    break;
                }
                std::unique_lock<std::mutex> lock(keepaliveSession->ioMutex,
                                                  std::try_to_lock);
                if (!lock.owns_lock()) continue;
                int secondsToNext = 0;
                const int rc = ::libssh2_keepalive_send(
                    keepaliveSession->connection.session, &secondsToNext);
                if (rc < 0 && rc != LIBSSH2_ERROR_EAGAIN) {
                    keepaliveSession->broken.store(true);
                    break;
                }
            }
        });
        {
            std::lock_guard<std::mutex> lock(sessionMutex);
            sessions[id] = created;
        }
        out = std::move(created);
        return true;
    }

    bool ensureSftpLocked(RemoteSession& remote, std::string& error) {
        if (remote.sftp != nullptr) return true;
        for (;;) {
            remote.sftp = ::libssh2_sftp_init(remote.connection.session);
            if (remote.sftp != nullptr) return true;
            if (::libssh2_session_last_errno(remote.connection.session) !=
                LIBSSH2_ERROR_EAGAIN) {
                error = "cannot initialize SFTP: " +
                        libssh2Error(remote.connection.session, "SFTP error");
                return false;
            }
            if (waitSocket(remote.connection.session, remote.connection.socket, 100) < 0) {
                error = "cannot initialize SFTP: socket wait failed";
                return false;
            }
        }
    }

    template <typename Fn>
    auto retryValue(RemoteSession& remote, Fn&& fn) -> decltype(fn()) {
        for (;;) {
            const auto value = fn();
            if (value != LIBSSH2_ERROR_EAGAIN) return value;
            if (waitSocket(remote.connection.session, remote.connection.socket, 100) < 0) {
                return value;
            }
        }
    }

    template <typename Fn>
    auto retryPointer(RemoteSession& remote, Fn&& fn) -> decltype(fn()) {
        for (;;) {
            auto* value = fn();
            if (value != nullptr) return value;
            if (::libssh2_session_last_errno(remote.connection.session) !=
                LIBSSH2_ERROR_EAGAIN) {
                return nullptr;
            }
            if (waitSocket(remote.connection.session, remote.connection.socket, 100) < 0) {
                return nullptr;
            }
        }
    }
    SshPromptHandler promptHandlerCopy() const {
        std::lock_guard<std::mutex> lock(promptMutex);
        return promptHandler;
    }

    void rememberKeyboard(const std::string& hostId,
                          const std::vector<std::pair<std::string, std::string>>& values) {
        if (hostId.empty() || values.empty()) return;
        std::lock_guard<std::mutex> lock(mutex);
        auto found = hosts.find(hostId);
        if (found == hosts.end()) return;
        auto& cache = found->second.host.keyboardCache;
        for (const auto& value : values) {
            const auto item = std::find_if(
                cache.begin(), cache.end(),
                [&](const std::pair<std::string, std::string>& existing) {
                    return existing.first == value.first;
                });
            if (item == cache.end()) {
                cache.push_back(value);
            } else {
                item->second = value.second;
            }
        }
    }

    void clearKeyboard(const std::string& hostId) {
        std::lock_guard<std::mutex> lock(mutex);
        auto found = hosts.find(hostId);
        if (found != hosts.end()) found->second.host.keyboardCache.clear();
    }

    bool requestPassword(AuthPromptState& state, const std::string& instruction,
                         std::string& out) {
        if (!state.handler) return false;
        SshPrompt prompt;
        prompt.kind = SshPromptKind::Password;
        prompt.hostId = state.hostId;
        prompt.hostName = state.hostName;
        prompt.instruction = instruction;
        prompt.prompts = {"密码"};
        prompt.echo = {false};
        std::vector<std::string> responses;
        if (!state.handler(prompt, responses) || responses.empty()) return false;
        out = responses.front();
        return true;
    }

    bool requestPassphrase(AuthPromptState& state, const std::string& instruction,
                           std::string& out) {
        if (!state.handler) return false;
        SshPrompt prompt;
        prompt.kind = SshPromptKind::Passphrase;
        prompt.hostId = state.hostId;
        prompt.hostName = state.hostName;
        prompt.instruction = instruction;
        prompt.prompts = {"私钥口令"};
        prompt.echo = {false};
        std::vector<std::string> responses;
        if (!state.handler(prompt, responses) || responses.empty()) return false;
        out = responses.front();
        return true;
    }

    bool authenticatePassword(Connection& connection, const SshHostConfig& config,
                              AuthPromptState& state, std::string& lastError) {
        std::string password = config.password;
        if (password.empty() &&
            !requestPassword(state, "SSH 密码", password)) {
            lastError = "password is required";
            return false;
        }
        const int rc = ::libssh2_userauth_password_ex(
            connection.session, config.host.user.c_str(),
            static_cast<unsigned int>(config.host.user.size()), password.c_str(),
            static_cast<unsigned int>(password.size()), nullptr);
        if (rc == 0 && ::libssh2_userauth_authenticated(connection.session) != 0) {
            return true;
        }
        lastError = libssh2Error(connection.session, "password authentication failed");
        return false;
    }

    bool authenticatePrivateKey(Connection& connection, const SshHostConfig& config,
                                AuthPromptState& state, std::string& lastError) {
        std::vector<std::string> paths;
        if (!config.host.privateKeyPath.empty()) {
            paths.push_back(config.host.privateKeyPath);
        } else {
            paths = defaultPrivateKeyPaths();
        }
        if (paths.empty()) {
            lastError = "private key is not configured";
            return false;
        }
        const bool allowPassphrasePrompt = !config.host.privateKeyPath.empty();
        for (const auto& path : paths) {
            std::string keyBytes;
            std::string keyError;
            if (!readFileBytes(path, keyBytes, keyError)) {
                lastError = keyError;
                continue;
            }
            std::string passphrase = config.passphrase;
            int rc = ::libssh2_userauth_publickey_frommemory(
                connection.session, config.host.user.c_str(), config.host.user.size(),
                nullptr, 0, keyBytes.data(), keyBytes.size(),
                passphrase.empty() ? nullptr : passphrase.c_str());
            if (rc != 0 && passphrase.empty() && allowPassphrasePrompt &&
                requestPassphrase(state, "私钥口令", passphrase)) {
                rc = ::libssh2_userauth_publickey_frommemory(
                    connection.session, config.host.user.c_str(),
                    config.host.user.size(), nullptr, 0, keyBytes.data(),
                    keyBytes.size(), passphrase.c_str());
            }
            if (rc == 0 && ::libssh2_userauth_authenticated(connection.session) != 0) {
                return true;
            }
            lastError =
                libssh2Error(connection.session, "private key authentication failed");
        }
        return false;
    }

    bool authenticateAgent(Connection& connection, const SshHostConfig& config,
                           std::string& lastError) {
        LIBSSH2_AGENT* agent = ::libssh2_agent_init(connection.session);
        if (agent == nullptr) {
            lastError = "cannot initialize ssh-agent";
            return false;
        }
        if (!config.host.agentIdentityPath.empty()) {
            ::libssh2_agent_set_identity_path(agent, config.host.agentIdentityPath.c_str());
        }
        bool ok = false;
        if (::libssh2_agent_connect(agent) != 0) {
            lastError = "cannot connect to ssh-agent";
        } else if (::libssh2_agent_list_identities(agent) != 0) {
            lastError = "cannot list ssh-agent identities";
        } else {
            struct libssh2_agent_publickey* identity = nullptr;
            struct libssh2_agent_publickey* previous = nullptr;
            for (;;) {
                const int next =
                    ::libssh2_agent_get_identity(agent, &identity, previous);
                if (next != 0) break;
                const int rc = ::libssh2_agent_userauth(
                    agent, config.host.user.c_str(), identity);
                if (rc == 0 && ::libssh2_userauth_authenticated(connection.session) != 0) {
                    ok = true;
                    break;
                }
                previous = identity;
            }
            if (!ok) lastError = "ssh-agent authentication failed";
        }
        ::libssh2_agent_disconnect(agent);
        ::libssh2_agent_free(agent);
        return ok;
    }

    bool authenticateKeyboard(Connection& connection, const SshHostConfig& config,
                              AuthPromptState& state, std::string& lastError) {
        state.cache = config.host.keyboardCache;
        state.pending.clear();
        const int rc = ::libssh2_userauth_keyboard_interactive_ex(
            connection.session, config.host.user.c_str(),
            static_cast<unsigned int>(config.host.user.size()), &keyboardResponse);
        if (!state.pending.empty()) {
            if (rc == 0 && ::libssh2_userauth_authenticated(connection.session) != 0) {
                rememberKeyboard(state.hostId, state.pending);
            } else {
                clearKeyboard(state.hostId);
            }
        } else if (rc != 0 && !state.cache.empty()) {
            clearKeyboard(state.hostId);
        }
        if (rc == 0 && ::libssh2_userauth_authenticated(connection.session) != 0) {
            return true;
        }
        lastError = libssh2Error(connection.session, "keyboard-interactive authentication failed");
        return false;
    }

    bool authenticateConnection(Connection& connection, const SshHostConfig& config,
                                std::string& error) {
        if (connection.auth == nullptr) {
            connection.auth = std::make_shared<AuthPromptState>();
        }
        auto& state = *connection.auth;
        state.hostId = config.host.id;
        state.hostName = config.host.name.empty() ? config.host.host : config.host.name;
        state.handler = promptHandlerCopy();

        std::string methods;
        if (char* list = ::libssh2_userauth_list(
                connection.session, config.host.user.c_str(),
                static_cast<unsigned int>(config.host.user.size()))) {
            methods = list;
        }
        std::vector<std::string> order = config.host.authOrder;
        if (order.empty()) order = defaultAuthOrder(config.host);

        std::string lastError;
        for (const auto& method : order) {
            if (!containsMethod(methods, method)) continue;
            bool ok = false;
            if (method == "password") {
                ok = authenticatePassword(connection, config, state, lastError);
            } else if (method == "publickey") {
                ok = authenticatePrivateKey(connection, config, state, lastError);
            } else if (method == "agent") {
                ok = authenticateAgent(connection, config, lastError);
            } else if (method == "keyboard-interactive") {
                ok = authenticateKeyboard(connection, config, state, lastError);
            }
            if (ok) return true;
        }
        error = "SSH authentication failed";
        if (!lastError.empty()) error += ": " + lastError;
        return false;
    }

    bool openSocket(const SshHostConfig& config, bool authenticate, bool allowUnknown,
                    Connection& connection, SshTestResult* result, std::string& error) {
        const domain::SshHost& host = config.host;
        if (host.host.empty() || host.user.empty()) {
            error = "host and user are required";
            return false;
        }
        if (connection.auth == nullptr) {
            connection.auth = std::make_shared<AuthPromptState>();
        }
        connection.session = ::libssh2_session_init_ex(
            nullptr, nullptr, nullptr, connection.auth.get());
        if (connection.session == nullptr) {
            error = "cannot create SSH session";
            return false;
        }
        ::libssh2_session_set_timeout(connection.session, 20000);
        if (::libssh2_session_handshake(connection.session, connection.socket) != 0) {
            error = "SSH handshake failed: " +
                    libssh2Error(connection.session, "handshake error");
            return false;
        }

        int keyType = 0;
        std::string key;
        const std::string fingerprint =
            fingerprintOf(connection.session, keyType, key, error);
        if (fingerprint.empty()) return false;
        if (result != nullptr) result->fingerprint = fingerprint;

        if (host.strictHostKey) {
            LIBSSH2_KNOWNHOSTS* knownHosts = ::libssh2_knownhost_init(connection.session);
            if (knownHosts == nullptr) {
                error = "cannot initialize known_hosts";
                return false;
            }
            const std::string path = knownHostsPath();
            ::libssh2_knownhost_readfile(knownHosts, path.c_str(),
                                         LIBSSH2_KNOWNHOST_FILE_OPENSSH);
            struct libssh2_knownhost* matched = nullptr;
            const int typeMask = LIBSSH2_KNOWNHOST_TYPE_PLAIN |
                                 LIBSSH2_KNOWNHOST_KEYENC_RAW |
                                 knownHostKeyType(keyType);
            const int port = host.port <= 0 ? 22 : host.port;
            int check = ::libssh2_knownhost_checkp(
                knownHosts, host.host.c_str(), port, key.data(), key.size(), typeMask,
                &matched);
            if (check == LIBSSH2_KNOWNHOST_CHECK_NOTFOUND && port == 22) {
                check = ::libssh2_knownhost_check(knownHosts, host.host.c_str(),
                                                  key.data(), key.size(), typeMask,
                                                  &matched);
            }
            const bool known = check == LIBSSH2_KNOWNHOST_CHECK_MATCH;
            if (result != nullptr) {
                result->hostKnown = known;
                result->hostMismatch = check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH;
            }
            ::libssh2_knownhost_free(knownHosts);
            if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) {
                error = "host key mismatch: " + fingerprint;
                return false;
            }
            if (check == LIBSSH2_KNOWNHOST_CHECK_FAILURE) {
                error = "known_hosts check failed";
                return false;
            }
            if (!known && !allowUnknown) {
                error = "unknown host key " + fingerprint +
                        "; trust it in SSH settings first";
                return false;
            }
        }

        if (!authenticate) return true;
        if (!authenticateConnection(connection, config, error)) return false;
        if (::libssh2_userauth_authenticated(connection.session) == 0) {
            error = "SSH authentication was not accepted";
            return false;
        }
        if (result != nullptr) result->authenticated = true;
        return true;
    }

    bool open(const SshHostConfig& config, bool authenticate, bool allowUnknown,
              Connection& connection, SshTestResult* result, std::string& error) {
        if (!connectTcp(config.host.host, config.host.port <= 0 ? 22 : config.host.port,
                        connection.socket, error)) {
            return false;
        }
        return openSocket(config, authenticate, allowUnknown, connection, result, error);
    }

    bool startTunnel(const std::shared_ptr<Connection>& jump,
                     const std::string& targetHost, int targetPort,
                     std::shared_ptr<Tunnel>& out, std::string& error,
                     int requestedLocalPort = 0) {
        if (jump == nullptr || jump->session == nullptr) {
            error = "jump connection is unavailable";
            return false;
        }
        SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) {
            error = "cannot create tunnel listener";
            return false;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        address.sin_port = ::htons(static_cast<unsigned short>(
            std::max(0, std::min(requestedLocalPort, 65535))));
        if (::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            ::listen(listener, 1) != 0) {
            ::closesocket(listener);
            error = "cannot bind tunnel listener";
            return false;
        }
        int addressLength = sizeof(address);
        if (::getsockname(listener, reinterpret_cast<sockaddr*>(&address),
                          &addressLength) != 0) {
            ::closesocket(listener);
            error = "cannot query tunnel port";
            return false;
        }

        LIBSSH2_CHANNEL* channel = nullptr;
        for (;;) {
            channel = ::libssh2_channel_direct_tcpip_ex(
                jump->session, targetHost.c_str(), targetPort, "127.0.0.1", 0);
            if (channel != nullptr) break;
            if (::libssh2_session_last_errno(jump->session) != LIBSSH2_ERROR_EAGAIN) {
                error = "cannot open tunnel channel: " +
                        libssh2Error(jump->session, "tunnel error");
                ::closesocket(listener);
                return false;
            }
            if (waitSocket(jump->session, jump->socket, 100) < 0) {
                error = "tunnel socket wait failed";
                ::closesocket(listener);
                return false;
            }
        }

        auto tunnel = std::make_shared<Tunnel>();
        tunnel->jump = jump;
        tunnel->channel = channel;
        tunnel->listener = listener;
        tunnel->localPort = static_cast<int>(::ntohs(address.sin_port));
        tunnel->worker = std::thread([tunnel]() {
            SOCKET client = INVALID_SOCKET;
            while (!tunnel->stop.load()) {
                fd_set readSet;
                FD_ZERO(&readSet);
                FD_SET(tunnel->listener, &readSet);
                timeval timeout{0, 50 * 1000};
                const int ready = ::select(0, &readSet, nullptr, nullptr, &timeout);
                if (ready > 0) {
                    client = ::accept(tunnel->listener, nullptr, nullptr);
                    break;
                }
            }
            if (client == INVALID_SOCKET) return;
            tunnel->accepted = client;
            u_long nonBlocking = 1;
            ::ioctlsocket(client, FIONBIO, &nonBlocking);
            std::string toRemote;
            std::string toLocal;
            char buffer[16 * 1024];
            while (!tunnel->stop.load()) {
                bool progress = false;
                for (;;) {
                    const ssize_t count =
                        ::libssh2_channel_read(tunnel->channel, buffer, sizeof(buffer));
                    if (count > 0) {
                        toLocal.append(buffer, static_cast<size_t>(count));
                        progress = true;
                        continue;
                    }
                    if (count == 0 && ::libssh2_channel_eof(tunnel->channel)) {
                        tunnel->stop.store(true);
                    }
                    break;
                }
                while (!toLocal.empty()) {
                    const int sent = ::send(client, toLocal.data(),
                                            static_cast<int>(toLocal.size()), 0);
                    if (sent <= 0) break;
                    toLocal.erase(0, static_cast<size_t>(sent));
                    progress = true;
                }
                while (!toRemote.empty()) {
                    const ssize_t written = ::libssh2_channel_write(
                        tunnel->channel, toRemote.data(), toRemote.size());
                    if (written <= 0) break;
                    toRemote.erase(0, static_cast<size_t>(written));
                    progress = true;
                }
                for (;;) {
                    const int count = ::recv(client, buffer, sizeof(buffer), 0);
                    if (count > 0) {
                        toRemote.append(buffer, static_cast<size_t>(count));
                        progress = true;
                        if (toRemote.size() > 8u * 1024u * 1024u) {
                            tunnel->stop.store(true);
                        }
                        continue;
                    }
                    if (count == 0) tunnel->stop.store(true);
                    break;
                }
                if (tunnel->stop.load()) break;
                if (!progress) {
                    fd_set localRead;
                    FD_ZERO(&localRead);
                    FD_SET(client, &localRead);
                    timeval timeout{0, 20 * 1000};
                    ::select(0, &localRead, nullptr, nullptr, &timeout);
                    waitSocket(tunnel->jump->session, tunnel->jump->socket, 20);
                }
            }
            if (tunnel->accepted != INVALID_SOCKET) {
                ::closesocket(tunnel->accepted);
                tunnel->accepted = INVALID_SOCKET;
            }
        });
        out = std::move(tunnel);
        return true;
    }

    bool addKnownHost(LIBSSH2_SESSION* session, const domain::SshHost& host,
                      int keyType, const std::string& key, std::string& error) {
        LIBSSH2_KNOWNHOSTS* knownHosts = ::libssh2_knownhost_init(session);
        if (knownHosts == nullptr) {
            error = "cannot initialize known_hosts";
            return false;
        }
        const std::string path = knownHostsPath();
        core::ensureDir(core::appDataDir());
        ::libssh2_knownhost_readfile(knownHosts, path.c_str(),
                                     LIBSSH2_KNOWNHOST_FILE_OPENSSH);
        const int typeMask = LIBSSH2_KNOWNHOST_TYPE_PLAIN |
                             LIBSSH2_KNOWNHOST_KEYENC_RAW |
                             knownHostKeyType(keyType);
        const int port = host.port <= 0 ? 22 : host.port;
        const std::string knownName =
            "[" + host.host + "]:" + std::to_string(port);
        struct libssh2_knownhost* existing = nullptr;
        int check = ::libssh2_knownhost_checkp(knownHosts, host.host.c_str(), port,
                                               key.data(), key.size(), typeMask,
                                               &existing);
        if (check == LIBSSH2_KNOWNHOST_CHECK_NOTFOUND && port == 22) {
            check = ::libssh2_knownhost_check(knownHosts, host.host.c_str(),
                                              key.data(), key.size(), typeMask,
                                              &existing);
        }
        if (check == LIBSSH2_KNOWNHOST_CHECK_MATCH) {
            ::libssh2_knownhost_free(knownHosts);
            return true;
        }
        if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) {
            ::libssh2_knownhost_free(knownHosts);
            error = "known_hosts entry has a different key";
            return false;
        }
        struct libssh2_knownhost* stored = nullptr;
        const int added = ::libssh2_knownhost_addc(
            knownHosts, knownName.c_str(), nullptr, key.data(), key.size(), nullptr, 0,
            typeMask, &stored);
        if (added != 0) {
            ::libssh2_knownhost_free(knownHosts);
            error = "cannot add known_hosts entry";
            return false;
        }
        const int written = ::libssh2_knownhost_writefile(
            knownHosts, path.c_str(), LIBSSH2_KNOWNHOST_FILE_OPENSSH);
        ::libssh2_knownhost_free(knownHosts);
        if (written != 0) {
            error = "cannot write known_hosts";
            return false;
        }
        return true;
    }
};

SshManager::SshManager() : impl_(std::make_unique<Impl>()) { winsock(); }

SshManager::~SshManager() { shutdown(); }

void SshManager::configure(std::vector<SshHostConfig> hosts) {
    disconnect();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->hosts.clear();
    for (auto& host : hosts) {
        if (!host.host.id.empty()) {
            if (host.host.authOrder.empty()) {
                host.host.authOrder = defaultAuthOrder(host.host);
            }
            impl_->hosts[host.host.id] = std::move(host);
        }
    }
}

bool SshManager::connect(const std::string& hostId, std::string& error,
                         SshAccessOrigin origin) {
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) {
        error = "unknown SSH host";
        return false;
    }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    error.clear();
    return true;
}

void SshManager::disconnect() {
    stopShell();
    std::vector<std::shared_ptr<Tunnel>> stopping;
    {
        std::lock_guard<std::mutex> lock(impl_->forwardMutex);
        for (auto& [id, record] : impl_->forwards) {
            (void)id;
            if (record.tunnel) stopping.push_back(std::move(record.tunnel));
        }
        impl_->forwards.clear();
    }
    for (const auto& tunnel : stopping) {
        if (tunnel) tunnel->stopTunnel();
    }
    std::map<std::string, std::shared_ptr<Impl::RemoteSession>> sessions;
    {
        std::lock_guard<std::mutex> lock(impl_->sessionMutex);
        sessions.swap(impl_->sessions);
    }
    for (auto& [id, remote] : sessions) {
        (void)id;
        if (!remote) continue;
        remote->broken.store(true);
        std::unique_lock<std::mutex> ioLock(remote->ioMutex,
                                            std::try_to_lock);
        if (ioLock.owns_lock() && remote->sftp != nullptr) {
            ::libssh2_sftp_shutdown(remote->sftp);
            remote->sftp = nullptr;
        }
    }
    impl_->notifyConnectionChanged();
}

bool SshManager::disconnectHost(const std::string& hostId, std::string& error) {
    error.clear();
    std::vector<std::shared_ptr<Tunnel>> stopping;
    {
        std::lock_guard<std::mutex> lock(impl_->forwardMutex);
        for (auto it = impl_->forwards.begin(); it != impl_->forwards.end();) {
            if (it->second.info.hostId == hostId) {
                if (it->second.tunnel) stopping.push_back(std::move(it->second.tunnel));
                it = impl_->forwards.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto& tunnel : stopping) {
        if (tunnel) tunnel->stopTunnel();
    }
    std::shared_ptr<Impl::RemoteSession> remote;
    {
        std::lock_guard<std::mutex> lock(impl_->sessionMutex);
        const auto found = impl_->sessions.find(hostId);
        if (found == impl_->sessions.end()) return true;
        remote = found->second;
        impl_->sessions.erase(found);
    }
    {
        std::lock_guard<std::mutex> lock(impl_->shellMutex);
        if (impl_->shell != nullptr && impl_->shell->session == remote) {
            impl_->shell->stop.store(true);
        }
    }
    if (remote != nullptr) {
        remote->broken.store(true);
        std::unique_lock<std::mutex> ioLock(remote->ioMutex, std::try_to_lock);
        if (ioLock.owns_lock() && remote->sftp != nullptr) {
            ::libssh2_sftp_shutdown(remote->sftp);
            remote->sftp = nullptr;
        }
    }
    impl_->notifyConnectionChanged();
    return true;
}

bool SshManager::connected() const {
    std::lock_guard<std::mutex> lock(impl_->sessionMutex);
    for (const auto& [id, remote] : impl_->sessions) {
        (void)id;
        if (remote && !remote->broken.load() && remote->connection.session != nullptr) {
            return true;
        }
    }
    return false;
}

std::vector<domain::SshHost> SshManager::hosts() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::vector<domain::SshHost> result;
    result.reserve(impl_->hosts.size());
    for (const auto& entry : impl_->hosts) result.push_back(entry.second.host);
    return result;
}

std::vector<SshConnectionInfo> SshManager::connections() const {
    std::vector<std::shared_ptr<Impl::RemoteSession>> sessions;
    {
        std::lock_guard<std::mutex> lock(impl_->sessionMutex);
        sessions.reserve(impl_->sessions.size());
        for (const auto& entry : impl_->sessions) sessions.push_back(entry.second);
    }
    std::map<std::string, SshHostConfig> hosts;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        hosts = impl_->hosts;
    }
    std::string shellHostId;
    {
        std::lock_guard<std::mutex> lock(impl_->shellMutex);
        if (impl_->shell != nullptr && !impl_->shell->stop.load() &&
            impl_->shell->session != nullptr) {
            shellHostId = impl_->shell->session->hostId;
        }
    }
    std::vector<SshConnectionInfo> result;
    result.reserve(sessions.size());
    for (const auto& remote : sessions) {
        if (remote == nullptr) continue;
        SshConnectionInfo info;
        info.hostId = remote->hostId;
        info.connected =
            !remote->broken.load() && remote->connection.session != nullptr;
        info.createdAt = remote->createdAt;
        info.lastUsedAt = remote->lastUsedAt.load();
        info.busy = remote->activeOps.load() > 0;
        info.manualUsed = remote->manualUsed.load();
        info.modelUsed = remote->modelUsed.load();
        info.shellActive = info.connected && shellHostId == remote->hostId;
        const auto found = hosts.find(remote->hostId);
        if (found != hosts.end()) {
            const domain::SshHost& host = found->second.host;
            info.name = host.name.empty() ? host.host : host.name;
            info.user = host.user;
            info.host = host.host;
            info.port = host.port <= 0 ? 22 : host.port;
        } else {
            info.name = remote->hostId;
        }
        result.push_back(std::move(info));
    }
    std::sort(result.begin(), result.end(),
              [](const SshConnectionInfo& left, const SshConnectionInfo& right) {
                  if (left.lastUsedAt != right.lastUsedAt) {
                      return left.lastUsedAt > right.lastUsedAt;
                  }
                  return left.createdAt > right.createdAt;
              });
    return result;
}

std::string SshManager::startPortForward(const std::string& hostId,
                                         const std::string& remoteHost,
                                         int remotePort, int localPort,
                                         std::string& error) {
    if (remoteHost.empty()) {
        error = "remote host is required";
        return {};
    }
    if (remotePort <= 0 || remotePort > 65535) {
        error = "remote port is invalid";
        return {};
    }
    if (localPort < 0 || localPort > 65535) {
        error = "local port is invalid";
        return {};
    }
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) {
        error = "unknown SSH host";
        return {};
    }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return {};
    Impl::AccessScope scope(*impl_, remote, SshAccessOrigin::Manual);
    auto connection = std::shared_ptr<Connection>(&remote->connection,
                                                  [](Connection*) {});
    std::shared_ptr<Tunnel> tunnel;
    if (!impl_->startTunnel(connection, remoteHost, remotePort, tunnel, error,
                            localPort)) {
        return {};
    }
    static std::atomic<uint64_t> counter{0};
    const int64_t stamp = Impl::nowMs();
    const std::string id =
        "f" + std::to_string(stamp) + "-" + std::to_string(counter.fetch_add(1));
    Impl::ForwardRecord record;
    record.info.id = id;
    record.info.hostId = hostId;
    record.info.remoteHost = remoteHost;
    record.info.remotePort = remotePort;
    record.info.localPort = tunnel->localPort;
    record.info.createdAt = stamp;
    record.info.active = true;
    record.tunnel = tunnel;
    record.owner = remote;
    {
        std::lock_guard<std::mutex> lock(impl_->forwardMutex);
        impl_->forwards[id] = std::move(record);
    }
    return id;
}

std::vector<SshPortForwardInfo> SshManager::portForwards() const {
    std::lock_guard<std::mutex> lock(impl_->forwardMutex);
    std::vector<SshPortForwardInfo> result;
    result.reserve(impl_->forwards.size());
    for (const auto& [id, record] : impl_->forwards) {
        (void)id;
        SshPortForwardInfo info = record.info;
        info.active = record.tunnel != nullptr && !record.tunnel->stop.load();
        result.push_back(std::move(info));
    }
    std::sort(result.begin(), result.end(),
              [](const SshPortForwardInfo& left, const SshPortForwardInfo& right) {
                  return left.createdAt > right.createdAt;
              });
    return result;
}

bool SshManager::stopPortForward(const std::string& forwardId, std::string& error) {
    error.clear();
    std::shared_ptr<Tunnel> tunnel;
    std::shared_ptr<Impl::RemoteSession> owner;
    {
        std::lock_guard<std::mutex> lock(impl_->forwardMutex);
        const auto found = impl_->forwards.find(forwardId);
        if (found == impl_->forwards.end()) return true;
        tunnel = std::move(found->second.tunnel);
        owner = std::move(found->second.owner);
        impl_->forwards.erase(found);
    }
    if (tunnel) tunnel->stopTunnel();
    (void)owner;
    impl_->notifyConnectionChanged();
    return true;
}

void SshManager::setConnectionObserver(SshConnectionObserver observer) {
    std::lock_guard<std::mutex> lock(impl_->observerMutex);
    impl_->observer = std::move(observer);
}

void SshManager::setPromptHandler(SshPromptHandler handler) {
    std::lock_guard<std::mutex> lock(impl_->promptMutex);
    impl_->promptHandler = std::move(handler);
}

std::vector<std::pair<std::string, std::string>> SshManager::keyboardCache(
    const std::string& hostId) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto found = impl_->hosts.find(hostId);
    if (found == impl_->hosts.end()) return {};
    return found->second.host.keyboardCache;
}

void SshManager::setKeyboardCache(
    const std::string& hostId,
    std::vector<std::pair<std::string, std::string>> cache) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto found = impl_->hosts.find(hostId);
    if (found != impl_->hosts.end()) {
        found->second.host.keyboardCache = std::move(cache);
    }
}

SshTestResult SshManager::test(const std::string& hostId,
                               const std::atomic<bool>* cancelled) {
    SshTestResult result;
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) {
        result.error = "unknown SSH host";
        return result;
    }
    if (cancelled != nullptr && cancelled->load()) {
        result.error = "cancelled";
        return result;
    }
    Impl::RemoteSession remote;
    std::string error;
    result.connected = impl_->connectChain(config, true, remote, &result, error);
    result.error = error;
    return result;
}

bool SshManager::trust(const std::string& hostId, const std::string& expectedFingerprint,
                       std::string& error) {
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) {
        error = "unknown SSH host";
        return false;
    }
    Impl::RemoteSession remote;
    SshTestResult result;
    if (!impl_->connectChain(config, true, remote, &result, error, false)) return false;
    if (!expectedFingerprint.empty() && result.fingerprint != expectedFingerprint) {
        error = "host key changed; refusing to trust";
        return false;
    }
    int keyType = 0;
    std::string key;
    if (fingerprintOf(remote.connection.session, keyType, key, error).empty()) {
        return false;
    }
    return impl_->addKnownHost(remote.connection.session, config.host, keyType, key,
                               error);
}

bool SshManager::forgetHost(const std::string& hostId, std::string& error) {
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) {
        error = "unknown SSH host";
        return false;
    }
    const std::string path = knownHostsPath();
    std::ifstream input(std::filesystem::path(core::toWide(path)));
    if (!input) return true;
    std::vector<std::string> kept;
    const int port = config.host.port <= 0 ? 22 : config.host.port;
    const std::string bracketed =
        "[" + config.host.host + "]:" + std::to_string(port);
    const std::string bracketedDefault =
        "[" + config.host.host + "]:22";
    std::string line;
    while (std::getline(input, line)) {
        std::string token = line.substr(0, line.find_first_of(" \t"));
        if (token == config.host.host || token == bracketed ||
            token == bracketedDefault) {
            continue;
        }
        kept.push_back(line);
    }
    input.close();
    std::ofstream output(std::filesystem::path(core::toWide(path)),
                         std::ios::binary | std::ios::trunc);
    if (!output) {
        error = "cannot write known_hosts";
        return false;
    }
    for (const auto& value : kept) output << value << "\n";
    return true;
}

bool SshManager::exec(const std::string& hostId, const std::string& command,
                      int timeoutSeconds, std::atomic<bool>& cancelled,
                      const SshStreamCallback& onData, std::string& output,
                      int& exitCode, std::string& error, SshAccessOrigin origin) {
    output.clear();
    error.clear();
    exitCode = -1;
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) {
        error = "unknown SSH host";
        return false;
    }
    if (command.empty()) {
        error = "command is required";
        return false;
    }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    if (remote->broken.load()) {
        error = "remote connection lost; reconnect";
        return false;
    }
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    LIBSSH2_CHANNEL* channel = impl_->retryPointer(
        *remote, [&] { return ::libssh2_channel_open_session(remote->connection.session); });
    if (channel == nullptr) {
        error = "cannot open SSH channel: " +
                libssh2Error(remote->connection.session, "channel error");
        return false;
    }
    const int execResult = impl_->retryValue(
        *remote, [&] { return ::libssh2_channel_exec(channel, command.c_str()); });
    if (execResult != 0) {
        error = "cannot execute SSH command: " +
                libssh2Error(remote->connection.session, "exec error");
        ::libssh2_channel_free(channel);
        return false;
    }

    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(std::max(1, std::min(timeoutSeconds, 3600)));
    bool timedOut = false;
    bool stopped = false;
    constexpr size_t kCollectLimit = 256u * 1024u;
    bool truncated = false;

    while (true) {
        if (remote->broken.load()) {
            error = "remote connection closed";
            break;
        }
        if (cancelled.load()) {
            stopped = true;
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            timedOut = true;
            break;
        }

        bool received = false;
        for (int stream = 0; stream < 2 && error.empty(); ++stream) {
            char buffer[8192];
            for (;;) {
                const ssize_t count = impl_->retryValue(*remote, [&] {
                    return stream == 0
                               ? ::libssh2_channel_read(channel, buffer, sizeof(buffer))
                               : ::libssh2_channel_read_stderr(channel, buffer,
                                                               sizeof(buffer));
                });
                if (count > 0) {
                    received = true;
                    const std::string chunk(buffer, static_cast<size_t>(count));
                    if (onData) onData(chunk, stream == 1);
                    if (output.size() < kCollectLimit) {
                        const size_t remaining = kCollectLimit - output.size();
                        output.append(chunk.data(),
                                      std::min(remaining, chunk.size()));
                        if (chunk.size() > remaining) truncated = true;
                    } else {
                        truncated = true;
                    }
                } else if (count == 0) {
                    break;
                } else if (count == LIBSSH2_ERROR_EAGAIN) {
                    break;
                } else {
                    error = "SSH read failed: " +
                            libssh2Error(remote->connection.session, "read error");
                    break;
                }
            }
        }
        if (!error.empty()) break;
        if (::libssh2_channel_eof(channel)) {
            if (!received) break;
        }
        if (!received) {
            if (waitSocket(remote->connection.session, remote->connection.socket, 100) < 0) {
                error = "SSH socket wait failed";
                break;
            }
        }
    }

    if (stopped) {
        error = "cancelled";
        ::libssh2_channel_send_eof(channel);
    } else if (timedOut) {
        error = "SSH command timed out";
        ::libssh2_channel_send_eof(channel);
    }

    ::libssh2_channel_close(channel);
    exitCode = ::libssh2_channel_get_exit_status(channel);
    ::libssh2_channel_free(channel);
    if (truncated && output.size() >= kCollectLimit) {
        output += "\n[output truncated]";
    }
    return error.empty();
}

bool SshManager::shellWorkingDirectory(const std::string& hostId, std::string& path,
                                       std::string& error,
                                       std::atomic<bool>* cancelled) {
    path.clear();
    error.clear();
    static constexpr const char* kCommand = R"SH(
pp=$PPID
for n in $(cat /proc/$pp/task/$pp/children 2>/dev/null); do
  [ "$n" = "$$" ] && continue
  comm=$(cat /proc/$n/comm 2>/dev/null) || continue
  case "$comm" in
    bash|zsh|fish|sh|dash|ksh|tcsh|mksh|yash) ;;
    *) continue ;;
  esac
  target=$(readlink /proc/$n/cwd 2>/dev/null) || continue
  case "$target" in
    ""|*" (deleted)") continue ;;
  esac
  printf '%s\n' "$target"
  exit 0
done
exit 1
)SH";
    std::atomic<bool> localCancelled{false};
    std::atomic<bool>& token = cancelled != nullptr ? *cancelled : localCancelled;
    std::string output;
    int exitCode = -1;
    if (!exec(hostId, kCommand, 5, token, {}, output, exitCode, error)) {
        if (error.empty()) error = "cannot query shell working directory";
        return false;
    }
    const size_t first = output.find_first_not_of(" \t\r\n");
    const size_t last = output.find_last_not_of(" \t\r\n");
    if (first == std::string::npos || last == std::string::npos) {
        error = "cannot locate shell working directory";
        return false;
    }
    std::string value = output.substr(first, last - first + 1);
    if (value.empty() || value.front() != '/') {
        error = "cannot locate shell working directory";
        return false;
    }
    path = std::move(value);
    return true;
}

bool SshManager::sftpRealpath(const std::string& hostId, const std::string& path,
                              std::string& output, std::string& error,
                              SshAccessOrigin origin) {
    output.clear();
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) {
        error = "unknown SSH host";
        return false;
    }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    char buffer[4096];
    const int length = impl_->retryValue(*remote, [&] {
        return ::libssh2_sftp_realpath(remote->sftp, path.c_str(), buffer,
                                       sizeof(buffer));
    });
    if (length < 0) {
        error = "cannot resolve remote path: " +
                libssh2Error(remote->connection.session, "SFTP error");
        return false;
    }
    output.assign(buffer, static_cast<size_t>(length));
    return true;
}

bool SshManager::sftpListEntries(const std::string& hostId, const std::string& path,
                                 std::vector<SftpEntry>& entries, std::string& error,
                                 SshAccessOrigin origin) {
    entries.clear();
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    LIBSSH2_SFTP_HANDLE* handle = impl_->retryPointer(
        *remote, [&] { return ::libssh2_sftp_opendir(remote->sftp, path.c_str()); });
    if (handle == nullptr) {
        error = "cannot open remote directory: " +
                libssh2Error(remote->connection.session, "SFTP error");
        return false;
    }
    char name[1024];
    for (;;) {
        LIBSSH2_SFTP_ATTRIBUTES attrs{};
        const int length = impl_->retryValue(*remote, [&] {
            return ::libssh2_sftp_readdir(handle, name, sizeof(name), &attrs);
        });
        if (length == 0) break;
        if (length < 0) {
            error = "cannot read remote directory: " +
                    libssh2Error(remote->connection.session, "SFTP error");
            impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
            return false;
        }
        const std::string entryName(name, static_cast<size_t>(length));
        if (entryName == "." || entryName == "..") continue;
        SftpEntry entry;
        entry.name = entryName;
        if ((attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) != 0) {
            entry.permissions = attrs.permissions;
            entry.directory = LIBSSH2_SFTP_S_ISDIR(attrs.permissions) != 0;
            entry.symlink = LIBSSH2_SFTP_S_ISLNK(attrs.permissions) != 0;
        }
        if ((attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) != 0) {
            entry.size = attrs.filesize;
        }
        if ((attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) != 0) {
            entry.mtime = static_cast<int64_t>(attrs.mtime);
        }
        entries.push_back(std::move(entry));
    }
    impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
    std::sort(entries.begin(), entries.end(),
              [](const SftpEntry& left, const SftpEntry& right) {
                  if (left.directory != right.directory) return left.directory;
                  return left.name < right.name;
              });
    return true;
}

bool SshManager::sftpList(const std::string& hostId, const std::string& path,
                          std::string& output, std::string& error,
                          SshAccessOrigin origin) {
    output.clear();
    std::vector<SftpEntry> entries;
    if (!sftpListEntries(hostId, path, entries, error, origin)) return false;
    for (const auto& entry : entries) {
        output += entry.directory ? "d " : "- ";
        output += entry.name;
        if (!entry.directory) {
            output += "  " + std::to_string(entry.size) + " bytes";
        }
        output += "\n";
    }
    return true;
}

bool SshManager::sftpStat(const std::string& hostId, const std::string& path,
                          std::string& output, std::string& error,
                          SshAccessOrigin origin) {
    output.clear();
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    LIBSSH2_SFTP_ATTRIBUTES attrs{};
    const int rc = impl_->retryValue(
        *remote, [&] { return ::libssh2_sftp_stat(remote->sftp, path.c_str(), &attrs); });
    if (rc != 0) {
        error = "remote path not found";
        return false;
    }
    output = "path: " + path + "\n";
    if ((attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) != 0) {
        output += "size: " + std::to_string(attrs.filesize) + "\n";
    }
    if ((attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) != 0) {
        output += std::string("type: ") +
                  (LIBSSH2_SFTP_S_ISDIR(attrs.permissions) ? "directory" : "file") +
                  "\n";
    }
    if ((attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) != 0) {
        output += "mtime: " + std::to_string(attrs.mtime) + "\n";
    }
    return true;
}

bool SshManager::sftpRead(const std::string& hostId, const std::string& path, int offset,
                          int limit, std::string& output, std::string& error,
                          SshAccessOrigin origin) {
    output.clear();
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    LIBSSH2_SFTP_HANDLE* handle = impl_->retryPointer(*remote, [&] {
        return ::libssh2_sftp_open(remote->sftp, path.c_str(), LIBSSH2_FXF_READ, 0);
    });
    if (handle == nullptr) {
        error = "cannot open remote file: " +
                libssh2Error(remote->connection.session, "SFTP error");
        return false;
    }
    ::libssh2_sftp_seek64(handle, static_cast<uint64_t>(std::max(0, offset)));
    const size_t wanted =
        static_cast<size_t>(std::max(1, std::min(limit, 2 * 1024 * 1024)));
    char buffer[8192];
    while (output.size() < wanted) {
        const size_t remaining = wanted - output.size();
        const ssize_t count = impl_->retryValue(*remote, [&] {
            return ::libssh2_sftp_read(handle, buffer,
                                       std::min(sizeof(buffer), remaining));
        });
        if (count == 0) break;
        if (count < 0) {
            error = "cannot read remote file: " +
                    libssh2Error(remote->connection.session, "SFTP error");
            impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
            return false;
        }
        output.append(buffer, static_cast<size_t>(count));
    }
    impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
    return true;
}

bool SshManager::sftpWrite(const std::string& hostId, const std::string& path,
                           const std::string& content, std::string& error,
                           SshAccessOrigin origin) {
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    LIBSSH2_SFTP_HANDLE* handle = impl_->retryPointer(*remote, [&] {
        return ::libssh2_sftp_open(
            remote->sftp, path.c_str(),
            LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_TRUNC, 0644);
    });
    if (handle == nullptr) {
        error = "cannot open remote file for writing: " +
                libssh2Error(remote->connection.session, "SFTP error");
        return false;
    }
    size_t offset = 0;
    while (offset < content.size()) {
        const ssize_t count = impl_->retryValue(*remote, [&] {
            return ::libssh2_sftp_write(handle, content.data() + offset,
                                        content.size() - offset);
        });
        if (count <= 0) {
            error = "cannot write remote file: " +
                    libssh2Error(remote->connection.session, "SFTP error");
            impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
            return false;
        }
        offset += static_cast<size_t>(count);
    }
    impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
    return true;
}

bool SshManager::sftpMkdir(const std::string& hostId, const std::string& path,
                           std::string& error, SshAccessOrigin origin) {
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    const int rc = impl_->retryValue(
        *remote, [&] { return ::libssh2_sftp_mkdir(remote->sftp, path.c_str(), 0755); });
    if (rc != 0) {
        error = "cannot create remote directory: " +
                libssh2Error(remote->connection.session, "SFTP error");
        return false;
    }
    return true;
}

bool SshManager::sftpRemove(const std::string& hostId, const std::string& path,
                            std::string& error, SshAccessOrigin origin) {
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    const int unlinkResult = impl_->retryValue(
        *remote, [&] { return ::libssh2_sftp_unlink(remote->sftp, path.c_str()); });
    if (unlinkResult == 0) return true;
    const int rmdirResult = impl_->retryValue(
        *remote, [&] { return ::libssh2_sftp_rmdir(remote->sftp, path.c_str()); });
    if (rmdirResult != 0) {
        error = "cannot remove remote path: " +
                libssh2Error(remote->connection.session, "SFTP error");
        return false;
    }
    return true;
}

bool SshManager::sftpRename(const std::string& hostId, const std::string& from,
                            const std::string& to, std::string& error,
                            SshAccessOrigin origin) {
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::lock_guard<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
        int rc = impl_->retryValue(*remote, [&] {
            return ::libssh2_sftp_posix_rename_ex(
                remote->sftp, from.c_str(), from.size(), to.c_str(), to.size());
        });
        std::string firstError =
            rc == 0 ? std::string()
                    : libssh2Error(remote->connection.session, "SFTP error");
        if (rc != 0) {
            rc = impl_->retryValue(*remote, [&] {
                return ::libssh2_sftp_rename(remote->sftp, from.c_str(), to.c_str());
            });
        }
        if (rc != 0) {
            ::libssh2_sftp_unlink(remote->sftp, to.c_str());
            rc = impl_->retryValue(*remote, [&] {
                return ::libssh2_sftp_rename(remote->sftp, from.c_str(), to.c_str());
            });
        }
        if (rc != 0) {
            error = "cannot rename remote path: " +
                    (firstError.empty()
                         ? libssh2Error(remote->connection.session, "SFTP error")
                         : firstError);
            return false;
        }
        return true;
    }

bool SshManager::sftpUpload(const std::string& hostId, const std::string& localPath,
                            const std::string& remotePath, std::string& error,
                            SftpProgressCallback progress, SshAccessOrigin origin,
                            const std::atomic<bool>* cancelled) {
    const std::filesystem::path local(core::toWide(localPath));
    std::ifstream input(local, std::ios::binary);
    if (!input) { error = "cannot open local file"; return false; }
    std::error_code ec;
    const uint64_t total = std::filesystem::file_size(local, ec);
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::unique_lock<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    LIBSSH2_SFTP_HANDLE* handle = impl_->retryPointer(*remote, [&] {
        return ::libssh2_sftp_open(
            remote->sftp, remotePath.c_str(),
            LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_TRUNC, 0644);
    });
    if (handle == nullptr) {
        error = "cannot open remote file: " +
                libssh2Error(remote->connection.session, "SFTP error");
        return false;
    }
    if (progress) progress(0, total);
    uint64_t done = 0;
    int lastPercent = -1;
    char buffer[32 * 1024];
    while (input && !remote->broken.load() &&
           !(cancelled != nullptr && cancelled->load())) {
        input.read(buffer, sizeof(buffer));
        const std::streamsize count = input.gcount();
        if (count <= 0) break;
        size_t offset = 0;
        while (offset < static_cast<size_t>(count)) {
            const ssize_t written = impl_->retryValue(*remote, [&] {
                return ::libssh2_sftp_write(handle, buffer + offset,
                                            static_cast<size_t>(count) - offset);
            });
            if (written <= 0) {
                error = "cannot upload remote file: " +
                        libssh2Error(remote->connection.session, "SFTP error");
                impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
                return false;
            }
            offset += static_cast<size_t>(written);
        }
        done += static_cast<uint64_t>(count);
        if (progress && total > 0) {
            const int percent = static_cast<int>(done * 100 / total);
            if (percent != lastPercent) {
                lastPercent = percent;
                progress(done, total);
            }
        }
    }
    if (cancelled != nullptr && cancelled->load()) {
        error = "cancelled";
        impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
        return false;
    }
    if (remote->broken.load()) {
        error = "remote connection lost";
        impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
        return false;
    }
    if (progress) progress(total, total);
    impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
    return true;
}

bool SshManager::sftpDownload(const std::string& hostId, const std::string& remotePath,
                              const std::string& localPath, std::string& error,
                              SftpProgressCallback progress, SshAccessOrigin origin,
                            const std::atomic<bool>* cancelled) {
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, origin);
    std::unique_lock<std::mutex> ioLock(remote->ioMutex);
    if (!impl_->ensureSftpLocked(*remote, error)) return false;
    LIBSSH2_SFTP_ATTRIBUTES attrs{};
    uint64_t total = 0;
    if (impl_->retryValue(*remote, [&] {
            return ::libssh2_sftp_stat(remote->sftp, remotePath.c_str(), &attrs);
        }) == 0 &&
        (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) != 0) {
        total = attrs.filesize;
    }
    LIBSSH2_SFTP_HANDLE* handle = impl_->retryPointer(*remote, [&] {
        return ::libssh2_sftp_open(remote->sftp, remotePath.c_str(), LIBSSH2_FXF_READ, 0);
    });
    if (handle == nullptr) {
        error = "cannot open remote file: " +
                libssh2Error(remote->connection.session, "SFTP error");
        return false;
    }
    const std::filesystem::path target(core::toWide(localPath));
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    std::ofstream output(target, std::ios::binary | std::ios::trunc);
    if (!output) {
        error = "cannot open local file for writing";
        impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
        return false;
    }
    if (progress) progress(0, total);
    uint64_t done = 0;
    int lastPercent = -1;
    char buffer[32 * 1024];
    while (!remote->broken.load() &&
           !(cancelled != nullptr && cancelled->load())) {
        const ssize_t count = impl_->retryValue(*remote, [&] {
            return ::libssh2_sftp_read(handle, buffer, sizeof(buffer));
        });
        if (count == 0) break;
        if (count < 0) {
            error = "cannot download remote file: " +
                    libssh2Error(remote->connection.session, "SFTP error");
            impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
            return false;
        }
        output.write(buffer, count);
        done += static_cast<uint64_t>(count);
        if (progress && total > 0) {
            const int percent = static_cast<int>(done * 100 / total);
            if (percent != lastPercent) {
                lastPercent = percent;
                progress(done, total);
            }
        }
    }
    if (cancelled != nullptr && cancelled->load()) {
        error = "cancelled";
        impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
        return false;
    }
    if (remote->broken.load()) {
        error = "remote connection lost";
        impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
        return false;
    }
    if (progress) progress(done, done);
    impl_->retryValue(*remote, [&] { return ::libssh2_sftp_close(handle); });
    return true;
}
bool SshManager::sftpUploadRecursive(
    const std::string& hostId, const std::string& localDirectory,
    const std::string& remoteDirectory, std::string& error,
    SftpProgressCallback progress, SshAccessOrigin origin,
    const std::atomic<bool>* cancelled, bool skipUnchanged) {
    namespace fs = std::filesystem;
    const fs::path localRoot(core::toWide(localDirectory));
    std::error_code ec;
    if (!fs::is_directory(localRoot, ec)) {
        error = "local directory does not exist";
        return false;
    }
    std::string remoteRoot = remoteDirectory;
    while (remoteRoot.size() > 1 && remoteRoot.back() == '/') remoteRoot.pop_back();
    if (remoteRoot.empty()) remoteRoot = "/";

    const auto ensureDirectory = [&](const std::string& path) {
        if (sftpMkdir(hostId, path, error, origin)) return true;
        std::string stat;
        std::string statError;
        if (sftpStat(hostId, path, stat, statError, origin) &&
            stat.find("type: directory") != std::string::npos) {
            error.clear();
            return true;
        }
        return false;
    };
    if (remoteRoot != "/" && !ensureDirectory(remoteRoot)) return false;

    uint64_t total = 0;
    for (fs::recursive_directory_iterator it(localRoot, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) break;
        if (it->is_regular_file(ec)) {
            const auto size = fs::file_size(it->path(), ec);
            if (!ec) total += size;
        }
    }

    uint64_t done = 0;
    for (fs::recursive_directory_iterator it(localRoot, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (cancelled != nullptr && cancelled->load()) {
            error = "cancelled";
            return false;
        }
        if (ec) break;
        const fs::path relative = it->path().lexically_relative(localRoot);
        std::string relativeUtf8 = core::toUtf8(relative.wstring());
        std::replace(relativeUtf8.begin(), relativeUtf8.end(), '\\', '/');
        const std::string remotePath = joinRemotePath(remoteRoot, relativeUtf8);
        if (it->is_directory(ec)) {
            if (!ensureDirectory(remotePath)) return false;
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        const uint64_t localSize = fs::file_size(it->path(), ec);
        if (ec) {
            error = "cannot read local file size";
            return false;
        }
        if (skipUnchanged) {
            std::string stat;
            std::string statError;
            uint64_t remoteSize = 0;
            if (sftpStat(hostId, remotePath, stat, statError, origin) &&
                parseStatSize(stat, remoteSize) && remoteSize == localSize) {
                done += localSize;
                if (progress) progress(done, total);
                continue;
            }
        }
        const std::string localPath = core::toUtf8(it->path().wstring());
        const uint64_t base = done;
        const auto fileProgress = [&](uint64_t fileDone, uint64_t fileTotal) {
            if (progress) progress(base + fileDone, total);
        };
        if (!sftpUpload(hostId, localPath, remotePath, error, fileProgress, origin,
                        cancelled)) {
            return false;
        }
        done += localSize;
        if (progress) progress(done, total);
    }
    if (ec) {
        error = "cannot enumerate local directory";
        return false;
    }
    return true;
}

bool SshManager::sftpDownloadRecursive(
    const std::string& hostId, const std::string& remoteDirectory,
    const std::string& localDirectory, std::string& error,
    SftpProgressCallback progress, SshAccessOrigin origin,
    const std::atomic<bool>* cancelled, bool skipUnchanged) {
    namespace fs = std::filesystem;
    const fs::path localRoot(core::toWide(localDirectory));
    std::error_code ec;
    fs::create_directories(localRoot, ec);
    if (ec) {
        error = "cannot create local directory";
        return false;
    }

    std::function<bool(const std::string&, const fs::path&)> walk;
    walk = [&](const std::string& remotePath, const fs::path& localPath) -> bool {
        if (cancelled != nullptr && cancelled->load()) {
            error = "cancelled";
            return false;
        }
        std::vector<SftpEntry> entries;
        if (!sftpListEntries(hostId, remotePath, entries, error, origin)) {
            return false;
        }
        for (const auto& entry : entries) {
            if (cancelled != nullptr && cancelled->load()) {
                error = "cancelled";
                return false;
            }
            const std::string childRemote = joinRemotePath(remotePath, entry.name);
            const fs::path childLocal = localPath / core::toWide(entry.name);
            if (entry.directory) {
                std::error_code createError;
                fs::create_directories(childLocal, createError);
                if (createError) {
                    error = "cannot create local directory";
                    return false;
                }
                if (!walk(childRemote, childLocal)) return false;
                continue;
            }
            if (skipUnchanged) {
                std::error_code sizeError;
                const auto localSize = fs::file_size(childLocal, sizeError);
                if (!sizeError && localSize == entry.size) continue;
            }
            std::error_code createError;
            fs::create_directories(childLocal.parent_path(), createError);
            if (createError) {
                error = "cannot create local directory";
                return false;
            }
            if (!sftpDownload(hostId, childRemote, core::toUtf8(childLocal.wstring()),
                              error, progress, origin, cancelled)) {
                return false;
            }
        }
        return true;
    };
    return walk(remoteDirectory, localRoot);
}

bool SshManager::startShell(const std::string& hostId, int columns, int rows,
                            SshStreamCallback onData, std::string& error) {
    stopShell();
    SshHostConfig config;
    if (!impl_->lookup(hostId, config)) { error = "unknown SSH host"; return false; }
    std::shared_ptr<Impl::RemoteSession> remote;
    if (!impl_->ensureSession(hostId, config, remote, error)) return false;
    Impl::AccessScope scope(*impl_, remote, SshAccessOrigin::Manual);
    std::unique_lock<std::mutex> ioLock(remote->ioMutex, std::try_to_lock);
    if (!ioLock.owns_lock()) {
        error = "SSH session is busy";
        return false;
    }
    if (remote->broken.load()) {
        error = "remote connection lost; reconnect";
        return false;
    }
    LIBSSH2_CHANNEL* channel = impl_->retryPointer(
        *remote, [&] { return ::libssh2_channel_open_session(remote->connection.session); });
    if (channel == nullptr) {
        error = "cannot open SSH shell channel: " +
                libssh2Error(remote->connection.session, "channel error");
        return false;
    }
    const int ptyResult = impl_->retryValue(*remote, [&] {
        return ::libssh2_channel_request_pty_ex(channel, "xterm", 5, nullptr, 0,
                                                std::max(20, columns),
                                                std::max(5, rows), 0, 0);
    });
    if (ptyResult != 0) {
        error = "cannot allocate remote PTY: " +
                libssh2Error(remote->connection.session, "PTY error");
        ::libssh2_channel_free(channel);
        return false;
    }
    const int shellResult = impl_->retryValue(
        *remote, [&] { return ::libssh2_channel_shell(channel); });
    if (shellResult != 0) {
        error = "cannot start remote shell: " +
                libssh2Error(remote->connection.session, "shell error");
        ::libssh2_channel_free(channel);
        return false;
    }

    auto state = std::make_shared<Impl::ShellState>();
    state->session = remote;
    state->channel = channel;
    state->callback = std::move(onData);
    state->reader = std::thread([state]() {
        while (!state->stop.load() && !state->session->broken.load()) {
            std::vector<std::pair<std::string, bool>> chunks;
            bool eof = false;
            {
                std::unique_lock<std::mutex> lock(state->session->ioMutex,
                                                  std::try_to_lock);
                if (!lock.owns_lock()) {
                    waitSocket(state->session->connection.session,
                               state->session->connection.socket, 50);
                    continue;
                }
                if (state->stop.load() || state->session->broken.load() ||
                    state->channel == nullptr) {
                    break;
                }
                for (int stream = 0; stream < 2; ++stream) {
                    char buffer[8192];
                    size_t readBytes = 0;
                    for (;;) {
                        if (readBytes >= 32 * 1024) break;
                        const ssize_t count =
                            stream == 0
                                ? ::libssh2_channel_read(state->channel, buffer,
                                                         sizeof(buffer))
                                : ::libssh2_channel_read_stderr(state->channel, buffer,
                                                                sizeof(buffer));
                        if (count <= 0) break;
                        readBytes += static_cast<size_t>(count);
                        chunks.emplace_back(
                            std::string(buffer, static_cast<size_t>(count)),
                            stream == 1);
                    }
                }
                eof = ::libssh2_channel_eof(state->channel) != 0;
            }
            if (state->callback) {
                for (const auto& [chunk, stderrStream] : chunks) {
                    state->callback(chunk, stderrStream);
                }
            }
            if (eof) break;
            if (chunks.empty()) {
                waitSocket(state->session->connection.session,
                           state->session->connection.socket, 50);
            }
        }
        state->stop.store(true);
    });
    {
        std::lock_guard<std::mutex> lock(impl_->shellMutex);
        impl_->shell = state;
    }
    return true;
}

bool SshManager::writeShell(const std::string& data, std::string& error) {
    std::shared_ptr<Impl::ShellState> state;
    {
        std::lock_guard<std::mutex> lock(impl_->shellMutex);
        state = impl_->shell;
    }
    if (!state || state->stop.load() || state->session->broken.load()) {
        error = "SSH shell is not active";
        return false;
    }
    std::unique_lock<std::mutex> ioLock(state->session->ioMutex,
                                        std::try_to_lock);
    if (!ioLock.owns_lock()) {
        error = "SSH session is busy";
        return false;
    }
    if (state->stop.load() || state->channel == nullptr ||
        state->session->broken.load()) {
        error = "SSH shell is not active";
        return false;
    }
    size_t offset = 0;
    while (offset < data.size()) {
        if (state->stop.load() || state->session->broken.load()) {
            error = "SSH shell is not active";
            return false;
        }
        const ssize_t count = impl_->retryValue(*state->session, [&] {
            return ::libssh2_channel_write(state->channel, data.data() + offset,
                                           data.size() - offset);
        });
        if (count > 0) {
            offset += static_cast<size_t>(count);
        } else {
            error = "cannot write SSH shell: " +
                    libssh2Error(state->session->connection.session, "write error");
            return false;
        }
    }
    return true;
}

bool SshManager::resizeShell(int columns, int rows, std::string& error) {
    std::shared_ptr<Impl::ShellState> state;
    {
        std::lock_guard<std::mutex> lock(impl_->shellMutex);
        state = impl_->shell;
    }
    if (!state || state->stop.load() || state->session->broken.load()) {
        error = "SSH shell is not active";
        return false;
    }
    std::unique_lock<std::mutex> ioLock(state->session->ioMutex,
                                        std::try_to_lock);
    if (!ioLock.owns_lock()) {
        error = "SSH session is busy";
        return false;
    }
    if (state->stop.load() || state->channel == nullptr) {
        error = "SSH shell is not active";
        return false;
    }
    const int rc = impl_->retryValue(*state->session, [&] {
        return ::libssh2_channel_request_pty_size_ex(state->channel,
                                                      std::max(20, columns),
                                                      std::max(5, rows), 0, 0);
    });
    if (rc != 0) {
        error = "cannot resize remote PTY: " +
                libssh2Error(state->session->connection.session, "PTY error");
        return false;
    }
    return true;
}

void SshManager::stopShell() {
    std::shared_ptr<Impl::ShellState> state;
    {
        std::lock_guard<std::mutex> lock(impl_->shellMutex);
        state = std::move(impl_->shell);
        impl_->shell.reset();
    }
    if (!state) return;
    state->stop.store(true);
    if (state->reader.joinable()) state->reader.join();
    if (state->session) {
        std::unique_lock<std::mutex> ioLock(state->session->ioMutex,
                                            std::try_to_lock);
        if (ioLock.owns_lock() && state->channel != nullptr) {
            ::libssh2_channel_close(state->channel);
            ::libssh2_channel_free(state->channel);
            state->channel = nullptr;
        }
    }
    impl_->notifyConnectionChanged();
}

bool SshManager::shellActive() const {
    std::lock_guard<std::mutex> lock(impl_->shellMutex);
    return impl_->shell != nullptr && !impl_->shell->stop.load() &&
           impl_->shell->session != nullptr && !impl_->shell->session->broken.load();
}
void SshManager::shutdown() {
    disconnect();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->hosts.clear();
}

}  // namespace agent


