#pragma once

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

#include "agent/checkpoints.hpp"
#include "agent/jobs.hpp"
#include "agent/mcp.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/tool_packs.hpp"
#include "agent/tools.hpp"
#include "api/chat_client.hpp"
#include "app/scratch_store.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/path.hpp"
#include "core/strings.hpp"
#include "core/utf8.hpp"
#include "domain/model.hpp"
#include "domain/plan.hpp"
#include "platform/win/check_list.hpp"
#include "platform/win/file_dialog.hpp"
#include "platform/win/text_prompt.hpp"
#include "ui/app_window.hpp"
#include "ui/remote_path_picker.hpp"
#include "ui/theme_catalog.hpp"

namespace ui {
namespace {


constexpr UINT_PTR kToastTimerId = 1;
constexpr UINT_PTR kStreamTimerId = 2;
constexpr UINT_PTR kJobsTimerId = 3;
constexpr UINT_PTR kSessionPulseTimerId = 4;
constexpr UINT_PTR kModelListTimerId = 5;
constexpr UINT_PTR kComposerLayoutTimerId = 6;
constexpr int kModelListTimerMs = 50;
constexpr ULONGLONG kModelListScrollSettleMs = 120;
constexpr int kSessionPulseMs = 1000;
constexpr int kToastDurationMs = 2400;
constexpr int kStreamFlushMs = 32;
constexpr int kAppIconResource = 101;

std::string sessionScratchDir(const std::string& sessionId) {
    return app::ScratchStore().sessionDir(sessionId);
}

bool personaAllowsSubagent(const domain::Persona* persona) {
    if (persona == nullptr) return false;
    const auto tool = agent::ToolRegistry::instance().find("delegate");
    return tool.has_value() && agent::toolEnabledByPolicy(*tool, persona->toolPolicy);
}

void removeSessionScratch(const std::string& sessionId) {
    if (sessionId.empty()) return;
    std::string error;
    if (!app::ScratchStore().removeSession(sessionId, error) && !error.empty()) {
        core::logWarn("cannot remove session scratch " + sessionId + ": " + error);
    }
}

std::wstring remoteHomePath(agent::SshManager& ssh, const std::string& hostId,
                            std::string& error) {
    std::string resolved;
    std::string realpathError;
    if (ssh.sftpRealpath(hostId, ".", resolved, realpathError,
                         agent::SshAccessOrigin::Manual)) {
        if (!resolved.empty() && resolved.front() == '/') {
            return core::toWide(resolved);
        }
    }
    const std::string lowerError = core::lowerAscii(realpathError);
    if (lowerError.find("cancel") != std::string::npos ||
        lowerError.find("authent") != std::string::npos ||
        lowerError.find("connect") != std::string::npos) {
        error = realpathError;
        return {};
    }
    std::atomic<bool> cancelled{false};
    std::string output;
    std::string execError;
    int exitCode = -1;
    if (ssh.exec(hostId, "printf '%s' \"$HOME\"", 15, cancelled, {}, output,
                 exitCode, execError, agent::SshAccessOrigin::Manual) &&
        exitCode == 0) {
        output = core::trimAscii(output);
        if (!output.empty() && output.front() == '/') {
            return core::toWide(output);
        }
    }
    error = execError.empty() ? realpathError : execError;
    return {};
}

bool intersects(const RECT& a, const RECT& b) {
    return a.left < b.right && a.right > b.left && a.top < b.bottom &&
           a.bottom > b.top;
}

bool containsRect(const RECT& outer, const RECT& inner) {
    return outer.left <= inner.left && outer.top <= inner.top &&
           outer.right >= inner.right && outer.bottom >= inner.bottom;
}

std::wstring formatBytes(uint64_t value) {
    const wchar_t* units[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
    double amount = static_cast<double>(value);
    int unit = 0;
    while (amount >= 1024.0 && unit < 4) {
        amount /= 1024.0;
        ++unit;
    }
    wchar_t buffer[32];
    if (unit == 0) {
        std::swprintf(buffer, 32, L"%llu B", static_cast<unsigned long long>(value));
    } else {
        std::swprintf(buffer, 32, L"%.1f %s", amount, units[unit]);
    }
    return buffer;
}

std::wstring formatSshAccessTime(int64_t milliseconds) {
    if (milliseconds <= 0) return L"\u672A\u8BBF\u95EE";
    const std::time_t stamp = static_cast<std::time_t>(milliseconds / 1000);
    std::tm local{};
    if (localtime_s(&local, &stamp) != 0) return L"--:--:--";
    SYSTEMTIME now{};
    ::GetLocalTime(&now);
    wchar_t buffer[32];
    if (now.wYear == local.tm_year + 1900 && now.wMonth == local.tm_mon + 1 &&
        now.wDay == local.tm_mday) {
        std::swprintf(buffer, 32, L"%02d:%02d:%02d", local.tm_hour, local.tm_min,
                      local.tm_sec);
    } else {
        std::swprintf(buffer, 32, L"%02d-%02d %02d:%02d", local.tm_mon + 1,
                      local.tm_mday, local.tm_hour, local.tm_min);
    }
    return buffer;
}

std::wstring formatSftpTime(int64_t value) {
    if (value <= 0) return L"?";
    const std::time_t stamp = static_cast<std::time_t>(value);
    std::tm local{};
    if (localtime_s(&local, &stamp) != 0) return L"?";
    wchar_t buffer[32];
    std::swprintf(buffer, 32, L"%04d-%02d-%02d %02d:%02d", local.tm_year + 1900,
                  local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min);
    return buffer;
}

std::wstring formatSftpMode(uint32_t permissions, bool directory) {
    if (permissions == 0) return directory ? L"d" : L"-";
    wchar_t text[11] = {};
    text[0] = directory ? L'd' : L'-';
    const uint32_t bits[9] = {0400, 0200, 0100, 0040, 0020, 0010, 0004, 0002, 0001};
    const wchar_t chars[9] = {L'r', L'w', L'x', L'r', L'w', L'x', L'r', L'w', L'x'};
    for (int i = 0; i < 9; ++i) {
        text[i + 1] = (permissions & bits[i]) != 0 ? chars[i] : L'-';
    }
    return text;
}

D2D1_COLOR_F fileTint(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    std::string ext = dot == std::string::npos ? std::string() : name.substr(dot + 1);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "gif" || ext == "webp") {
        return rgb(64, 170, 110);
    }
    if (ext == "cpp" || ext == "h" || ext == "hpp" || ext == "c" || ext == "js" ||
        ext == "ts" || ext == "tsx" || ext == "py" || ext == "rs" || ext == "go") {
        return rgb(72, 126, 230);
    }
    if (ext == "zip" || ext == "7z" || ext == "tar" || ext == "gz" || ext == "rar") {
        return rgb(214, 154, 56);
    }
    if (ext == "md" || ext == "txt" || ext == "log") return rgb(130, 140, 156);
    return rgb(110, 132, 168);
}
std::wstring shortTokenCount(int64_t value) {
    if (value >= 1000000) {
        wchar_t buffer[32];
        std::swprintf(buffer, 32, L"%.1fM", static_cast<double>(value) / 1000000.0);
        return buffer;
    }
    if (value >= 1000) {
        wchar_t buffer[32];
        std::swprintf(buffer, 32, L"%.1fk", static_cast<double>(value) / 1000.0);
        return buffer;
    }
    return std::to_wstring(value);
}

std::wstring shortened(const std::wstring& text, size_t limit);

std::wstring approvalModeLabel(domain::ApprovalMode mode) {
    switch (mode) {
        case domain::ApprovalMode::Strict: return L"\u4E25\u683C";
        case domain::ApprovalMode::FullAccess: return L"\u5168\u6743\u9650";
        case domain::ApprovalMode::Custom: return L"\u81EA\u5B9A\u4E49";
        default: return L"\u6807\u51C6";
    }
}

std::wstring chatModeLabel(domain::ChatMode mode) {
    return mode == domain::ChatMode::Plan ? L"计划" : L"执行";
}

std::wstring taskApprovalLabel(domain::TaskApprovalMode mode) {
    switch (mode) {
        case domain::TaskApprovalMode::Strict: return L"\u4E25\u683C";
        case domain::TaskApprovalMode::Standard: return L"\u6807\u51C6";
        case domain::TaskApprovalMode::FullAccess: return L"\u5168\u6743\u9650";
        default: return L"\u7EE7\u627F\u5168\u5C40";
    }
}

std::wstring scheduleWhenText(const storage::ScheduleTask& task) {
    if (task.type == "every") {
        return L"\u6BCF " + std::to_wstring(task.intervalMinutes) + L" \u5206\u949F";
    }
    if (task.type == "once") return L"\u4E00\u6B21 " + core::toWide(task.at);
    return L"\u6BCF\u5929 " + core::toWide(task.time);
}

std::wstring jobStatusLabel(const std::string& status) {
    if (status == "running") return L"\u8FD0\u884C\u4E2D";
    if (status == "completed") return L"\u5DF2\u5B8C\u6210";
    if (status == "killed") return L"\u5DF2\u505C\u6B62";
    return L"\u5931\u8D25";
}
std::wstring jobElapsed(const agent::JobSnapshot& job) {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    const int64_t end = job.endedAt > 0 ? job.endedAt : now;
    const int64_t ms = std::max<int64_t>(0, end - job.startedAt);
    if (ms < 1000) return std::to_wstring(ms) + L"ms";
    const int64_t seconds = ms / 1000;
    if (seconds < 60) return std::to_wstring(seconds) + L"s";
    return std::to_wstring(seconds / 60) + L"m" +
           std::to_wstring(seconds % 60) + L"s";
}

std::wstring jobOutputPreview(const std::string& output, size_t limit) {
    if (output.empty()) return L"（暂无输出）";
    std::wstring wide = core::toWide(output);
    std::wstring flat;
    flat.reserve(wide.size());
    bool space = false;
    for (wchar_t c : wide) {
        if (c == L'\r' || c == L'\n' || c == L'\t') {
            if (!space && !flat.empty()) flat.push_back(L' ');
            space = true;
            continue;
        }
        flat.push_back(c);
        space = c == L' ';
    }
    return shortened(flat, limit);
}

constexpr int kIdBaseUrl = 101;
constexpr int kIdModel = 102;
constexpr int kIdApiKey = 103;
constexpr int kIdComposer = 104;
constexpr int kIdTools = 105;
constexpr int kIdWorkspace = 106;
constexpr int kIdFormat = 107;
constexpr int kIdReasoning = 108;
constexpr int kIdContext = 109;
constexpr int kIdMemory = 110;
constexpr int kIdSchedule = 111;
constexpr int kIdLog = 113;
constexpr int kIdProvider = 114;
constexpr int kIdModelList = 115;
constexpr int kIdModelContext = 116;
constexpr int kIdModelMaxOutput = 117;
constexpr int kIdModelReasoning = 118;
constexpr int kIdToolList = 119;
constexpr int kIdSshHost = 120;
constexpr int kIdSshName = 121;
constexpr int kIdSshHostField = 122;
constexpr int kIdSshPort = 123;
constexpr int kIdSshUser = 124;
constexpr int kIdSshAuth = 125;
constexpr int kIdSshPassword = 126;
constexpr int kIdSshKeyPath = 127;
constexpr int kIdSshPassphrase = 128;
constexpr int kIdSshStrict = 129;
constexpr int kIdSshPanelHost = 130;
constexpr int kIdSshOutput = 131;
constexpr int kIdSshCommand = 132;
constexpr int kIdSshJump = 133;
constexpr int kIdSshAgent = 134;
constexpr int kIdSshRemember = 135;
constexpr int kIdProviderName = 133;
constexpr int kIdSftpHost = 140;
constexpr int kIdSftpPath = 141;
constexpr int kIdSftpList = 142;
constexpr int kIdToolBox = 143;
constexpr int kIdPersona = 150;
constexpr int kIdPersonaName = 151;
constexpr int kIdPersonaTagline = 152;
constexpr int kIdPersonaAvatar = 153;
constexpr int kIdPersonaColor = 154;
constexpr int kIdPersonaGreeting = 155;
constexpr int kIdPersonaPrompt = 156;
constexpr int kIdPersonaRules = 157;
constexpr int kIdPersonaPlanTools = 188;
constexpr int kIdSubagentJson = 189;
constexpr int kIdSubagentProfiles = 190;
constexpr int kIdSubagentEnabled = 191;
constexpr int kIdSubagentTool = 192;
constexpr int kIdSubagentAuto = 193;
constexpr int kIdSubagentHttp = 194;
constexpr int kIdSubagentSsh = 195;
constexpr int kIdSubagentApprove = 196;
constexpr int kIdSubagentWait = 197;
constexpr int kIdSubagentPersist = 198;
constexpr int kIdSubagentProfileEnabled = 199;
constexpr int kIdSubagentProfileAuto = 200;
constexpr int kIdSubagentProfileMenu = 201;
constexpr int kIdSubagentMaxConcurrent = 202;
constexpr int kIdSubagentQueue = 203;
constexpr int kIdSubagentTimeout = 204;
constexpr int kIdSubagentMaxSteps = 205;
constexpr int kIdSubagentFanout = 206;
constexpr int kIdSubagentContext = 207;
constexpr int kIdSubagentProfileName = 208;
constexpr int kIdSubagentProfileModel = 209;
constexpr int kIdSubagentProfileTimeout = 210;
constexpr int kIdSubagentProfileSteps = 211;
constexpr int kIdSubagentProfilePrompt = 212;
constexpr int kIdPersonaStream = 214;
constexpr int kIdPersonaSubagents = 213;
constexpr int kIdPersonaTools = 158;
constexpr int kIdPersonaSkills = 159;
constexpr int kIdPersonaMcp = 160;
constexpr int kIdSidebarSearch = 161;
constexpr int kIdMcpList = 162;
constexpr int kIdMcpEnabled = 163;
constexpr int kIdMcpName = 164;
constexpr int kIdMcpCommand = 165;
constexpr int kIdMcpArgs = 166;
constexpr int kIdMcpEnv = 167;
constexpr int kIdMcpCwd = 168;
constexpr int kIdMcpTransport = 169;
constexpr int kIdMcpUrl = 170;
constexpr int kIdMcpHeaders = 171;
constexpr int kIdMcpToolList = 172;
constexpr int kIdMcpToolDetail = 173;
constexpr int kIdPluginMode = 172;
constexpr int kIdPluginName = 173;
constexpr int kIdPluginDescription = 174;
constexpr int kIdPluginExec = 175;
constexpr int kIdPluginCommand = 176;
constexpr int kIdPluginTimeout = 177;
constexpr int kIdPluginWorkDir = 178;
constexpr int kIdPluginParams = 179;
constexpr int kIdToolPreview = 180;
constexpr int kIdScheduleList = 181;
constexpr int kIdScheduleTitle = 182;
constexpr int kIdSchedulePrompt = 183;
constexpr int kIdScheduleType = 184;
constexpr int kIdScheduleWhen = 185;
constexpr int kIdScheduleTools = 186;
constexpr int kIdScheduleApproval = 187;

const char* const kFormatValues[] = {"openai-chat-completions", "openai-responses",
                                     "anthropic-messages"};
const char* const kReasoningValues[] = {"", "low", "medium", "high", "off"};

constexpr wchar_t kToolsTemplate[] =
    L"{\n  \"version\": 1,\n  \"tools\": []\n}\n";
constexpr wchar_t kScheduleTemplate[] =
    LR"JSON({
  "version": 1,
  "tasks": []
}
)JSON";
constexpr wchar_t kToolsSample[] = LR"JSON({
  "version": 1,
  "tools": [
    {
      "name": "git_status",
      "description": "Show git status in the workspace",
      "parameters": {"type": "object", "properties": {}},
      "exec": ["git", "status", "--short"],
      "timeout_seconds": 30
    }
  ]
}
)JSON";

