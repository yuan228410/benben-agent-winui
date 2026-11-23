#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "domain/chat.hpp"
#include "domain/persona.hpp"
#include "domain/plan.hpp"

namespace domain {

enum class SubagentKind { Explore, Review, Compare, Summarize };
enum class SubagentStatus {
    Queued,
    Running,
    Completed,
    Failed,
    Cancelled,
};

inline const char* subagentKindName(SubagentKind kind) {
    switch (kind) {
        case SubagentKind::Review: return "review";
        case SubagentKind::Compare: return "compare";
        case SubagentKind::Summarize: return "summarize";
        default: return "explore";
    }
}

inline SubagentKind parseSubagentKind(const std::string& value) {
    if (value == "review") return SubagentKind::Review;
    if (value == "compare") return SubagentKind::Compare;
    if (value == "summarize") return SubagentKind::Summarize;
    return SubagentKind::Explore;
}

inline const char* subagentStatusName(SubagentStatus status) {
    switch (status) {
        case SubagentStatus::Running: return "running";
        case SubagentStatus::Completed: return "completed";
        case SubagentStatus::Failed: return "failed";
        case SubagentStatus::Cancelled: return "cancelled";
        default: return "queued";
    }
}

struct SubagentProfile {
    std::string id;
    std::string name;
    bool enabled = false;
    std::string systemPrompt;
    std::vector<std::string> allowedTools;
    std::string model;
    int timeoutSeconds = 480;
    int maxSteps = 12;
    bool autoDelegate = false;
    bool showInMenu = true;
};

struct SubagentSettings {
    int maxConcurrent = 3;
    int queueLimit = 12;
    int timeoutSeconds = 480;
    int maxSteps = 12;
    bool autoDelegate = false;
    int maxFanoutPerTurn = 3;
    bool inheritParentModel = true;
    std::string contextMode = "task_only";
    bool inheritPersonaTools = true;
    bool allowHttp = true;
    bool allowSshRead = true;
    bool autoApproveReadonly = true;
    bool requireWaitBeforeFinal = true;
    bool persistReports = false;
    int reportMaxChars = 16000;
    bool cleanupOnExit = true;
    std::string communicationMode = "parent_only";
    int maxContextFromSubagentChars = 8000;
};

struct SubagentConfig {
    int schemaVersion = 2;
    SubagentSettings settings;
    std::vector<SubagentProfile> profiles;
};

struct SubagentRequest {
    SubagentKind kind = SubagentKind::Explore;
    std::string name;
    std::string task;
    std::string context;
};

struct ImageInspectRequest {
    std::vector<std::string> paths;
    std::string question;
    std::string scratchPath;
};

struct SubagentParentContext {
    std::string sessionId;
    std::string workspacePath;
    std::string remoteHostId;
    std::string remoteRoot;
    std::string personaPrompt;
    Connection connection;
    PersonaToolPolicy toolPolicy;
    ChatMode mode = ChatMode::Execute;
};

struct SubagentSnapshot {
    std::string id;
    std::string sessionId;
    std::string profileId;
    std::string name;
    std::string task;
    SubagentKind kind = SubagentKind::Explore;
    SubagentStatus status = SubagentStatus::Queued;
    std::string error;
    std::string report;
    std::string currentTool;
    int64_t createdAt = 0;
    int64_t startedAt = 0;
    int64_t finishedAt = 0;
    int64_t promptTokens = 0;
    int64_t completionTokens = 0;
};

inline std::vector<std::string> defaultSubagentTools() {
    return {"list_dir",      "read_file",      "search",       "glob",
            "file_info",     "git_status",     "git_diff",     "git_log",
            "git_show",      "git_blame",      "project_info", "current_datetime",
            "http_fetch",    "ssh_list_hosts",  "ssh_inspect",  "sftp_list",
            "sftp_stat",     "sftp_read",       "list_jobs",    "job_output",
            "search_memory", "load_skill",      "csv_query",    "ics_agenda"};
}

inline SubagentProfile defaultVisionProfile() {
    SubagentProfile vision;
    vision.id = "vision";
    vision.name = "视觉分析";
    vision.systemPrompt =
        "你是 Benben 的视觉分析子代理。只根据提供的图片回答，"
        "提取可观察的文字、OCR、界面布局、错误信息、代码片段和状态；"
        "不确定必须标注；不要推测图片之外的内容。"
        "输出简洁 Markdown，先结论后证据。";
    vision.timeoutSeconds = 120;
    vision.maxSteps = 1;
    return vision;
}

inline SubagentConfig defaultSubagentConfig() {
    SubagentConfig config;
    const std::string reportRules =
        "\n\n最终报告必须包含：Summary、Findings、Files、Risks、Open Questions。"
        "Findings 中的每条结论必须附文件路径/行号、URL 或实际读取到的证据。"
        "禁止编造文件内容，禁止修改文件，禁止执行命令，禁止使用子代理工具。";
    SubagentProfile explore;
    explore.id = "explore";
    explore.name = "代码探索";
    explore.systemPrompt =
        "你是 Benben 的只读代码探索子代理。定位文件、调用链、配置和测试，"
        "返回精确证据和不确定项。" + reportRules;
    explore.allowedTools = defaultSubagentTools();
    SubagentProfile review;
    review.id = "review";
    review.name = "代码审查";
    review.systemPrompt =
        "你是 Benben 的只读代码审查子代理。检查风险、边界条件、遗漏和回归点，"
        "不要提出没有证据的问题。" + reportRules;
    review.allowedTools = defaultSubagentTools();
    SubagentProfile compare;
    compare.id = "compare";
    compare.name = "方案对比";
    compare.systemPrompt =
        "你是 Benben 的只读方案对比子代理。对比多个实现或方案的成本、风险、"
        "可维护性和验证方式。" + reportRules;
    compare.allowedTools = defaultSubagentTools();
    SubagentProfile summarize;
    summarize.id = "summarize";
    summarize.name = "资料汇总";
    summarize.systemPrompt =
        "你是 Benben 的只读资料汇总子代理。把大段代码、日志或文档压缩成"
        "可核验的结论。" + reportRules;
    summarize.allowedTools = defaultSubagentTools();
    config.profiles = {explore, review, compare, summarize, defaultVisionProfile()};
    return config;
}

inline bool subagentAvailable(const SubagentConfig& config) {
    for (const auto& profile : config.profiles) {
        if (profile.enabled) return true;
    }
    return false;
}

}  // namespace domain
