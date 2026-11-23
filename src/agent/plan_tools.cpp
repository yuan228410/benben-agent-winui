#include "agent/plan_tools.hpp"

#include "agent/tools.hpp"
#include "core/json.hpp"
#include "core/strings.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace agent {
namespace {

constexpr size_t kScratchTextLimit = 2u * 1024u * 1024u;
constexpr int kMaxTodos = 50;
constexpr int kMaxListEntries = 500;

std::string stringArg(const core::Json& args, const char* key,
                      const std::string& fallback = {}) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isString()) {
        return value->string();
    }
    return fallback;
}

int intArg(const core::Json& args, const char* key, int fallback) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isNumber()) {
        return static_cast<int>(value->integer(fallback));
    }
    return fallback;
}

bool boolArg(const core::Json& args, const char* key, bool fallback) {
    if (const core::Json* value = args.find(key);
        value != nullptr && value->isBool()) {
        return value->boolean(fallback);
    }
    return fallback;
}

std::string lower(const std::string& text) {
    std::string out = text;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool samePath(const std::filesystem::path& left,
              const std::filesystem::path& right) {
    return lower(core::toUtf8(left.wstring())) ==
           lower(core::toUtf8(right.wstring()));
}

bool pathInside(const std::filesystem::path& parent,
                const std::filesystem::path& child) {
    const std::string parentText = lower(core::toUtf8(parent.wstring()));
    const std::string childText = lower(core::toUtf8(child.wstring()));
    if (childText.size() <= parentText.size()) return false;
    if (childText.compare(0, parentText.size(), parentText) != 0) return false;
    const char next = childText[parentText.size()];
    return next == '\\' || next == '/';
}

bool prepareScratch(ToolContext& context, std::filesystem::path& root,
                    std::string& error) {
    if (context.scratchRoot.empty()) {
        error = "scratch directory is unavailable";
        return false;
    }
    root = context.scratchRoot;
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec) {
        error = "cannot create scratch directory: " + ec.message();
        return false;
    }
    root = std::filesystem::weakly_canonical(root, ec);
    if (ec) {
        error = "cannot resolve scratch directory: " + ec.message();
        return false;
    }
    return true;
}

bool resolveScratchPath(ToolContext& context, const std::string& relative,
                        bool forWrite, std::filesystem::path& target,
                        std::string& error) {
    std::filesystem::path root;
    if (!prepareScratch(context, root, error)) return false;
    std::filesystem::path input(core::toWide(relative.empty() ? "." : relative));
    if (input.is_absolute()) {
        error = "path must be relative to the scratch directory";
        return false;
    }
    std::error_code ec;
    std::filesystem::path candidate = root / input;
    candidate = forWrite ? std::filesystem::weakly_canonical(candidate, ec)
                         : std::filesystem::weakly_canonical(candidate, ec);
    if (ec) {
        error = "cannot resolve path: " + ec.message();
        return false;
    }
    if (!samePath(root, candidate) && !pathInside(root, candidate)) {
        error = "path escapes the scratch directory";
        return false;
    }
    target = std::move(candidate);
    return true;
}

std::string readTextFile(const std::filesystem::path& path, std::string& error) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "cannot open file";
        return {};
    }
    std::string text((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
    if (text.size() > kScratchTextLimit) {
        error = "file exceeds 2MB";
        return {};
    }
    return text;
}

std::string todoListText(const domain::TodoList& todos) {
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
    return root.dump(2);
}

void addTool(ToolRegistry& registry, const std::string& name,
             const std::string& description, const char* parameters,
             Tool::Handler handler, Tool::DetailBuilder detail,
             const std::string& category) {
    Tool tool{name, description, core::Json::parse(parameters), false,
              std::move(handler), std::move(detail), "builtin", "", "core"};
    tool.category = category;
    registry.add(std::move(tool));
}

}  // namespace