const wchar_t* kTabLabels[10] = {L"\u6D3B\u52A8", L"\u6587\u4EF6", L"\u540E\u53F0", L"\u6280\u80FD",
                                 L"\u8BB0\u5FC6", L"\u5B9A\u65F6", L"\u8FDC\u7A0B", L"SFTP",
                                 L"\u8BA1\u5212", L"\u5B50\u4EE3\u7406"};
constexpr int kInspectorTabSlots = 7;

int inspectorTabForSlot(int slot) {
    static constexpr int kSlots[kInspectorTabSlots] = {0, 8, 9, 2, 4, 5, 6};
    return slot >= 0 && slot < kInspectorTabSlots ? kSlots[slot] : 0;
}

const wchar_t* kTabMessages[10] = {
    L"工具调用、用量与上下文将在这里实时显示",
    L"工作区文件树与最近修改的文件",
    L"后台任务状态与实时输出",
    L"从工作区与用户目录发现的技能",
    L"长期记忆与每日情景记录",
    L"定时任务、下次运行时间与历史记录",
    L"输入命令并在远程主机上执行",
    L"浏览远程目录并传输文件",
    L"当前计划、待办进度与验证依据",
    L"后台只读调研子代理、状态与报告",
};

struct ChatEventPayload {
    std::string sessionId;
    app::ChatEvent event;
};

