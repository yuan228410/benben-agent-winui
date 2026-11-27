#include "storage/session_store.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <chrono>
#include <utility>
#include <thread>
#include <random>
#include <sstream>

#include "core/strings.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace storage {
namespace {

constexpr int kVersion = 1;

std::string localDate() {
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
    return buffer;
}

std::string localIsoTime() {
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02uT%02u:%02u:%02u", st.wYear,
                  st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buffer;
}

bool removeSucceeded(const std::error_code& error) {
    return !error || error == std::errc::no_such_file_or_directory;
}

bool removeAllWithRetry(const std::filesystem::path& path) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            std::error_code error;
            std::filesystem::remove_all(path, error);
            std::error_code existsError;
            const bool exists = std::filesystem::exists(path, existsError);
            if (removeSucceeded(error) && (!exists || existsError)) return true;
            std::this_thread::sleep_for(
                std::chrono::milliseconds(std::min(200, 20 + attempt * 10)));
        }
        return false;
}

std::recursive_mutex& sessionMutex() {
    static std::recursive_mutex mutex;
    return mutex;
}

std::string randomHex8() {
    static thread_local std::mt19937 generator{std::random_device{}()};
    std::uniform_int_distribution<int> distribution(0, 15);
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 8; ++i) out.push_back(digits[distribution(generator)]);
    return out;
}

std::wstring safeSegment(const std::string& value, const wchar_t* fallback) {
    std::wstring out;
    for (const wchar_t c : core::toWide(value)) {
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
            (c >= L'0' && c <= L'9') || c == L'-' || c == L'_' || c == L'.') {
            out.push_back(c);
        } else {
            out.push_back(L'_');
        }
    }
    while (!out.empty() && out.front() == L'.') out.erase(out.begin());
    if (out.empty()) out = fallback;
    return out;
}

std::string trimTitle(const std::string& text, size_t limit = 48) {
    std::string flat;
    bool lastSpace = false;
    for (const char c : text) {
        if (c == '\r' || c == '\n' || c == '\t') {
            if (!lastSpace && !flat.empty()) flat.push_back(' ');
            lastSpace = true;
            continue;
        }
        flat.push_back(c);
        lastSpace = c == ' ';
    }
    while (!flat.empty() && flat.back() == ' ') flat.pop_back();
    const std::wstring wide = core::toWide(flat);
    if (wide.size() <= limit) return flat;
    return core::toUtf8(wide.substr(0, limit)) + "...";
}

std::filesystem::path sidecarPath(const std::filesystem::path& sessionPath) {
    std::filesystem::path path = sessionPath;
    path += L".meta";
    return path;
}

core::Json todoListJson(const domain::TodoList& todos) {
    core::Json root = core::Json::makeObject();
    root.set("summary", core::Json(todos.summary));
    core::Json items = core::Json::makeArray();
    for (const auto& todo : todos.items) {
        core::Json item = core::Json::makeObject();
        item.set("id", core::Json(todo.id));
        item.set("content", core::Json(todo.content));
        item.set("status", core::Json(todo.status));
        item.set("priority", core::Json(todo.priority));
        item.set("evidence", core::Json(todo.evidence));
        items.push(std::move(item));
    }
    root.set("items", std::move(items));
    return root;
}

void readTodoList(const core::Json& root, domain::TodoList& todos) {
    todos = {};
    if (const core::Json* summary = root.find("summary");
        summary != nullptr && summary->isString()) {
        todos.summary = summary->string();
    }
    const core::Json* items = root.find("items");
    if (items == nullptr || !items->isArray()) return;
    for (const auto& entry : items->array()) {
        if (!entry.isObject()) continue;
        domain::TodoItem todo;
        const auto read = [&](const char* key, std::string& value) {
            if (const core::Json* item = entry.find(key);
                item != nullptr && item->isString()) {
                value = item->string();
            }
        };
        read("id", todo.id);
        read("content", todo.content);
        read("status", todo.status);
        read("priority", todo.priority);
        read("evidence", todo.evidence);
        if (todo.id.empty()) todo.id = std::to_string(todos.items.size() + 1);
        if (!domain::validTodoStatus(todo.status)) todo.status = "pending";
        if (todo.priority.empty()) todo.priority = "medium";
        todos.items.push_back(std::move(todo));
    }
}