void registerPlanTools(ToolRegistry& registry) {
    addTool(
        registry, "todo_write",
        "Replace the current todo list. Completed items must include factual evidence.",
        R"({"type":"object","properties":{"summary":{"type":"string","description":"One-line plan summary."},"items":{"type":"array","maxItems":50,"items":{"type":"object","properties":{"id":{"type":"string"},"content":{"type":"string"},"status":{"type":"string","enum":["pending","in_progress","completed","cancelled"]},"priority":{"type":"string","enum":["high","medium","low"]},"evidence":{"type":"string","description":"Required when status is completed: command, exit code, test result, file path or observation."}},"required":["content","status"]}}},"required":["items"]})",
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            if (context.todos == nullptr) {
                return {false, "error: todo list is unavailable"};
            }
            const core::Json* items = args.find("items");
            if (items == nullptr || !items->isArray()) {
                return {false, "error: items array is required"};
            }
            if (items->array().size() > static_cast<size_t>(kMaxTodos)) {
                return {false, "error: too many todo items (max 50)"};
            }
            domain::TodoList next;
            next.summary = stringArg(args, "summary");
            for (const auto& entry : items->array()) {
                if (!entry.isObject()) {
                    return {false, "error: each todo item must be an object"};
                }
                domain::TodoItem todo;
                todo.id = stringArg(entry, "id");
                todo.content = core::trimAscii(stringArg(entry, "content"));
                todo.status = lower(stringArg(entry, "status", "pending"));
                todo.priority = lower(stringArg(entry, "priority", "medium"));
                todo.evidence = core::trimAscii(stringArg(entry, "evidence"));
                if (todo.content.empty()) {
                    return {false, "error: todo content is required"};
                }
                if (todo.content.size() > 500) {
                    return {false, "error: todo content exceeds 500 characters"};
                }
                if (!domain::validTodoStatus(todo.status)) {
                    return {false, "error: invalid todo status '" + todo.status + "'"};
                }
                if (todo.priority != "high" && todo.priority != "medium" &&
                    todo.priority != "low") {
                    return {false, "error: invalid todo priority '" + todo.priority + "'"};
                }
                if (todo.status == "completed" && todo.evidence.empty()) {
                    return {false, "error: completed todo requires evidence"};
                }
                if (todo.id.empty() ||
                    std::any_of(next.items.begin(), next.items.end(),
                                [&](const domain::TodoItem& item) {
                                    return item.id == todo.id;
                                })) {
                    todo.id = std::to_string(next.items.size() + 1);
                }
                while (std::any_of(next.items.begin(), next.items.end(),
                                   [&](const domain::TodoItem& item) {
                                       return item.id == todo.id;
                                   })) {
                    todo.id = std::to_string(next.items.size() + 1) + "_" +
                              std::to_string(std::chrono::steady_clock::now()
                                                 .time_since_epoch()
                                                 .count());
                }
                next.items.push_back(std::move(todo));
            }
            *context.todos = next;
            if (context.onTodosChanged) context.onTodosChanged(next);
            return {true, todoListText(next)};
        },
        [](const core::Json& args) {
            const core::Json* items = args.find("items");
            return "summary: " + stringArg(args, "summary") + "\nitems: " +
                   std::to_string(items != nullptr && items->isArray()
                                      ? items->array().size()
                                      : 0);
        },
        "计划与待办");

    addTool(
        registry, "scratch_file",
        "Read and write temporary files inside the session scratch directory.",
        R"({"type":"object","properties":{"action":{"type":"string","enum":["list","read","write","edit","delete","move","copy","mkdir","cleanup"]},"path":{"type":"string"},"from":{"type":"string"},"to":{"type":"string"},"content":{"type":"string"},"old_string":{"type":"string"},"new_string":{"type":"string"},"replace_all":{"type":"boolean"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["action"]})",
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            const std::string action = lower(stringArg(args, "action"));
            if (action.empty()) return {false, "error: action is required"};
            if (action == "cleanup") {
                std::filesystem::path root;
                std::string error;
                if (!prepareScratch(context, root, error)) {
                    return {false, "error: " + error};
                }
                std::error_code ec;
                std::filesystem::remove_all(root, ec);
                if (ec) return {false, "error: " + ec.message()};
                std::filesystem::create_directories(root, ec);
                if (ec) return {false, "error: " + ec.message()};
                return {true, "scratch directory cleaned"};
            }

            std::filesystem::path target;
            std::string error;
            if (!resolveScratchPath(context, stringArg(args, "path"), action == "write" ||
                                                                      action == "edit" ||
                                                                      action == "mkdir",
                                    target, error)) {
                return {false, "error: " + error};
            }

            if (action == "list") {
                std::error_code ec;
                if (!std::filesystem::exists(target, ec) ||
                    !std::filesystem::is_directory(target, ec)) {
                    return {false, "error: scratch path is not a directory"};
                }
                std::string output;
                int count = 0;
                for (const auto& entry : std::filesystem::directory_iterator(target, ec)) {
                    if (ec || count >= kMaxListEntries) break;
                    const bool directory = entry.is_directory(ec);
                    output += directory ? "[dir] " : "      ";
                    output += core::toUtf8(entry.path().filename().wstring());
                    if (!directory) {
                        const auto size = entry.file_size(ec);
                        if (!ec) output += "  " + std::to_string(size) + " bytes";
                    }
                    output += "\n";
                    ++count;
                }
                return {true, output.empty() ? "(empty)" : output};
            }
            if (action == "read") {
                const std::string text = readTextFile(target, error);
                if (!error.empty()) return {false, "error: " + error};
                const int offset = std::max(1, intArg(args, "offset", 1));
                const int limit = std::max(1, std::min(intArg(args, "limit", 400), 2000));
                std::string out;
                int line = 1;
                size_t start = 0;
                while (start <= text.size()) {
                    const size_t end = text.find('\n', start);
                    if (line >= offset && line < offset + limit) {
                        out += std::to_string(line) + " | " +
                               text.substr(start, end == std::string::npos
                                                     ? std::string::npos
                                                     : end - start) +
                               "\n";
                    }
                    if (end == std::string::npos) break;
                    start = end + 1;
                    ++line;
                }
                return {true, out.empty() ? "(empty)" : out};
            }
            if (action == "write") {
                const std::string content = stringArg(args, "content");
                if (content.size() > kScratchTextLimit) {
                    return {false, "error: content exceeds 2MB"};
                }
                std::error_code ec;
                std::filesystem::create_directories(target.parent_path(), ec);
                if (ec) return {false, "error: " + ec.message()};
                std::ofstream output(target, std::ios::binary | std::ios::trunc);
                if (!output) return {false, "error: cannot open file for writing"};
                output.write(content.data(), static_cast<std::streamsize>(content.size()));
                if (!output) return {false, "error: cannot write file"};
                return {true, "wrote " + std::to_string(content.size()) + " bytes"};
            }
            if (action == "edit") {
                std::string text = readTextFile(target, error);
                if (!error.empty()) return {false, "error: " + error};
                const std::string oldText = stringArg(args, "old_string");
                const std::string newText = stringArg(args, "new_string");
                if (oldText.empty()) return {false, "error: old_string is required"};
                const bool replaceAll = boolArg(args, "replace_all", false);
                size_t position = text.find(oldText);
                if (position == std::string::npos) {
                    return {false, "error: old_string not found"};
                }
                int count = 0;
                do {
                    text.replace(position, oldText.size(), newText);
                    ++count;
                    if (!replaceAll) break;
                    position = text.find(oldText, position + newText.size());
                } while (position != std::string::npos);
                std::ofstream output(target, std::ios::binary | std::ios::trunc);
                if (!output) return {false, "error: cannot open file for writing"};
                output.write(text.data(), static_cast<std::streamsize>(text.size()));
                if (!output) return {false, "error: cannot write file"};
                return {true, "replaced " + std::to_string(count) + " occurrence(s)"};
            }
            if (action == "mkdir") {
                std::error_code ec;
                std::filesystem::create_directories(target, ec);
                if (ec) return {false, "error: " + ec.message()};
                return {true, "created directory"};
            }
            if (action == "delete") {
                std::filesystem::path root;
                if (!prepareScratch(context, root, error)) {
                    return {false, "error: " + error};
                }
                if (samePath(root, target)) {
                    return {false, "error: use cleanup to clear the scratch directory"};
                }
                std::error_code ec;
                if (!std::filesystem::exists(target, ec)) {
                    return {false, "error: path does not exist"};
                }
                const auto removed = std::filesystem::remove_all(target, ec);
                if (ec) return {false, "error: " + ec.message()};
                return {true, "removed " + std::to_string(removed) + " path(s)"};
            }
            if (action == "move" || action == "copy") {
                std::filesystem::path from;
                std::filesystem::path to;
                if (!resolveScratchPath(context, stringArg(args, "from"), false,
                                        from, error) ||
                    !resolveScratchPath(context, stringArg(args, "to"), true, to,
                                        error)) {
                    return {false, "error: " + error};
                }
                std::error_code ec;
                if (!std::filesystem::exists(from, ec)) {
                    return {false, "error: source does not exist"};
                }
                std::filesystem::create_directories(to.parent_path(), ec);
                if (ec) return {false, "error: " + ec.message()};
                if (action == "move") {
                    std::filesystem::rename(from, to, ec);
                } else if (std::filesystem::is_directory(from, ec)) {
                    std::filesystem::copy(from, to,
                                          std::filesystem::copy_options::recursive |
                                              std::filesystem::copy_options::overwrite_existing,
                                          ec);
                } else {
                    std::filesystem::copy_file(
                        from, to, std::filesystem::copy_options::overwrite_existing, ec);
                }
                if (ec) return {false, "error: " + ec.message()};
                return {true, (action == "move" ? "moved " : "copied ") +
                                  stringArg(args, "from") + " -> " +
                                  stringArg(args, "to")};
            }
            return {false, "error: unsupported action '" + action + "'"};
        },
        [](const core::Json& args) {
            return "action: " + stringArg(args, "action") +
                   "\npath: " + stringArg(args, "path");
        },
        "计划与待办");
}

}  // namespace agent