struct CompactPayload {
    std::string sessionId;
    bool ok = false;
    app::CompactResult result;
    std::string error;
};

struct ScheduleDuePayload {
    std::string taskId;
};

struct ScheduleDonePayload {
    app::ScheduledResult result;
};

struct ModelsPayload {
    std::vector<std::string> models;
    std::string error;
    bool forModelList = false;
    std::string providerId;
};

struct McpPayload {
    std::vector<std::string> errors;
};

struct McpTestPayload {
    std::string name;
    std::string transport;
    std::string error;
    std::vector<agent::McpToolInfo> tools;
    int toolCount = 0;
    bool ok = false;
};

struct SubagentPayload {
    domain::SubagentSnapshot snapshot;
};

struct JobDonePayload {
    agent::JobSnapshot job;
};

struct SshOutputPayload {
    std::string text;
    bool stderrStream = false;
};

struct SshDonePayload {
    bool ok = false;
    int exitCode = -1;
    std::string error;
};

struct SshTestPayload {
    agent::SshTestResult result;
    std::string hostId;
    bool trust = false;
    std::vector<std::pair<std::string, std::string>> keyboardCache;
};

struct SftpListPayload {
    std::vector<agent::SftpEntry> entries;
    std::string path;
    std::string error;
};

struct SftpActionPayload {
    bool ok = false;
    std::string action;
    std::string error;
};