void writeSidecar(const std::filesystem::path& sessionPath, const SessionMeta& meta,
                  const std::string& title) {
    core::Json root = core::Json::makeObject();
    root.set("_type", core::Json("session_meta"));
    root.set("version", core::Json(1));
    root.set("uuid", core::Json(meta.uuid));
    root.set("sequence", core::Json(meta.sequence));
    root.set("created", core::Json(meta.created));
    root.set("model", core::Json(meta.model));
    root.set("persona_id", core::Json(meta.personaId));
    root.set("workspace", core::Json(meta.workspace));
    root.set("workspace_id", core::Json(meta.workspaceId));
    root.set("title", core::Json(title));
    root.set("chat_mode", core::Json(domain::chatModeName(meta.mode)));
    root.set("todos", todoListJson(meta.todos));
    const std::filesystem::path target = sidecarPath(sessionPath);
    static std::atomic<unsigned> temporaryId{0};
    const std::filesystem::path temporary =
        target.wstring() + L".tmp." + std::to_wstring(::GetCurrentProcessId()) + L"." +
        std::to_wstring(temporaryId.fetch_add(1));
    std::error_code ec;
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) {
            core::logWarn("session sidecar write failed: cannot open " +
                          core::toUtf8(temporary.wstring()));
            return;
        }
        const std::string text = root.dump();
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.put('\n');
        out.flush();
        if (!out) {
            out.close();
            std::filesystem::remove(temporary, ec);
            return;
        }
    }
    if (!::MoveFileExW(temporary.c_str(), target.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, ec);
    }
}

bool readSidecar(const std::filesystem::path& sessionPath, SessionMeta& meta) {
    std::ifstream input(sidecarPath(sessionPath), std::ios::binary);
    if (!input) return false;
    std::string line;
    if (!std::getline(input, line) || line.empty()) return false;
    std::string parseError;
    const core::Json root = core::Json::parse(line, &parseError);
    if (!parseError.empty() || !root.isObject()) return false;
    const auto* type = root.find("_type");
    if (type == nullptr || !type->isString() || type->string() != "session_meta") {
        return false;
    }
    const auto readString = [&](const char* key, std::string& value) {
        if (const auto* item = root.find(key); item != nullptr && item->isString()) {
            value = item->string();
        }
    };
    readString("uuid", meta.uuid);
    readString("created", meta.created);
    readString("model", meta.model);
    readString("persona_id", meta.personaId);
    readString("workspace", meta.workspace);
    readString("workspace_id", meta.workspaceId);
    readString("title", meta.title);
    if (const auto* chatMode = root.find("chat_mode");
        chatMode != nullptr && chatMode->isString()) {
        meta.mode = domain::parseChatMode(chatMode->string());
    }
    if (const auto* todos = root.find("todos");
        todos != nullptr && todos->isObject()) {
        readTodoList(*todos, meta.todos);
    }
    if (const auto* sequence = root.find("sequence");
        sequence != nullptr && sequence->isNumber()) {
        meta.sequence = static_cast<int>(sequence->integer(meta.sequence));
    }
    return !meta.uuid.empty();
}

