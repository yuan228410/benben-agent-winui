#pragma once

#include <string>
#include <vector>

namespace domain {

enum class ChatMode { Execute, Plan };

inline const char* chatModeName(ChatMode mode) {
    return mode == ChatMode::Plan ? "plan" : "execute";
}

inline ChatMode parseChatMode(const std::string& value) {
    return value == "plan" ? ChatMode::Plan : ChatMode::Execute;
}

inline bool validTodoStatus(const std::string& status) {
    return status == "pending" || status == "in_progress" ||
           status == "completed" || status == "cancelled";
}

struct TodoItem {
    std::string id;
    std::string content;
    std::string status = "pending";
    std::string priority = "medium";
    std::string evidence;
};

struct TodoList {
    std::string summary;
    std::vector<TodoItem> items;
};

inline std::vector<std::string> defaultPlanModeTools() {
    return {"list_dir",      "read_file",      "read_files",     "search",
            "glob",          "file_info",      "git_status",     "git_diff",
            "git_log",
            "git_show",      "git_blame",      "project_info",   "current_datetime",
            "http_fetch",    "ssh_list_hosts",  "ssh_inspect",    "sftp_list",
            "sftp_stat",     "sftp_read",      "list_jobs",      "job_output",
            "search_memory", "load_skill",     "csv_query",      "ics_agenda",
            "todo_write",    "scratch_file",   "delegate",       "inspect_image",
            "file_outline"};
}

}  // namespace domain