struct SshShellStartedPayload {
    bool ok = false;
    std::string error;
};

struct PortForwardPayload {
    bool ok = false;
    int localPort = 0;
    std::string error;
};

struct SshCwdPayload {
    std::string hostId;
    std::string path;
    std::string error;
};

struct MarkdownImagePayload {
    std::string url;
    std::string dataUrl;
    std::vector<uint8_t> bytes;
    std::string error;
};

std::string sftpJoinRemote(const std::string& base, const std::string& name) {
    if (base.empty() || base == ".") return name;
    if (base.back() == '/') return base + name;
    return base + "/" + name;
}

struct ApprovalPayload {
    std::string sessionId;
    uint64_t id = 0;
    std::string tool;
    std::string detail;
    std::string scopeLabel;
};

std::wstring runsText(const std::vector<RichRun>& runs) {
    std::wstring text;
    for (const auto& run : runs) text += run.text;
    return text;
}

[[maybe_unused]] size_t hashMessage(const domain::Message& message) {
    size_t hash = std::hash<std::string>{}(message.role);
    const auto mix = [&hash](const std::string& value) {
        hash ^= std::hash<std::string>{}(value) + 0x9e3779b97f4a7c15ull + (hash << 6) +
                (hash >> 2);
    };
    mix(message.content);
    mix(message.reasoning);
    mix(message.toolCallId);
    for (const auto& call : message.toolCalls) {
        mix(call.id);
        mix(call.name);
        mix(call.arguments);
    }
    return hash;
}
size_t hashBlock(const markdown::Block& block) {
    size_t hash = static_cast<size_t>(block.type);
    const auto mixValue = [&hash](size_t value) {
        hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
    };
    const auto mixText = [&mixValue](const std::wstring& value) {
        mixValue(std::hash<std::wstring>{}(value));
        mixValue(value.size());
    };
    mixValue(static_cast<size_t>(block.level));
    mixText(block.marker);
    mixText(block.code);
    mixText(block.language);
    for (const auto& run : block.runs) {
        mixText(run.text);
        mixValue(static_cast<size_t>(run.bold) | (static_cast<size_t>(run.italic) << 1) |
                 (static_cast<size_t>(run.mono) << 2) |
                 (static_cast<size_t>(run.strike) << 3));
        mixText(run.link);
    }
    mixValue(static_cast<size_t>(block.task) |
             (static_cast<size_t>(block.checked) << 1));
    mixText(block.url);
    mixText(block.alt);
    mixText(block.title);
    mixValue(block.alignments.size());
    for (const int alignment : block.alignments) {
        mixValue(static_cast<size_t>(alignment));
    }
    mixValue(block.table.size());
    for (const auto& row : block.table) {
        mixValue(row.size());
        for (const auto& cell : row) mixText(cell);
    }
    mixValue(block.tableRuns.size());
    for (const auto& row : block.tableRuns) {
        mixValue(row.size());
        for (const auto& cell : row) {
            mixValue(cell.size());
            for (const auto& run : cell) {
                mixText(run.text);
                mixValue(static_cast<size_t>(run.bold) |
                         (static_cast<size_t>(run.italic) << 1) |
                         (static_cast<size_t>(run.mono) << 2) |
                         (static_cast<size_t>(run.strike) << 3));
                mixText(run.link);
            }
        }
    }
    return hash;
}
std::wstring trimWhitespace(std::wstring value) {
    const size_t first = value.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    const size_t last = value.find_last_not_of(L" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::wstring multilineForEdit(const std::string& text) {
    const std::wstring wide = core::toWide(text);
    std::wstring out;
    out.reserve(wide.size() + 16);
    for (size_t i = 0; i < wide.size(); ++i) {
        const wchar_t c = wide[i];
        if (c == L'\r') {
            out += L"\r\n";
            if (i + 1 < wide.size() && wide[i + 1] == L'\n') ++i;
        } else if (c == L'\n') {
            out += L"\r\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string multilineFromEdit(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'\r') {
            out.push_back(L'\n');
            if (i + 1 < text.size() && text[i + 1] == L'\n') ++i;
        } else {
            out.push_back(c);
        }
    }
    return core::toUtf8(out);
}

std::wstring firstLine(const std::wstring& text, size_t limit = 40) {
    std::wstring flat;
    bool space = false;
    for (const wchar_t c : text) {
        if (c == L'\r' || c == L'\n' || c == L'\t') {
            if (!space && !flat.empty()) flat.push_back(L' ');
            space = true;
            continue;
        }
        flat.push_back(c);
        space = c == L' ';
    }
    while (!flat.empty() && flat.back() == L' ') flat.pop_back();
    if (flat.size() > limit) flat = flat.substr(0, limit) + L"...";
    return flat;
}

std::wstring sessionTimestamp(const std::string& created) {
    if (created.size() < 16) return {};
    std::string value = created.substr(5, 11);
    std::replace(value.begin(), value.end(), 'T', ' ');
    return core::toWide(value);
}

std::string imageDataUrl(const std::wstring& path) {
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) return {};
    std::string bytes((std::istreambuf_iterator<char>(input)),
                      std::istreambuf_iterator<char>());
    if (bytes.empty() || bytes.size() > 10u * 1024u * 1024u) return {};
    const std::wstring lower = path;
    std::string media = "image/png";
    if (lower.find(L".jpg") != std::wstring::npos ||
        lower.find(L".jpeg") != std::wstring::npos) {
        media = "image/jpeg";
    } else if (lower.find(L".gif") != std::wstring::npos) {
        media = "image/gif";
    } else if (lower.find(L".webp") != std::wstring::npos) {
        media = "image/webp";
    } else if (lower.find(L".bmp") != std::wstring::npos) {
        media = "image/bmp";
    }
    static const char* alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve(((bytes.size() + 2) / 3) * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const uint32_t value =
            (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
            ((i + 1 < bytes.size() ? static_cast<uint32_t>(
                                         static_cast<unsigned char>(bytes[i + 1]))
                                   : 0)
             << 8) |
            (i + 2 < bytes.size()
                 ? static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 2]))
                 : 0);
        encoded.push_back(alphabet[(value >> 18) & 63]);
        encoded.push_back(alphabet[(value >> 12) & 63]);
        encoded.push_back(i + 1 < bytes.size() ? alphabet[(value >> 6) & 63] : '=');
        encoded.push_back(i + 2 < bytes.size() ? alphabet[value & 63] : '=');
    }
    return "data:" + media + ";base64," + encoded;
}