void scanSessionFile(const std::filesystem::path& sessionPath, SessionMeta& meta) {
    std::ifstream input(sessionPath, std::ios::binary);
    if (!input) return;
    std::string line;
    int lineNumber = 0;
    bool explicitTitle = false;
    while (std::getline(input, line)) {
        ++lineNumber;
        if (line.empty()) continue;
        const bool first = lineNumber == 1;
        const bool titleLine = line.find("\"title\"") != std::string::npos;
        const bool userLine = meta.title.empty() &&
                              line.find("\"user\"") != std::string::npos;
        if (!first && !titleLine && !userLine) continue;
        std::string parseError;
        const core::Json record = core::Json::parse(line, &parseError);
        if (!parseError.empty() || !record.isObject()) continue;
        const core::Json* type = record.find("_type");
        const std::string kind =
            type != nullptr && type->isString() ? type->string() : "";
        if (first || kind == "meta") {
            if (const auto* uuid = record.find("uuid"); uuid && uuid->isString()) {
                meta.uuid = uuid->string();
            }
            if (const auto* created = record.find("created");
                created && created->isString()) {
                meta.created = created->string();
            }
            if (const auto* model = record.find("model"); model && model->isString()) {
                meta.model = model->string();
            }
            if (const auto* persona = record.find("persona_id");
                persona && persona->isString()) {
                meta.personaId = persona->string();
            }
            if (const auto* workspace = record.find("workspace");
                workspace && workspace->isString()) {
                meta.workspace = workspace->string();
            }
            if (const auto* workspaceId = record.find("workspace_id");
                workspaceId && workspaceId->isString()) {
                meta.workspaceId = workspaceId->string();
            }
            if (const auto* seq = record.find("sequence"); seq && seq->isNumber()) {
                meta.sequence = static_cast<int>(seq->integer(meta.sequence));
            }
        } else if (kind == "title") {
            if (const auto* title = record.find("title"); title && title->isString()) {
                meta.title = title->string();
                explicitTitle = true;
            }
        } else if (meta.title.empty() && kind == "message") {
            const core::Json* role = record.find("role");
            const core::Json* content = record.find("content");
            if (role != nullptr && role->isString() && role->string() == "user" &&
                content != nullptr && content->isString()) {
                meta.title = trimTitle(content->string());
            }
        }
        if (explicitTitle) break;
    }
}

int sequenceFromName(const std::string& name) {
    int value = 0;
    size_t index = 0;
    while (index < name.size() && name[index] >= '0' && name[index] <= '9') {
        value = value * 10 + (name[index] - '0');
        ++index;
    }
    return index == 0 ? 0 : value;
}

core::Json messageRecord(const domain::Message& message) {
    core::Json record = core::Json::makeObject();
    record.set("_type", core::Json("message"));
    record.set("role", core::Json(message.role));
    record.set("content", core::Json(message.content));
    if (!message.reasoning.empty()) {
        record.set("reasoning", core::Json(message.reasoning));
    }
    if (!message.reasoningSignature.empty()) {
        record.set("reasoning_signature", core::Json(message.reasoningSignature));
    }
    if (!message.toolCalls.empty()) {
        core::Json calls = core::Json::makeArray();
        for (const auto& call : message.toolCalls) {
            core::Json entry = core::Json::makeObject();
            entry.set("id", core::Json(call.id));
            entry.set("name", core::Json(call.name));
            entry.set("arguments", core::Json(call.arguments));
            calls.push(std::move(entry));
        }
        record.set("tool_calls", std::move(calls));
    }
    if (!message.toolCallId.empty()) {
        record.set("tool_call_id", core::Json(message.toolCallId));
    }
    if (!message.toolName.empty()) {
        record.set("tool_name", core::Json(message.toolName));
    }
    if (message.compact) {
        record.set("_compact", core::Json(true));
        core::Json info = core::Json::makeObject();
        info.set("before_messages", core::Json(message.compactInfo.beforeMessages));
        info.set("after_messages", core::Json(message.compactInfo.afterMessages));
        info.set("kept_messages", core::Json(message.compactInfo.keptMessages));

        info.set("before_tokens", core::Json(message.compactInfo.beforeTokens));
        info.set("after_tokens", core::Json(message.compactInfo.afterTokens));
        info.set("trigger", core::Json(message.compactInfo.trigger));
        record.set("_compact_meta", std::move(info));
    }
    if (!message.images.empty()) {
        core::Json images = core::Json::makeArray();
        for (const auto& image : message.images) images.push(core::Json(image));
        record.set("images", std::move(images));
    }
    return record;
}

bool appendLine(const std::string& path, const std::string& line, std::string& error) {
    std::ofstream out(std::filesystem::path(core::toWide(path)),
                      std::ios::binary | std::ios::app);
    if (!out) {
        error = "cannot open session file";
        return false;
    }
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.put('\n');
    out.flush();
    if (!out) {
        error = "cannot write session file";
        return false;
    }
    return true;
}

bool rewriteSessionFile(const std::string& path, const std::vector<std::string>& lines,
                        std::string& error) {
    const std::filesystem::path target(core::toWide(path));
    static std::atomic<unsigned> temporaryId{0};
    const std::filesystem::path temporary =
        target.wstring() + L".tmp." + std::to_wstring(::GetCurrentProcessId()) +
        L"." + std::to_wstring(temporaryId.fetch_add(1));
    std::error_code ec;
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot open session file for rewrite";
            return false;
        }
        for (const auto& line : lines) {
            out.write(line.data(), static_cast<std::streamsize>(line.size()));
            out.put('\n');
        }
        out.flush();
        if (!out) {
            out.close();
            std::filesystem::remove(temporary, ec);
            error = "cannot write session file";
            return false;
        }
    }
    if (!::MoveFileExW(temporary.c_str(), target.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, ec);
        error = "cannot replace session file";
        return false;
    }
    return true;
}

std::string makeSnippet(const std::string& content, const std::string& needle) {
    std::string flat;
    flat.reserve(content.size());
    bool space = false;
    for (const char c : content) {
        if (c == '\r' || c == '\n' || c == '\t') {
            if (!space && !flat.empty()) flat.push_back(' ');
            space = true;
            continue;
        }
        flat.push_back(c);
        space = c == ' ';
    }
    const std::string lower = core::lowerAscii(flat);
    const size_t found = lower.find(needle);
    if (found == std::string::npos) return {};
    size_t start = found > 24 ? found - 24 : 0;
    size_t end = std::min(flat.size(), found + needle.size() + 48);
    while (start > 0 && (static_cast<unsigned char>(flat[start]) & 0xC0) == 0x80) --start;
    while (end < flat.size() && (static_cast<unsigned char>(flat[end]) & 0xC0) == 0x80) ++end;
    std::string snippet;
    if (start > 0) snippet += "...";
    snippet += flat.substr(start, end - start);
    if (end < flat.size()) snippet += "...";
    return snippet;
}

}  // namespace

SessionStore::SessionStore(std::wstring directory) {
    directory_ = directory.empty() ? core::joinPath(core::appDataDir(), L"sessions")
                                   : std::move(directory);
}

bool SessionStore::create(const std::string& model, const std::string& personaId,
                          const std::string& workspaceId, const std::string& workspace,
                          SessionMeta& meta, std::string& error) {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    core::ensureDir(directory_);
    const std::wstring personaDirectory =
        core::joinPath(directory_, safeSegment(personaId, L"default"));
    const std::wstring workspaceDirectory =
        core::joinPath(personaDirectory, safeSegment(workspaceId, L"default"));
    core::ensureDir(personaDirectory);
    core::ensureDir(workspaceDirectory);
    int sequence = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(
             std::filesystem::path(workspaceDirectory), ec)) {
        if (!entry.is_regular_file()) continue;
        const std::string name = core::toUtf8(entry.path().filename().wstring());
        if (name.size() < 6 || name.substr(name.size() - 6) != ".jsonl") continue;
        sequence = std::max(sequence, sequenceFromName(name));
    }
    ++sequence;

    meta = {};
    meta.uuid = randomHex8();
    meta.sequence = sequence;
    meta.created = localIsoTime();
    meta.model = model;
    meta.personaId = personaId;
    meta.workspace = workspace;
    meta.workspaceId = workspaceId;
    const std::string filename = [&] {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%03d-%s-%s.jsonl", sequence,
                      localDate().c_str(), meta.uuid.c_str());
        return std::string(buffer);
    }();
    meta.path = core::toUtf8(core::joinPath(workspaceDirectory, core::toWide(filename)));

    core::Json record = core::Json::makeObject();
    record.set("_type", core::Json("meta"));
    record.set("version", core::Json(kVersion));
    record.set("uuid", core::Json(meta.uuid));
    record.set("sequence", core::Json(meta.sequence));
    record.set("created", core::Json(meta.created));
    record.set("model", core::Json(meta.model));
    record.set("persona_id", core::Json(meta.personaId));
    record.set("workspace", core::Json(meta.workspace));
    record.set("workspace_id", core::Json(meta.workspaceId));
    if (!appendLine(meta.path, record.dump(), error)) return false;
    writeSidecar(std::filesystem::path(core::toWide(meta.path)), meta, {});
    return true;
}