std::vector<uint8_t> decodeImageDataUrl(const std::string& dataUrl) {
    std::vector<uint8_t> out;
    const size_t comma = dataUrl.find(',');
    if (comma == std::string::npos) return out;
    static int table[256];
    static bool ready = false;
    if (!ready) {
        std::fill(std::begin(table), std::end(table), -1);
        const char* alphabet =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) table[static_cast<unsigned char>(alphabet[i])] = i;
        ready = true;
    }
    int value = 0;
    int bits = -8;
    for (size_t i = comma + 1; i < dataUrl.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(dataUrl[i]);
        if (c == '=') break;
        const int decoded = table[c];
        if (decoded < 0) continue;
        value = (value << 6) + decoded;
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((value >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

std::string encodeImageBase64(const std::vector<uint8_t>& bytes) {
    static const char* alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve(((bytes.size() + 2) / 3) * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const uint32_t value =
            (static_cast<uint32_t>(bytes[i]) << 16) |
            ((i + 1 < bytes.size() ? static_cast<uint32_t>(bytes[i + 1]) : 0) << 8) |
            (i + 2 < bytes.size() ? static_cast<uint32_t>(bytes[i + 2]) : 0);
        encoded.push_back(alphabet[(value >> 18) & 63]);
        encoded.push_back(alphabet[(value >> 12) & 63]);
        encoded.push_back(i + 1 < bytes.size() ? alphabet[(value >> 6) & 63] : '=');
        encoded.push_back(i + 2 < bytes.size() ? alphabet[value & 63] : '=');
    }
    return encoded;
}

std::string imageDataUrlFromBytes(const std::vector<uint8_t>& bytes,
                                  const std::string& mediaType) {
    std::string media = mediaType.empty() ? "image/png" : mediaType;
    const size_t semicolon = media.find(';');
    if (semicolon != std::string::npos) media.erase(semicolon);
    return "data:" + media + ";base64," + encodeImageBase64(bytes);
}

bool codeKeyword(const std::wstring& word) {
    static const wchar_t* words[] = {L"if", L"else", L"for", L"while", L"return",
        L"class", L"struct", L"void", L"int", L"bool", L"true", L"false",
        L"null", L"nullptr", L"function", L"const", L"auto", L"new", L"delete",
        L"try", L"catch", L"def", L"import", L"from", L"async", L"await",
        L"let", L"var", L"public", L"private", L"static", L"namespace", L"using",
        L"std", L"string", L"vector"};
    for (const wchar_t* item : words) if (word == item) return true;
    return false;
}

std::vector<RichRun> highlightCode(const std::wstring& code, const Theme& theme) {
    std::vector<RichRun> runs;
    const auto add = [&](const std::wstring& text, bool color, D2D1_COLOR_F value) {
        if (text.empty()) return;
        RichRun run;
        run.text = text;
        run.mono = true;
        run.hasColor = color;
        run.color = value;
        if (!runs.empty() && runs.back().mono && runs.back().hasColor == color &&
            (!color || (runs.back().color.r == value.r && runs.back().color.g == value.g &&
                        runs.back().color.b == value.b))) {
            runs.back().text += text;
        } else {
            runs.push_back(std::move(run));
        }
    };
    const D2D1_COLOR_F keyword = theme.codeKeyword;
    const D2D1_COLOR_F str = theme.codeString;
    const D2D1_COLOR_F comment = theme.codeComment;
    const D2D1_COLOR_F number = theme.codeNumber;
    size_t i = 0;
    while (i < code.size()) {
        if (code[i] == L'/' && i + 1 < code.size() && code[i + 1] == L'/') {
            const size_t end = code.find(L'\n', i);
            add(code.substr(i, end == std::wstring::npos ? code.size() - i : end - i), true, comment);
            i = end == std::wstring::npos ? code.size() : end;
            continue;
        }
        if (code[i] == L'#') {
            const size_t end = code.find(L'\n', i);
            add(code.substr(i, end == std::wstring::npos ? code.size() - i : end - i), true, comment);
            i = end == std::wstring::npos ? code.size() : end;
            continue;
        }
        if (code[i] == L'"' || code[i] == L'\'' || code[i] == L'`') {
            const wchar_t quote = code[i];
            size_t end = i + 1;
            while (end < code.size()) {
                if (code[end] == L'\\') { end += 2; continue; }
                if (code[end] == quote) { ++end; break; }
                ++end;
            }
            add(code.substr(i, end - i), true, str);
            i = end;
            continue;
        }
        if (std::iswalpha(code[i]) || code[i] == L'_') {
            size_t end = i + 1;
            while (end < code.size() && (std::iswalnum(code[end]) || code[end] == L'_')) ++end;
            const std::wstring word = code.substr(i, end - i);
            add(word, codeKeyword(word), keyword);
            i = end;
            continue;
        }
        if (std::iswdigit(code[i])) {
            size_t end = i + 1;
            while (end < code.size() && (std::iswalnum(code[end]) || code[end] == L'.')) ++end;
            add(code.substr(i, end - i), true, number);
            i = end;
            continue;
        }
        add(std::wstring(1, code[i]), false, keyword);
        ++i;
    }
    return runs;
}

std::wstring shortened(const std::wstring& text, size_t limit) {
    if (text.size() <= limit) return text;
    return text.substr(0, limit) + L"...";
}

COLORREF colorRef(D2D1_COLOR_F color) {
    const auto channel = [](float value) {
        return static_cast<int>(std::max(0.0f, std::min(1.0f, value)) * 255.0f + 0.5f);
    };
    return RGB(channel(color.r), channel(color.g), channel(color.b));
}

D2D1_COLOR_F colorFromHex(const std::string& value, D2D1_COLOR_F fallback) {
    if (value.size() != 7 || value.front() != '#') return fallback;
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    int channels[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        const int high = hex(value[static_cast<size_t>(i * 2 + 1)]);
        const int low = hex(value[static_cast<size_t>(i * 2 + 2)]);
        if (high < 0 || low < 0) return fallback;
        channels[i] = high * 16 + low;
    }
    return rgb(static_cast<unsigned>(channels[0]), static_cast<unsigned>(channels[1]),
               static_cast<unsigned>(channels[2]));
}

std::wstring joinPolicyList(const std::vector<std::string>& values) {
    std::wstring out;
    for (const auto& value : values) {
        if (value.empty()) continue;
        if (!out.empty()) out += L", ";
        out += core::toWide(value);
    }
    return out;
}

std::vector<std::string> splitPolicyList(const std::wstring& text) {
    std::vector<std::string> values;
    std::wstring current;
    const auto flush = [&] {
        const std::string value =
            core::trimAscii(core::toUtf8(current));
        current.clear();
        if (value.empty()) return;
        if (std::find(values.begin(), values.end(), value) == values.end()) {
            values.push_back(value);
        }
    };
    for (const wchar_t c : text) {
        if (c == L',' || c == L' ' || c == L';' || c == L'\t' ||
            c == L'\r' || c == L'\n') {
            flush();
        } else {
            current.push_back(c);
        }
    }
    flush();
    return values;
}

core::Json personaToJson(const domain::Persona& persona) {
    core::Json root = core::Json::makeObject();
    root.set("id", core::Json(persona.id));
    root.set("name", core::Json(persona.name));
    root.set("tagline", core::Json(persona.tagline));
    root.set("avatar", core::Json(persona.avatar));
    root.set("color", core::Json(persona.color));
    root.set("greeting", core::Json(persona.greeting));
    root.set("system_prompt", core::Json(persona.systemPrompt));
    root.set("behavior_rules", core::Json(persona.behaviorRules));
    const auto writeList = [&](const char* key,
                               const std::vector<std::string>& values) {
        core::Json list = core::Json::makeArray();
        for (const auto& value : values) list.push(core::Json(value));
        root.set(key, std::move(list));
    };
    root.set("subagent_enabled", core::Json(persona.toolPolicy.subagentsEnabled));
    writeList("enabled_tool_packs", persona.toolPolicy.enabledToolPacks);
    writeList("plan_mode_tools", persona.toolPolicy.planModeTools);
    writeList("allowed_tools", persona.toolPolicy.allowedTools);
    writeList("blocked_tools", persona.toolPolicy.blockedTools);
    writeList("allowed_skills", persona.toolPolicy.allowedSkills);
    writeList("allowed_mcp_servers", persona.toolPolicy.allowedMcpServers);
    core::Json workspaces = core::Json::makeArray();
    for (const auto& workspace : persona.workspaces) {
        core::Json item = core::Json::makeObject();
        item.set("id", core::Json(workspace.id));
        item.set("name", core::Json(workspace.name));
        item.set("path", core::Json(workspace.path));
        item.set("kind", core::Json(workspace.isRemote() ? "remote" : "local"));
        item.set("host_id", core::Json(workspace.hostId));
        item.set("remote_path", core::Json(workspace.remoteRoot));
        workspaces.push(std::move(item));
    }
    root.set("workspaces", std::move(workspaces));
    return root;
}

bool personaFromJson(const core::Json& root, domain::Persona& persona,
                     std::string& error) {
    if (!root.isObject()) {
        error = "persona must be a JSON object";
        return false;
    }
    const auto read = [&](const char* key, std::string& target) {
        if (const core::Json* value = root.find(key);
            value != nullptr && value->isString()) {
            target = value->string();
        }
    };
    read("name", persona.name);
    read("tagline", persona.tagline);
    read("avatar", persona.avatar);
    read("color", persona.color);
    read("greeting", persona.greeting);
    read("system_prompt", persona.systemPrompt);
    read("behavior_rules", persona.behaviorRules);
    const auto readList = [&](const char* key, std::vector<std::string>& target) {
        if (const core::Json* value = root.find(key);
            value != nullptr && value->isArray()) {
            target.clear();
            for (const auto& item : value->array()) {
                if (item.isString() && !item.string().empty()) {
                    target.push_back(item.string());
                }
            }
        }
    };
    if (const core::Json* subagents = root.find("subagent_enabled");
        subagents != nullptr && subagents->isBool()) {
        persona.toolPolicy.subagentsEnabled = subagents->boolean(false);
    }
    readList("enabled_tool_packs", persona.toolPolicy.enabledToolPacks);
    readList("plan_mode_tools", persona.toolPolicy.planModeTools);
    readList("allowed_tools", persona.toolPolicy.allowedTools);
    readList("blocked_tools", persona.toolPolicy.blockedTools);
    readList("allowed_skills", persona.toolPolicy.allowedSkills);
    readList("allowed_mcp_servers", persona.toolPolicy.allowedMcpServers);
    if (const core::Json* workspaces = root.find("workspaces");
        workspaces != nullptr && workspaces->isArray()) {
        for (const auto& item : workspaces->array()) {
            if (!item.isObject()) continue;
            domain::Workspace workspace;
            if (const auto* value = item.find("id"); value && value->isString()) {
                workspace.id = value->string();
            }
            if (const auto* value = item.find("name"); value && value->isString()) {
                workspace.name = value->string();
            }
            if (const auto* value = item.find("path"); value && value->isString()) {
                workspace.path = value->string();
            }
            if (const auto* value = item.find("kind"); value && value->isString()) {
                workspace.kind = value->string() == "remote"
                                     ? domain::WorkspaceKind::Remote
                                     : domain::WorkspaceKind::Local;
            }
            if (const auto* value = item.find("host_id"); value && value->isString()) {
                workspace.hostId = value->string();
            }
            if (const auto* value = item.find("remote_path");
                value && value->isString()) {
                workspace.remoteRoot = value->string();
            }
            if ((workspace.isRemote() && !workspace.remoteRoot.empty()) ||
                !workspace.path.empty()) {
                persona.workspaces.push_back(std::move(workspace));
            }
        }
    }
    if (persona.name.empty()) {
        error = "persona name is empty";
        return false;
    }
    if (persona.color.empty()) persona.color = "#4C8DFF";
    return true;
}

std::string userProfilePath() {
    wchar_t buffer[32768];
    const DWORD length = ::GetEnvironmentVariableW(
        L"USERPROFILE", buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return {};
    return core::toUtf8(std::wstring(buffer, length));
}


}  // namespace
}  // namespace ui

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