bool SessionStore::appendMessage(const SessionMeta& meta, const domain::Message& message,
                                 std::string& error) {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    return appendLine(meta.path, messageRecord(message).dump(), error);
}

bool SessionStore::appendCompact(const SessionMeta& meta, const std::string& summary,
                                 const std::vector<domain::Message>& tail,
                                 const domain::CompactInfo& info, std::string& error) {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    core::Json record = core::Json::makeObject();
    record.set("_type", core::Json("compact"));
    record.set("version", core::Json(1));
    record.set("summary", core::Json(summary));
    record.set("tail_count", core::Json(static_cast<int64_t>(tail.size())));

    domain::Message summaryMessage;
    summaryMessage.role = "user";
    summaryMessage.content = domain::kCompactSummaryPrefix + summary;
    summaryMessage.compact = true;
    summaryMessage.compactInfo = info;

    std::vector<std::string> lines;
    lines.reserve(tail.size() + 2);
    lines.push_back(record.dump());
    lines.push_back(messageRecord(summaryMessage).dump());
    for (const auto& message : tail) {
        lines.push_back(messageRecord(message).dump());
    }

    const std::filesystem::path path(core::toWide(meta.path));
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
        error = "cannot inspect session file for compact";
        return false;
    }
    std::vector<std::string> allLines;
    if (exists) {
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            error = "cannot open session file for compact";
            return false;
        }
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty()) allLines.push_back(std::move(line));
        }
        if (!input.eof() && input.fail()) {
            error = "cannot read session file for compact";
            return false;
        }
    }
    allLines.insert(allLines.end(), std::make_move_iterator(lines.begin()),
                    std::make_move_iterator(lines.end()));
    return rewriteSessionFile(meta.path, allLines, error);
}

bool SessionStore::setTitle(const SessionMeta& meta, const std::string& title,
                            std::string& error) {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    core::Json record = core::Json::makeObject();
    record.set("_type", core::Json("title"));
    record.set("title", core::Json(title));
    if (!appendLine(meta.path, record.dump(), error)) return false;
    writeSidecar(std::filesystem::path(core::toWide(meta.path)), meta, title);
    return true;
}

bool SessionStore::saveState(const SessionMeta& meta, std::string& error) {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    if (meta.path.empty()) {
        error = "session path is empty";
        return false;
    }
    writeSidecar(std::filesystem::path(core::toWide(meta.path)), meta, meta.title);
    return true;
}

std::vector<SessionMeta> SessionStore::list(const std::string& personaId) const {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    std::vector<SessionMeta> result;
    std::vector<std::pair<std::filesystem::path, SessionMeta>> pendingSidecars;
    std::error_code ec;
    std::filesystem::directory_iterator personas(std::filesystem::path(directory_), ec);
    if (ec) return result;

    for (const auto& personaEntry : personas) {
        if (!personaEntry.is_directory()) continue;
        const std::string directoryPersona =
            core::toUtf8(personaEntry.path().filename().wstring());
        if (!personaId.empty() &&
            directoryPersona != core::toUtf8(safeSegment(personaId, L"default"))) {
            continue;
        }
        std::error_code workspaceEc;
        std::filesystem::directory_iterator workspaces(personaEntry.path(), workspaceEc);
        if (workspaceEc) continue;
        for (const auto& workspaceEntry : workspaces) {
            if (!workspaceEntry.is_directory()) continue;
            std::error_code fileEc;
            std::filesystem::directory_iterator files(workspaceEntry.path(), fileEc);
            if (fileEc) continue;
            for (const auto& entry : files) {
                if (!entry.is_regular_file()) continue;
                const std::string filename =
                    core::toUtf8(entry.path().filename().wstring());
                if (filename.size() < 6 ||
                    filename.substr(filename.size() - 6) != ".jsonl") {
                    continue;
                }

                SessionMeta meta;
                meta.path = core::toUtf8(entry.path().wstring());
                meta.personaId = directoryPersona;
                meta.workspaceId =
                    core::toUtf8(workspaceEntry.path().filename().wstring());
                meta.sequence = sequenceFromName(filename);

                const bool indexed = readSidecar(entry.path(), meta);
                if (!indexed || meta.title.empty()) {
                    const std::string previousTitle = meta.title;
                    scanSessionFile(entry.path(), meta);
                    if (!indexed || meta.title != previousTitle) {
                        pendingSidecars.emplace_back(entry.path(), meta);
                    }
                }
                if (meta.uuid.empty()) continue;
                if (!personaId.empty() && meta.personaId != personaId) continue;
                if (meta.title.empty()) meta.title = "新对话";
                result.push_back(std::move(meta));
            }
        }
    }

    for (const auto& [path, pending] : pendingSidecars) {
        writeSidecar(path, pending, pending.title);
    }

    std::sort(result.begin(), result.end(),
              [](const SessionMeta& a, const SessionMeta& b) {
                  if (a.sequence != b.sequence) return a.sequence > b.sequence;
                  return a.path > b.path;
              });
    return result;
}

std::vector<SessionMeta> SessionStore::search(const std::string& query, size_t limit) const {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    std::vector<SessionMeta> matches;
    const std::string needle = core::lowerAscii(query);
    if (needle.empty() || limit == 0) return matches;

    for (SessionMeta meta : list()) {
        bool matched = core::lowerAscii(meta.title).find(needle) != std::string::npos;
        std::string snippet;
        if (!matched) {
            std::vector<domain::Message> messages;
            std::string error;
            if (load(meta, messages, error)) {
                for (const auto& message : messages) {
                    snippet = makeSnippet(message.content, needle);
                    if (!snippet.empty()) {
                        matched = true;
                        break;
                    }
                }
            }
        }
        if (!matched) continue;
        meta.snippet = std::move(snippet);
        matches.push_back(std::move(meta));
        if (matches.size() >= limit) break;
    }
    return matches;
}

bool SessionStore::load(const SessionMeta& meta, std::vector<domain::Message>& messages,
                        std::string& error) const {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    messages.clear();
    std::ifstream input(std::filesystem::path(core::toWide(meta.path)), std::ios::binary);
    if (!input) {
        error = "cannot open session file";
        return false;
    }
    std::string line;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        std::string parseError;
        const core::Json record = core::Json::parse(line, &parseError);
        if (!parseError.empty() || !record.isObject()) continue;
        const core::Json* type = record.find("_type");
        const std::string kind = type != nullptr && type->isString() ? type->string() : "";
        if (kind == "compact") {
            messages.clear();
            continue;
        }
        if (kind != "message") continue;
        const core::Json* role = record.find("role");
        if (role == nullptr || !role->isString()) continue;
        if (role->string() == "system") continue;
        domain::Message message;
        message.role = role->string();
        if (const core::Json* content = record.find("content");
            content != nullptr && content->isString()) {
            message.content = content->string();
        }
        if (const core::Json* reasoning = record.find("reasoning");
            reasoning != nullptr && reasoning->isString()) {
            message.reasoning = reasoning->string();
        }
        if (const core::Json* signature = record.find("reasoning_signature");
            signature != nullptr && signature->isString()) {
            message.reasoningSignature = signature->string();
        }
        if (const core::Json* callId = record.find("tool_call_id");
            callId != nullptr && callId->isString()) {
            message.toolCallId = callId->string();
        }
        if (const core::Json* toolName = record.find("tool_name");
            toolName != nullptr && toolName->isString()) {
            message.toolName = toolName->string();
        }
        if (const core::Json* compact = record.find("_compact");
            compact != nullptr && compact->isBool()) {
            message.compact = compact->boolean(false);
        }
        if (message.compact) {
            const core::Json* meta = record.find("_compact_meta");
            if (meta != nullptr && meta->isObject()) {
                if (const auto* value = meta->find("before_messages");
                    value != nullptr && value->isNumber()) {
                    message.compactInfo.beforeMessages =
                        static_cast<int>(value->integer());
                }
                if (const auto* value = meta->find("after_messages");
                    value != nullptr && value->isNumber()) {
                    message.compactInfo.afterMessages =
                        static_cast<int>(value->integer());
                }
                if (const auto* value = meta->find("kept_messages");
                    value != nullptr && value->isNumber()) {
                    message.compactInfo.keptMessages =
                        static_cast<int>(value->integer());
                }
                if (const auto* value = meta->find("before_tokens");
                    value != nullptr && value->isNumber()) {
                    message.compactInfo.beforeTokens = value->integer();
                }
                if (const auto* value = meta->find("after_tokens");
                    value != nullptr && value->isNumber()) {
                    message.compactInfo.afterTokens = value->integer();
                }
                if (const auto* value = meta->find("trigger");
                    value != nullptr && value->isString()) {
                    message.compactInfo.trigger = value->string();
                }
            }
        }
        if (const core::Json* images = record.find("images");
            images != nullptr && images->isArray()) {
            for (const auto& image : images->array()) {
                if (image.isString()) message.images.push_back(image.string());
            }
        }
        if (const core::Json* calls = record.find("tool_calls");
            calls != nullptr && calls->isArray()) {
            for (const auto& entry : calls->array()) {
                if (!entry.isObject()) continue;
                domain::ToolCall call;
                if (const auto* id = entry.find("id"); id && id->isString()) {
                    call.id = id->string();
                }
                if (const auto* name = entry.find("name"); name && name->isString()) {
                    call.name = name->string();
                }
                if (const auto* args = entry.find("arguments"); args && args->isString()) {
                    call.arguments = args->string();
                }
                message.toolCalls.push_back(std::move(call));
            }
        }
        messages.push_back(std::move(message));
    }
    return true;
}

bool SessionStore::remove(const SessionMeta& meta) const {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    const std::filesystem::path path(core::toWide(meta.path));
    std::error_code ec;
    std::filesystem::remove(sidecarPath(path), ec);
    ec.clear();
    std::filesystem::remove(path, ec);
    return removeSucceeded(ec);
}

bool SessionStore::removeWorkspace(const std::string& personaId,
                                   const std::string& workspaceId) const {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    const std::wstring directory =
        core::joinPath(core::joinPath(directory_,
                                      safeSegment(personaId, L"default")),
                       safeSegment(workspaceId, L"default"));
    return removeAllWithRetry(std::filesystem::path(directory));
}

bool SessionStore::removePersona(const std::string& personaId) const {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    const std::wstring directory =
        core::joinPath(directory_, safeSegment(personaId, L"default"));
    return removeAllWithRetry(std::filesystem::path(directory));
}

bool SessionStore::reset(std::string& error) const {
    std::lock_guard<std::recursive_mutex> sessionLock(sessionMutex());
    if (!removeAllWithRetry(std::filesystem::path(directory_))) {
        error = "cannot reset sessions";
        return false;
    }
    error.clear();
    return true;
}

}  // namespace storage
