#include "ui/app_window.hpp"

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
#include <functional>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <thread>
#include <string>

#include "agent/checkpoints.hpp"
#include "agent/jobs.hpp"
#include "agent/mcp.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/tool_packs.hpp"
#include "agent/tools.hpp"
#include "api/chat_client.hpp"
#include "app/scratch_store.hpp"
#include "domain/model.hpp"
#include "domain/plan.hpp"
#include "platform/win/check_list.hpp"
#include "platform/win/file_dialog.hpp"
#include "platform/win/text_prompt.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/path.hpp"
#include "core/strings.hpp"
#include "core/utf8.hpp"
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

AppWindow::AppWindow(std::unique_ptr<application::AppController> controller)
    : controller_(std::move(controller)) {}

AppWindow::~AppWindow() {
    agent::setRemoteJobSshManager(nullptr);
    persistence_.stop();
    cwdProbeCancel_.store(true);
    if (cwdWorker_.joinable()) cwdWorker_.join();
    cwdProbeRunning_.store(false);
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        if (runtime->service) runtime->service->shutdown();
    }
    sessionRegistry_.clear();
    destroyControls();
    releaseAppIcons();
}

int AppWindow::S(int value) const { return ::MulDiv(value, dpi_, 96); }

RECT AppWindow::R(int left, int top, int right, int bottom) const {
    RECT r{left, top, right, bottom};
    return r;
}

RECT AppWindow::inset(const RECT& r, int delta) {
    RECT out{r.left + delta, r.top + delta, r.right - delta, r.bottom - delta};
    return out;
}

bool AppWindow::inRect(const RECT& r, POINT p) {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

RECT AppWindow::unite(const RECT& a, const RECT& b) {
    if (empty(a)) return b;
    if (empty(b)) return a;
    RECT out{std::min(a.left, b.left), std::min(a.top, b.top), std::max(a.right, b.right),
             std::max(a.bottom, b.bottom)};
    return out;
}

bool AppWindow::empty(const RECT& r) {
    return r.right <= r.left || r.bottom <= r.top;
}

bool AppWindow::create(HINSTANCE instance, int showCommand) {
    instance_ = instance;
    if (controller_ == nullptr) {
        core::logError("AppWindow requires an AppController");
        return false;
    }
    controller_->loadSettings(settings_);
    if (settings_.schemaVersion < 3) {
        std::string resetError;
        if (!controller_->resetStorage(resetError)) {
            core::logWarn("reset storage failed: " + resetError);
        }
        settings_ = storage::AppSettings{};
        controller_->saveSettings(settings_);
    }
    sidebarWidthDip_ = settings_.window.sidebarWidth;
    inspectorWidthDip_ = settings_.window.inspectorWidth;
    sidebarCollapsed_ = settings_.window.sidebarCollapsed;
    inspectorCollapsed_ = settings_.window.inspectorCollapsed;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &AppWindow::WndProc;
    wc.hInstance = instance;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    appIcon_ = static_cast<HICON>(::LoadImageW(
        instance, MAKEINTRESOURCEW(kAppIconResource), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR));
    appIconOwned_ = appIcon_ != nullptr;
    if (appIcon_ == nullptr) {
        appIcon_ = ::LoadIconW(nullptr, IDI_APPLICATION);
    }
    appIconSmall_ = static_cast<HICON>(::LoadImageW(
        instance, MAKEINTRESOURCEW(kAppIconResource), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR));
    appIconSmallOwned_ = appIconSmall_ != nullptr;
    if (appIconSmall_ == nullptr) appIconSmall_ = appIcon_;
    wc.hIcon = appIcon_;
    wc.hIconSm = appIconSmall_;
    wc.lpszClassName = kWindowClass;
    if (::RegisterClassExW(&wc) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        core::logError("RegisterClassExW failed");
        return false;
    }

    RECT work{};
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int workWidth = work.right - work.left;
    const int workHeight = work.bottom - work.top;
    int width = std::min(settings_.window.width, workWidth);
    int height = std::min(settings_.window.height, workHeight);
    width = std::max(width, 900);
    height = std::max(height, 600);

    int x = settings_.window.x;
    int y = settings_.window.y;
    if (x < 0 || y < 0) {
        x = work.left + (workWidth - width) / 2;
        y = work.top + (workHeight - height) / 2;
    }
    RECT probe{x, y, x + width, y + height};
    if (::MonitorFromRect(&probe, MONITOR_DEFAULTTONULL) == nullptr) {
        x = work.left + (workWidth - width) / 2;
        y = work.top + (workHeight - height) / 2;
    }

    HWND hwnd = ::CreateWindowExW(
        WS_EX_APPWINDOW, kWindowClass, L"Benben Agent",
        WS_OVERLAPPED | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU |
            WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        x, y, width, height, nullptr, nullptr, instance, this);
    if (hwnd == nullptr) {
        core::logError("CreateWindowExW failed");
        return false;
    }
    if (appIcon_ != nullptr) {
        ::SendMessageW(hwnd, WM_SETICON, ICON_BIG,
                       reinterpret_cast<LPARAM>(appIcon_));
    }
    if (appIconSmall_ != nullptr) {
        ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL,
                       reinterpret_cast<LPARAM>(appIconSmall_));
    }
    const LONG_PTR windowStyle = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
    ::SetWindowLongPtrW(hwnd, GWL_STYLE, windowStyle & ~WS_CAPTION);
    ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                       SWP_FRAMECHANGED);

    if (settings_.window.maximized) {
        ::ShowWindow(hwnd_, SW_SHOWMAXIMIZED);
    } else {
        ::ShowWindow(hwnd_, showCommand == SW_SHOWMINIMIZED ? SW_SHOW : showCommand);
    }
    ::UpdateWindow(hwnd_);
    core::logInfo("main window created");
    return true;
}

int AppWindow::run() {
    MSG message{};
    while (::GetMessageW(&message, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&message);
        ::DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

LRESULT CALLBACK AppWindow::WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    AppWindow* self = reinterpret_cast<AppWindow*>(
        ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<AppWindow*>(createStruct->lpCreateParams);
        self->hwnd_ = hwnd;
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self != nullptr) {
        return self->handle(message, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT AppWindow::handle(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_CREATE:
            onCreate();
            return 0;
        case WM_DESTROY:
            onDestroy();
            return 0;
        case WM_CLOSE:
            requestClose();
            return 0;
        case WM_PAINT:
            onPaint();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            onSize(LOWORD(lParam), HIWORD(lParam));
            return 0;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            break;
        case WM_SETTINGCHANGE:
            if (wParam == SPI_SETHIGHCONTRAST) {
                applyTheme();
                ::InvalidateRect(hwnd_, nullptr, TRUE);
            }
            break;
        case WM_THEMECHANGED:
        case WM_SYSCOLORCHANGE:
            applyTheme();
            ::InvalidateRect(hwnd_, nullptr, TRUE);
            return 0;
        case WM_DPICHANGED:
            onDpiChanged(wParam, lParam);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            info->ptMinTrackSize.x = S(900);
            info->ptMinTrackSize.y = S(600);
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (::GetMonitorInfoW(
                    ::MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST),
                    &monitor)) {
                info->ptMaxPosition.x = monitor.rcWork.left - monitor.rcMonitor.left;
                info->ptMaxPosition.y = monitor.rcWork.top - monitor.rcMonitor.top;
                info->ptMaxSize.x = monitor.rcWork.right - monitor.rcWork.left;
                info->ptMaxSize.y = monitor.rcWork.bottom - monitor.rcWork.top;
            }
            return 0;
        }
        case WM_NCACTIVATE:
            return TRUE;
        case WM_NCPAINT:
            return 0;
        case WM_NCCALCSIZE:
            if (wParam != 0) return 0;
            break;
        case WM_NCHITTEST: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ::ScreenToClient(hwnd_, &point);
            RECT client{};
            ::GetClientRect(hwnd_, &client);
            if (!empty(btnWindowMax_) && inRect(btnWindowMax_, point)) {
                return HTMAXBUTTON;
            }
            if ((!empty(btnWindowMin_) && inRect(btnWindowMin_, point)) ||
                (!empty(btnWindowClose_) && inRect(btnWindowClose_, point))) {
                return HTCLIENT;
            }
            if (!::IsZoomed(hwnd_)) {
                const int border = S(6);
                const bool top = point.y < border;
                const bool bottom = point.y >= client.bottom - border;
                const bool left = point.x < border;
                const bool right = point.x >= client.right - border;
                if (top && left) return HTTOPLEFT;
                if (top && right) return HTTOPRIGHT;
                if (bottom && left) return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (top) return HTTOP;
                if (bottom) return HTBOTTOM;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
            }
            if (!empty(topbar_) && point.y >= topbar_.top &&
                point.y < topbar_.bottom && point.x >= topbar_.left &&
                point.x < topbar_.right) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_NCMOUSEMOVE:
            if (wParam == HTMAXBUTTON) {
                if (hot_ != Hit::WindowMax) {
                    hot_ = Hit::WindowMax;
                    ::InvalidateRect(hwnd_, &topbar_, FALSE);
                }
                if (!trackingNonClient_) {
                    TRACKMOUSEEVENT track{};
                    track.cbSize = sizeof(track);
                    track.dwFlags = TME_NONCLIENT | TME_LEAVE;
                    track.hwndTrack = hwnd_;
                    ::TrackMouseEvent(&track);
                    trackingNonClient_ = true;
                }
            } else if (hot_ == Hit::WindowMax) {
                hot_ = Hit::None;
                ::InvalidateRect(hwnd_, &topbar_, FALSE);
            }
            return 0;
        case WM_NCMOUSELEAVE:
            trackingNonClient_ = false;
            if (hot_ == Hit::WindowMax) {
                hot_ = Hit::None;
                ::InvalidateRect(hwnd_, &topbar_, FALSE);
            }
            return 0;
        case WM_NCLBUTTONDOWN:
            if (wParam == HTMAXBUTTON) {
                toggleMaximize();
                return 0;
            }
            break;
        case WM_MOUSEMOVE:
            onMouseMove(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_MOUSELEAVE:
            invalidateHit(hot_);
            hot_ = Hit::None;
            if (hoverSession_ != -1 || hoverPersona_ != -1) {
                hoverSession_ = -1;
                hoverPersona_ = -1;
                ::InvalidateRect(hwnd_, &sidebar_, FALSE);
            }
            trackingMouse_ = false;
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                POINT point{};
                ::GetCursorPos(&point);
                ::ScreenToClient(hwnd_, &point);
                updateCursor(point);
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN:
            onLeftDown(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_LBUTTONUP:
            onLeftUp(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_LBUTTONDBLCLK: {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Files &&
                !settingsOpen_ && !closePrompt_ && !approvalOpen_) {
                const int row = sftpRowAt(point);
                if (row >= 0) {
                    openSftpRow(row);
                    return 0;
                }
            }
            if (!settingsOpen_ && !closePrompt_ && !approvalOpen_ &&
                !terminalFullscreen_ && !imageViewerOpen_) {
                const int personaIndex = personaIndexAt(point);
                if (personaIndex >= 0 &&
                    personaIndex < static_cast<int>(controller_->personas().size())) {
                    const std::string id =
                        controller_->personas()[static_cast<size_t>(personaIndex)].id;
                    if (!collapsedPersonas_.erase(id)) collapsedPersonas_.insert(id);
                    persistCollapsedPersonas();
                    layout();
                    layoutControls();
                    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
                    return 0;
                }
                const int workspaceIndex = workspaceIndexAt(point);
                if (workspaceIndex >= 0 &&
                    workspaceIndex < static_cast<int>(workspaceRows_.size())) {
                    const WorkspaceRowInfo& row = workspaceRows_[workspaceIndex];
                    if (row.path == recentWorkspaceActivation_ &&
                        ::GetTickCount64() - recentWorkspaceActivationAt_ < 800) {
                        recentWorkspaceActivation_.clear();
                        return 0;
                    }
                    if (!row.activePersona || row.path != activeWorkspacePath()) {
                        return 0;
                    }
                    const std::string key =
                        workspaceCollapseKey(row.personaId, row.workspaceId);
                    if (!collapsedWorkspaces_.erase(key)) {
                        collapsedWorkspaces_.insert(key);
                    }
                    persistCollapsedWorkspaces();
                    layout();
                    layoutControls();
                    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
                    return 0;
                }
                if (!empty(sidebarSplitter_) && inRect(sidebarSplitter_, point)) {
                    toggleSidebar();
                    return 0;
                }
                if (!empty(inspectorSplitter_) && inRect(inspectorSplitter_, point)) {
                    toggleInspector();
                    return 0;
                }
            }
            break;
        }
        case WM_RBUTTONUP: {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Files &&
                !settingsOpen_ && !closePrompt_ && !approvalOpen_ &&
                inRect(remoteTable_, point)) {
                const int row = sftpRowAt(point);
                if (row >= 0) {
                    if (sftpSelection_.count(row) == 0) selectSftpRow(row, false, false);
                    showSftpContextMenu(point);
                }
                return 0;
            }
            if (!settingsOpen_ && !closePrompt_ && !approvalOpen_) {
                const int personaIndex = personaIndexAt(point);
                if (personaIndex >= 0) {
                    showPersonaRowMenu(personaIndex);
                    return 0;
                }
                const int workspaceIndex = workspaceIndexAt(point);
                if (workspaceIndex >= 0 &&
                    workspaceIndex < static_cast<int>(workspaceRows_.size())) {
                    const WorkspaceRowInfo row = workspaceRows_[workspaceIndex];
                    if (!row.activePersona) {
                        const auto& personas = controller_->personas();
                        for (size_t pi = 0; pi < personas.size(); ++pi) {
                            if (personas[pi].id == row.personaId) {
                                switchPersona(static_cast<int>(pi));
                                break;
                            }
                        }
                        return 0;
                    }
                    const auto& workspaces = activeWorkspaces();
                    for (size_t wi = 0; wi < workspaces.size(); ++wi) {
                        if (workspaces[wi].id == row.workspaceId) {
                            showWorkspaceRowMenu(static_cast<int>(wi));
                            break;
                        }
                    }
                    return 0;
                }
                const int index = sessionIndexAt(point);
                if (index >= 0) {
                    showSessionMenu(index);
                    return 0;
                }
            }
            break;
        }
        case WM_VSCROLL:
            if (settingsOpen_ && settingsTab_ == 1 && listModels_ != nullptr) {
                noteModelListScroll();
                ::SendMessageW(listModels_, WM_VSCROLL, wParam, lParam);
                return 0;
            }
            break;
        case WM_MOUSEWHEEL: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (settingsOpen_ && settingsTab_ == 1 && listModels_ != nullptr) {
                RECT listRect{};
                if (::GetWindowRect(listModels_, &listRect) &&
                    ::PtInRect(&listRect, point)) {
                    noteModelListScroll();
                    ::SendMessageW(listModels_, WM_MOUSEWHEEL, wParam, lParam);
                    return 0;
                }
            }
            ::ScreenToClient(hwnd_, &point);
            if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Files &&
                inRect(remoteTable_, point)) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                const int viewHeight = remoteTable_.bottom - remoteTableHeader_.bottom;
                const int total = static_cast<int>(sftpEntries_.size()) * S(38);
                const int maxScroll = std::max(0, total - viewHeight);
                sftpScrollY_ = std::clamp(sftpScrollY_ - (delta / WHEEL_DELTA) * S(72),
                                          0, maxScroll);
                ::InvalidateRect(hwnd_, &remoteTable_, FALSE);
                return 0;
            }
            if (!settingsOpen_ && !closePrompt_ && !approvalOpen_ &&
                sidebarMaxScroll_ > 0 && inRect(sidebar_, point) &&
                point.y > btnNewChat_.bottom && point.y < btnSettings_.top) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                sidebarScrollY_ =
                    std::clamp(sidebarScrollY_ - (delta / WHEEL_DELTA) * S(54), 0,
                               sidebarMaxScroll_);
                layout();
                ::InvalidateRect(hwnd_, &sidebar_, FALSE);
                return 0;
            }
            if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Execution &&
                inRect(remoteConsole_, point)) {
                if (SessionRuntime* runtime = activeRuntime();
                    runtime != nullptr && runtime->remoteConsole) {
                    const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                    runtime->remoteConsole->scrollView((delta / WHEEL_DELTA) * 3);
                    runtime->remoteConsoleFollow =
                        runtime->remoteConsole->scrollOffset() == 0;
                    ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
                }
                return 0;
            }
            if (terminalVisible() && terminal_ && inRect(terminalScreen_, point)) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                scrollTerminal((delta / WHEEL_DELTA) * 3);
                return 0;
            }
            if (!settingsOpen_ && !closePrompt_ && inRect(transcript_, point)) {
                clearSelection();
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                scrollY_ -= (delta / WHEEL_DELTA) * S(72);
                scrollY_ = std::max(0, std::min(scrollY_, maxScroll_));
                stickToBottom_ = scrollY_ >= maxScroll_ - S(4);
                ::InvalidateRect(hwnd_, &transcript_, FALSE);
                return 0;
            }
            break;
        }
        case WM_COPY:
            copySelection();
            return 0;
        case WM_COMMAND:
            if (HIWORD(wParam) == EN_CHANGE &&
                reinterpret_cast<HWND>(lParam) == edComposer_) {
                invalidateHit(Hit::Send);
                if (composerLayoutTimer_ == 0) {
                    composerLayoutTimer_ =
                        ::SetTimer(hwnd_, kComposerLayoutTimerId, 16, nullptr);
                }
                return 0;
            }
            if (HIWORD(wParam) == EN_CHANGE && settingsOpen_ &&
                reinterpret_cast<HWND>(lParam) != nullptr) {
                personaDirty_ = true;
            }
            if (LOWORD(wParam) == kIdMcpList && HIWORD(wParam) == LBN_SELCHANGE) {
                const int index = static_cast<int>(
                    ::SendMessageW(listMcp_, LB_GETCURSEL, 0, 0));
                selectMcpServer(index);
                return 0;
            }
            if (LOWORD(wParam) == kIdMcpToolList &&
                HIWORD(wParam) == LBN_SELCHANGE) {
                mcpToolIndex_ = static_cast<int>(
                    ::SendMessageW(listMcpTools_, LB_GETCURSEL, 0, 0));
                refreshMcpToolDetail();
                return 0;
            }
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                if (settingsOpen_) personaDirty_ = true;
                const int id = LOWORD(wParam);
                const HWND combo = reinterpret_cast<HWND>(lParam);
                const int selection =
                    static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
                if (id == kIdPersona && selection >= 0 && !personaComboUpdating_) {
                    selectPersonaFromCombo(selection);
                    return 0;
                }
                if (id == kIdMcpEnabled && !mcpComboUpdating_) {
                    return 0;
                }
                if (id == kIdFormat && selection >= 0 && selection < 3) {
                    settingsFormatDraft_ = kFormatValues[selection];
                    return 0;
                }
                if (id == kIdReasoning && selection >= 0 && selection < 5) {
                    settingsReasoningDraft_ = kReasoningValues[selection];
                    return 0;
                }
                if (id == kIdProvider && selection >= 0 && !providerUpdating_) {
                    switchProvider(selection);
                    return 0;
                }
                if (id == kIdSshHost && !sshComboUpdating_) {
                    loadSshHost();
                    return 0;
                }
                if (id == kIdSshAuth && !sshComboUpdating_) {
                    updateChildVisibility();
                    ::InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (id == kIdSftpHost && !sshComboUpdating_) {
                    if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Terminal) {
                        const int index = static_cast<int>(
                            ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0));
                        if (index >= 0 &&
                            index < static_cast<int>(settings_.sshHosts.size())) {
                            openTerminal(settings_.sshHosts[static_cast<size_t>(index)].id);
                        } else {
                            openTerminal();
                        }
                        return 0;
                    }
                    loadSftpList();
                    return 0;
                }
                if (id == kIdScheduleType) {
                    if (edScheduleWhen_ != nullptr) {
                        const wchar_t* value = selection == 0 ? L"60"
                                              : selection == 2
                                                  ? L"YYYY-MM-DDTHH:MM"
                                                  : L"09:00";
                        ::SetWindowTextW(edScheduleWhen_, value);
                    }
                    return 0;
                }
                if (id == kIdSshPanelHost && !sshComboUpdating_) {
                    if (sshShellActive_) {
                        ssh_.stopShell();
                        sshShellActive_ = false;
                    }
                    if (selection >= 0 &&
                        selection < static_cast<int>(settings_.sshHosts.size())) {
                        sshPanelHostId_ =
                            settings_.sshHosts[static_cast<size_t>(selection)].id;
                    }
                    return 0;
                }
            }
            if (HIWORD(wParam) == LBN_DBLCLK && LOWORD(wParam) == kIdSftpList) {
                const int index = static_cast<int>(
                    ::SendMessageW(listSftp_, LB_GETCARETINDEX, 0, 0));
                openSftpEntry(index);
                return 0;
            }
            if (HIWORD(wParam) == LBN_SELCHANGE && LOWORD(wParam) == kIdToolBox) {
                const int row = static_cast<int>(
                    ::SendMessageW(listTools_, LB_GETCURSEL, 0, 0));
                if (row >= 0 && row < static_cast<int>(toolRowGroupPacks_.size()) &&
                    !toolRowGroupPacks_[static_cast<size_t>(row)].empty()) {
                    toggleToolPackEnabled(toolRowGroupPacks_[static_cast<size_t>(row)]);
                    return 0;
                }
                refreshToolDetail();
                return 0;
            }
            if (HIWORD(wParam) == LBN_SELCHANGE &&
                LOWORD(wParam) == kIdSubagentProfiles) {
                selectSubagentProfile(static_cast<int>(
                    ::SendMessageW(listSubagentProfiles_, LB_GETCURSEL, 0, 0)));
                return 0;
            }
            if (HIWORD(wParam) == LBN_SELCHANGE &&
                LOWORD(wParam) == kIdScheduleList) {
                const int index = static_cast<int>(
                    ::SendMessageW(listSchedules_, LB_GETCURSEL, 0, 0));
                if (index >= 0 &&
                    index < static_cast<int>(scheduleRowTaskIds_.size())) {
                    storeScheduleEditor();
                    scheduleSelectedId_ = scheduleRowTaskIds_[static_cast<size_t>(index)];
                    refreshScheduleEditor();
                }
                return 0;
            }
            if (HIWORD(wParam) == LBN_SELCHANGE && LOWORD(wParam) == kIdModelList &&
                !modelUpdating_) {
                applyModelCandidateFields();
                const int index = static_cast<int>(
                    ::SendMessageW(listModels_, LB_GETCARETINDEX, 0, 0));
                loadModelCandidate(index);
                return 0;
            }
            break;
        case WM_CTLCOLORLISTBOX: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            if (highContrast_) {
                ::SetTextColor(dc, ::GetSysColor(COLOR_WINDOWTEXT));
                ::SetBkColor(dc, ::GetSysColor(COLOR_WINDOW));
                return reinterpret_cast<LRESULT>(::GetSysColorBrush(COLOR_WINDOW));
            }
            ::SetTextColor(dc, colorRef(theme_.text));
            if (settingsOpen_) {
                ::SetBkColor(dc, colorRef(theme_.surface));
                return reinterpret_cast<LRESULT>(
                    surfaceBrush_ != nullptr ? surfaceBrush_
                                             : ::GetStockObject(WHITE_BRUSH));
            }
            ::SetBkColor(dc, colorRef(theme_.surfaceAlt));
            return reinterpret_cast<LRESULT>(listBrush_ != nullptr
                                                 ? listBrush_
                                                 : ::GetStockObject(WHITE_BRUSH));
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            if (highContrast_) {
                ::SetTextColor(dc, ::GetSysColor(COLOR_WINDOWTEXT));
                ::SetBkColor(dc, ::GetSysColor(COLOR_WINDOW));
                return reinterpret_cast<LRESULT>(::GetSysColorBrush(COLOR_WINDOW));
            }
            ::SetTextColor(dc, colorRef(theme_.text));
            if (reinterpret_cast<HWND>(lParam) == edComposer_ || settingsOpen_) {
                ::SetBkColor(dc, colorRef(theme_.surface));
                return reinterpret_cast<LRESULT>(
                    surfaceBrush_ != nullptr ? surfaceBrush_
                                             : ::GetStockObject(WHITE_BRUSH));
            }
            ::SetBkColor(dc, colorRef(theme_.input));
            return reinterpret_cast<LRESULT>(editBrush_ != nullptr
                                                 ? editBrush_
                                                 : ::GetStockObject(WHITE_BRUSH));
        }
        case WM_MEASUREITEM: {
            auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if (measure != nullptr && measure->CtlType == ODT_COMBOBOX) {
                measure->itemHeight = static_cast<UINT>(S(30));
                return TRUE;
            }
            if (measure != nullptr && measure->CtlType == ODT_LISTBOX) {
                if (measure->CtlID == kIdModelList) {
                    measure->itemHeight = static_cast<UINT>(S(38));
                } else if (measure->CtlID == kIdToolBox) {
                    measure->itemHeight = static_cast<UINT>(S(34));
                } else {
                    measure->itemHeight = static_cast<UINT>(S(28));
                }
                return TRUE;
            }
            break;
        }
        case WM_DRAWITEM: {
            auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if (draw == nullptr) break;
            if (draw->CtlType == ODT_LISTBOX && draw->hwndItem == listSftp_) {
                const int item = static_cast<int>(draw->itemID);
                if (item < 0 || item >= static_cast<int>(sftpEntries_.size())) return TRUE;
                const auto& entry = sftpEntries_[static_cast<size_t>(item)];
                const bool selected = (draw->itemState & ODS_SELECTED) != 0;
                COLORREF background = selected ? colorRef(theme_.accentSoft)
                                               : colorRef(theme_.surfaceAlt);
                COLORREF foreground = colorRef(theme_.text);
                if (highContrast_) {
                    background = selected ? ::GetSysColor(COLOR_HIGHLIGHT)
                                          : ::GetSysColor(COLOR_WINDOW);
                    foreground = selected ? ::GetSysColor(COLOR_HIGHLIGHTTEXT)
                                          : ::GetSysColor(COLOR_WINDOWTEXT);
                }
                HBRUSH brush = ::CreateSolidBrush(background);
                ::FillRect(draw->hDC, &draw->rcItem, brush);
                ::DeleteObject(brush);
                ::SetBkMode(draw->hDC, TRANSPARENT);
                if (editFont_ != nullptr) ::SelectObject(draw->hDC, editFont_);
                ::SetTextColor(draw->hDC, foreground);
                RECT text = draw->rcItem;
                text.left += S(8);
                text.right -= S(74);
                const std::wstring label =
                    (entry.directory ? L"D  " : L"   ") + core::toWide(entry.name);
                ::DrawTextW(draw->hDC, label.c_str(), -1, &text,
                            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS |
                                DT_NOPREFIX);
                if (!entry.directory) {
                    RECT sizeRect = draw->rcItem;
                    sizeRect.left = sizeRect.right - S(70);
                    sizeRect.right -= S(7);
                    ::SetTextColor(draw->hDC, colorRef(theme_.faint));
                    ::DrawTextW(draw->hDC, std::to_wstring(entry.size).c_str(), -1,
                                &sizeRect,
                                DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
                if ((draw->itemState & ODS_FOCUS) != 0) {
                    RECT focus = draw->rcItem;
                    ::InflateRect(&focus, -S(1), -S(1));
                    ::DrawFocusRect(draw->hDC, &focus);
                }
                return TRUE;
            }
            if (draw->CtlType == ODT_LISTBOX && draw->hwndItem == listMcp_) {
                const int item = static_cast<int>(draw->itemID);
                if (item < 0 || item >= static_cast<int>(mcpServers_.size())) return TRUE;
                const auto& server = mcpServers_[static_cast<size_t>(item)];
                std::string statusText = server.enabled ? "待连" : "已停";
                bool ok = false;
                for (const auto& status : agent::McpManager::instance().statuses()) {
                    if (status.name != server.name) continue;
                    if (!status.enabled) {
                        statusText = "已停";
                    } else if (status.connected) {
                        statusText = std::to_string(status.toolCount) + " 个工具";
                        ok = true;
                    } else {
                        statusText = status.error.empty() ? "连接失败" : status.error;
                    }
                    break;
                }
                const bool selected = (draw->itemState & ODS_SELECTED) != 0;
                COLORREF background = selected ? colorRef(theme_.accentSoft)
                                               : colorRef(theme_.surface);
                COLORREF foreground = colorRef(theme_.text);
                if (highContrast_) {
                    background = selected ? ::GetSysColor(COLOR_HIGHLIGHT)
                                          : ::GetSysColor(COLOR_WINDOW);
                    foreground = selected ? ::GetSysColor(COLOR_HIGHLIGHTTEXT)
                                          : ::GetSysColor(COLOR_WINDOWTEXT);
                }
                HBRUSH brush = ::CreateSolidBrush(background);
                ::FillRect(draw->hDC, &draw->rcItem, brush);
                ::DeleteObject(brush);
                ::SetBkMode(draw->hDC, TRANSPARENT);
                if (editFont_ != nullptr) ::SelectObject(draw->hDC, editFont_);
                const RECT row = draw->rcItem;
                ::SetTextColor(draw->hDC, foreground);
                RECT text = row;
                text.left += S(22);
                text.right -= S(88);
                ::DrawTextW(draw->hDC, core::toWide(server.name).c_str(), -1, &text,
                            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS |
                                DT_NOPREFIX);
                RECT statusRect = row;
                statusRect.left = statusRect.right - S(86);
                statusRect.right -= S(6);
                ::SetTextColor(draw->hDC, ok ? colorRef(theme_.success)
                                             : colorRef(theme_.faint));
                ::DrawTextW(draw->hDC, core::toWide(statusText).c_str(), -1,
                            &statusRect,
                            DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS |
                                DT_NOPREFIX);
                if ((draw->itemState & ODS_FOCUS) != 0) {
                    RECT focus = row;
                    ::InflateRect(&focus, -S(1), -S(1));
                    ::DrawFocusRect(draw->hDC, &focus);
                }
                return TRUE;
            }
            if (draw->CtlType == ODT_LISTBOX && draw->hwndItem == listTools_) {
                const int rowIndex = static_cast<int>(draw->itemID);
                if (rowIndex < 0 ||
                    rowIndex >= static_cast<int>(toolRowToolIndex_.size()) ||
                    rowIndex >= static_cast<int>(toolRowLabels_.size())) {
                    return TRUE;
                }
                const int item = toolIndexForListRow(rowIndex);
                if (item < 0) {
                    COLORREF background = colorRef(settingsOpen_ ? theme_.surface
                                                                 : theme_.surfaceAlt);
                    COLORREF foreground = colorRef(theme_.subtext);
                    if (highContrast_) {
                        background = ::GetSysColor(COLOR_BTNFACE);
                        foreground = ::GetSysColor(COLOR_WINDOWTEXT);
                    }
                    HBRUSH brush = ::CreateSolidBrush(background);
                    ::FillRect(draw->hDC, &draw->rcItem, brush);
                    ::DeleteObject(brush);
                    ::SetBkMode(draw->hDC, TRANSPARENT);
                    if (editFont_ != nullptr) ::SelectObject(draw->hDC, editFont_);
                    const std::wstring& label = toolRowLabels_[rowIndex];
                    const int groupState =
                        rowIndex < static_cast<int>(toolRowGroupStates_.size())
                            ? toolRowGroupStates_[rowIndex]
                            : 0;
                    const int box = S(14);
                    const int boxLeft = draw->rcItem.left + S(10);
                    const int boxTop =
                        (draw->rcItem.top + draw->rcItem.bottom) / 2 - box / 2;
                    RECT boxRect{boxLeft, boxTop, boxLeft + box, boxTop + box};
                    ::SetTextColor(draw->hDC, foreground);
                    ::Rectangle(draw->hDC, boxRect.left, boxRect.top, boxRect.right,
                                boxRect.bottom);
                    if (groupState == 1) {
                        ::MoveToEx(draw->hDC, boxRect.left + S(3),
                                   boxRect.top + S(7), nullptr);
                        ::LineTo(draw->hDC, boxRect.left + S(6),
                                 boxRect.top + S(10));
                        ::LineTo(draw->hDC, boxRect.left + S(12),
                                 boxRect.top + S(3));
                    } else if (groupState == 2) {
                        ::MoveToEx(draw->hDC, boxRect.left + S(3),
                                   boxRect.top + S(7), nullptr);
                        ::LineTo(draw->hDC, boxRect.right - S(3),
                                 boxRect.top + S(7));
                    }
                    RECT text = draw->rcItem;
                    text.left = boxRect.right + S(10);
                    text.right -= S(10);
                    ::DrawTextW(draw->hDC, label.c_str(), -1, &text,
                                DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                                    DT_NOPREFIX | DT_END_ELLIPSIS);
                    HPEN pen = ::CreatePen(PS_SOLID, 1, colorRef(theme_.border));
                    if (pen != nullptr) {
                        HGDIOBJ previous = ::SelectObject(draw->hDC, pen);
                        ::MoveToEx(draw->hDC, draw->rcItem.left,
                                   draw->rcItem.bottom - 1, nullptr);
                        ::LineTo(draw->hDC, draw->rcItem.right,
                                 draw->rcItem.bottom - 1);
                        ::SelectObject(draw->hDC, previous);
                        ::DeleteObject(pen);
                    }
                    return TRUE;
                }
                const auto& tool = toolList_[static_cast<size_t>(item)];
                const bool selected = (draw->itemState & ODS_SELECTED) != 0;
                COLORREF background = selected ? colorRef(theme_.accentSoft)
                                               : colorRef(theme_.surface);
                COLORREF foreground = colorRef(theme_.text);
                if (highContrast_) {
                    background = selected ? ::GetSysColor(COLOR_HIGHLIGHT)
                                          : ::GetSysColor(COLOR_WINDOW);
                    foreground = selected ? ::GetSysColor(COLOR_HIGHLIGHTTEXT)
                                          : ::GetSysColor(COLOR_WINDOWTEXT);
                }
                HBRUSH brush = ::CreateSolidBrush(background);
                ::FillRect(draw->hDC, &draw->rcItem, brush);
                ::DeleteObject(brush);
                ::SetBkMode(draw->hDC, TRANSPARENT);
                if (editFont_ != nullptr) ::SelectObject(draw->hDC, editFont_);
                const RECT row = draw->rcItem;
                const int boxSize = S(14);
                const int boxTop = (row.top + row.bottom) / 2 - boxSize / 2;
                const RECT enabledBox =
                    R(row.left + S(8), boxTop, row.left + S(8) + boxSize,
                      boxTop + boxSize);
                const RECT approvalBox =
                    R(row.right - S(24), boxTop, row.right - S(24) + boxSize,
                      boxTop + boxSize);
                const auto drawCheck = [&](const RECT& box, bool checked,
                                           bool editable) {
                    const COLORREF fillColor =
                        checked ? (editable ? colorRef(theme_.accent)
                                            : colorRef(theme_.faint))
                                : (editable ? colorRef(theme_.surface)
                                            : colorRef(theme_.surfaceAlt));
                    HBRUSH fillBrush = ::CreateSolidBrush(fillColor);
                    ::FillRect(draw->hDC, &box, fillBrush);
                    ::DeleteObject(fillBrush);
                    HBRUSH edgeBrush = ::CreateSolidBrush(
                        checked ? fillColor : colorRef(theme_.border));
                    ::FrameRect(draw->hDC, &box, edgeBrush);
                    ::DeleteObject(edgeBrush);
                    if (checked) {
                        ::SetTextColor(draw->hDC, colorRef(theme_.onAccent));
                        ::DrawTextW(draw->hDC, L"\u2713", -1,
                                    const_cast<RECT*>(&box),
                                    DT_CENTER | DT_VCENTER | DT_SINGLELINE |
                                        DT_NOPREFIX);
                    }
                };
                const bool customApproval =
                    activeApprovalMode() == domain::ApprovalMode::Custom;
                drawCheck(enabledBox, tool.enabled, true);
                drawCheck(approvalBox, effectiveToolApproval(tool.needsApproval),
                          customApproval);
                ::SetTextColor(draw->hDC,
                               tool.enabled ? foreground : colorRef(theme_.faint));
                RECT text = row;
                text.left += S(30);
                text.right -= S(108);
                ::DrawTextW(draw->hDC, core::toWide(tool.name).c_str(), -1, &text,
                            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS |
                                DT_NOPREFIX);
                std::wstring source = L"其他";
                if (tool.source == "builtin") source = L"内置";
                else if (tool.source == "plugin") source = L"插件";
                else if (tool.source == "mcp") source = L"MCP";
                RECT tag = row;
                tag.left = tag.right - S(102);
                tag.right -= S(34);
                ::SetTextColor(draw->hDC, colorRef(theme_.faint));
                ::DrawTextW(draw->hDC, source.c_str(), -1, &tag,
                            DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                if ((draw->itemState & ODS_FOCUS) != 0) {
                    RECT focus = draw->rcItem;
                    ::InflateRect(&focus, -S(1), -S(1));
                    ::DrawFocusRect(draw->hDC, &focus);
                }
                return TRUE;
            }
            if (draw->CtlType == ODT_LISTBOX && draw->hwndItem == listModels_) {
                const int item = static_cast<int>(draw->itemID);
                if (item < 0 || item >= static_cast<int>(modelCandidates_.size())) {
                    return TRUE;
                }
                const auto& candidate = modelCandidates_[static_cast<size_t>(item)];
                const bool checked = candidate.checked;
                const bool focused = (draw->itemState & ODS_FOCUS) != 0;
                const bool selected = (draw->itemState & ODS_SELECTED) != 0;
                COLORREF background = selected ? colorRef(theme_.surfaceAlt)
                                               : colorRef(theme_.surface);
                COLORREF foreground = colorRef(theme_.text);
                COLORREF border = colorRef(theme_.borderStrong);
                if (highContrast_) {
                    background = selected ? ::GetSysColor(COLOR_HIGHLIGHT)
                                          : ::GetSysColor(COLOR_WINDOW);
                    foreground = selected ? ::GetSysColor(COLOR_HIGHLIGHTTEXT)
                                          : ::GetSysColor(COLOR_WINDOWTEXT);
                    border = ::GetSysColor(COLOR_WINDOWTEXT);
                }
                HBRUSH brush = ::CreateSolidBrush(background);
                ::FillRect(draw->hDC, &draw->rcItem, brush);
                ::DeleteObject(brush);
                ::SetBkMode(draw->hDC, TRANSPARENT);
                if (editFont_ != nullptr) ::SelectObject(draw->hDC, editFont_);
                RECT box = draw->rcItem;
                box.left += S(9);
                box.right = box.left + S(14);
                box.top += S(7);
                box.bottom -= S(7);
                HBRUSH checkBrush = ::CreateSolidBrush(
                    checked ? colorRef(theme_.accent) : colorRef(theme_.surface));
                ::FillRect(draw->hDC, &box, checkBrush);
                ::DeleteObject(checkBrush);
                HBRUSH borderBrush = ::CreateSolidBrush(border);
                ::FrameRect(draw->hDC, &box, borderBrush);
                ::DeleteObject(borderBrush);
                if (checked) {
                    ::SetTextColor(draw->hDC, colorRef(theme_.onAccent));
                    ::DrawTextW(draw->hDC, L"\u2713", -1, &box,
                                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
                RECT check{};
                RECT name{};
                RECT context{};
                RECT max{};
                RECT reasoning{};
                modelColumnRects(draw->rcItem, check, name, context, max, reasoning);
                (void)check;
                const bool current = candidate.id == settings_.connection.model;
                ::SetTextColor(draw->hDC,
                               current ? colorRef(theme_.accent) : foreground);
                ::DrawTextW(draw->hDC, core::toWide(candidate.name).c_str(), -1, &name,
                            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS |
                                DT_NOPREFIX);
                const auto drawValue = [&](const RECT& cell, const std::wstring& value) {
                    ::SetTextColor(draw->hDC, colorRef(theme_.text));
                    ::DrawTextW(draw->hDC, value.c_str(), -1,
                                const_cast<RECT*>(&cell),
                                DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                                    DT_END_ELLIPSIS | DT_NOPREFIX);
                };
                const int64_t contextValue = candidate.contextWindow > 0
                                                 ? candidate.contextWindow
                                                 : defaultModelContext(candidate.id);
                const int64_t maxOutputValue = candidate.maxOutputTokens > 0
                                                   ? candidate.maxOutputTokens
                                                   : defaultModelMaxOutput(candidate.id);
                const int reasoningValue = candidate.supportsReasoning >= 0
                                               ? candidate.supportsReasoning
                                               : defaultModelReasoning(candidate.id);
                const bool inlineShown =
                    item == modelEditIndex_ && edModelContext_ != nullptr &&
                    ::IsWindowVisible(edModelContext_);
                if (!inlineShown) {
                    drawValue(context, std::to_wstring(contextValue));
                    drawValue(max, std::to_wstring(maxOutputValue));
                }
                drawValue(reasoning, reasoningValue != 0 ? L"支持" : L"不支");
                if (focused) {
                    RECT focus = draw->rcItem;
                    ::InflateRect(&focus, -S(1), -S(1));
                    ::DrawFocusRect(draw->hDC, &focus);
                }
                return TRUE;
            }
            if (draw->CtlType != ODT_COMBOBOX) break;
            const bool editing = (draw->itemState & ODS_COMBOBOXEDIT) != 0;
            const bool selected = (draw->itemState & ODS_SELECTED) != 0;
            COLORREF background = colorRef(settingsOpen_ ? theme_.surface
                                                         : theme_.input);
            COLORREF foreground = colorRef(theme_.subtext);
            if (highContrast_) {
                background = selected ? ::GetSysColor(COLOR_HIGHLIGHT)
                                      : ::GetSysColor(COLOR_WINDOW);
                foreground = selected ? ::GetSysColor(COLOR_HIGHLIGHTTEXT)
                                      : ::GetSysColor(COLOR_WINDOWTEXT);
            } else if (editing) {
                background = colorRef(settingsOpen_ ? theme_.surface
                                                    : theme_.input);
                foreground = colorRef(theme_.text);
            } else if (selected) {
                background = colorRef(theme_.accentSoft);
                foreground = colorRef(theme_.accent);
            }
            HBRUSH brush = ::CreateSolidBrush(background);
            ::FillRect(draw->hDC, &draw->rcItem, brush);
            ::DeleteObject(brush);
            ::SetBkMode(draw->hDC, TRANSPARENT);
            ::SetTextColor(draw->hDC, foreground);
            if (editFont_ != nullptr) ::SelectObject(draw->hDC, editFont_);

            int item = static_cast<int>(draw->itemID);
            if (item < 0) {
                item = static_cast<int>(::SendMessageW(draw->hwndItem, CB_GETCURSEL, 0, 0));
            }
            std::wstring text;
            if (item >= 0) {
                const int length =
                    static_cast<int>(::SendMessageW(draw->hwndItem, CB_GETLBTEXTLEN,
                                                    static_cast<WPARAM>(item), 0));
                if (length > 0) {
                    std::wstring buffer(static_cast<size_t>(length) + 1, L'\0');
                    ::SendMessageW(draw->hwndItem, CB_GETLBTEXT,
                                   static_cast<WPARAM>(item),
                                   reinterpret_cast<LPARAM>(buffer.data()));
                    buffer.resize(static_cast<size_t>(length));
                    text = std::move(buffer);
                }
            }
            RECT textRect = draw->rcItem;
            textRect.left += S(10);
            textRect.right -= editing ? S(38) : S(8);
            ::DrawTextW(draw->hDC, text.c_str(), static_cast<int>(text.size()), &textRect,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            return TRUE;
        }
        case WM_IME_CHAR:
            if (terminalInputActive()) {
                if (wParam >= 0x20 && wParam != 0x7f) {
                    terminal_->scrollToBottom();
                    sendTerminalInput(
                        core::toUtf8(std::wstring(1, static_cast<wchar_t>(wParam))));
                }
                return 0;
            }
            break;
        case WM_CHAR:
            if (terminalInputActive()) {
                if (wParam >= 0x20 && wParam != 0x7f) {
                    const wchar_t ch = static_cast<wchar_t>(wParam);
                    terminal_->scrollToBottom();
                    sendTerminalInput(core::toUtf8(std::wstring(1, ch)));
                }
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (remoteWorkspaceOpen_) {
                if (wParam == VK_F11) {
                    toggleRemoteFullscreen();
                    return 0;
                }
                if (wParam == VK_ESCAPE && remoteFullscreen_) {
                    toggleRemoteFullscreen();
                    return 0;
                }
                if (remoteTab_ == RemoteTab::Execution) {
                    if (wParam == VK_PRIOR || wParam == VK_NEXT ||
                        wParam == VK_HOME || wParam == VK_END) {
                        if (SessionRuntime* runtime = activeRuntime();
                            runtime != nullptr && runtime->remoteConsole) {
                            const int page =
                                std::max(1, runtime->remoteConsole->rows() - 1);
                            if (wParam == VK_HOME) {
                                runtime->remoteConsole->setScrollOffset(
                                    runtime->remoteConsole->historySize());
                            } else if (wParam == VK_END) {
                                runtime->remoteConsole->scrollToBottom();
                            } else {
                                runtime->remoteConsole->scrollView(
                                    wParam == VK_PRIOR ? page : -page);
                            }
                            runtime->remoteConsoleFollow =
                                runtime->remoteConsole->scrollOffset() == 0;
                        }
                        ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
                        return 0;
                    }
                }
                if (remoteTab_ == RemoteTab::Files) {
                    const bool control = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
                    const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
                    if (control && wParam == 'A') {
                        sftpSelection_.clear();
                        for (int i = 0; i < static_cast<int>(sftpEntries_.size()); ++i) {
                            sftpSelection_.insert(i);
                        }
                        ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
                        return 0;
                    }
                    if (wParam == VK_F5) { loadSftpList(); return 0; }
                    if (wParam == VK_F2) { renameSftpEntry(); return 0; }
                    if (wParam == VK_DELETE) { deleteSftpEntry(); return 0; }
                    if (wParam == VK_RETURN) {
                        if (sftpAnchorRow_ >= 0) openSftpRow(sftpAnchorRow_);
                        return 0;
                    }
                    if (wParam == VK_BACK) {
                        std::string path = sftpCurrentPath();
                        const size_t slash = path.find_last_of('/');
                        if (slash == std::string::npos || slash == 0) {
                            path = "/";
                        } else {
                            path.erase(slash);
                        }
                        if (edSftpPath_ != nullptr) {
                            ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
                        }
                        loadSftpList();
                        return 0;
                    }
                    if (wParam == VK_DOWN || wParam == VK_UP || wParam == VK_HOME ||
                        wParam == VK_END) {
                        if (sftpEntries_.empty()) return 0;
                        int index = sftpAnchorRow_;
                        if (wParam == VK_HOME) index = 0;
                        else if (wParam == VK_END) index = static_cast<int>(sftpEntries_.size()) - 1;
                        else if (wParam == VK_DOWN) index = index < 0 ? 0 : index + 1;
                        else index = index < 0 ? 0 : index - 1;
                        index = std::clamp(index, 0, static_cast<int>(sftpEntries_.size()) - 1);
                        selectSftpRow(index, false, shift);
                        return 0;
                    }
                }
                if (wParam == VK_ESCAPE && remoteTab_ == RemoteTab::Files) {
                    closeRemoteWorkspace();
                    return 0;
                }
            }
            if (terminalInputActive()) {
                if (terminalHostMenuOpen_ && wParam == VK_ESCAPE) {
                    closeTerminalHostMenu();
                    return 0;
                }
                const bool control = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (control && shift && wParam == 'Q') {
                    closeTerminal();
                    return 0;
                }
                if (control && shift && wParam == 'C') {
                    copyTerminalSelection();
                    return 0;
                }
                if (shift && (wParam == VK_PRIOR || wParam == VK_NEXT)) {
                    terminal_->scrollView((wParam == VK_PRIOR ? 1 : -1) *
                                          std::max(1, terminal_->rows() - 1));
                    ::InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (shift && wParam == VK_HOME) {
                    terminal_->scrollView(terminal_->historySize());
                    ::InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (shift && wParam == VK_END) {
                    terminal_->scrollToBottom();
                    ::InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (control && wParam == 'V') {
                    if (::OpenClipboard(hwnd_)) {
                        HANDLE data = ::GetClipboardData(CF_UNICODETEXT);
                        if (data != nullptr) {
                            const auto* text =
                                static_cast<const wchar_t*>(::GlobalLock(data));
                            if (text != nullptr) {
                                std::string pasted = core::toUtf8(text);
                                if (terminal_->bracketedPaste()) {
                                    pasted = "\x1b[200~" + pasted + "\x1b[201~";
                                }
                                terminal_->scrollToBottom();
                                sendTerminalInput(pasted);
                                ::GlobalUnlock(data);
                            }
                        }
                        ::CloseClipboard();
                    }
                    return 0;
                }
                if (control && wParam >= 'A' && wParam <= 'Z') {
                    terminal_->scrollToBottom();
                    sendTerminalInput(
                        std::string(1, static_cast<char>(wParam - 'A' + 1)));
                    return 0;
                }
                const bool appCursor = terminal_->applicationCursor();
                const char* sequence = nullptr;
                switch (wParam) {
                    case VK_UP: sequence = appCursor ? "\x1bOA" : "\x1b[A"; break;
                    case VK_DOWN: sequence = appCursor ? "\x1bOB" : "\x1b[B"; break;
                    case VK_RIGHT: sequence = appCursor ? "\x1bOC" : "\x1b[C"; break;
                    case VK_LEFT: sequence = appCursor ? "\x1bOD" : "\x1b[D"; break;
                    case VK_HOME: sequence = appCursor ? "\x1bOH" : "\x1b[H"; break;
                    case VK_END: sequence = appCursor ? "\x1bOF" : "\x1b[F"; break;
                    case VK_PRIOR: sequence = "\x1b[5~"; break;
                    case VK_NEXT: sequence = "\x1b[6~"; break;
                    case VK_INSERT: sequence = "\x1b[2~"; break;
                    case VK_DELETE: sequence = "\x1b[3~"; break;
                    case VK_BACK: sequence = "\x7f"; break;
                    case VK_RETURN: sequence = "\r"; break;
                    case VK_TAB: sequence = shift ? "\x1b[Z" : "\t"; break;
                    case VK_ESCAPE: sequence = "\x1b"; break;
                    case VK_F1: sequence = "\x1bOP"; break;
                    case VK_F2: sequence = "\x1bOQ"; break;
                    case VK_F3: sequence = "\x1bOR"; break;
                    case VK_F4: sequence = "\x1bOS"; break;
                    case VK_F5: sequence = "\x1b[15~"; break;
                    case VK_F6: sequence = "\x1b[17~"; break;
                    case VK_F7: sequence = "\x1b[18~"; break;
                    case VK_F8: sequence = "\x1b[19~"; break;
                    case VK_F9: sequence = "\x1b[20~"; break;
                    case VK_F10: sequence = "\x1b[21~"; break;
                    case VK_F11: sequence = "\x1b[23~"; break;
                    case VK_F12: sequence = "\x1b[24~"; break;
                    default: break;
                }
                if (sequence != nullptr) {
                    terminal_->scrollToBottom();
                    sendTerminalInput(sequence);
                    return 0;
                }
                return 0;
            }
            if ((::GetKeyState(VK_CONTROL) & 0x8000) != 0 && wParam == 'C') {
                copySelection();
                return 0;
            }
            if ((::GetKeyState(VK_CONTROL) & 0x8000) != 0 && wParam == 'N') {
                startNewChat();
                return 0;
            }
            if ((::GetKeyState(VK_CONTROL) & 0x8000) != 0 && wParam == VK_OEM_COMMA) {
                openSettings();
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                if (imageViewerOpen_) {
                    imageViewerOpen_ = false;
                    viewerImage_.clear();
                    viewerImageKey_ = 0;
                    updateChildVisibility();
                    ::InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (approvalOpen_) {
                    respondApproval(app::ApprovalDecision::Deny);
                } else if (settingsOpen_) {
                    closeSettings();
                } else if (closePrompt_) {
                    closePrompt_ = false;
                    updateChildVisibility();
                    ::InvalidateRect(hwnd_, nullptr, FALSE);
                } else if (turnActive_) {
                    stopCurrent();
                }
                return 0;
            }
            if (wParam == VK_TAB && (::GetKeyState(VK_CONTROL) & 0x8000) == 0 &&
                (::GetKeyState(VK_MENU) & 0x8000) == 0) {
                moveFocus((::GetKeyState(VK_SHIFT) & 0x8000) != 0);
                return 0;
            }
            if (focusSession_ >= 0) {
                if (wParam == VK_UP || wParam == VK_DOWN) {
                    const int delta = wParam == VK_UP ? -1 : 1;
                    const int count = static_cast<int>(sessionList_.size());
                    if (count > 0) {
                        int next = focusSession_ + delta;
                        next = std::max(0, std::min(next, count - 1));
                        setFocusItem(FocusItem{Hit::SessionRow, next, nullptr});
                    }
                    return 0;
                }
                if (wParam == VK_RETURN || wParam == VK_SPACE) {
                    activateFocused();
                    return 0;
                }
                if (wParam == VK_APPS ||
                    (wParam == VK_F10 && (::GetKeyState(VK_SHIFT) & 0x8000) != 0)) {
                    showSessionMenu(focusSession_);
                    return 0;
                }
            }
            if (focusHit_ != Hit::None) {
                const int hitIndex = static_cast<int>(focusHit_);
                const int normalFirst = static_cast<int>(Hit::Tab0);
                const int settingsFirst = static_cast<int>(Hit::SettingsTab0);
                if (wParam == VK_LEFT || wParam == VK_RIGHT) {
                    const int delta = wParam == VK_LEFT ? -1 : 1;
                    if (hitIndex >= normalFirst && hitIndex <= static_cast<int>(Hit::Tab9)) {
                        int slot = -1;
                        for (int i = 0; i < kInspectorTabSlots; ++i) {
                            if (normalFirst + inspectorTabForSlot(i) == hitIndex) {
                                slot = i;
                                break;
                            }
                        }
                        if (slot >= 0) {
                            slot = std::clamp(slot + delta, 0, kInspectorTabSlots - 1);
                            const Hit next =
                                static_cast<Hit>(normalFirst + inspectorTabForSlot(slot));
                            if (next == Hit::Tab6) {
                                activateSshTab();
                                setFocusItem(FocusItem{Hit::Tab6, -1, nullptr});
                                return 0;
                            }
                            if (activeTab_ == Hit::Tab6) blurTerminal();
                            activeTab_ = next;
                            updateChildVisibility();
                            layoutControls();
                            if (activeTab_ == Hit::Tab7) loadSftpList(false);
                            ::InvalidateRect(hwnd_, &inspector_, FALSE);
                            setFocusItem(FocusItem{activeTab_, -1, nullptr});
                            return 0;
                        }
                    }
                    if (hitIndex >= settingsFirst &&
                        hitIndex <= static_cast<int>(Hit::SettingsTab10)) {
                        const int next = std::max(0, std::min(hitIndex + delta,
                                                             static_cast<int>(Hit::SettingsTab10)));
                        setSettingsTab(next - settingsFirst);
                        setFocusItem(FocusItem{static_cast<Hit>(next), -1, nullptr});
                        return 0;
                    }
                }
                if (wParam == VK_RETURN || wParam == VK_SPACE) {
                    activateFocused();
                    return 0;
                }
            }
            break;
        case WM_TIMER:
            if (wParam == kToastTimerId) {
                ::KillTimer(hwnd_, kToastTimerId);
                toastTimer_ = 0;
                toast_.clear();
                ::InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            if (wParam == kStreamTimerId) {
                ::KillTimer(hwnd_, kStreamTimerId);
                streamTimer_ = 0;
                if (SessionRuntime* runtime = activeRuntime(); runtime != nullptr) {
                    streamingContent_ = runtime->streamingContent;
                    streamingThinking_ = runtime->streamingThinking;
                }
                ::InvalidateRect(hwnd_, &transcript_, FALSE);
                return 0;
            }
            if (wParam == kComposerLayoutTimerId) {
                ::KillTimer(hwnd_, kComposerLayoutTimerId);
                composerLayoutTimer_ = 0;
                layout();
                layoutControls();
                updateChildVisibility();
                ::InvalidateRect(hwnd_, &centerCard_, FALSE);
                ::SendMessageW(edComposer_, EM_SCROLLCARET, 0, 0);
                return 0;
            }
            if (wParam == kSessionPulseTimerId) {
                ++sessionPulsePhase_;
                if (!anyRuntimeBusy() && !approvalOpen_) {
                    ::KillTimer(hwnd_, kSessionPulseTimerId);
                    sessionPulseTimer_ = 0;
                } else {
                    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
                }
                return 0;
            }
            if (wParam == kModelListTimerId) {
                if (!settingsOpen_ || settingsTab_ != 1 || listModels_ == nullptr) {
                    ::KillTimer(hwnd_, kModelListTimerId);
                    modelListTimer_ = 0;
                } else {
                    if (modelListScrollAt_ != 0) {
                        if (::GetTickCount64() - modelListScrollAt_ <
                            kModelListScrollSettleMs) {
                            return 0;
                        }
                        modelListScrollAt_ = 0;
                    }
                    const int top = static_cast<int>(
                        ::SendMessageW(listModels_, LB_GETTOPINDEX, 0, 0));
                    modelListTopIndex_ = top;
                    positionModelCellEditors();
                }
                return 0;
            }
            if (wParam == kJobsTimerId) {
                bool running = false;
                for (const auto& job : agent::JobManager::instance().list()) {
                    if (job.running) {
                        running = true;
                        break;
                    }
                }
                if (!running && agent::remoteJobSnapshots().empty()) {
                    ::KillTimer(hwnd_, kJobsTimerId);
                    jobsTimer_ = 0;
                }
                if (activeTab_ == Hit::Tab2) {
                    ::InvalidateRect(hwnd_, &inspector_, FALSE);
                }
                return 0;
            }
            break;
        case kApprovalMessage:
            onApprovalRequest(lParam);
            return 0;
        case kChatEventMessage:
            onChatEvent(lParam);
            return 0;
        case kCompactMessage:
            onCompactDone(lParam);
            return 0;
        case kScheduleDueMessage:
            onScheduleDue(lParam);
            return 0;
        case kScheduleDoneMessage:
            onScheduleDone(lParam);
            return 0;
        case kModelsFetchedMessage:
            onModelsFetched(lParam);
            return 0;
        case kMcpLoadedMessage:
            onMcpLoaded(lParam);
            return 0;
        case kMcpTestDoneMessage:
            onMcpTestDone(lParam);
            return 0;
        case kSubagentMessage:
            onSubagentUpdate(lParam);
            return 0;
        case kJobDoneMessage:
            onJobDone(lParam);
            return 0;
        case kSshOutputMessage:
            onSshOutput(lParam);
            return 0;
        case kSshDoneMessage:
            onSshDone(lParam);
            return 0;
        case kSshTestMessage:
            onSshTest(lParam);
            return 0;
        case kSshRunMessage:
            runSshCommand();
            return 0;
        case kSftpListMessage:
            onSftpList(lParam);
            return 0;
        case kSftpActionMessage:
            onSftpAction(lParam);
            return 0;
        case kSftpProgressMessage:
            sftpProgress_ = static_cast<int>(wParam);
            ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
            return 0;
        case kSshCwdMessage:
            onSshCwd(lParam);
            return 0;
        case kMarkdownImageMessage:
            onMarkdownImage(lParam);
            return 0;
        case kPortForwardMessage:
                onPortForwardStarted(lParam);
                return 0;
        case kSshConnectionsMessage:
                syncSshKeyboardCaches();
                if (activeTab_ == Hit::Tab0 && !inspectorCollapsed_) {
                    ::InvalidateRect(hwnd_, &inspector_, FALSE);
                }
                return 0;
        case kSshShellStartedMessage: {
            std::unique_ptr<SshShellStartedPayload> payload(
                reinterpret_cast<SshShellStartedPayload*>(lParam));
                if (payload->ok) {
                    sshShellActive_ = true;
                    syncSshKeyboardCaches();
                    sshShellUtf8_.clear();
                    sshShellAnsiState_ = 0;
                if (terminal_) {
                    resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                                   terminalScreen_.bottom - terminalScreen_.top);
                }
                showToast(L"SSH 终端已连");
            } else {
                sshShellActive_ = false;
                closeTerminal();
                showToast(L"无法启动 SSH Shell" + core::toWide(payload->error));
            }
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case kComposerSendMessage:
            sendCurrent();
            return 0;
        case kComposerEscapeMessage:
            if (turnActive_) stopCurrent();
            return 0;
        case kSettingsActionMessage:
            if (wParam == 1) {
                saveCurrentSettingsTab();
            } else if (wParam == 2) {
                closeSettings();
            }
            return 0;
        case kTrayMessage:
            onTrayEvent(wParam, lParam);
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd_, message, wParam, lParam);
}

void AppWindow::onCreate() {
    dpi_ = platform::dpiForWindow(hwnd_);
    applyTheme();
    renderer_.create(hwnd_);
    tray_.add(hwnd_, kTrayMessage, L"Benben Agent",
               appIconSmall_ != nullptr ? appIconSmall_ : appIcon_);
    platform::applyWin11Chrome(hwnd_, theme_.dark);

    recreateFonts();
    createControls();
    defaultWorkspacePath_ = userProfilePath();
    if (defaultWorkspacePath_.empty()) {
        defaultWorkspacePath_ =
            core::toUtf8(std::filesystem::current_path().wstring());
    }
    std::string personaError;
    if (!controller_->loadOrCreate(defaultWorkspacePath_, personaError)) {
        core::logWarn("persona load failed: " + personaError);
    }
    persistence_.start();
    controller_->setEventSink([this](const application::AppEvent&) {
        if (hwnd_ != nullptr) ::InvalidateRect(hwnd_, &sidebar_, FALSE);
    });
    if (!settings_.activePersonaId.empty()) {
        controller_->setActivePersona(settings_.activePersonaId);
    }
    settings_.activePersonaId = controller_->activePersonaId();
    syncWorkspaceList();
    controller_->saveSettings(settings_);
    collapsedWorkspaces_.clear();
    for (const auto& key : settings_.collapsedWorkspaces) {
        collapsedWorkspaces_.insert(key);
    }
    collapsedPersonas_.clear();
    for (const auto& id : settings_.collapsedPersonas) {
        collapsedPersonas_.insert(id);
    }
    loadConnectionState();
    ssh_.setConnectionObserver([this]() {
        if (hwnd_ != nullptr) {
            ::PostMessageW(hwnd_, kSshConnectionsMessage, 0, 0);
        }
    });
    ssh_.setPromptHandler([this](const agent::SshPrompt& prompt,
                                 std::vector<std::string>& responses) {
        if (hwnd_ == nullptr) return false;
        const std::wstring title =
            L"SSH 认证" + (prompt.hostName.empty()
                               ? std::wstring()
                               : L" - " + core::toWide(prompt.hostName));
        std::vector<std::string> values;
        values.reserve(prompt.prompts.size());
        for (size_t i = 0; i < prompt.prompts.size(); ++i) {
            std::wstring label = core::toWide(prompt.prompts[i]);
            if (!prompt.instruction.empty()) {
                label = core::toWide(prompt.instruction) + L"\n" + label;
            }
            const bool secret =
                i < prompt.echo.size() ? !prompt.echo[i] : true;
            std::wstring value;
            if (!platform::promptText(hwnd_, title, label, L"", value, secret)) {
                return false;
            }
            values.push_back(core::toUtf8(value));
        }
        responses = std::move(values);
        return true;
    });
    loadSshManager();
    agent::setRemoteJobSshManager(&ssh_);
    refreshSshHostCombo();

    loadToolPlugins();
    reloadSkills();
    reloadMemory();
    startMcpReload();

    reloadSessions(-1);
    restoreActivePersonaSession();
    updateContextUsage();

    if (!session_.path.empty()) {
        auto& runtime = ensureRuntime(session_);
        runtime.messages = messages_;
        runtime.messageTokens = domain::estimateMessages(runtime.messages);
        messageTokens_ = runtime.messageTokens;
        for (auto& message : messages_) ensureImageKeys(message);
        sessionRegistry_.setActive(session_.uuid);
    }
    scheduleService_ = std::make_unique<app::ScheduleService>(
        [this](const storage::ScheduleTask& task) {
            auto* payload = new ScheduleDuePayload{task.id};
            if (::PostMessageW(hwnd_, kScheduleDueMessage, 0,
                               reinterpret_cast<LPARAM>(payload))) {
                return true;
            }
            delete payload;
            return false;
        },
        [this](const app::ScheduledResult& result) {
            auto* payload = new ScheduleDonePayload{result};
            if (!::PostMessageW(hwnd_, kScheduleDoneMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        });
    std::string scheduleError;
    if (!scheduleService_->start(scheduleError)) {
        core::logWarn("scheduler start failed: " + scheduleError);
    }
    subagents_ = std::make_unique<app::SubagentManager>(
        controller_->settingsDirectory(), &ssh_,
        [this](const domain::SubagentSnapshot& snapshot) {
            auto* payload = new SubagentPayload{snapshot};
            if (!::PostMessageW(hwnd_, kSubagentMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        });
    agent::JobManager::instance().setCompletionCallback(
        [this](const agent::JobSnapshot& job) {
            auto* payload = new JobDonePayload{job};
            if (!::PostMessageW(hwnd_, kJobDoneMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        });

    layout();
    layoutControls();
    updateChildVisibility();
}

void AppWindow::onDestroy() {
    if (sessionPulseTimer_ != 0) {
        ::KillTimer(hwnd_, kSessionPulseTimerId);
        sessionPulseTimer_ = 0;
    }
    if (modelListTimer_ != 0) {
        ::KillTimer(hwnd_, kModelListTimerId);
        modelListTimer_ = 0;
    }
    if (scheduleService_) scheduleService_->shutdown();
    
    if (subagents_) subagents_->shutdown();
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        if (runtime->service) runtime->service->shutdown();
    }
    sessionRegistry_.clear();
    sessionRegistry_.clearActive();
    persistence_.stop();
    agent::McpManager::instance().shutdown();
    agent::JobManager::instance().setCompletionCallback({});
    agent::JobManager::instance().killAll();
    sshCancel_.store(true);
    cwdProbeCancel_.store(true);
    if (sshWorker_.joinable()) sshWorker_.join();
    if (sftpWorker_.joinable()) sftpWorker_.join();
    if (terminalWorker_.joinable()) terminalWorker_.join();
    if (cwdWorker_.joinable()) cwdWorker_.join();
    cwdProbeRunning_.store(false);
    ssh_.setConnectionObserver({});
    ssh_.shutdown();
    saveWindowState();
    controller_->saveSettings(settings_);
    tray_.remove();
    destroyControls();
    releaseAppIcons();
    renderer_.discard();
    core::logInfo("main window destroyed");
    ::PostQuitMessage(0);
}

void AppWindow::recreateFonts() {
    terminalCellValid_ = false;
    if (editFont_ != nullptr) ::DeleteObject(editFont_);
    if (monoFont_ != nullptr) ::DeleteObject(monoFont_);
    if (editBrush_ != nullptr) ::DeleteObject(editBrush_);
    if (listBrush_ != nullptr) ::DeleteObject(listBrush_);
    if (surfaceBrush_ != nullptr) ::DeleteObject(surfaceBrush_);
    editFont_ = ::CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    monoFont_ = ::CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Consolas");
    editBrush_ = ::CreateSolidBrush(colorRef(theme_.input));
    surfaceBrush_ = ::CreateSolidBrush(colorRef(theme_.surface));
    listBrush_ = ::CreateSolidBrush(colorRef(theme_.surfaceAlt));
    applyEditFonts();
}

void AppWindow::createControls() {
    const auto makeEdit = [this](DWORD style, int id, const wchar_t* cue) -> HWND {
        HWND handle = ::CreateWindowExW(
            0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | style, 0, 0, 10, 10, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        if (handle == nullptr) return nullptr;
        if (cue != nullptr && *cue != L'\0') {
            editCues_[handle] = cue;
        }
        ::SendMessageW(handle, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                       MAKELPARAM(S(8), S(8)));
        ::SetWindowSubclass(handle, &AppWindow::EditSubclassProc, static_cast<UINT_PTR>(id),
                            reinterpret_cast<DWORD_PTR>(this));
        return handle;
    };

    const auto makeCombo = [this](int id, const wchar_t* const* items, int count) -> HWND {
        HWND handle = ::CreateWindowExW(
            0, L"COMBOBOX", L"",
            WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED |
                CBS_HASSTRINGS | WS_VSCROLL,
            0, 0, 100, 200, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        if (handle == nullptr) return nullptr;
        for (int i = 0; i < count; ++i) {
            ::SendMessageW(handle, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
        }
        ::SendMessageW(handle, CB_SETCURSEL, 0, 0);
        ::SetWindowSubclass(handle, &AppWindow::EditSubclassProc, static_cast<UINT_PTR>(id),
                            reinterpret_cast<DWORD_PTR>(this));
        return handle;
    };

    const auto makeCheck = [this](int id, const wchar_t* label) -> HWND {
        return ::CreateWindowExW(
            0, L"BUTTON", label, WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
            0, 0, 100, 24, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    };

    edBase_ = makeEdit(ES_AUTOHSCROLL, kIdBaseUrl, L"https://api.deepseek.com/v1");
    edModel_ = makeEdit(ES_AUTOHSCROLL, kIdModel, L"deepseek-chat");
    comboProvider_ = makeCombo(kIdProvider, nullptr, 0);
    edProviderName_ = makeEdit(ES_AUTOHSCROLL, kIdProviderName, L"供应商名");
    const wchar_t* formatItems[] = {L"OpenAI Chat Completions", L"OpenAI Responses",
                                    L"Anthropic Messages"};
    const wchar_t* reasoningItems[] = {L"默认", L"", L"", L"", L"关闭"};
    comboFormat_ = makeCombo(kIdFormat, formatItems, 3);
    comboReasoning_ = makeCombo(kIdReasoning, reasoningItems, 5);
    const wchar_t* modelReasoningItems[] = {L"支持推理", L"不支"};
    comboModelReasoning_ = makeCombo(kIdModelReasoning, modelReasoningItems, 2);
    edModelContext_ = makeEdit(ES_AUTOHSCROLL | ES_NUMBER | WS_CLIPSIBLINGS,
                               kIdModelContext, L"默认上下");
    edModelMaxOutput_ = makeEdit(ES_AUTOHSCROLL | ES_NUMBER | WS_CLIPSIBLINGS,
                                 kIdModelMaxOutput, L"默认最大输");
    for (HWND inlineEdit : {edModelContext_, edModelMaxOutput_}) {
        if (inlineEdit != nullptr) {
            ::SendMessageW(inlineEdit, EM_SETMARGINS,
                           EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(2), S(8)));
        }
    }
    listModels_ = ::CreateWindowExW(
        0, L"LISTBOX", L"",
        WS_CHILD | WS_TABSTOP | LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT |
            LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_CLIPSIBLINGS,
        0, 0, 100, 200, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdModelList)), instance_,
        nullptr);
    if (listModels_ != nullptr) {
        ::SetWindowSubclass(listModels_, &AppWindow::EditSubclassProc,
                            static_cast<UINT_PTR>(kIdModelList),
                            reinterpret_cast<DWORD_PTR>(this));
    }
    comboSshHost_ = makeCombo(kIdSshHost, nullptr, 0);
    edSshName_ = makeEdit(ES_AUTOHSCROLL, kIdSshName, L"名称");
    edSshHost_ = makeEdit(ES_AUTOHSCROLL, kIdSshHostField, L"主机名或 IP");
    edSshPort_ = makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdSshPort, L"22");
    edSshUser_ = makeEdit(ES_AUTOHSCROLL, kIdSshUser, L"用户");
    const wchar_t* sshAuthItems[] = {L"自动（密码→私钥→agent→2FA）", L"仅密码",
                                     L"仅私钥", L"仅交互/2FA"};
    comboSSHAuth_ = makeCombo(kIdSshAuth, sshAuthItems, 4);
    edSshPassword_ = makeEdit(ES_PASSWORD | ES_AUTOHSCROLL, kIdSshPassword, L"密码");
    edSshKeyPath_ = makeEdit(ES_AUTOHSCROLL, kIdSshKeyPath, L"私钥文件路径");
    edSshPassphrase_ =
        makeEdit(ES_PASSWORD | ES_AUTOHSCROLL, kIdSshPassphrase, L"私钥口令（可选）");
    edSshJump_ = makeEdit(ES_AUTOHSCROLL, kIdSshJump,
                          L"跳板机名称或 ID，用逗号分隔（可选）");
    chkSshAgent_ = makeCheck(kIdSshAgent, L"尝试 ssh-agent");
    chkSshRemember_ = makeCheck(kIdSshRemember, L"记住 2FA/交互认证");
    const wchar_t* sshStrictItems[] = {L"严格校验主机指纹", L"不校验（危险）"};
    comboSshStrict_ = makeCombo(kIdSshStrict, sshStrictItems, 2);
    comboSshPanelHost_ = makeCombo(kIdSshPanelHost, nullptr, 0);
    edSshOutput_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL |
                                WS_BORDER,
                            kIdSshOutput, nullptr);
    comboSftpHost_ = makeCombo(kIdSftpHost, nullptr, 0);
    edSftpPath_ = makeEdit(ES_AUTOHSCROLL, kIdSftpPath, L"/path");
    listSftp_ = ::CreateWindowExW(
        0, L"LISTBOX", L"",
        WS_CHILD | WS_TABSTOP | LBS_OWNERDRAWFIXED | LBS_NOTIFY | LBS_EXTENDEDSEL |
            LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_CLIPSIBLINGS,
        0, 0, 100, 200, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSftpList)), instance_,
        nullptr);
    if (listSftp_ != nullptr) {
        ::SetWindowSubclass(listSftp_, &AppWindow::EditSubclassProc,
                            static_cast<UINT_PTR>(kIdSftpList),
                            reinterpret_cast<DWORD_PTR>(this));
    }
    edSshCommand_ = makeEdit(ES_AUTOHSCROLL, kIdSshCommand, L"输入命令，Enter 运行");
    if (edSshOutput_ != nullptr) {
        ::SendMessageW(edSshOutput_, EM_SETLIMITTEXT, 4 * 1024 * 1024, 0);
    }
    edContext_ = makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdContext, L"自动（按模型）");
    edKey_ = makeEdit(ES_PASSWORD | ES_AUTOHSCROLL, kIdApiKey, L"sk-...");
    edTools_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdTools, nullptr);
    if (edTools_ != nullptr) {
        ::SendMessageW(edTools_, EM_SETLIMITTEXT, 1024 * 1024, 0);
    }
    edSubagentJson_ =
        makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdSubagentJson, nullptr);
    if (edSubagentJson_ != nullptr) {
        ::SendMessageW(edSubagentJson_, EM_SETLIMITTEXT, 1024 * 1024, 0);
    }
    listSubagentProfiles_ = ::CreateWindowExW(
        0, L"LISTBOX", L"",
        WS_CHILD | WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL |
            WS_BORDER,
        0, 0, 100, 200, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSubagentProfiles)), instance_,
        nullptr);
    chkSubagentAuto_ = makeCheck(kIdSubagentAuto, L"允许自动派发");
    chkSubagentHttp_ = makeCheck(kIdSubagentHttp, L"允许 HTTP 只读");
    chkSubagentSsh_ = makeCheck(kIdSubagentSsh, L"允许 SSH 只读");
    chkSubagentApprove_ = makeCheck(kIdSubagentApprove, L"只读自动放行");
    chkSubagentWait_ = makeCheck(kIdSubagentWait, L"结束前强制等待");
    chkSubagentPersist_ = makeCheck(kIdSubagentPersist, L"持久化报告");
    chkSubagentProfileEnabled_ = makeCheck(kIdSubagentProfileEnabled, L"启用 Profile");
    chkSubagentProfileAuto_ = makeCheck(kIdSubagentProfileAuto, L"允许自动派发");
    chkSubagentProfileMenu_ = makeCheck(kIdSubagentProfileMenu, L"手动菜单显示");
    edSubagentMaxConcurrent_ =
        makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdSubagentMaxConcurrent, L"3");
    edSubagentQueue_ = makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdSubagentQueue, L"12");
    edSubagentTimeout_ =
        makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdSubagentTimeout, L"480");
    edSubagentMaxSteps_ =
        makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdSubagentMaxSteps, L"12");
    edSubagentMaxFanout_ =
        makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdSubagentFanout, L"3");
    const wchar_t* contextItems[] = {L"仅任务", L"任务 + 摘要", L"任务 + 选中内容"};
    comboSubagentContext_ = makeCombo(kIdSubagentContext, contextItems, 3);
    edSubagentProfileName_ =
        makeEdit(ES_AUTOHSCROLL, kIdSubagentProfileName, L"Profile 名称");
    edSubagentProfileModel_ =
        makeEdit(ES_AUTOHSCROLL, kIdSubagentProfileModel, L"继承父模型");
    edSubagentProfileTimeout_ =
        makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdSubagentProfileTimeout, L"480");
    edSubagentProfileSteps_ =
        makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdSubagentProfileSteps, L"12");
    edSubagentProfilePrompt_ =
        makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdSubagentProfilePrompt,
                 nullptr);
    if (edSubagentProfilePrompt_ != nullptr) {
        ::SendMessageW(edSubagentProfilePrompt_, EM_SETLIMITTEXT, 512 * 1024, 0);
    }
    edToolList_ = makeEdit(
        ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL, kIdToolList,
        nullptr);
    if (edToolList_ != nullptr) {
        ::SendMessageW(edToolList_, EM_SETLIMITTEXT, 256 * 1024, 0);
    }
    listTools_ = ::CreateWindowExW(
        0, L"LISTBOX", L"",
        WS_CHILD | WS_TABSTOP | LBS_OWNERDRAWFIXED | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT |
            WS_VSCROLL | WS_BORDER,
        0, 0, 100, 200, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdToolBox)), instance_, nullptr);
    if (listTools_ != nullptr) {
        ::SetWindowSubclass(listTools_, &AppWindow::EditSubclassProc,
                            static_cast<UINT_PTR>(kIdToolBox),
                            reinterpret_cast<DWORD_PTR>(this));
    }
    const wchar_t* pluginModeItems[] = {L"exec 数组", L"command 字符"};
    comboPluginMode_ = makeCombo(kIdPluginMode, pluginModeItems, 2);
    edPluginName_ = makeEdit(ES_AUTOHSCROLL, kIdPluginName, L"工具名称");
    edPluginDescription_ = makeEdit(ES_AUTOHSCROLL, kIdPluginDescription, L"工具说明");
    edPluginTimeout_ = makeEdit(ES_AUTOHSCROLL | ES_NUMBER, kIdPluginTimeout, L"60");
    edPluginWorkingDir_ = makeEdit(ES_AUTOHSCROLL, kIdPluginWorkDir, L".");
    edPluginExec_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                             kIdPluginExec, L"每行一个参数，支持 {arg} 模板");
    edPluginCommand_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                                kIdPluginCommand, L"命令模板，支持 {arg}");
    edPluginParams_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                               kIdPluginParams, nullptr);
    edToolPreview_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY |
                                  WS_VSCROLL | WS_BORDER,
                              kIdToolPreview, nullptr);
    for (HWND edit : {edPluginExec_, edPluginCommand_, edPluginParams_,
                      edToolPreview_}) {
        if (edit != nullptr) {
            ::SendMessageW(edit, EM_SETLIMITTEXT, 512 * 1024, 0);
        }
    }
    comboPersona_ = makeCombo(kIdPersona, nullptr, 0);
    edPersonaName_ = makeEdit(ES_AUTOHSCROLL, kIdPersonaName, L"人设名称");
    edPersonaTagline_ = makeEdit(ES_AUTOHSCROLL, kIdPersonaTagline, L"一句话说明");
    edPersonaAvatar_ = makeEdit(ES_AUTOHSCROLL, kIdPersonaAvatar, L"B");
    edPersonaColor_ = makeEdit(ES_AUTOHSCROLL, kIdPersonaColor, L"#4C8DFF");
    edPersonaGreeting_ = makeEdit(ES_AUTOHSCROLL, kIdPersonaGreeting, L"开场白");
    edPersonaPlanTools_ =
        makeEdit(ES_AUTOHSCROLL, kIdPersonaPlanTools, L"留空表示默认只读");
    chkPersonaStream_ = makeCheck(kIdPersonaStream, L"流式输出（手动对话）");
    chkPersonaSubagents_ = makeCheck(kIdPersonaSubagents, L"允许子代理");
    edPersonaTools_ =
        makeEdit(ES_AUTOHSCROLL | ES_READONLY, kIdPersonaTools, L"点击选择工具");
    edPersonaSkills_ =
        makeEdit(ES_AUTOHSCROLL, kIdPersonaSkills, L"留空表示全部，逗号分隔");
    edPersonaMcp_ =
        makeEdit(ES_AUTOHSCROLL, kIdPersonaMcp, L"留空表示全部，逗号分隔");
    edPersonaPrompt_ =
        makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdPersonaPrompt, nullptr);
    edPersonaRules_ =
        makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdPersonaRules, nullptr);
    if (edPersonaPrompt_ != nullptr) {
        ::SendMessageW(edPersonaPrompt_, EM_SETLIMITTEXT, 256 * 1024, 0);
    }
    if (edPersonaRules_ != nullptr) {
        ::SendMessageW(edPersonaRules_, EM_SETLIMITTEXT, 256 * 1024, 0);
    }
    listMcp_ = ::CreateWindowExW(
        0, L"LISTBOX", L"",
        WS_CHILD | WS_TABSTOP | LBS_OWNERDRAWFIXED | LBS_NOTIFY |
            LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_BORDER,
        0, 0, 100, 200, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdMcpList)), instance_,
        nullptr);
    if (listMcp_ != nullptr) {
        ::SetWindowSubclass(listMcp_, &AppWindow::EditSubclassProc,
                            static_cast<UINT_PTR>(kIdMcpList),
                            reinterpret_cast<DWORD_PTR>(this));
    }
    const wchar_t* mcpEnabledItems[] = {L"启用", L"停用"};
    comboMcpEnabled_ = makeCombo(kIdMcpEnabled, mcpEnabledItems, 2);
    edMcpName_ = makeEdit(ES_AUTOHSCROLL, kIdMcpName, L"服务名称");
    edMcpCommand_ = makeEdit(ES_AUTOHSCROLL, kIdMcpCommand, L"命令，例如 npx");
    edMcpArgs_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdMcpArgs,
                          L"每行一个参数");
    edMcpEnv_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdMcpEnv,
                         L"KEY=VALUE，每行一个");
    edMcpCwd_ = makeEdit(ES_AUTOHSCROLL, kIdMcpCwd, L"工作目录（可选）");
    const wchar_t* mcpTransportItems[] = {L"stdio", L"http", L"sse"};
    comboMcpTransport_ = makeCombo(kIdMcpTransport, mcpTransportItems, 3);
    edMcpUrl_ = makeEdit(ES_AUTOHSCROLL, kIdMcpUrl, L"https://.../mcp");
    edMcpHeaders_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                             kIdMcpHeaders, L"Header: value，每行一个");
    listMcpTools_ = ::CreateWindowExW(
        0, L"LISTBOX", L"",
        WS_CHILD | WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL |
            WS_BORDER,
        0, 0, 100, 200, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdMcpToolList)), instance_,
        nullptr);
    edMcpToolDetail_ =
        makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL | WS_BORDER,
                 kIdMcpToolDetail, nullptr);
    if (edMcpHeaders_ != nullptr) {
        ::SendMessageW(edMcpHeaders_, EM_SETLIMITTEXT, 64 * 1024, 0);
    }
    if (listMcpTools_ != nullptr) {
        ::SendMessageW(listMcpTools_, LB_SETITEMHEIGHT, 0, S(30));
    }
    if (edMcpToolDetail_ != nullptr) {
        ::SendMessageW(edMcpToolDetail_, EM_SETLIMITTEXT, 2 * 1024 * 1024, 0);
    }
    if (edMcpArgs_ != nullptr) {
        ::SendMessageW(edMcpArgs_, EM_SETLIMITTEXT, 64 * 1024, 0);
    }
    if (edMcpEnv_ != nullptr) {
        ::SendMessageW(edMcpEnv_, EM_SETLIMITTEXT, 64 * 1024, 0);
    }
    edMemory_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdMemory, nullptr);
    edSchedule_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdSchedule, nullptr);
    listSchedules_ = ::CreateWindowExW(
        0, L"LISTBOX", L"",
        WS_CHILD | WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL |
            WS_BORDER,
        0, 0, 100, 200, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdScheduleList)), instance_,
        nullptr);
    if (listSchedules_ != nullptr) {
        ::SetWindowSubclass(listSchedules_, &AppWindow::EditSubclassProc,
                            static_cast<UINT_PTR>(kIdScheduleList),
                            reinterpret_cast<DWORD_PTR>(this));
    }
    edScheduleTitle_ = makeEdit(ES_AUTOHSCROLL, kIdScheduleTitle, L"任务标题");
    edSchedulePrompt_ =
        makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdSchedulePrompt, nullptr);
    const wchar_t* scheduleTypeItems[] = {L"间隔执行", L"每天", L"一"};
    comboScheduleType_ = makeCombo(kIdScheduleType, scheduleTypeItems, 3);
    edScheduleWhen_ = makeEdit(ES_AUTOHSCROLL, kIdScheduleWhen,
                               L"HH:MM / 分钟 / YYYY-MM-DDTHH:MM");
    edScheduleTools_ = makeEdit(ES_AUTOHSCROLL | ES_READONLY, kIdScheduleTools,
                                L"继承人设工具");
    const wchar_t* scheduleApprovalItems[] = {L"继承全局", L"严格", L"标准",
                                              L"全权"};
    comboScheduleApproval_ =
        makeCombo(kIdScheduleApproval, scheduleApprovalItems, 4);
    if (edSchedulePrompt_ != nullptr) {
        ::SendMessageW(edSchedulePrompt_, EM_SETLIMITTEXT, 256 * 1024, 0);
    }
    if (edMemory_ != nullptr) {
        ::SendMessageW(edMemory_, EM_SETLIMITTEXT, 1024 * 1024, 0);
    }
    edSidebarSearch_ =
        makeEdit(ES_AUTOHSCROLL, kIdSidebarSearch, L"搜索会话");
    edComposer_ =
        makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, kIdComposer, nullptr);
    if (edComposer_ != nullptr) {
        ::SendMessageW(edComposer_, EM_SETLIMITTEXT, 1024 * 64, 0);
    }
    edLog_ = makeEdit(ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
                      kIdLog, nullptr);
    if (edLog_ != nullptr) {
        ::SendMessageW(edLog_, EM_SETLIMITTEXT, 2 * 1024 * 1024, 0);
    }
    applyEditFonts();
}

void AppWindow::releaseAppIcons() {
    if (appIconSmallOwned_ && appIconSmall_ != nullptr) {
        ::DestroyIcon(appIconSmall_);
    }
    if (appIconOwned_ && appIcon_ != nullptr) {
        ::DestroyIcon(appIcon_);
    }
    appIconSmall_ = nullptr;
    appIcon_ = nullptr;
    appIconSmallOwned_ = false;
    appIconOwned_ = false;
}

void AppWindow::destroyControls() {
    const HWND edits[] = {edBase_,         edModel_,        edContext_, edKey_,
                          edTools_,        edToolList_,     edSubagentJson_,
                          edPersonaName_,  edPersonaTagline_, edPersonaAvatar_,
                          edPersonaColor_, edPersonaGreeting_, edPersonaPlanTools_,
                          chkPersonaStream_, chkPersonaSubagents_, edPersonaTools_, edPersonaSkills_,
                          edPersonaMcp_,
                          edPersonaPrompt_, edPersonaRules_, edMemory_, edSchedule_,
                          edLog_,
                          edScheduleTitle_, edSchedulePrompt_, edScheduleWhen_,
                          edScheduleTools_,
                          edComposer_,     edSidebarSearch_, edMcpName_,
                          edMcpCommand_,   edMcpArgs_,      edMcpEnv_,
                          edMcpCwd_,       edMcpUrl_,       edMcpHeaders_,
                          edMcpToolDetail_, listMcpTools_,
                          edPluginName_,   edPluginDescription_, edPluginExec_,
                          edPluginCommand_, edPluginTimeout_, edPluginWorkingDir_,
                          edPluginParams_, edToolPreview_,
                          listModels_,
                          edModelContext_, edModelMaxOutput_, edProviderName_, edSshName_,
                          edSshHost_,      edSshPort_,      edSshUser_, edSshPassword_,
                          edSshKeyPath_,   edSshPassphrase_, edSshJump_,
                          chkSshAgent_,    chkSshRemember_, edSshOutput_,
                          edSshCommand_,   edSftpPath_,     listSftp_,
                           chkSubagentAuto_,
                          chkSubagentHttp_, chkSubagentSsh_, chkSubagentApprove_,
                          chkSubagentWait_, chkSubagentPersist_,
                          chkSubagentProfileEnabled_, chkSubagentProfileAuto_,
                          chkSubagentProfileMenu_, edSubagentMaxConcurrent_,
                          edSubagentQueue_, edSubagentTimeout_, edSubagentMaxSteps_,
                          edSubagentMaxFanout_, edSubagentProfileName_,
                          edSubagentProfileModel_, edSubagentProfileTimeout_,
                          edSubagentProfileSteps_, edSubagentProfilePrompt_};
    for (HWND edit : edits) {
        if (edit != nullptr) {
            ::RemoveWindowSubclass(edit, &AppWindow::EditSubclassProc,
                                   static_cast<UINT_PTR>(::GetDlgCtrlID(edit)));
            ::DestroyWindow(edit);
        }
    }
    if (listTools_ != nullptr) {
        ::RemoveWindowSubclass(listTools_, &AppWindow::EditSubclassProc,
                               static_cast<UINT_PTR>(kIdToolBox));
        ::DestroyWindow(listTools_);
        listTools_ = nullptr;
    }
    if (listSubagentProfiles_ != nullptr) {
        ::DestroyWindow(listSubagentProfiles_);
        listSubagentProfiles_ = nullptr;
    }
    if (listMcp_ != nullptr) {
        ::RemoveWindowSubclass(listMcp_, &AppWindow::EditSubclassProc,
                               static_cast<UINT_PTR>(kIdMcpList));
        ::DestroyWindow(listMcp_);
        listMcp_ = nullptr;
    }
    if (listSchedules_ != nullptr) {
        ::RemoveWindowSubclass(listSchedules_, &AppWindow::EditSubclassProc,
                               static_cast<UINT_PTR>(kIdScheduleList));
        ::DestroyWindow(listSchedules_);
        listSchedules_ = nullptr;
    }
    const HWND combos[] = {comboFormat_,      comboReasoning_,   comboProvider_,
                           comboPersona_,     comboMcpEnabled_, comboMcpTransport_,
                           comboPluginMode_,  comboSshHost_,     comboModelReasoning_, comboSshPanelHost_,
                           comboSSHAuth_,     comboSshStrict_,   comboSftpHost_,
                           comboScheduleType_, comboScheduleApproval_,
                           comboSubagentContext_};
    for (HWND combo : combos) {
        if (combo != nullptr) {
            ::RemoveWindowSubclass(combo, &AppWindow::EditSubclassProc,
                                   static_cast<UINT_PTR>(::GetDlgCtrlID(combo)));
            ::DestroyWindow(combo);
        }
    }
    comboFormat_ = nullptr;
    comboReasoning_ = nullptr;
    comboProvider_ = nullptr;
    comboPersona_ = nullptr;
    comboMcpEnabled_ = nullptr;
    comboMcpTransport_ = nullptr;
    comboPluginMode_ = nullptr;
    comboScheduleType_ = nullptr;
    comboScheduleApproval_ = nullptr;
    comboSubagentContext_ = nullptr;
    listMcp_ = nullptr;
    listSchedules_ = nullptr;
    edScheduleTitle_ = nullptr;
    edSchedulePrompt_ = nullptr;
    edScheduleWhen_ = nullptr;
    edScheduleTools_ = nullptr;
    edMcpName_ = nullptr;
    edMcpCommand_ = nullptr;
    edMcpArgs_ = nullptr;
    edMcpEnv_ = nullptr;
    edMcpCwd_ = nullptr;
    edMcpUrl_ = nullptr;
    edMcpHeaders_ = nullptr;
    edPluginName_ = nullptr;
    edPluginDescription_ = nullptr;
    edPluginExec_ = nullptr;
    edPluginCommand_ = nullptr;
    edPluginTimeout_ = nullptr;
    edPluginWorkingDir_ = nullptr;
    edPluginParams_ = nullptr;
    edToolPreview_ = nullptr;
    edPersonaName_ = nullptr;
    edPersonaTagline_ = nullptr;
    edPersonaAvatar_ = nullptr;
    edPersonaColor_ = nullptr;
    edPersonaGreeting_ = nullptr;
    edPersonaPlanTools_ = nullptr;
    chkPersonaStream_ = nullptr;
    chkPersonaSubagents_ = nullptr;
    edPersonaTools_ = nullptr;
    edPersonaSkills_ = nullptr;
    edPersonaMcp_ = nullptr;
    edPersonaPrompt_ = nullptr;
    edPersonaRules_ = nullptr;
    edProviderName_ = nullptr;
    comboModelReasoning_ = nullptr;
    comboSshHost_ = nullptr;
    comboSshPanelHost_ = nullptr;
    comboSSHAuth_ = nullptr;
    comboSshStrict_ = nullptr;
    listModels_ = nullptr;
    edSshName_ = nullptr;
    edSshHost_ = nullptr;
    edSshPort_ = nullptr;
    edSshUser_ = nullptr;
    edSshPassword_ = nullptr;
    edSshKeyPath_ = nullptr;
    edSshPassphrase_ = nullptr;
    edSshJump_ = nullptr;
    chkSshAgent_ = nullptr;
    chkSshRemember_ = nullptr;
    edSshOutput_ = nullptr;
    edSshCommand_ = nullptr;
    comboSftpHost_ = nullptr;
    edSftpPath_ = nullptr;
    listSftp_ = nullptr;
    edModelContext_ = nullptr;
    edModelMaxOutput_ = nullptr;
    edBase_ = nullptr;
    edModel_ = nullptr;
    edKey_ = nullptr;
    edComposer_ = nullptr;
    edSidebarSearch_ = nullptr;
    edTools_ = nullptr;
    edSubagentJson_ = nullptr;
    edMemory_ = nullptr;
    edSchedule_ = nullptr;
    edLog_ = nullptr;
    edToolList_ = nullptr;
    editCues_.clear();
    if (editFont_ != nullptr) {
        ::DeleteObject(editFont_);
        editFont_ = nullptr;
    }
    if (monoFont_ != nullptr) {
        ::DeleteObject(monoFont_);
        monoFont_ = nullptr;
    }
    if (editBrush_ != nullptr) {
        ::DeleteObject(editBrush_);
        editBrush_ = nullptr;
    }
    if (listBrush_ != nullptr) {
        ::DeleteObject(listBrush_);
        listBrush_ = nullptr;
    }
    if (surfaceBrush_ != nullptr) {
        ::DeleteObject(surfaceBrush_);
        surfaceBrush_ = nullptr;
    }
}

void AppWindow::applyEditFonts() {
    const HWND simple[] = {edBase_,         edModel_,        edContext_, edKey_,
                           edComposer_,     edSidebarSearch_, edProviderName_, edPersonaName_,
                           edMcpName_,      edMcpCommand_,   edMcpCwd_,
                           edMcpUrl_,       edPluginName_,   edPluginDescription_,
                           edPluginTimeout_, edPluginWorkingDir_,
                           edPersonaTagline_, edPersonaAvatar_, edPersonaColor_,
                            edPersonaGreeting_, edPersonaPlanTools_,
                            chkPersonaStream_, chkPersonaSubagents_,
                           edPersonaTools_, edPersonaSkills_, edPersonaMcp_,
                           edModelContext_,
                           edModelMaxOutput_, edSshName_,
                           edSshHost_,      edSshPort_,      edSshUser_, edSshPassword_,
                           edSshKeyPath_,   edSshPassphrase_, edSshJump_,
                           chkSshAgent_,    chkSshRemember_, edSshCommand_,
                           edSftpPath_,     edScheduleTitle_, edScheduleWhen_,
                           edScheduleTools_, edMcpToolDetail_,
                           edSubagentMaxConcurrent_, edSubagentQueue_,
                           edSubagentTimeout_, edSubagentMaxSteps_,
                           edSubagentMaxFanout_, edSubagentProfileName_,
                           edSubagentProfileModel_, edSubagentProfileTimeout_,
                           edSubagentProfileSteps_, edSubagentProfilePrompt_,
                          chkSubagentAuto_,
                           chkSubagentHttp_, chkSubagentSsh_, chkSubagentApprove_,
                           chkSubagentWait_, chkSubagentPersist_,
                           chkSubagentProfileEnabled_, chkSubagentProfileAuto_,
                           chkSubagentProfileMenu_};
    for (HWND edit : simple) {
        if (edit != nullptr && editFont_ != nullptr) {
            ::SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
        }
    }
    if (listModels_ != nullptr && editFont_ != nullptr) {
        ::SendMessageW(listModels_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(editFont_), TRUE);
    }
    if (listTools_ != nullptr && editFont_ != nullptr) {
        ::SendMessageW(listTools_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(editFont_), TRUE);
    }
    if (listSubagentProfiles_ != nullptr && editFont_ != nullptr) {
        ::SendMessageW(listSubagentProfiles_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(editFont_), TRUE);
    }
    if (listMcp_ != nullptr && editFont_ != nullptr) {
        ::SendMessageW(listMcp_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_),
                       TRUE);
    }
    if (listMcpTools_ != nullptr && editFont_ != nullptr) {
        ::SendMessageW(listMcpTools_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(editFont_), TRUE);
    }
    if (listSchedules_ != nullptr && editFont_ != nullptr) {
        ::SendMessageW(listSchedules_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(editFont_), TRUE);
    }
    if (edSshOutput_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edSshOutput_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    const HWND combos[] = {comboFormat_,      comboReasoning_,   comboProvider_,
                           comboPersona_,     comboMcpEnabled_, comboMcpTransport_,
                           comboPluginMode_,  comboSshHost_,     comboModelReasoning_, comboSshPanelHost_,
                           comboSSHAuth_,     comboSshStrict_,   comboSftpHost_,
                           comboScheduleType_, comboScheduleApproval_,
                           comboSubagentContext_};
    for (HWND combo : combos) {
        if (combo == nullptr || editFont_ == nullptr) continue;
        ::SendMessageW(combo, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
        ::SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(32));
        ::SendMessageW(combo, CB_SETITEMHEIGHT, 0, S(26));
    }
    if (edMcpArgs_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edMcpArgs_, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    if (edMcpEnv_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edMcpEnv_, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    if (edMcpHeaders_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edMcpHeaders_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    for (HWND edit : {edPluginExec_, edPluginCommand_, edPluginParams_,
                      edToolPreview_}) {
        if (edit != nullptr && monoFont_ != nullptr) {
            ::SendMessageW(edit, WM_SETFONT,
                           reinterpret_cast<WPARAM>(monoFont_), TRUE);
        }
    }
    if (edTools_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edTools_, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    if (edSubagentJson_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edSubagentJson_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    if (edToolList_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edToolList_, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont_),
                       TRUE);
    }
    if (edPersonaPrompt_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edPersonaPrompt_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    if (edPersonaRules_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edPersonaRules_, WM_SETFONT,
                       reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    if (edMemory_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edMemory_, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    if (edSchedule_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edSchedule_, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
    if (edLog_ != nullptr && monoFont_ != nullptr) {
        ::SendMessageW(edLog_, WM_SETFONT, reinterpret_cast<WPARAM>(monoFont_), TRUE);
    }
}

int AppWindow::activeProviderIndex() const {
    for (size_t i = 0; i < settings_.providers.size(); ++i) {
        if (settings_.providers[i].id == settings_.activeProvider) {
            return static_cast<int>(i);
        }
    }
    return settings_.providers.empty() ? -1 : 0;
}

std::string AppWindow::providerSecretName(const std::string& id) const {
    return id == "default" ? "default" : "p_" + id;
}

std::string AppWindow::deriveProviderName(const std::string& baseUrl) const {
    std::wstring value = core::toWide(baseUrl);
    const size_t scheme = value.find(L"://");
    if (scheme != std::wstring::npos) value = value.substr(scheme + 3);
    const size_t slash = value.find_first_of(L"/?#");
    if (slash != std::wstring::npos) value = value.substr(0, slash);
    while (!value.empty() && value.back() == L'/') value.pop_back();
    if (value.empty()) return "供应?" + std::to_string(settings_.providers.size() + 1);
    return core::toUtf8(value);
}

std::wstring AppWindow::providerDisplayName() const {
    const int index = activeProviderIndex();
    if (index < 0) return L"供应";
    const std::string& name = settings_.providers[static_cast<size_t>(index)].name;
    return shortened(core::toWide(name.empty() ? "供应" : name), 10);
}

void AppWindow::applyProviderModelOverrides() {
    std::vector<domain::ModelOverride> overrides;
    const int index = activeProviderIndex();
    if (index >= 0) {
        const auto& provider = settings_.providers[static_cast<size_t>(index)];
        for (const auto& model : provider.models) {
            if (model.id.empty()) continue;
            domain::ModelOverride overrideModel;
            overrideModel.key = model.id;
            overrideModel.name = model.name;
            overrideModel.contextWindow =
                model.contextWindow > 0 ? model.contextWindow : provider.contextWindow;
            overrideModel.maxOutputTokens = model.maxOutputTokens;
            overrideModel.supportsReasoning = model.supportsReasoning;
            overrides.push_back(std::move(overrideModel));
        }
    }
    domain::ModelRegistry::instance().setProviderModels(std::move(overrides));
}

void AppWindow::refreshProviderCombo() {
    if (comboProvider_ == nullptr) return;
    providerUpdating_ = true;
    ::SendMessageW(comboProvider_, CB_RESETCONTENT, 0, 0);
    int selection = 0;
    for (size_t i = 0; i < settings_.providers.size(); ++i) {
        const auto& provider = settings_.providers[i];
        const std::wstring label =
            core::toWide(provider.name.empty() ? provider.id : provider.name);
        ::SendMessageW(comboProvider_, CB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
        if (provider.id == settings_.activeProvider) {
            selection = static_cast<int>(i);
        }
    }
    if (!settings_.providers.empty()) {
        ::SendMessageW(comboProvider_, CB_SETCURSEL, selection, 0);
    }
    providerUpdating_ = false;
}

void AppWindow::populateProviderFields() {
    const int index = activeProviderIndex();
    if (index < 0) return;
    const auto& provider = settings_.providers[static_cast<size_t>(index)];
    settingsFormatDraft_ = api::normalizeApiFormat(provider.apiFormat);
    settingsReasoningDraft_ = provider.reasoningLevel;
    const auto selectCombo = [](HWND combo, const char* const* values, int count,
                                const std::string& current) {
        if (combo == nullptr) return;
        int selected = 0;
        for (int i = 0; i < count; ++i) {
            if (current == values[i]) {
                selected = i;
                break;
            }
        }
        ::SendMessageW(combo, CB_SETCURSEL, selected, 0);
    };
    selectCombo(comboFormat_, kFormatValues, 3, settingsFormatDraft_);
    selectCombo(comboReasoning_, kReasoningValues, 5, settingsReasoningDraft_);
    if (edBase_ != nullptr) {
        ::SetWindowTextW(edBase_, core::toWide(provider.baseUrl).c_str());
    }
    if (edProviderName_ != nullptr) {
        ::SetWindowTextW(edProviderName_, core::toWide(provider.name).c_str());
    }
    if (edModel_ != nullptr) {
        ::SetWindowTextW(edModel_, core::toWide(provider.model).c_str());
    }
    if (edContext_ != nullptr) {
        const int64_t effective =
            provider.contextWindow > 0 ? provider.contextWindow
                                       : defaultModelContext(provider.model);
        const std::wstring value =
            effective > 0 ? std::to_wstring(effective) : std::wstring();
        ::SetWindowTextW(edContext_, value.c_str());
    }
    if (edKey_ != nullptr) {
        ::SetWindowTextW(edKey_, core::toWide(apiKey_).c_str());
    }
    refreshProviderCombo();
}

void AppWindow::storeActiveProviderDraft() {
    const int index = activeProviderIndex();
    if (index < 0 || edBase_ == nullptr) return;
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    auto& provider = settings_.providers[static_cast<size_t>(index)];
    const std::wstring providerName = trimWhitespace(readEdit(edProviderName_));
    if (!providerName.empty()) {
        provider.name = core::toUtf8(providerName);
    }
    provider.baseUrl = core::toUtf8(trimWhitespace(readEdit(edBase_)));
    provider.model = core::toUtf8(trimWhitespace(readEdit(edModel_)));
    provider.apiFormat = api::normalizeApiFormat(settingsFormatDraft_);
    provider.reasoningLevel = settingsReasoningDraft_;
    const std::wstring contextText = trimWhitespace(readEdit(edContext_));
    if (!contextText.empty()) {
        wchar_t* end = nullptr;
        const long long value = std::wcstoll(contextText.c_str(), &end, 10);
        provider.contextWindow =
            end != contextText.c_str() && *end == L'\0' && value >= 1000 &&
                    value <= 10000000
                ? static_cast<int64_t>(value)
                : 0;
    } else {
        provider.contextWindow = 0;
    }
    if (provider.name.empty() || provider.name.rfind("供应?", 0) == 0) {
        provider.name = deriveProviderName(provider.baseUrl);
    }
    const std::string key = core::toUtf8(trimWhitespace(readEdit(edKey_)));
    std::string error;
    if (!secrets_.save(providerSecretName(provider.id), key, error)) {
        core::logWarn("save provider key failed: " + error);
    }
    apiKey_ = key;
    settings_.connection.name = provider.name;
    settings_.connection.baseUrl = provider.baseUrl;
    settings_.connection.model = provider.model;
    settings_.connection.apiFormat = provider.apiFormat;
    settings_.connection.reasoningLevel = provider.reasoningLevel;
    settings_.connection.contextWindow = provider.contextWindow;
}

void AppWindow::switchProvider(int index) {
    if (turnActive_) {
        showToast(L"请先停止当前生成，再切换供应");
        refreshProviderCombo();
        return;
    }
    if (index < 0 || index >= static_cast<int>(settings_.providers.size())) return;
    const std::string target = settings_.providers[static_cast<size_t>(index)].id;
    if (target == settings_.activeProvider) return;
    if (settingsOpen_) {
        storeActiveProviderDraft();
        storeModelCandidatesToActiveProvider();
    }
    settings_.activeProvider = target;
    const auto& provider = settings_.providers[static_cast<size_t>(index)];
    settings_.connection.name = provider.name;
    settings_.connection.baseUrl = provider.baseUrl;
    settings_.connection.model = provider.model;
    settings_.connection.apiFormat = provider.apiFormat;
    settings_.connection.reasoningLevel = provider.reasoningLevel;
    settings_.connection.contextWindow = provider.contextWindow;
    apiKey_ = secrets_.load(providerSecretName(provider.id));
    controller_->saveSettings(settings_);
    populateProviderFields();
    reloadModelCandidates();
    applyProviderModelOverrides();
    updateContextUsage();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::createProvider() {
    if (turnActive_) {
        showToast(L"请先停止当前生成");
        return;
    }
    storeActiveProviderDraft();
    storeModelCandidatesToActiveProvider();
    storage::ProviderProfile provider;
    const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    provider.id = "p" + std::to_string(stamp);
    while (std::any_of(settings_.providers.begin(), settings_.providers.end(),
                       [&](const storage::ProviderProfile& item) {
                           return item.id == provider.id;
                       })) {
        provider.id += "x";
    }
    provider.name = "供应?" + std::to_string(settings_.providers.size() + 1);
    provider.baseUrl.clear();
    provider.model.clear();
    provider.apiFormat = "openai-chat-completions";
    settings_.providers.push_back(provider);
    settings_.activeProvider = provider.id;
    settings_.connection = storage::ConnectionSettings{};
    settings_.connection.name = provider.name;
    settings_.connection.baseUrl.clear();
    settings_.connection.model.clear();
    apiKey_.clear();
    controller_->saveSettings(settings_);
    populateProviderFields();
    reloadModelCandidates();
    applyProviderModelOverrides();
    updateContextUsage();
    if (edProviderName_ != nullptr) {
        ::SetFocus(edProviderName_);
        ::SendMessageW(edProviderName_, EM_SETSEL, 0, -1);
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"已新建供应商，请填写名称、Base URL 和模");
}

void AppWindow::deleteProvider() {
    if (turnActive_) {
        showToast(L"请先停止当前生成");
        return;
    }
    if (settings_.providers.size() <= 1) {
        showToast(L"至少保留一个供应商");
        return;
    }
    const int index = activeProviderIndex();
    if (index < 0) return;
    const std::string id = settings_.providers[static_cast<size_t>(index)].id;
    secrets_.remove(providerSecretName(id));
    settings_.providers.erase(settings_.providers.begin() + index);
    settings_.activeProvider = settings_.providers.front().id;
    const auto& provider = settings_.providers.front();
    settings_.connection.name = provider.name;
    settings_.connection.baseUrl = provider.baseUrl;
    settings_.connection.model = provider.model;
    settings_.connection.apiFormat = provider.apiFormat;
    settings_.connection.reasoningLevel = provider.reasoningLevel;
    settings_.connection.contextWindow = provider.contextWindow;
    apiKey_ = secrets_.load(providerSecretName(provider.id));
    controller_->saveSettings(settings_);
    populateProviderFields();
    reloadModelCandidates();
    applyProviderModelOverrides();
    updateContextUsage();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"已删除供应商");
}

void AppWindow::reloadModelCandidates() {
    modelCandidates_.clear();
    const int index = activeProviderIndex();
    modelCandidatesProvider_ = index >= 0 ? settings_.providers[static_cast<size_t>(index)].id
                                          : std::string();
    modelCandidatesLoaded_ = index >= 0;
    if (index >= 0) {
        for (const auto& model :
             settings_.providers[static_cast<size_t>(index)].models) {
            ModelCandidate candidate;
            candidate.id = model.id;
            candidate.name = model.name.empty() ? model.id : model.name;
            candidate.contextWindow = model.contextWindow;
            candidate.maxOutputTokens = model.maxOutputTokens;
            candidate.supportsReasoning = model.supportsReasoning;
            candidate.checked = true;
            modelCandidates_.push_back(std::move(candidate));
        }
    }
    modelEditIndex_ = -1;
    refreshModelList();
    if (!modelCandidates_.empty()) {
        loadModelCandidate(0);
    } else {
        if (edModelContext_ != nullptr) ::SetWindowTextW(edModelContext_, L"");
        if (edModelMaxOutput_ != nullptr) ::SetWindowTextW(edModelMaxOutput_, L"");
        if (comboModelReasoning_ != nullptr) {
            ::SendMessageW(comboModelReasoning_, CB_SETCURSEL, 0, 0);
        }
    }
}

void AppWindow::refreshModelList() {
    if (listModels_ == nullptr) return;
    modelUpdating_ = true;
    ::SendMessageW(listModels_, LB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < modelCandidates_.size(); ++i) {
        const auto& candidate = modelCandidates_[i];
        const std::wstring label = core::toWide(candidate.name.empty() ? candidate.id
                                                                       : candidate.name);
        ::SendMessageW(listModels_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
    }
    if (modelEditIndex_ >= 0 &&
        modelEditIndex_ < static_cast<int>(modelCandidates_.size())) {
        ::SendMessageW(listModels_, LB_SETCURSEL,
                       static_cast<WPARAM>(modelEditIndex_), 0);
    }
    modelUpdating_ = false;
    ::InvalidateRect(listModels_, nullptr, TRUE);
}

void AppWindow::loadModelCandidate(int index) {
    if (index < 0 || index >= static_cast<int>(modelCandidates_.size())) return;
    modelEditIndex_ = index;
    if (listModels_ != nullptr) {
        modelUpdating_ = true;
        ::SendMessageW(listModels_, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
        ::SendMessageW(listModels_, LB_SETCARETINDEX, static_cast<WPARAM>(index), FALSE);
        modelUpdating_ = false;
    }
    const auto& candidate = modelCandidates_[static_cast<size_t>(index)];
    const int64_t context =
        candidate.contextWindow > 0 ? candidate.contextWindow
                                    : defaultModelContext(candidate.id);
    const int64_t maxOutput =
        candidate.maxOutputTokens > 0 ? candidate.maxOutputTokens
                                      : defaultModelMaxOutput(candidate.id);
    if (edModelContext_ != nullptr) {
        ::SetWindowTextW(edModelContext_, std::to_wstring(context).c_str());
    }
    if (edModelMaxOutput_ != nullptr) {
        ::SetWindowTextW(edModelMaxOutput_, std::to_wstring(maxOutput).c_str());
    }
    if (comboModelReasoning_ != nullptr) {
        const int reasoning = candidate.supportsReasoning >= 0
                                  ? candidate.supportsReasoning
                                  : defaultModelReasoning(candidate.id);
        ::SendMessageW(comboModelReasoning_, CB_SETCURSEL, reasoning != 0 ? 0 : 1, 0);
    }
    positionModelCellEditors();
}

int64_t AppWindow::defaultModelContext(const std::string& modelId) const {
    const domain::ModelInfo info =
        domain::ModelRegistry::instance().resolve(modelId);
    if (info.contextWindow > 0) return info.contextWindow;
    return settings_.connection.contextWindow > 0 ? settings_.connection.contextWindow
                                                  : 0;
}

int64_t AppWindow::defaultModelMaxOutput(const std::string& modelId) const {
    const domain::ModelInfo info =
        domain::ModelRegistry::instance().resolve(modelId);
    return info.maxOutputTokens > 0 ? info.maxOutputTokens : 0;
}

int AppWindow::defaultModelReasoning(const std::string& modelId) const {
    const domain::ModelInfo info =
        domain::ModelRegistry::instance().resolve(modelId);
    return info.supportsReasoning ? 1 : 0;
}

void AppWindow::refreshContextFieldFromModel() {
    if (edContext_ == nullptr || edModel_ == nullptr) return;
    const int length = ::GetWindowTextLengthW(edModel_);
    std::wstring model;
    if (length > 0) {
        model.resize(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edModel_, model.data(), length + 1);
        model.resize(static_cast<size_t>(length));
    }
    const std::string modelId = core::toUtf8(trimWhitespace(model));
    const int64_t value = settings_.connection.contextWindow > 0
                              ? settings_.connection.contextWindow
                              : defaultModelContext(modelId);
    const std::wstring text = value > 0 ? std::to_wstring(value) : std::wstring();
    ::SetWindowTextW(edContext_, text.c_str());
}

void AppWindow::modelColumnRects(const RECT& row, RECT& check, RECT& name,
                                 RECT& context, RECT& max, RECT& reasoning) const {
    const int width = row.right - row.left;
    check = R(row.left + S(7), row.top + S(8), row.left + S(25), row.bottom - S(8));
    name = R(check.right + S(8), row.top, row.left + width * 36 / 100, row.bottom);
    context = R(row.left + width * 36 / 100, row.top + S(4),
                row.left + width * 55 / 100, row.bottom - S(4));
    max = R(row.left + width * 55 / 100, context.top, row.left + width * 73 / 100,
            context.bottom);
    reasoning = R(row.left + width * 73 / 100, context.top, row.right - S(4),
                  context.bottom);
}

void AppWindow::noteModelListScroll() {
    modelListScrollAt_ = ::GetTickCount64();
    positionModelCellEditors();
}

void AppWindow::positionModelCellEditors() {
    const auto hideEditors = [&] {
        RECT oldRow{};
        const bool haveOldRow =
            modelCellEditRow_ >= 0 && listModels_ != nullptr &&
            ::SendMessageW(listModels_, LB_GETITEMRECT,
                           static_cast<WPARAM>(modelCellEditRow_),
                           reinterpret_cast<LPARAM>(&oldRow)) != 0;
        if (edModelContext_ != nullptr) ::ShowWindow(edModelContext_, SW_HIDE);
        if (edModelMaxOutput_ != nullptr) ::ShowWindow(edModelMaxOutput_, SW_HIDE);
        if (comboModelReasoning_ != nullptr) ::ShowWindow(comboModelReasoning_, SW_HIDE);
        if (haveOldRow) {
            ::InvalidateRect(listModels_, &oldRow, TRUE);
        } else if (modelCellEditRow_ >= 0 && listModels_ != nullptr) {
            ::InvalidateRect(listModels_, nullptr, TRUE);
        }
        modelCellEditRow_ = -1;
    };
    if (modelListScrollAt_ != 0) {
        hideEditors();
        return;
    }
    const bool visible =
        settingsOpen_ && settingsTab_ == 1 && listModels_ != nullptr &&
        ::IsWindowVisible(listModels_) && modelEditIndex_ >= 0 &&
        modelEditIndex_ < static_cast<int>(modelCandidates_.size());
    if (!visible) {
        hideEditors();
        return;
    }
    if (modelCellEditRow_ >= 0 && modelCellEditRow_ != modelEditIndex_) {
        hideEditors();
    }
    const int topIndex = static_cast<int>(
        ::SendMessageW(listModels_, LB_GETTOPINDEX, 0, 0));
    if (modelEditIndex_ < topIndex) {
        hideEditors();
        return;
    }
    RECT row{};
    if (!::SendMessageW(listModels_, LB_GETITEMRECT,
                        static_cast<WPARAM>(modelEditIndex_),
                        reinterpret_cast<LPARAM>(&row))) {
        hideEditors();
        return;
    }
    ::MapWindowPoints(listModels_, hwnd_, reinterpret_cast<POINT*>(&row), 2);
    RECT client{};
    ::GetClientRect(listModels_, &client);
    ::MapWindowPoints(listModels_, hwnd_, reinterpret_cast<POINT*>(&client), 2);
    if (row.top < client.top || row.bottom > client.bottom) {
        hideEditors();
        return;
    }
    RECT check{};
    RECT name{};
    RECT context{};
    RECT max{};
    RECT reasoning{};
    modelColumnRects(row, check, name, context, max, reasoning);
    const auto placeEdit = [&](HWND edit, const RECT& cell) {
        if (edit == nullptr) return;
        RECT target = cell;
        ::InflateRect(&target, -S(2), -S(4));
        ::SetWindowPos(edit, HWND_TOP, target.left, target.top,
                       target.right - target.left, target.bottom - target.top,
                       SWP_NOACTIVATE);
        ::ShowWindow(edit, SW_SHOWNA);
    };
    placeEdit(edModelContext_, context);
    placeEdit(edModelMaxOutput_, max);
    modelCellEditRow_ = modelEditIndex_;
    if (comboModelReasoning_ != nullptr) {
        ::ShowWindow(comboModelReasoning_, SW_HIDE);
    }
}

void AppWindow::showModelReasoningMenu(int index, POINT screen) {
    if (index < 0 || index >= static_cast<int>(modelCandidates_.size())) return;
    applyModelCandidateFields();
    auto& candidate = modelCandidates_[static_cast<size_t>(index)];
    const int effective = candidate.supportsReasoning >= 0
                              ? candidate.supportsReasoning
                              : defaultModelReasoning(candidate.id);
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    ::AppendMenuW(menu, MF_STRING | (effective != 0 ? MF_CHECKED : 0), 1,
                  L"支持推理");
    ::AppendMenuW(menu, MF_STRING | (effective == 0 ? MF_CHECKED : 0), 2,
                  L"不支");
    const int command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screen.x, screen.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    if (command != 1 && command != 2) return;
    const bool supported = command == 1;
    const bool defaultSupported = defaultModelReasoning(candidate.id) != 0;
    candidate.supportsReasoning =
        supported == defaultSupported ? -1 : (supported ? 1 : 0);
    modelUpdating_ = true;
    ::SendMessageW(listModels_, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
    ::SendMessageW(listModels_, LB_SETCARETINDEX, static_cast<WPARAM>(index), FALSE);
    modelUpdating_ = false;
    modelEditIndex_ = index;
    loadModelCandidate(index);
    ::InvalidateRect(listModels_, nullptr, TRUE);
}

void AppWindow::applyModelCandidateFields() {
    if (modelEditIndex_ < 0 ||
        modelEditIndex_ >= static_cast<int>(modelCandidates_.size())) {
        return;
    }
    auto& candidate = modelCandidates_[static_cast<size_t>(modelEditIndex_)];
    const auto readNumber = [](HWND edit) -> int64_t {
        if (edit == nullptr) return 0;
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        text = trimWhitespace(text);
        if (text.empty()) return 0;
        wchar_t* end = nullptr;
        const long long value = std::wcstoll(text.c_str(), &end, 10);
        if (end == text.c_str() || *end != L'\0' || value <= 0) return 0;
        return static_cast<int64_t>(value);
    };
    const int64_t context = readNumber(edModelContext_);
    const int64_t maxOutput = readNumber(edModelMaxOutput_);
    candidate.contextWindow =
        context > 0 && context != defaultModelContext(candidate.id) ? context : 0;
    candidate.maxOutputTokens =
        maxOutput > 0 && maxOutput != defaultModelMaxOutput(candidate.id) ? maxOutput
                                                                          : 0;
    if (comboModelReasoning_ != nullptr) {
        const int selection = static_cast<int>(
            ::SendMessageW(comboModelReasoning_, CB_GETCURSEL, 0, 0));
        const bool supported = selection == 0;
        const bool defaultSupported = defaultModelReasoning(candidate.id) != 0;
        candidate.supportsReasoning =
            supported == defaultSupported ? -1 : (supported ? 1 : 0);
    }
}

void AppWindow::selectModelCandidate(int index, bool checked) {
    if (index < 0 || index >= static_cast<int>(modelCandidates_.size())) return;
    applyModelCandidateFields();
    modelCandidates_[static_cast<size_t>(index)].checked = checked;
    modelUpdating_ = true;
    ::SendMessageW(listModels_, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
    ::SendMessageW(listModels_, LB_SETCARETINDEX, static_cast<WPARAM>(index), FALSE);
    modelUpdating_ = false;
    modelEditIndex_ = index;
    loadModelCandidate(index);
    ::InvalidateRect(listModels_, nullptr, TRUE);
}

void AppWindow::storeModelCandidatesToActiveProvider() {
    if (!modelCandidatesLoaded_ ||
        modelCandidatesProvider_ != settings_.activeProvider) {
        return;
    }
    applyModelCandidateFields();
    const int index = activeProviderIndex();
    if (index < 0) return;
    auto& provider = settings_.providers[static_cast<size_t>(index)];
    provider.models.clear();
    for (const auto& candidate : modelCandidates_) {
        if (!candidate.checked || candidate.id.empty()) continue;
        storage::ProviderModel model;
        model.id = candidate.id;
        model.name = candidate.name.empty() ? candidate.id : candidate.name;
        model.contextWindow = candidate.contextWindow;
        model.maxOutputTokens = candidate.maxOutputTokens;
        model.supportsReasoning = candidate.supportsReasoning;
        provider.models.push_back(std::move(model));
    }
}

void AppWindow::saveModelSettingsFromDialog() {
    storeModelCandidatesToActiveProvider();
    if (!controller_->saveSettings(settings_)) {
        showToast(L"保存模型配置失败");
        return;
    }
    applyProviderModelOverrides();
    updateContextUsage();
    showToast(L"模型配置已保");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

bool AppWindow::focusFormFieldAt(POINT point) {
    const auto focus = [&](const RECT& field, HWND control) {
        if (control == nullptr || !::IsWindowVisible(control) || !inRect(field, point)) {
            return false;
        }
        ::SetFocus(control);
        return true;
    };
    if (settingsTab_ == 1) {
        return focus(settingsBase_, edBase_) || focus(settingsFormat_, comboFormat_) ||
               focus(settingsKey_, edKey_) ||
               focus(settingsReasoning_, comboReasoning_) ||
               focus(settingsContext_, edContext_) ||
               focus(settingsModel_, edModel_) ||
               focus(settingsModelContext_, edModelContext_) ||
               focus(settingsModelMaxOutput_, edModelMaxOutput_) ||
               focus(settingsModelReasoning_, comboModelReasoning_);
    }
    if (settingsTab_ == 7) {
        return focus(settingsSshName_, edSshName_) ||
               focus(settingsSshHostField_, edSshHost_) ||
               focus(settingsSshPort_, edSshPort_) ||
               focus(settingsSshUser_, edSshUser_) ||
               focus(settingsSshAuth_, comboSSHAuth_) ||
                   focus(settingsSshPassword_, edSshPassword_) ||
                   focus(settingsSshKey_, edSshKeyPath_) ||
                   focus(settingsSshPassphrase_, edSshPassphrase_) ||
                   focus(settingsSshJump_, edSshJump_) ||
                   focus(settingsSshAgent_, chkSshAgent_) ||
                   focus(settingsSshRemember_, chkSshRemember_) ||
                   focus(settingsSshStrict_, comboSshStrict_);
    }
    return false;
}

std::string AppWindow::sshSecretName(const std::string& id, const char* kind) const {
    return "ssh_" + id + "_" + kind;
}

int AppWindow::activeSshHostIndex() const {
    if (comboSshHost_ == nullptr) return -1;
    const int index = static_cast<int>(
        ::SendMessageW(comboSshHost_, CB_GETCURSEL, 0, 0));
    return index >= 0 && index < static_cast<int>(settings_.sshHosts.size()) ? index : -1;
}

agent::SshHostConfig AppWindow::sshConfigAt(int index) const {
    agent::SshHostConfig config;
    if (index < 0 || index >= static_cast<int>(settings_.sshHosts.size())) return config;
    config.host = settings_.sshHosts[static_cast<size_t>(index)];
    config.password = secrets_.load(sshSecretName(config.host.id, "password"));
    config.passphrase = secrets_.load(sshSecretName(config.host.id, "passphrase"));
    return config;
}

agent::SshHostConfig AppWindow::sshConfigFromForm() const {
    const auto readEdit = [](HWND edit) {
        if (edit == nullptr) return std::wstring();
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return trimWhitespace(text);
    };
    agent::SshHostConfig config;
    const int index = activeSshHostIndex();
    if (index >= 0) config.host = settings_.sshHosts[static_cast<size_t>(index)];
    config.host.id = index >= 0 ? config.host.id : "draft";
    config.host.name = core::toUtf8(readEdit(edSshName_));
    config.host.host = core::toUtf8(readEdit(edSshHost_));
    config.host.user = core::toUtf8(readEdit(edSshUser_));
    const std::wstring portText = readEdit(edSshPort_);
    config.host.port = 22;
    if (!portText.empty()) {
        wchar_t* end = nullptr;
        const long value = std::wcstol(portText.c_str(), &end, 10);
        if (end != portText.c_str() && *end == L'\0' && value > 0 && value <= 65535) {
            config.host.port = static_cast<int>(value);
        }
    }
    if (config.host.name.empty()) config.host.name = config.host.host;
    if (config.host.name.empty()) config.host.name = "SSH 主机";
    config.host.privateKeyPath = core::toUtf8(readEdit(edSshKeyPath_));
    applySshAuthSelection(config.host);
    config.host.jumpHostIds =
        sshJumpHostIdsFromText(core::toUtf8(readEdit(edSshJump_)));
    if (comboSshStrict_ != nullptr) {
        config.host.strictHostKey =
            static_cast<int>(::SendMessageW(comboSshStrict_, CB_GETCURSEL, 0, 0)) != 1;
    }
    config.password = core::toUtf8(readEdit(edSshPassword_));
    config.passphrase = core::toUtf8(readEdit(edSshPassphrase_));
    return config;
}

int AppWindow::ensureSshHostFromForm() {
    int index = activeSshHostIndex();
    if (index >= 0) return index;
    const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    domain::SshHost host;
    host.id = "ssh" + std::to_string(stamp);
    while (std::any_of(settings_.sshHosts.begin(), settings_.sshHosts.end(),
                       [&](const domain::SshHost& item) { return item.id == host.id; })) {
        host.id += "x";
    }
    host.name = "SSH 主机 " + std::to_string(settings_.sshHosts.size() + 1);
    host.port = 22;
    host.strictHostKey = true;
    settings_.sshHosts.push_back(std::move(host));
    index = static_cast<int>(settings_.sshHosts.size()) - 1;
    refreshSshHostCombo();
    if (comboSshHost_ != nullptr) {
        ::SendMessageW(comboSshHost_, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    }
    return index;
}

std::string AppWindow::sftpCurrentPath() const {
    if (edSftpPath_ == nullptr) return ".";
    const int length = ::GetWindowTextLengthW(edSftpPath_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edSftpPath_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    text = trimWhitespace(text);
    return text.empty() ? "." : core::toUtf8(text);
}

std::string AppWindow::sftpSelectedName() const {
    const auto entries = sftpSelectedEntries();
    return entries.empty() ? std::string() : entries.front().name;
}

std::vector<agent::SftpEntry> AppWindow::sftpSelectedEntries() const {
    std::vector<agent::SftpEntry> result;
    if (sftpSelection_.empty()) {
        if (sftpAnchorRow_ >= 0 &&
            sftpAnchorRow_ < static_cast<int>(sftpEntries_.size())) {
            result.push_back(sftpEntries_[static_cast<size_t>(sftpAnchorRow_)]);
        }
        return result;
    }
    for (const int index : sftpSelection_) {
        if (index >= 0 && index < static_cast<int>(sftpEntries_.size())) {
            result.push_back(sftpEntries_[static_cast<size_t>(index)]);
        }
    }
    return result;
}

std::vector<std::string> AppWindow::sftpSelectedNames() const {
    std::vector<std::string> result;
    for (const auto& entry : sftpSelectedEntries()) result.push_back(entry.name);
    return result;
}
void AppWindow::followTerminalDirectory() {
    if (!sshShellActive_ || terminal_ == nullptr || sshPanelHostId_.empty()) {
        showToast(L"\u8BF7\u5148\u5728\u7EC8\u7AEF\u8FDE\u63A5\u4E3B\u673A");
        return;
    }
    if (sftpBusy_) {
        showToast(L"\u6587\u4EF6\u64CD\u4F5C\u8FDB\u884C\u4E2D");
        return;
    }
    const auto applyPath = [&](std::string path) {
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        if (path.empty() || path.front() != '/') {
            showToast(L"\u65E0\u6CD5\u83B7\u53D6\u7EC8\u7AEF\u5F53\u524D\u76EE\u5F55");
            return;
        }
        if (edSftpPath_ != nullptr) {
            ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
        }
        loadSftpList();
    };
    const std::string cwd = terminal_->currentDirectory();
    if (!cwd.empty()) {
        applyPath(cwd);
        return;
    }
    if (cwdProbeRunning_.load()) return;
    if (cwdWorker_.joinable()) cwdWorker_.join();
    const std::string hostId = sshPanelHostId_;
    const HWND target = hwnd_;
    cwdProbeCancel_.store(false);
    cwdProbeRunning_.store(true);
    ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
    cwdWorker_ = std::thread([this, target, hostId]() {
        std::string path;
        std::string error;
        const bool ok = ssh_.shellWorkingDirectory(hostId, path, error,
                                                   &cwdProbeCancel_);
        cwdProbeRunning_.store(false);
        if (!ok) path.clear();
        auto* payload =
            new SshCwdPayload{hostId, std::move(path), std::move(error)};
        if (!::PostMessageW(target, kSshCwdMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::onSshCwd(LPARAM lParam) {
    std::unique_ptr<SshCwdPayload> payload(
        reinterpret_cast<SshCwdPayload*>(lParam));
    cwdProbeRunning_.store(false);
    if (!payload) return;
    if (payload->hostId != sshPanelHostId_ || !remoteWorkspaceOpen_ ||
        remoteTab_ != RemoteTab::Files) {
        ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
        return;
    }
    std::string path = payload->path;
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    if (path.empty() || path.front() != '/') {
        if (payload->error != "cancelled") {
            showToast(L"\u65E0\u6CD5\u83B7\u53D6\u7EC8\u7AEF\u5F53\u524D\u76EE\u5F55");
        }
        ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
        return;
    }
    if (edSftpPath_ != nullptr) {
        ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
    }
    loadSftpList();
}

void AppWindow::loadSftpList(bool notify) {
    if (sftpBusy_) return;
    sftpHoverRow_ = -1;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        sftpEntries_.clear();
        sftpPath_.clear();
        sftpSelection_.clear();
        sftpAnchorRow_ = -1;
        sftpScrollY_ = 0;
        if (listSftp_ != nullptr) ::SendMessageW(listSftp_, LB_RESETCONTENT, 0, 0);
        if (notify) {
            showToast(settings_.sshHosts.empty() ? L"\u8BF7\u5148\u5728\u8BBE\u7F6E\u4E2D\u914D\u7F6E SSH \u4E3B\u673A"
                                                 : L"\u8BF7\u9009\u62E9 SFTP \u4E3B\u673A");
        }
        ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
        return;
    }
    const std::string path = sftpCurrentPath();
    sftpPath_ = path;
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    if (!sshPanelHostId_.empty() && sshPanelHostId_ != hostId) {
        ssh_.stopShell();
        sshShellActive_ = false;
        terminalOpen_ = false;
        terminal_ = nullptr;
    }
    sshPanelHostId_ = hostId;
    sftpSelection_.clear();
    sftpAnchorRow_ = -1;
    sftpScrollY_ = 0;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
    const HWND target = hwnd_;
    sftpWorker_ = std::thread([this, target, hostId, path] {
        std::vector<agent::SftpEntry> entries;
        std::string error;
        ssh_.sftpListEntries(hostId, path, entries, error);
        auto* payload = new SftpListPayload{std::move(entries), path, std::move(error)};
        if (!::PostMessageW(target, kSftpListMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::toggleSftpHidden() {
    settings_.sftpShowHidden = !settings_.sftpShowHidden;
    if (controller_ != nullptr) controller_->saveSettings(settings_);
    loadSftpList();
    showToast(settings_.sftpShowHidden ? L"已显示隐藏文件" : L"已隐藏隐藏文件");
}

void AppWindow::onSftpList(LPARAM lParam) {
    std::unique_ptr<SftpListPayload> payload(
        reinterpret_cast<SftpListPayload*>(lParam));
    sftpBusy_ = false;
    if (!payload) return;
    if (!payload->error.empty()) {
        core::logWarn("SFTP list failed: " + payload->error);
        showToast(L"SFTP \u8BFB\u53D6\u5931\u8D25\uFF1A" + core::toWide(payload->error));
        ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
        return;
    }
    sftpEntries_.clear();
    sftpEntries_.reserve(payload->entries.size());
    for (auto& entry : payload->entries) {
        const bool hidden = !entry.name.empty() && entry.name.front() == '.';
        if (hidden && !settings_.sftpShowHidden) continue;
        sftpEntries_.push_back(std::move(entry));
    }
    sftpPath_ = payload->path;
    core::logInfo("SFTP list ok: " + std::to_string(sftpEntries_.size()) + " entries at " + sftpPath_);
    if (edSftpPath_ != nullptr) {
        ::SetWindowTextW(edSftpPath_, core::toWide(sftpPath_).c_str());
    }
    sftpSelection_.clear();
    sftpAnchorRow_ = -1;
    sftpHoverRow_ = -1;
    sftpScrollY_ = 0;
    ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
}

void AppWindow::onSftpAction(LPARAM lParam) {
    std::unique_ptr<SftpActionPayload> payload(
        reinterpret_cast<SftpActionPayload*>(lParam));
    sftpBusy_ = false;
    sftpProgress_ = -1;
    sftpAction_.clear();
    if (!payload) return;
    if (!payload->ok) {
        showToast(core::toWide(payload->action) + L"\u5931\u8D25\uFF1A" +
                  core::toWide(payload->error));
    } else {
        showToast(core::toWide(payload->action) + L"\u5B8C\u6210");
        loadSftpList();
    }
    ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
}

void AppWindow::openSftpEntry(int index) {
    if (index < 0 || index >= static_cast<int>(sftpEntries_.size())) return;
    const auto& entry = sftpEntries_[static_cast<size_t>(index)];
    if (!entry.directory) return;
    std::string path = sftpCurrentPath();
    if (path.empty() || path == ".") path = entry.name;
    else if (path.back() == '/') path += entry.name;
    else path += "/" + entry.name;
    if (edSftpPath_ != nullptr) {
        ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
    }
    loadSftpList();
}

void AppWindow::uploadSftpFile() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    std::vector<std::wstring> locals;
    if (!platform::pickFiles(hwnd_, locals, nullptr)) return;
    const std::string base = sftpCurrentPath();
    std::vector<std::pair<std::string, std::string>> items;
    items.reserve(locals.size());
    for (const auto& local : locals) {
        const std::wstring name = std::filesystem::path(local).filename().wstring();
        items.emplace_back(core::toUtf8(local),
                           sftpJoinRemote(base, core::toUtf8(name)));
    }
    if (items.empty()) return;
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = items.size() > 1 ? "上传文件" : "上传";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, items] {
        std::string error;
        bool ok = true;
        for (const auto& item : items) {
            const auto progress = [target](uint64_t done, uint64_t total) {
                const int percent =
                    total > 0 ? static_cast<int>(done * 100 / total) : 0;
                ::PostMessageW(target, kSftpProgressMessage,
                               static_cast<WPARAM>(percent), 0);
            };
            bool itemOk =
                ssh_.sftpUpload(hostId, item.first, item.second, error, progress);
            if (!itemOk) {
                error.clear();
                itemOk =
                    ssh_.sftpUpload(hostId, item.first, item.second, error, progress);
            }
            if (!itemOk) {
                ok = false;
                break;
            }
        }
        auto* payload = new SftpActionPayload{ok, "上传", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::downloadSftpFile() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    const std::vector<std::string> names = sftpSelectedNames();
    if (names.empty()) {
        showToast(L"请选择远程文件");
        return;
    }
    std::vector<agent::SftpEntry> selected;
    for (const auto& name : names) {
        for (const auto& entry : sftpEntries_) {
            if (entry.name == name) {
                selected.push_back(entry);
                break;
            }
        }
    }
    selected.erase(std::remove_if(selected.begin(), selected.end(),
                                  [](const agent::SftpEntry& entry) {
                                      return entry.directory;
                                  }),
                   selected.end());
    if (selected.empty()) {
        showToast(L"暂不支持直接下载目录");
        return;
    }
    const std::string base = sftpCurrentPath();
    std::vector<std::pair<std::string, std::string>> items;
    if (selected.size() == 1) {
        std::wstring local;
        if (!platform::pickSaveFile(hwnd_, core::toWide(selected.front().name), local)) {
            return;
        }
        items.emplace_back(sftpJoinRemote(base, selected.front().name),
                           core::toUtf8(local));
    } else {
        std::wstring folder;
        if (!platform::pickFolder(hwnd_, L"", folder)) return;
        for (const auto& entry : selected) {
            const std::filesystem::path local =
                std::filesystem::path(folder) / core::toWide(entry.name);
            items.emplace_back(sftpJoinRemote(base, entry.name),
                               core::toUtf8(local.wstring()));
        }
    }
    if (items.empty()) return;
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = items.size() > 1 ? "下载文件" : "下载";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, items] {
        std::string error;
        bool ok = true;
        for (const auto& item : items) {
            const auto progress = [target](uint64_t done, uint64_t total) {
                const int percent =
                    total > 0 ? static_cast<int>(done * 100 / total) : 0;
                ::PostMessageW(target, kSftpProgressMessage,
                               static_cast<WPARAM>(percent), 0);
            };
            bool itemOk =
                ssh_.sftpDownload(hostId, item.first, item.second, error, progress);
            if (!itemOk) {
                error.clear();
                itemOk =
                    ssh_.sftpDownload(hostId, item.first, item.second, error, progress);
            }
            if (!itemOk) {
                ok = false;
                break;
            }
        }
        auto* payload = new SftpActionPayload{ok, "下载", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::startSftpRecursive(bool upload, bool skipUnchanged,
                                   const std::string& localFolder,
                                   const std::string& remoteFolder,
                                   const std::string& action) {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    if (localFolder.empty() || remoteFolder.empty()) return;
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = action;
    ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_,
                     FALSE);
    sftpWorker_ = std::thread([this, target, hostId, upload, skipUnchanged,
                               localFolder, remoteFolder, action] {
        std::string error;
        const auto progress = [target](uint64_t done, uint64_t total) {
            const int percent =
                total > 0 ? static_cast<int>(done * 100 / total) : 0;
            ::PostMessageW(target, kSftpProgressMessage,
                           static_cast<WPARAM>(percent), 0);
        };
        const bool ok =
            upload ? ssh_.sftpUploadRecursive(hostId, localFolder, remoteFolder,
                                              error, progress,
                                              agent::SshAccessOrigin::Manual,
                                              nullptr, skipUnchanged)
                   : ssh_.sftpDownloadRecursive(hostId, remoteFolder, localFolder,
                                                error, progress,
                                                agent::SshAccessOrigin::Manual,
                                                nullptr, skipUnchanged);
        auto* payload = new SftpActionPayload{ok, action, std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::uploadSftpDirectory() {
    std::wstring folder;
    if (!platform::pickFolder(hwnd_, L"选择要上传的本地目录", folder)) return;
    startSftpRecursive(true, false, core::toUtf8(folder), sftpCurrentPath(),
                       "上传目录");
}

void AppWindow::downloadSftpDirectory() {
    const auto entries = sftpSelectedEntries();
    if (entries.size() != 1 || !entries.front().directory) {
        showToast(L"请选择一个远程目录");
        return;
    }
    std::wstring folder;
    if (!platform::pickFolder(hwnd_, L"选择下载到的本地目录", folder)) return;
    const std::string remote =
        sftpJoinRemote(sftpCurrentPath(), entries.front().name);
    startSftpRecursive(false, false, core::toUtf8(folder), remote, "下载目录");
}

void AppWindow::syncSftpUpload() {
    std::wstring folder;
    if (!platform::pickFolder(hwnd_, L"选择要同步到远程的本地目录", folder)) return;
    startSftpRecursive(true, true, core::toUtf8(folder), sftpCurrentPath(),
                       "同步到远程");
}

void AppWindow::syncSftpDownload() {
    std::wstring folder;
    if (!platform::pickFolder(hwnd_, L"选择保存远程同步内容的本地目录", folder)) return;
    startSftpRecursive(false, true, core::toUtf8(folder), sftpCurrentPath(),
                       "从远程同步");
}

void AppWindow::deleteSftpEntry() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    const std::vector<std::string> names = sftpSelectedNames();
    if (names.empty()) {
        showToast(L"请选择远程文件或目");
        return;
    }
    const std::wstring message =
        names.size() > 1
            ? L"确定删除选中的 " + std::to_wstring(names.size()) + L" 个远程路径？"
            : L"确定删除选中的远程路径？";
    if (::MessageBoxW(hwnd_, message.c_str(), L"删除远程文件",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    const std::string base = sftpCurrentPath();
    std::vector<std::string> remotes;
    remotes.reserve(names.size());
    for (const auto& name : names) remotes.push_back(sftpJoinRemote(base, name));
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = "删除";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, remotes] {
        std::string error;
        bool ok = true;
        for (const auto& remote : remotes) {
            if (!ssh_.sftpRemove(hostId, remote, error)) {
                ok = false;
                break;
            }
        }
        auto* payload = new SftpActionPayload{ok, "删除", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::newSftpFolder() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    std::wstring name;
    if (!platform::promptText(hwnd_, L"新建文件", L"远程目录名称", L"", name)) return;
    const std::string remote = sftpJoinRemote(sftpCurrentPath(), core::toUtf8(name));
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = "新建文件";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, remote] {
        std::string error;
        const bool ok = ssh_.sftpMkdir(hostId, remote, error);
        auto* payload = new SftpActionPayload{ok, "新建文件", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::renameSftpEntry() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    const std::vector<std::string> names = sftpSelectedNames();
    if (names.size() != 1) {
        showToast(L"重命名需要选择一个远程路");
        return;
    }
    const std::string fromName = names.front();
    std::wstring newName;
    if (!platform::promptText(hwnd_, L"重命", L"新的名称", core::toWide(fromName),
                              newName)) {
        return;
    }
    if (newName == core::toWide(fromName)) return;
    const std::string base = sftpCurrentPath();
    const std::string from = sftpJoinRemote(base, fromName);
    const std::string to = sftpJoinRemote(base, core::toUtf8(newName));
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = "重命";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, from, to] {
        std::string error;
        const bool ok = ssh_.sftpRename(hostId, from, to, error);
        auto* payload = new SftpActionPayload{ok, "重命", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::loadSshManager() {
    std::vector<agent::SshHostConfig> configs;
    configs.reserve(settings_.sshHosts.size());
    for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
        configs.push_back(sshConfigAt(static_cast<int>(i)));
    }
    ssh_.configure(std::move(configs));
    sshShellActive_ = false;
}

void AppWindow::syncSshKeyboardCaches() {
    bool changed = false;
    for (auto& host : settings_.sshHosts) {
        auto cache = ssh_.keyboardCache(host.id);
        if (cache != host.keyboardCache) {
            host.keyboardCache = std::move(cache);
            changed = true;
        }
    }
    if (changed) controller_->saveSettings(settings_);
}

void AppWindow::refreshSshHostCombo() {
    if (comboSshHost_ == nullptr) return;
    const int previousEdit = static_cast<int>(
        ::SendMessageW(comboSshHost_, CB_GETCURSEL, 0, 0));
    std::string previousPanel = sshPanelHostId_;
    if (previousPanel.empty() && comboSshPanelHost_ != nullptr) {
        const int selected = static_cast<int>(
            ::SendMessageW(comboSshPanelHost_, CB_GETCURSEL, 0, 0));
        if (selected >= 0 && selected < static_cast<int>(settings_.sshHosts.size())) {
            previousPanel = settings_.sshHosts[static_cast<size_t>(selected)].id;
        }
    }

    sshComboUpdating_ = true;
    ::SendMessageW(comboSshHost_, CB_RESETCONTENT, 0, 0);
    int editSelection = 0;
    for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
        const auto& host = settings_.sshHosts[i];
        const std::wstring label =
            core::toWide(host.name.empty() ? host.host : host.name) + L"  " +
            core::toWide(host.user + "@" + host.host + ":" +
                         std::to_string(host.port));
        ::SendMessageW(comboSshHost_, CB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
        if (static_cast<int>(i) == previousEdit) editSelection = previousEdit;
    }
    if (!settings_.sshHosts.empty()) {
        editSelection = std::min(editSelection,
                                 static_cast<int>(settings_.sshHosts.size()) - 1);
        ::SendMessageW(comboSshHost_, CB_SETCURSEL, editSelection, 0);
    }

    if (comboSshPanelHost_ != nullptr) {
        ::SendMessageW(comboSshPanelHost_, CB_RESETCONTENT, 0, 0);
        int panelSelection = 0;
        for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
            const auto& host = settings_.sshHosts[i];
            const std::wstring label =
                core::toWide(host.name.empty() ? host.host : host.name);
            ::SendMessageW(comboSshPanelHost_, CB_ADDSTRING, 0,
                           reinterpret_cast<LPARAM>(label.c_str()));
            if (host.id == previousPanel) panelSelection = static_cast<int>(i);
        }
        if (!settings_.sshHosts.empty()) {
            ::SendMessageW(comboSshPanelHost_, CB_SETCURSEL, panelSelection, 0);
        }
        const bool selectedHostExists =
            std::any_of(settings_.sshHosts.begin(), settings_.sshHosts.end(),
                        [&](const domain::SshHost& host) {
                            return host.id == sshPanelHostId_;
                        });
        if (!selectedHostExists) sshPanelHostId_.clear();
    }
    if (comboSftpHost_ != nullptr) {
        const int previousSftp = static_cast<int>(
            ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0));
        ::SendMessageW(comboSftpHost_, CB_RESETCONTENT, 0, 0);
        for (const auto& host : settings_.sshHosts) {
            const std::wstring label =
                core::toWide(host.name.empty() ? host.host : host.name);
            ::SendMessageW(comboSftpHost_, CB_ADDSTRING, 0,
                           reinterpret_cast<LPARAM>(label.c_str()));
        }
        if (previousSftp >= 0 &&
            previousSftp < static_cast<int>(settings_.sshHosts.size())) {
            ::SendMessageW(comboSftpHost_, CB_SETCURSEL,
                           static_cast<WPARAM>(previousSftp), 0);
        } else {
            ::SendMessageW(comboSftpHost_, CB_SETCURSEL,
                           static_cast<WPARAM>(-1), 0);
        }
    }
    sshComboUpdating_ = false;
}

void AppWindow::loadSshHost() {
    sshTestFingerprint_.clear();
    sshTestHostId_.clear();
    const int index = activeSshHostIndex();
    const auto readEdit = [](HWND edit) {
        if (edit == nullptr) return std::wstring();
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    (void)readEdit;
    if (index < 0) {
        const HWND fields[] = {edSshName_, edSshHost_, edSshPort_, edSshUser_,
                               edSshPassword_, edSshKeyPath_, edSshPassphrase_,
                               edSshJump_};
        for (HWND field : fields) {
            if (field != nullptr) ::SetWindowTextW(field, L"");
        }
        if (chkSshAgent_ != nullptr) {
            ::SendMessageW(chkSshAgent_, BM_SETCHECK, BST_UNCHECKED, 0);
        }
        if (chkSshRemember_ != nullptr) {
            ::SendMessageW(chkSshRemember_, BM_SETCHECK, BST_UNCHECKED, 0);
        }
        return;
    }
    const auto& host = settings_.sshHosts[static_cast<size_t>(index)];
    if (edSshName_ != nullptr) ::SetWindowTextW(edSshName_, core::toWide(host.name).c_str());
    if (edSshHost_ != nullptr) ::SetWindowTextW(edSshHost_, core::toWide(host.host).c_str());
    if (edSshPort_ != nullptr) {
        ::SetWindowTextW(edSshPort_, std::to_wstring(host.port > 0 ? host.port : 22).c_str());
    }
    if (edSshUser_ != nullptr) ::SetWindowTextW(edSshUser_, core::toWide(host.user).c_str());
    if (edSshKeyPath_ != nullptr) {
        ::SetWindowTextW(edSshKeyPath_, core::toWide(host.privateKeyPath).c_str());
    }
    if (edSshPassword_ != nullptr) {
        ::SetWindowTextW(edSshPassword_,
                         core::toWide(secrets_.load(sshSecretName(host.id, "password")))
                             .c_str());
    }
    if (edSshPassphrase_ != nullptr) {
        ::SetWindowTextW(
            edSshPassphrase_,
            core::toWide(secrets_.load(sshSecretName(host.id, "passphrase"))).c_str());
    }
    if (comboSSHAuth_ != nullptr) {
        const int index = host.auth == "privatekey"
                              ? 2
                              : host.auth == "keyboard-interactive"
                                    ? 3
                                    : host.auth == "auto" ? 0 : 1;
        ::SendMessageW(comboSSHAuth_, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    }
    if (edSshJump_ != nullptr) {
        std::wstring jumps;
        for (const auto& jumpId : host.jumpHostIds) {
            const auto found = std::find_if(
                settings_.sshHosts.begin(), settings_.sshHosts.end(),
                [&](const domain::SshHost& item) { return item.id == jumpId; });
            const std::wstring name =
                found == settings_.sshHosts.end()
                    ? core::toWide(jumpId)
                    : core::toWide(found->name.empty() ? found->host : found->name);
            if (!jumps.empty()) jumps += L", ";
            jumps += name;
        }
        ::SetWindowTextW(edSshJump_, jumps.c_str());
    }
    if (chkSshAgent_ != nullptr) {
        ::SendMessageW(chkSshAgent_, BM_SETCHECK,
                       std::find(host.authOrder.begin(), host.authOrder.end(),
                                 "agent") != host.authOrder.end()
                           ? BST_CHECKED
                           : BST_UNCHECKED,
                       0);
    }
    if (chkSshRemember_ != nullptr) {
        ::SendMessageW(chkSshRemember_, BM_SETCHECK,
                       host.keyboardCache.empty() ? BST_UNCHECKED : BST_CHECKED, 0);
    }
    if (comboSshStrict_ != nullptr) {
        ::SendMessageW(comboSshStrict_, CB_SETCURSEL, host.strictHostKey ? 0 : 1, 0);
    }
    updateChildVisibility();
}

std::vector<std::string> AppWindow::sshJumpHostIdsFromText(
    const std::string& text) const {
    std::vector<std::string> result;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(',', start);
        const std::string token = core::trimAscii(
            text.substr(start, comma == std::string::npos ? std::string::npos
                                                          : comma - start));
        if (!token.empty()) {
            const std::string lower = core::lowerAscii(token);
            for (const auto& host : settings_.sshHosts) {
                if (host.id == token || core::lowerAscii(host.id) == lower ||
                    core::lowerAscii(host.name) == lower ||
                    core::lowerAscii(host.host) == lower) {
                    if (std::find(result.begin(), result.end(), host.id) ==
                        result.end()) {
                        result.push_back(host.id);
                    }
                    break;
                }
            }
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return result;
}

void AppWindow::applySshAuthSelection(domain::SshHost& host) const {
    const int index = comboSSHAuth_ == nullptr
                          ? 0
                          : static_cast<int>(
                                ::SendMessageW(comboSSHAuth_, CB_GETCURSEL, 0, 0));
    if (index == 2) {
        host.auth = "privatekey";
        host.authOrder = {"publickey"};
    } else if (index == 1) {
        host.auth = "password";
        host.authOrder = {"password"};
    } else if (index == 3) {
        host.auth = "keyboard-interactive";
        host.authOrder = {"keyboard-interactive"};
    } else {
        host.auth = "auto";
        host.authOrder = {"password", "publickey", "agent", "keyboard-interactive"};
    }
    if (chkSshAgent_ != nullptr &&
        ::SendMessageW(chkSshAgent_, BM_GETCHECK, 0, 0) == BST_CHECKED &&
        std::find(host.authOrder.begin(), host.authOrder.end(), "agent") ==
            host.authOrder.end()) {
        host.authOrder.push_back("agent");
    }
}

void AppWindow::storeSshHostDraft() {
    const int index = activeSshHostIndex();
    if (index < 0) return;
    const auto readEdit = [](HWND edit) {
        if (edit == nullptr) return std::wstring();
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return trimWhitespace(text);
    };
    auto& host = settings_.sshHosts[static_cast<size_t>(index)];
    host.name = core::toUtf8(readEdit(edSshName_));
    host.host = core::toUtf8(readEdit(edSshHost_));
    host.user = core::toUtf8(readEdit(edSshUser_));
    const std::wstring portText = readEdit(edSshPort_);
    if (!portText.empty()) {
        wchar_t* end = nullptr;
        const long value = std::wcstol(portText.c_str(), &end, 10);
        if (end != portText.c_str() && *end == L'\0' && value > 0 && value <= 65535) {
            host.port = static_cast<int>(value);
        }
    }
    if (host.port <= 0 || host.port > 65535) host.port = 22;
    if (host.name.empty()) host.name = host.host;
    host.privateKeyPath = core::toUtf8(readEdit(edSshKeyPath_));
    applySshAuthSelection(host);
    host.jumpHostIds = sshJumpHostIdsFromText(core::toUtf8(readEdit(edSshJump_)));
    if (chkSshRemember_ == nullptr ||
        ::SendMessageW(chkSshRemember_, BM_GETCHECK, 0, 0) != BST_CHECKED) {
        host.keyboardCache.clear();
    }
    if (comboSshStrict_ != nullptr) {
        host.strictHostKey =
            static_cast<int>(::SendMessageW(comboSshStrict_, CB_GETCURSEL, 0, 0)) != 1;
    }
    std::string error;
    secrets_.save(sshSecretName(host.id, "password"),
                  core::toUtf8(readEdit(edSshPassword_)), error);
    secrets_.save(sshSecretName(host.id, "passphrase"),
                  core::toUtf8(readEdit(edSshPassphrase_)), error);
}

void AppWindow::createSshHost() {
    storeSshHostDraft();
    const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    domain::SshHost host;
    host.id = "ssh" + std::to_string(stamp);
    host.name = "SSH 主机 " + std::to_string(settings_.sshHosts.size() + 1);
    host.port = 22;
    host.auth = "auto";
    host.authOrder = {"password", "publickey", "agent", "keyboard-interactive"};
    host.strictHostKey = true;
    settings_.sshHosts.push_back(std::move(host));
    controller_->saveSettings(settings_);
    loadSshManager();
    refreshSshHostCombo();
    ::SendMessageW(comboSshHost_, CB_SETCURSEL,
                   static_cast<WPARAM>(settings_.sshHosts.size() - 1), 0);
    loadSshHost();
    if (edSshHost_ != nullptr) ::SetFocus(edSshHost_);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::deleteSshHost() {
    const int index = activeSshHostIndex();
    if (index < 0) return;
    const domain::SshHost host = settings_.sshHosts[static_cast<size_t>(index)];
    secrets_.remove(sshSecretName(host.id, "password"));
    secrets_.remove(sshSecretName(host.id, "passphrase"));
    settings_.sshHosts.erase(settings_.sshHosts.begin() + index);
    controller_->saveSettings(settings_);
    loadSshManager();
    refreshSshHostCombo();
    if (!settings_.sshHosts.empty()) {
        ::SendMessageW(comboSshHost_, CB_SETCURSEL,
                       static_cast<WPARAM>(std::min(index,
                                                    static_cast<int>(settings_.sshHosts.size()) -
                                                        1)),
                       0);
    }
    loadSshHost();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::saveSshSettingsFromDialog() {
    const agent::SshHostConfig form = sshConfigFromForm();
    if (form.host.host.empty() || form.host.user.empty()) {
        showToast(L"请填写主机和用户");
        return;
    }
    if (form.host.auth == "privatekey" && form.host.privateKeyPath.empty()) {
        showToast(L"请选择私钥文件");
        return;
    }
    if (form.host.auth == "password" && form.password.empty()) {
        showToast(L"请填写 SSH 密码");
        return;
    }
    ensureSshHostFromForm();
    storeSshHostDraft();
    if (!controller_->saveSettings(settings_)) {
        showToast(L"保存 SSH 配置失败");
        return;
    }
    loadSshManager();
    refreshSshHostCombo();
    showToast(L"SSH 配置已保");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::testSshHost() {
    const agent::SshHostConfig config = sshConfigFromForm();
    if (config.host.host.empty() || config.host.user.empty()) {
        showToast(L"请填写主机和用户");
        return;
    }
    if (config.host.auth == "privatekey" && config.host.privateKeyPath.empty()) {
        showToast(L"请选择私钥文件");
        return;
    }
    if (config.host.auth == "password" && config.password.empty()) {
        showToast(L"请填写 SSH 密码");
        return;
    }
        const HWND target = hwnd_;
        std::vector<agent::SshHostConfig> testConfigs;
        for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
            testConfigs.push_back(sshConfigAt(static_cast<int>(i)));
        }
        bool replaced = false;
        for (auto& item : testConfigs) {
            if (item.host.id == config.host.id) {
                item = config;
                replaced = true;
                break;
            }
        }
        if (!replaced) testConfigs.push_back(config);
        const std::string testHostId = config.host.id;
        sshTestPending_ = true;
        std::thread([testConfigs = std::move(testConfigs), target, testHostId]() {
            agent::SshManager manager;
            manager.configure(testConfigs);
            manager.setPromptHandler(
                [target](const agent::SshPrompt& prompt,
                         std::vector<std::string>& responses) {
                    const std::wstring title =
                        L"SSH 认证" +
                        (prompt.hostName.empty()
                             ? std::wstring()
                             : L" - " + core::toWide(prompt.hostName));
                    std::vector<std::string> values;
                    for (size_t i = 0; i < prompt.prompts.size(); ++i) {
                        std::wstring label = core::toWide(prompt.prompts[i]);
                        if (!prompt.instruction.empty()) {
                            label = core::toWide(prompt.instruction) + L"\n" + label;
                        }
                        const bool secret =
                            i < prompt.echo.size() ? !prompt.echo[i] : true;
                        std::wstring value;
                        if (!platform::promptText(target, title, label, L"", value,
                                                  secret)) {
                            return false;
                        }
                        values.push_back(core::toUtf8(value));
                    }
                    responses = std::move(values);
                    return true;
                });
            agent::SshTestResult result = manager.test(testHostId);
            auto keyboardCache = manager.keyboardCache(testHostId);
        auto* payload = new SshTestPayload{result, testHostId, false,
                                           std::move(keyboardCache)};
        if (!::PostMessageW(target, kSshTestMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
    showToast(L"正在测试 SSH 连接");
}

void AppWindow::trustSshHost() {
    if (sshTestFingerprint_.empty()) {
        showToast(L"请先测试连接，获取主机指");
        return;
    }
    const agent::SshHostConfig config = sshConfigFromForm();
    if (config.host.host.empty()) {
        showToast(L"请填写主");
        return;
    }
        const std::string expected = sshTestFingerprint_;
        const HWND target = hwnd_;
        std::vector<agent::SshHostConfig> testConfigs;
        for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
            testConfigs.push_back(sshConfigAt(static_cast<int>(i)));
        }
        bool replaced = false;
        for (auto& item : testConfigs) {
            if (item.host.id == config.host.id) {
                item = config;
                replaced = true;
                break;
            }
        }
        if (!replaced) testConfigs.push_back(config);
        const std::string testHostId = config.host.id;
        sshTestPending_ = true;
        std::thread([testConfigs = std::move(testConfigs), expected, target,
                     testHostId]() {
            agent::SshManager manager;
            manager.configure(testConfigs);
            manager.setPromptHandler(
                [target](const agent::SshPrompt& prompt,
                         std::vector<std::string>& responses) {
                    const std::wstring title =
                        L"SSH 认证" +
                        (prompt.hostName.empty()
                             ? std::wstring()
                             : L" - " + core::toWide(prompt.hostName));
                    std::vector<std::string> values;
                    for (size_t i = 0; i < prompt.prompts.size(); ++i) {
                        std::wstring label = core::toWide(prompt.prompts[i]);
                        if (!prompt.instruction.empty()) {
                            label = core::toWide(prompt.instruction) + L"\n" + label;
                        }
                        const bool secret =
                            i < prompt.echo.size() ? !prompt.echo[i] : true;
                        std::wstring value;
                        if (!platform::promptText(target, title, label, L"", value,
                                                  secret)) {
                            return false;
                        }
                        values.push_back(core::toUtf8(value));
                    }
                    responses = std::move(values);
                    return true;
                });
            agent::SshTestResult result;
        std::string error;
            const bool trusted = manager.trust(testHostId, expected, error);
            result.connected = trusted;
            result.error = trusted ? std::string() : error;
            auto* payload = new SshTestPayload{result, testHostId, true};
        if (!::PostMessageW(target, kSshTestMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
    showToast(L"正在保存主机指纹");
}

void AppWindow::forgetSshHost() {
    const int index = activeSshHostIndex();
    if (index < 0 || index >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    const domain::SshHost host = settings_.sshHosts[static_cast<size_t>(index)];
    const std::wstring message =
        L"确定删除主机 " + core::toWide(host.name.empty() ? host.host : host.name) +
        L" 并清除 known_hosts 指纹？";
    if (::MessageBoxW(hwnd_, message.c_str(), L"清除主机指纹",
                      MB_YESNO | MB_ICONWARNING) != IDYES) {
        return;
    }
    std::string error;
    if (!ssh_.forgetHost(host.id, error)) {
        showToast(L"清除指纹失败" + core::toWide(error));
        return;
    }
    sshTestFingerprint_.clear();
    showToast(L"已清除主机指");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

D2D1_SIZE_F AppWindow::terminalCellSize() {
    if (terminalCellValid_ && terminalCellDpi_ == dpi_) {
        return terminalCellCache_;
    }
    const float fontSize = static_cast<float>(S(12));
    const D2D1_SIZE_F measured =
        renderer_.measure(L"MMMMMMMMMM", 1000000.0f, fontSize, true);
    float width = measured.width > 0.0f ? measured.width / 10.0f
                                        : static_cast<float>(S(8));
    float height = measured.height > 0.0f ? measured.height
                                          : static_cast<float>(S(18));
    width = std::max(1.0f, width);
    height = std::max(1.0f, height);
    terminalCellCache_ = D2D1::SizeF(width, height);
    terminalCellDpi_ = dpi_;
    terminalCellValid_ = true;
    return terminalCellCache_;
}

bool AppWindow::terminalVisible() const {
    return terminalOpen_ && remoteWorkspaceOpen_ &&
           remoteTab_ == RemoteTab::Terminal && !settingsOpen_ && !closePrompt_ &&
           !approvalOpen_ && !imageViewerOpen_;
}

bool AppWindow::terminalInputActive() const {
    return terminalVisible() && terminal_ != nullptr &&
           (terminalFullscreen_ || remoteFullscreen_ || terminalFocused_) && ::GetFocus() == hwnd_;
}

void AppWindow::focusTerminal() {
    if (!terminalOpen_ || terminal_ == nullptr) return;
    terminalFocused_ = true;
    ::SetFocus(hwnd_);
    const D2D1_SIZE_F cell = terminalCellSize();
    ::DestroyCaret();
    ::CreateCaret(hwnd_, nullptr, 1, std::max(1, static_cast<int>(cell.height)));
    ::InvalidateRect(hwnd_, &terminalPanel_, FALSE);
}

void AppWindow::blurTerminal() {
    closeTerminalHostMenu();
    if (!terminalFocused_) return;
    terminalFocused_ = false;
    ::DestroyCaret();
    ::InvalidateRect(hwnd_, &terminalPanel_, FALSE);
}

void AppWindow::activateSshTab() {
    openRemoteWorkspace(remoteTab_);
}

void AppWindow::openRemoteWorkspace(RemoteTab tab) {
    if (!remoteWorkspaceOpen_) {
        remotePreviousTab_ = activeTab_ == Hit::Tab6 ? Hit::Tab0 : activeTab_;
    }
    activeTab_ = Hit::Tab6;
    remoteWorkspaceOpen_ = true;
    remoteTab_ = tab;
    hot_ = Hit::None;
    focusHit_ = Hit::None;
    focusSession_ = -1;
    if (inspectorCollapsed_) {
        inspectorCollapsed_ = false;
        savePanelState();
    }
    if (tab == RemoteTab::Terminal) {
        if (!terminalOpen_ && !sshPanelHostId_.empty()) {
            openTerminal(sshPanelHostId_);
        } else if (!terminalOpen_) {
            openTerminal();
        }
        focusTerminal();
    } else if (tab == RemoteTab::Files) {
        blurTerminal();
        if (!sshPanelHostId_.empty() && sftpEntries_.empty() && !sftpBusy_) {
            loadSftpList(false);
        }
    } else {
        blurTerminal();
    }
    layout();
    layoutControls();
    updateChildVisibility();
    ensureRemoteConsole();
    if (remoteTab_ == RemoteTab::Terminal && terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::collapseRemoteWorkspace() {
    if (!remoteWorkspaceOpen_) return;
    closeTerminalHostMenu();
    if (terminalFocused_) {
        terminalFocused_ = false;
        ::DestroyCaret();
    }
    remoteWorkspaceOpen_ = false;
    remoteFullscreen_ = false;
    hot_ = Hit::None;
    down_ = Hit::None;
    activeTab_ = remotePreviousTab_ == Hit::Tab6 ? Hit::Tab0 : remotePreviousTab_;
    layout();
    layoutControls();
    updateChildVisibility();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::closeRemoteWorkspace() {
    closeTerminalHostMenu();
    cwdProbeCancel_.store(true);
    if (cwdWorker_.joinable()) cwdWorker_.join();
    cwdProbeRunning_.store(false);
    cwdProbeCancel_.store(false);
    ssh_.stopShell();
    sshShellActive_ = false;
    if (terminalWorker_.joinable()) terminalWorker_.join();
    terminalOpen_ = false;
    terminalFullscreen_ = false;
    terminal_ = nullptr;
    remoteWorkspaceOpen_ = false;
    remoteFullscreen_ = false;
    remoteTab_ = RemoteTab::Terminal;
    sshPanelHostId_.clear();
    sftpEntries_.clear();
    sftpSelection_.clear();
    sftpAnchorRow_ = -1;
    sftpHoverRow_ = -1;
    sftpScrollY_ = 0;
    if (comboSftpHost_ != nullptr) {
        sshComboUpdating_ = true;
        ::SendMessageW(comboSftpHost_, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        sshComboUpdating_ = false;
    }
    activeTab_ = remotePreviousTab_ == Hit::Tab6 ? Hit::Tab0 : remotePreviousTab_;
    layout();
    layoutControls();
    updateChildVisibility();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::setRemoteTab(RemoteTab tab) {
    if (!remoteWorkspaceOpen_) {
        openRemoteWorkspace(tab);
        return;
    }
    if (remoteTab_ == tab) return;
    remoteTab_ = tab;
    sftpSelection_.clear();
    sftpAnchorRow_ = -1;
    sftpHoverRow_ = -1;
    if (tab == RemoteTab::Terminal) {
        if (!terminalOpen_) {
            if (!sshPanelHostId_.empty()) {
                openTerminal(sshPanelHostId_);
            } else {
                openTerminal();
            }
        }
        focusTerminal();
    } else if (tab == RemoteTab::Files) {
        blurTerminal();
        if (!sshPanelHostId_.empty() && sftpEntries_.empty() && !sftpBusy_) {
            loadSftpList(false);
        }
    } else {
        blurTerminal();
    }
    layout();
    layoutControls();
    updateChildVisibility();
    ensureRemoteConsole();
    if (remoteTab_ == RemoteTab::Terminal && terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::syncRemoteWorkspaceToSession() {
    SessionRuntime* runtime = activeRuntime();
    const bool hasConsole = runtime != nullptr && runtime->remoteConsoleHasOutput &&
                            runtime->remoteConsole != nullptr;
    if (hasConsole) {
        if (!remoteWorkspaceOpen_ || remoteTab_ != RemoteTab::Execution) {
            openRemoteWorkspace(RemoteTab::Execution);
        } else {
            ensureRemoteConsole();
            if (runtime->remoteConsoleFollow) runtime->remoteConsole->scrollToBottom();
            ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
        }
        return;
    }
    if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Execution) {
        collapseRemoteWorkspace();
    }
}

void AppWindow::toggleRemoteFullscreen() {
    if (!remoteWorkspaceOpen_) return;
    remoteFullscreen_ = !remoteFullscreen_;
    terminalFullscreen_ = false;
    hot_ = Hit::None;
    layout();
    layoutControls();
    updateChildVisibility();
    if (remoteTab_ == RemoteTab::Terminal && terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    } else if (remoteTab_ == RemoteTab::Execution) {
        ensureRemoteConsole();
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}
void AppWindow::openPortForward(int localPort) {
    if (localPort <= 0) return;
    const std::wstring url =
        L"http://127.0.0.1:" + std::to_wstring(localPort);
    ::ShellExecuteW(hwnd_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void AppWindow::createPortForward() {
    std::string hostId = sshPanelHostId_;
    if (hostId.empty() && comboSftpHost_ != nullptr) {
        const int index = static_cast<int>(
            ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0));
        if (index >= 0 && index < static_cast<int>(settings_.sshHosts.size())) {
            hostId = settings_.sshHosts[static_cast<size_t>(index)].id;
        }
    }
    if (hostId.empty()) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    std::wstring remotePortText = L"3000";
    if (!platform::promptText(hwnd_, L"新建端口转发", L"远程端口",
                              remotePortText, remotePortText)) {
        return;
    }
    wchar_t* end = nullptr;
    const long remotePort = std::wcstol(remotePortText.c_str(), &end, 10);
    if (end == remotePortText.c_str() || *end != L'\0' || remotePort <= 0 ||
        remotePort > 65535) {
        showToast(L"远程端口无效");
        return;
    }
    std::wstring localPortText = L"0";
    if (!platform::promptText(hwnd_, L"新建端口转发",
                              L"本地端口（0 为自动分配）", localPortText,
                              localPortText)) {
        return;
    }
    end = nullptr;
    const long localPort = std::wcstol(localPortText.c_str(), &end, 10);
    if (end == localPortText.c_str() || *end != L'\0' || localPort < 0 ||
        localPort > 65535) {
        showToast(L"本地端口无效");
        return;
    }
    const HWND target = hwnd_;
    showToast(L"正在建立端口转发");
    std::thread([this, target, hostId, remotePort, localPort]() {
        std::string error;
        const std::string id = ssh_.startPortForward(
            hostId, "127.0.0.1", static_cast<int>(remotePort),
            static_cast<int>(localPort), error);
        auto* payload = new PortForwardPayload();
        if (id.empty()) {
            payload->ok = false;
            payload->error = std::move(error);
        } else {
            payload->ok = true;
            payload->localPort = static_cast<int>(localPort);
            for (const auto& item : ssh_.portForwards()) {
                if (item.id == id) {
                    payload->localPort = item.localPort;
                    break;
                }
            }
        }
        if (!::PostMessageW(target, kPortForwardMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void AppWindow::showPortForwardMenu() {
    std::string hostId = sshPanelHostId_;
    if (hostId.empty() && comboSftpHost_ != nullptr) {
        const int index = static_cast<int>(
            ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0));
        if (index >= 0 && index < static_cast<int>(settings_.sshHosts.size())) {
            hostId = settings_.sshHosts[static_cast<size_t>(index)].id;
        }
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    std::vector<agent::SshPortForwardInfo> forwards;
    for (const auto& item : ssh_.portForwards()) {
        if (hostId.empty() || item.hostId == hostId) forwards.push_back(item);
    }
    for (size_t i = 0; i < forwards.size(); ++i) {
        const auto& item = forwards[i];
        if (!item.active) continue;
        const std::wstring label =
            L"打开 127.0.0.1:" + std::to_wstring(item.localPort) + L"  ←  " +
            core::toWide(item.remoteHost) + L":" +
            std::to_wstring(item.remotePort);
        ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(i + 1),
                      label.c_str());
    }
    if (!forwards.empty()) ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 100, L"停止全部转发");
    ::AppendMenuW(menu, MF_STRING, 200, L"新建端口转发...");
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 200) {
        createPortForward();
    } else if (command == 100) {
        for (const auto& item : forwards) {
            std::string error;
            ssh_.stopPortForward(item.id, error);
        }
        showToast(L"已停止端口转发");
        ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
    } else if (command > 0 && command <= forwards.size()) {
        openPortForward(forwards[command - 1].localPort);
    }
}

void AppWindow::openTerminal(const std::string& hostId) {
    std::string target = hostId.empty() ? sshPanelHostId_ : hostId;
    const auto hostIt = std::find_if(
        settings_.sshHosts.begin(), settings_.sshHosts.end(),
        [&](const domain::SshHost& host) { return host.id == target; });
    if (hostIt == settings_.sshHosts.end()) target.clear();
    if (target != sshPanelHostId_) {
        cwdProbeCancel_.store(true);
        if (cwdWorker_.joinable()) cwdWorker_.join();
        cwdProbeRunning_.store(false);
        cwdProbeCancel_.store(false);
        sftpEntries_.clear();
        sftpSelection_.clear();
        sftpAnchorRow_ = -1;
        sftpHoverRow_ = -1;
        sftpScrollY_ = 0;
        sftpPath_.clear();
        if (edSftpPath_ != nullptr) {
            ::SetWindowTextW(edSftpPath_, L".");
        }
    }
    if (target.empty()) {
        if (terminalOpen_ && terminal_ != nullptr && sshPanelHostId_.empty()) {
            focusTerminal();
            return;
        }
        if (sshShellActive_) {
            ssh_.stopShell();
            sshShellActive_ = false;
        }
        if (terminalWorker_.joinable()) terminalWorker_.join();
        sshPanelHostId_.clear();
        terminalOpen_ = true;
        terminalFocused_ = true;
        terminalHasSelection_ = false;
        terminalSelecting_ = false;
        sshShellUtf8_.clear();
        layout();
        const D2D1_SIZE_F cell = terminalCellSize();
        const int columns = std::max(
            20, static_cast<int>((terminalScreen_.right - terminalScreen_.left) /
                                 cell.width));
        const int rows = std::max(
            5, static_cast<int>((terminalScreen_.bottom - terminalScreen_.top) /
                                cell.height));
        terminal_ = std::make_unique<TerminalBuffer>(columns, rows);
        terminal_->setPalette(theme_.terminal);
        terminal_->feed("未连接，请选择 SSH 主机。\r\n");
        updateChildVisibility();
        layoutControls();
        focusTerminal();
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    const domain::SshHost host = *hostIt;
    if (terminalOpen_ && target == sshPanelHostId_ && sshShellActive_) {
        focusTerminal();
        return;
    }
    if (sshShellActive_) {
        ssh_.stopShell();
        sshShellActive_ = false;
    }
    if (terminalWorker_.joinable()) terminalWorker_.join();
    sshPanelHostId_ = target;
    terminalOpen_ = true;
    terminalFocused_ = true;
    terminalHasSelection_ = false;
    terminalSelecting_ = false;
    sshShellUtf8_.clear();
    layout();
    const D2D1_SIZE_F cell = terminalCellSize();
    const int columns = std::max(
        20, static_cast<int>((terminalScreen_.right - terminalScreen_.left) / cell.width));
    const int rows = std::max(
        5, static_cast<int>((terminalScreen_.bottom - terminalScreen_.top) / cell.height));
    terminal_ = std::make_unique<TerminalBuffer>(columns, rows);
    terminal_->setPalette(theme_.terminal);
    terminal_->feed("正在连接 SSH...\r\n");
    updateChildVisibility();
    layoutControls();
    resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                   terminalScreen_.bottom - terminalScreen_.top);
    focusTerminal();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    const HWND targetWindow = hwnd_;
    terminalWorker_ = std::thread([this, targetWindow, host, columns, rows]() {
        const auto onData = [targetWindow](const std::string& chunk, bool stderrStream) {
            auto* payload = new SshOutputPayload{chunk, stderrStream};
            if (!::PostMessageW(targetWindow, kSshOutputMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        };
        std::string error;
        const bool ok = ssh_.startShell(host.id, columns, rows, onData, error);
        auto* payload = new SshShellStartedPayload{ok, std::move(error)};
        if (!::PostMessageW(targetWindow, kSshShellStartedMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::closeTerminal() {
    if (!terminalOpen_) return;
    closeTerminalHostMenu();
    cwdProbeCancel_.store(true);
    if (cwdWorker_.joinable()) cwdWorker_.join();
    cwdProbeRunning_.store(false);
    cwdProbeCancel_.store(false);
    if (sshShellActive_) {
        ssh_.stopShell();
        sshShellActive_ = false;
    }
    if (terminalWorker_.joinable()) terminalWorker_.join();
    sshPanelHostId_.clear();
    terminalFullscreen_ = false;
    terminalOpen_ = true;
    terminalFocused_ = true;
    terminalSelecting_ = false;
    terminalHasSelection_ = false;
    activeTab_ = Hit::Tab6;
    layout();
    const D2D1_SIZE_F cell = terminalCellSize();
    const int columns = std::max(
        20, static_cast<int>((terminalScreen_.right - terminalScreen_.left) / cell.width));
    const int rows = std::max(
        5, static_cast<int>((terminalScreen_.bottom - terminalScreen_.top) / cell.height));
    terminal_ = std::make_unique<TerminalBuffer>(columns, rows);
    terminal_->setPalette(theme_.terminal);
    terminal_->feed("未连接，请选择 SSH 主机。\r\n");
    updateChildVisibility();
    layoutControls();
    focusTerminal();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::toggleTerminalFullscreen() {
    if (!terminalOpen_) return;
    closeTerminalHostMenu();
    terminalFullscreen_ = !terminalFullscreen_;
    terminalFocused_ = true;
    layout();
    updateChildVisibility();
    layoutControls();
    resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                   terminalScreen_.bottom - terminalScreen_.top);
    focusTerminal();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::showTerminalHostMenu() {
    if (settings_.sshHosts.empty()) return;
    terminalHostMenuOpen_ = !terminalHostMenuOpen_;
    terminalHostMenuHot_ = -1;
    updateTerminalHostMenuLayout();
    ::InvalidateRect(hwnd_, &terminalPanel_, FALSE);
}

void AppWindow::updateTerminalHostMenuLayout() {
    terminalHostMenuItems_.clear();
    if (!terminalHostMenuOpen_ || settings_.sshHosts.empty() ||
        empty(terminalHost_)) {
        terminalHostMenu_ = RECT{};
        return;
    }
    const int pad = S(4);
    const int rowHeight = S(30);
    const int width =
        std::max(S(180), static_cast<int>(terminalHost_.right - terminalHost_.left));
    int left = terminalHost_.left;
    if (left + width > terminalPanel_.right - S(6)) {
        left = std::max(static_cast<int>(terminalPanel_.left) + S(6),
                        static_cast<int>(terminalPanel_.right) - S(6) - width);
    }
    const int height =
        std::min(static_cast<int>(terminalPanel_.bottom) - S(6) -
                     static_cast<int>(terminalHeader_.bottom),
                 static_cast<int>(settings_.sshHosts.size()) * rowHeight + pad * 2);
    int top = static_cast<int>(terminalHeader_.bottom) + S(4);
    if (top + height > static_cast<int>(terminalPanel_.bottom) - S(6)) {
        top = std::max(static_cast<int>(terminalPanel_.top) + S(6),
                       static_cast<int>(terminalPanel_.bottom) - S(6) - height);
    }
    terminalHostMenu_ = R(left, top, left + width, top + height);
    int y = top + pad;
    for (const auto& host : settings_.sshHosts) {
        if (y + rowHeight > terminalHostMenu_.bottom - pad) break;
        terminalHostMenuItems_.push_back(
            {R(left + pad, y, left + width - pad, y + rowHeight), host.id});
        y += rowHeight;
    }
}

int AppWindow::terminalHostMenuIndexAt(POINT point) const {
    if (!terminalHostMenuOpen_) return -1;
    for (size_t i = 0; i < terminalHostMenuItems_.size(); ++i) {
        if (inRect(terminalHostMenuItems_[i].first, point)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void AppWindow::closeTerminalHostMenu() {
    if (!terminalHostMenuOpen_) return;
    terminalHostMenuOpen_ = false;
    terminalHostMenuHot_ = -1;
    terminalHostMenuItems_.clear();
    terminalHostMenu_ = RECT{};
    ::InvalidateRect(hwnd_, &terminalPanel_, FALSE);
}

void AppWindow::switchTerminalHost(const std::string& hostId) {
    if (hostId.empty()) return;
    closeTerminalHostMenu();
    if (hostId == sshPanelHostId_ && sshShellActive_) {
        focusTerminal();
        return;
    }
    openTerminal(hostId);
}

void AppWindow::resizeTerminal(int width, int height) {
    if (!terminal_) return;
    const D2D1_SIZE_F cell = terminalCellSize();
    const int columns = std::max(20, static_cast<int>(width / cell.width));
    const int rows = std::max(5, static_cast<int>(height / cell.height));
    terminal_->setSize(columns, rows);
    if (sshShellActive_) {
        std::string error;
        ssh_.resizeShell(columns, rows, error);
    }
}

void AppWindow::sendTerminalInput(const std::string& bytes) {
    if (!sshShellActive_ || bytes.empty()) return;
    std::string error;
    if (!ssh_.writeShell(bytes, error)) {
        showToast(L"终端输入失败" + core::toWide(error));
    }
}

void AppWindow::paintTerminal(bool chrome) {
    const RECT surface = terminalFullscreen_ ? client_ : terminalPanel_;
    const TerminalPalette& palette = terminal_ != nullptr ? terminal_->palette()
                                                           : theme_.terminal;
    const auto color = [](uint32_t value) {
        return rgb((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF);
    };
    renderer_.fill(rectF(surface), color(palette.bg));
    if (!terminal_) return;
    if (chrome && !empty(terminalHeader_)) {
        renderer_.fill(rectF(terminalHeader_), theme_.surfaceAlt);
        renderer_.line(
            D2D1::Point2F(static_cast<float>(terminalHeader_.left),
                          static_cast<float>(terminalHeader_.bottom)),
            D2D1::Point2F(static_cast<float>(terminalHeader_.right),
                          static_cast<float>(terminalHeader_.bottom)),
            theme_.border, 1.0f);
    }
    const int columns = terminal_->columns();
    const int rows = terminal_->rows();
    const int width = terminalScreen_.right - terminalScreen_.left;
    const int height = terminalScreen_.bottom - terminalScreen_.top;
    if (columns <= 0 || rows <= 0 || width <= 0 || height <= 0) return;
    const D2D1_SIZE_F cell = terminalCellSize();
    const float cellWidth = cell.width;
    const float cellHeight = cell.height;
    renderer_.fill(rectF(terminalScreen_), color(palette.bg));
    int selStartCol = terminalSelStartCol_;
    int selStartRow = terminalSelStartRow_;
    int selEndCol = terminalSelEndCol_;
    int selEndRow = terminalSelEndRow_;
    if (selStartRow > selEndRow ||
        (selStartRow == selEndRow && selStartCol > selEndCol)) {
        std::swap(selStartCol, selEndCol);
        std::swap(selStartRow, selEndRow);
    }
    const auto isSelected = [&](int x, int y) {
        if (!terminalHasSelection_) return false;
        if (y < selStartRow || y > selEndRow) return false;
        if (y == selStartRow && x < selStartCol) return false;
        if (y == selEndRow && x > selEndCol) return false;
        return true;
    };
    for (int y = 0; y < rows; ++y) {
        std::wstring run;
        float runLeft = 0.0f;
        int runCells = 0;
        uint32_t runFg = 0;
        bool runBold = false;
        bool runUnderline = false;
        const auto flush = [&] {
            if (run.empty()) return;
            renderer_.text(run, static_cast<float>(S(12)), true,
                           rectF(runLeft, terminalScreen_.top + y * cellHeight,
                                 runLeft + runCells * cellWidth,
                                 terminalScreen_.top + (y + 1) * cellHeight),
                           color(runFg), HAlign::Left, VAlign::Middle, false,
                           runBold ? 700 : 400);
            run.clear();
            runCells = 0;
        };
        for (int x = 0; x < columns; ++x) {
            const TerminalCell& cell = terminal_->viewCell(x, y);
            const float left = terminalScreen_.left + x * cellWidth;
            const float top = terminalScreen_.top + y * cellHeight;
            uint32_t fg = cell.fg;
            uint32_t bg = cell.bg;
            if (cell.reverse) std::swap(fg, bg);
            if (bg != palette.bg) {
                renderer_.fill(rectF(left, top, left + cellWidth, top + cellHeight),
                               color(bg));
            }
            if (isSelected(x, y)) {
                D2D1_COLOR_F highlight = theme_.accent;
                highlight.a = 0.32f;
                renderer_.fill(rectF(left, top, left + cellWidth, top + cellHeight),
                               highlight);
            }
            if (cell.text.empty()) {
                flush();
                continue;
            }
            if (run.empty() || runFg != fg || runBold != cell.bold ||
                runUnderline != cell.underline) {
                flush();
                runLeft = left;
                runFg = fg;
                runBold = cell.bold;
                runUnderline = cell.underline;
            }
            run += cell.text;
            runCells += cell.wide ? 2 : 1;
        }
        flush();
    }
    if (terminal_->historySize() > 0) {
        const int history = terminal_->historySize();
        const int total = history + rows;
        const float trackTop = terminalScreen_.top + S(2);
        const float trackBottom = terminalScreen_.bottom - S(2);
        const float trackHeight = std::max(1.0f, trackBottom - trackTop);
        const float thumbHeight =
            std::max(static_cast<float>(S(18)), trackHeight * rows / total);
        const float maxThumb = std::max(0.0f, trackHeight - thumbHeight);
        const float ratio =
            history > 0 ? static_cast<float>(terminal_->scrollOffset()) / history : 0.0f;
        const float thumbTop = trackBottom - thumbHeight - maxThumb * ratio;
        renderer_.fillRound(
            rectF(terminalScreen_.right - S(7), trackTop, terminalScreen_.right - S(2),
                  trackBottom),
            static_cast<float>(S(2)), theme_.border);
        renderer_.fillRound(
            rectF(terminalScreen_.right - S(7), thumbTop, terminalScreen_.right - S(2),
                  thumbTop + thumbHeight),
            static_cast<float>(S(2)), theme_.subtext);
    }
    if (terminal_->cursorVisible() && terminal_->scrollOffset() == 0 &&
        (terminalFullscreen_ || remoteFullscreen_ || terminalFocused_)) {
        const float left = terminalScreen_.left + terminal_->cursorX() * cellWidth;
        const float top = terminalScreen_.top + terminal_->cursorY() * cellHeight;
        ::SetCaretPos(static_cast<int>(left), static_cast<int>(top));
        D2D1_COLOR_F cursor = color(palette.cursor);
        cursor.a = 0.55f;
        renderer_.fill(rectF(left, top, left + cellWidth, top + cellHeight), cursor);
    }
    if (chrome) {
    std::wstring hostLabel = L"SSH · 未选择主机";
    for (const auto& host : settings_.sshHosts) {
        if (host.id == sshPanelHostId_) {
            hostLabel = L"SSH · " +
                        core::toWide(host.name.empty() ? host.host : host.name);
            break;
        }
    }
    if (terminal_->scrollOffset() > 0) {
        hostLabel += L" · 回滚 " +
                     std::to_wstring(terminal_->scrollOffset()) + L" ";
    }
    drawTextIn(hostLabel, 11, false, terminalHost_, theme_.subtext,
               HAlign::Left, VAlign::Middle, false, 600);
    RECT hostArrow = terminalHost_;
    hostArrow.left = hostArrow.right - S(14);
    drawTextIn(L"\u25BE", 8, false, hostArrow, theme_.faint,
               HAlign::Center, VAlign::Middle);
    const auto drawTerminalButton = [&](const RECT& box, const wchar_t* label,
                                        bool danger) {
        const bool hot = hot_ == (danger ? Hit::TerminalClose
                                         : Hit::TerminalFullscreen);
        renderer_.fillRound(rectF(box), static_cast<float>(S(6)),
                            hot ? (danger ? theme_.dangerSoft : theme_.hover)
                                : theme_.surfaceAlt);
        drawTextIn(label, 10, false, box,
                   danger && hot ? theme_.danger : theme_.text, HAlign::Center,
                   VAlign::Middle, false, 500);
    };
    drawTerminalButton(terminalFullscreenButton_,
                       terminalFullscreen_ ? L"退出全" : L"全屏", false);
    drawTerminalButton(terminalClose_, L"×", true);
    if (terminalHostMenuOpen_ && !empty(terminalHostMenu_)) {
        RECT shadow = terminalHostMenu_;
        ::OffsetRect(&shadow, S(2), S(3));
        renderer_.fillRound(rectF(shadow), static_cast<float>(S(6)),
                            theme_.overlay);
        renderer_.fillRound(rectF(terminalHostMenu_), static_cast<float>(S(6)),
                            theme_.surface);
        renderer_.strokeRound(rectF(terminalHostMenu_), static_cast<float>(S(6)),
                              theme_.border, 1.0f);
        for (size_t i = 0; i < terminalHostMenuItems_.size(); ++i) {
            const auto& [row, hostId] = terminalHostMenuItems_[i];
            if (static_cast<int>(i) == terminalHostMenuHot_) {
                renderer_.fillRound(rectF(row), static_cast<float>(S(5)),
                                    theme_.hover);
            }
            std::wstring label;
            for (const auto& host : settings_.sshHosts) {
                if (host.id == hostId) {
                    label = core::toWide(host.name.empty() ? host.host : host.name);
                    break;
                }
            }
            RECT text = row;
            text.left += S(26);
            text.right -= S(10);
            drawTextIn(label, 10, false, text, theme_.text, HAlign::Left,
                       VAlign::Middle, false, 500);
            if (hostId == sshPanelHostId_) {
                RECT check = row;
                check.left += S(8);
                check.right = check.left + S(14);
                drawTextIn(L"\u2713", 10, false, check, theme_.accent,
                           HAlign::Center, VAlign::Middle, false, 700);
            }
        }
    }
    }
}

void AppWindow::terminalCellAt(POINT point, int& column, int& row) const {
    const D2D1_SIZE_F cell = const_cast<AppWindow*>(this)->terminalCellSize();
    const float x = static_cast<float>(point.x - terminalScreen_.left) / cell.width;
    const float y = static_cast<float>(point.y - terminalScreen_.top) / cell.height;
    column = std::clamp(static_cast<int>(x), 0, std::max(0, terminal_->columns() - 1));
    row = std::clamp(static_cast<int>(y), 0, std::max(0, terminal_->rows() - 1));
}

void AppWindow::updateTerminalSelection(POINT point, bool start) {
    if (!terminal_) return;
    int column = 0;
    int row = 0;
    terminalCellAt(point, column, row);
    if (start) {
        terminalSelStartCol_ = column;
        terminalSelStartRow_ = row;
        terminalSelEndCol_ = column;
        terminalSelEndRow_ = row;
        terminalHasSelection_ = false;
        terminalSelecting_ = true;
    } else {
        terminalSelEndCol_ = column;
        terminalSelEndRow_ = row;
        terminalHasSelection_ =
            row != terminalSelStartRow_ || column != terminalSelStartCol_;
    }
    ::InvalidateRect(hwnd_, &terminalScreen_, FALSE);
}

std::wstring AppWindow::terminalSelectedText() const {
    if (!terminal_ || !terminalHasSelection_) return {};
    int startCol = terminalSelStartCol_;
    int startRow = terminalSelStartRow_;
    int endCol = terminalSelEndCol_;
    int endRow = terminalSelEndRow_;
    if (startRow > endRow || (startRow == endRow && startCol > endCol)) {
        std::swap(startCol, endCol);
        std::swap(startRow, endRow);
    }
    std::wstring result;
    for (int y = startRow; y <= endRow; ++y) {
        std::wstring line;
        const int first = y == startRow ? startCol : 0;
        const int last = y == endRow ? endCol : terminal_->columns() - 1;
        for (int x = first; x <= last; ++x) {
            const auto& cell = terminal_->viewCell(x, y);
            if (!cell.text.empty()) line += cell.text;
        }
        while (!line.empty() && line.back() == L' ') line.pop_back();
        if (y > startRow) result += L"\r\n";
        result += line;
    }
    return result;
}

void AppWindow::copyTerminalSelection() {
    if (!terminal_) return;
    std::wstring text = terminalSelectedText();
    if (text.empty()) {
        for (int y = 0; y < terminal_->rows(); ++y) {
            std::wstring line;
            for (int x = 0; x < terminal_->columns(); ++x) {
                const auto& cell = terminal_->viewCell(x, y);
                if (!cell.text.empty()) line += cell.text;
            }
            while (!line.empty() && line.back() == L' ') line.pop_back();
            if (y > 0) text += L"\r\n";
            text += line;
        }
    }
    copyTextToClipboard(text);
    showToast(L"已复制终端内");
}

void AppWindow::scrollTerminal(int lines) {
    if (!terminal_) return;
    terminal_->scrollView(lines);
    terminalHasSelection_ = false;
    ::InvalidateRect(hwnd_, &terminalScreen_, FALSE);
}

void AppWindow::toggleSshMode() {
    if (sshRunning_.load()) {
        showToast(L"请先停止当前命令");
        return;
    }
    if (sshShellActive_) {
        ssh_.stopShell();
        sshShellActive_ = false;
    }
    sshShellMode_ = !sshShellMode_;
    showToast(sshShellMode_ ? L"已切换到持久 Shell" : L"已切换到命令模式");
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::sendSshShellInput() {
    if (edSshCommand_ == nullptr) return;
    const int index = static_cast<int>(
        comboSshPanelHost_ != nullptr ? ::SendMessageW(comboSshPanelHost_, CB_GETCURSEL, 0, 0)
                                      : -1);
    if (index < 0 || index >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先在设置中配置 SSH 主机");
        return;
    }
    const std::wstring command = trimWhitespace([this] {
        const int length = ::GetWindowTextLengthW(edSshCommand_);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edSshCommand_, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    }());
    if (command.empty()) return;
    const domain::SshHost host = settings_.sshHosts[static_cast<size_t>(index)];
    if (!sshShellActive_) {
        std::string startError;
        const HWND target = hwnd_;
        const auto onData = [target](const std::string& chunk, bool stderrStream) {
            auto* payload = new SshOutputPayload{chunk, stderrStream};
            if (!::PostMessageW(target, kSshOutputMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        };
        if (!ssh_.startShell(host.id, 100, 30, onData, startError)) {
            showToast(L"无法启动 SSH Shell" + core::toWide(startError));
            return;
        }
        sshShellActive_ = true;
        sshShellUtf8_.clear();
        sshShellAnsiState_ = 0;
        appendSshOutput(L"[Shell 已连接，cd / 环境变量会持续保留]\r\n");
    }
    std::string writeError;
    if (!ssh_.writeShell(core::toUtf8(command) + "\r", writeError)) {
        sshShellActive_ = false;
        showToast(L"Shell 写入失败" + core::toWide(writeError));
        return;
    }
    ::SetWindowTextW(edSshCommand_, L"");
    auto& history = sshHistory_[host.id];
    history.push_back(command);
    if (history.size() > 100) history.erase(history.begin());
    sshHistoryPos_ = history.size();
}

void AppWindow::runSshCommand() {
    if (sshShellMode_) {
        sendSshShellInput();
        return;
    }
    if (sshRunning_.load()) {
        showToast(L"SSH 命令正在运行");
        return;
    }
    if (edSshCommand_ == nullptr) return;
    const int index = static_cast<int>(
        comboSshPanelHost_ != nullptr ? ::SendMessageW(comboSshPanelHost_, CB_GETCURSEL, 0, 0)
                                      : -1);
    if (index < 0 || index >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先在设置中配置 SSH 主机");
        return;
    }
    const std::wstring command = trimWhitespace([this] {
        const int length = ::GetWindowTextLengthW(edSshCommand_);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edSshCommand_, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    }());
    if (command.empty()) return;
    const domain::SshHost host = settings_.sshHosts[static_cast<size_t>(index)];
    if (sshWorker_.joinable()) sshWorker_.join();
    sshCancel_.store(false);
    sshRunning_.store(true);
    if (edSshCommand_ != nullptr) ::SetWindowTextW(edSshCommand_, L"");
    appendSshOutput(L"\r\n$ " + command + L"\r\n");
    auto& history = sshHistory_[host.id];
    history.push_back(command);
    if (history.size() > 100) history.erase(history.begin());
    sshHistoryPos_ = history.size();
    const HWND target = hwnd_;
    const std::string hostId = host.id;
    sshWorker_ = std::thread([this, target, hostId, command] {
        const auto onData = [target](const std::string& chunk, bool stderrStream) {
            auto* payload = new SshOutputPayload{chunk, stderrStream};
            if (!::PostMessageW(target, kSshOutputMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        };
        std::string output;
        std::string error;
        int exitCode = -1;
        const bool ok = ssh_.exec(hostId, core::toUtf8(command), 600, sshCancel_, onData,
                                  output, exitCode, error);
        auto* payload = new SshDonePayload{ok, exitCode, error};
        if (!::PostMessageW(target, kSshDoneMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::stopSshCommand() {
    if (sshShellMode_) {
        ssh_.stopShell();
        sshShellActive_ = false;
        appendSshOutput(L"[Shell 已断开]\r\n");
        showToast(L"SSH Shell 已断开");
        ::InvalidateRect(hwnd_, &inspector_, FALSE);
        return;
    }
    if (!sshRunning_.load()) return;
    sshCancel_.store(true);
    showToast(L"正在停止 SSH 命令");
}

void AppWindow::clearSshOutput() {
    sshOutputText_.clear();
    if (edSshOutput_ != nullptr) ::SetWindowTextW(edSshOutput_, L"");
}

void AppWindow::appendSshOutput(const std::wstring& text) {
    if (text.empty()) return;
    sshOutputText_ += text;
    constexpr size_t kLimit = 2u * 1024u * 1024u;
    if (sshOutputText_.size() > kLimit) {
        sshOutputText_.erase(0, sshOutputText_.size() - kLimit);
    }
    if (edSshOutput_ == nullptr) return;
    sshComboUpdating_ = true;
    ::SetWindowTextW(edSshOutput_, sshOutputText_.c_str());
    sshComboUpdating_ = false;
    const int length = ::GetWindowTextLengthW(edSshOutput_);
    ::SendMessageW(edSshOutput_, EM_SETSEL, static_cast<WPARAM>(length),
                   static_cast<LPARAM>(length));
    ::SendMessageW(edSshOutput_, EM_SCROLLCARET, 0, 0);
}

void AppWindow::appendShellChunk(const std::string& chunk) {
    std::string clean;
    clean.reserve(chunk.size());
    for (const char byte : chunk) {
        const unsigned char c = static_cast<unsigned char>(byte);
        switch (sshShellAnsiState_) {
            case 1:
                if (c == '[') {
                    sshShellAnsiState_ = 2;
                } else if (c == ']') {
                    sshShellAnsiState_ = 3;
                } else if (c == '(' || c == ')' || c == '*' || c == '+') {
                    sshShellAnsiState_ = 4;
                } else if (c == 'P' || c == '^' || c == '_') {
                    sshShellAnsiState_ = 3;
                } else {
                    sshShellAnsiState_ = 0;
                }
                continue;
            case 2:
                if (c >= 0x40 && c <= 0x7e) sshShellAnsiState_ = 0;
                continue;
            case 3:
                if (c == 0x07) sshShellAnsiState_ = 0;
                else if (c == 0x1b) sshShellAnsiState_ = 5;
                continue;
            case 4:
                sshShellAnsiState_ = 0;
                continue;
            case 5:
                sshShellAnsiState_ = c == '\\' || c == 0x07 ? 0 : 3;
                continue;
            default:
                break;
        }
        if (c == 0x1b) {
            sshShellAnsiState_ = 1;
        } else if (c == '\r') {
            continue;
        } else if (c == '\n' || c == '\t' || (c >= 0x20 && c != 0x7f)) {
            clean.push_back(byte);
        }
    }
    if (!clean.empty()) appendShellText(clean);
}

void AppWindow::appendShellText(const std::string& bytes) {
    sshShellUtf8_ += bytes;
    std::wstring text;
    size_t index = 0;
    while (index < sshShellUtf8_.size()) {
        const unsigned char lead =
            static_cast<unsigned char>(sshShellUtf8_[index]);
        if (lead < 0x80) {
            text.push_back(static_cast<wchar_t>(lead));
            ++index;
            continue;
        }
        int need = 0;
        if ((lead & 0xE0) == 0xC0) need = 2;
        else if ((lead & 0xF0) == 0xE0) need = 3;
        else if ((lead & 0xF8) == 0xF0) need = 4;
        if (need == 0) {
            text.push_back(0xFFFD);
            ++index;
            continue;
        }
        if (index + static_cast<size_t>(need) > sshShellUtf8_.size()) break;
        uint32_t code = lead & (need == 2 ? 0x1F : need == 3 ? 0x0F : 0x07);
        bool valid = true;
        for (int i = 1; i < need; ++i) {
            const unsigned char c =
                static_cast<unsigned char>(sshShellUtf8_[index + static_cast<size_t>(i)]);
            if ((c & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            code = (code << 6) | (c & 0x3F);
        }
        if (!valid || (need == 2 && code < 0x80) ||
            (need == 3 && code < 0x800) ||
            (need == 4 && code < 0x10000) || code > 0x10FFFF ||
            (code >= 0xD800 && code <= 0xDFFF)) {
            text.push_back(0xFFFD);
            ++index;
            continue;
        }
        if (code <= 0xFFFF) {
            text.push_back(static_cast<wchar_t>(code));
        } else {
            code -= 0x10000;
            text.push_back(static_cast<wchar_t>(0xD800 + (code >> 10)));
            text.push_back(static_cast<wchar_t>(0xDC00 + (code & 0x3FF)));
        }
        index += static_cast<size_t>(need);
    }
    sshShellUtf8_.erase(0, index);
    if (!text.empty()) appendSshOutput(text);
}

void AppWindow::onSshOutput(LPARAM lParam) {
    std::unique_ptr<SshOutputPayload> payload(
        reinterpret_cast<SshOutputPayload*>(lParam));
    if (!payload) return;
    if (terminalOpen_ && terminal_) {
        terminal_->feed(payload->text);
        ::InvalidateRect(hwnd_, &terminalScreen_, FALSE);
        return;
    }
    appendShellChunk(payload->text);
}

void AppWindow::onSshDone(LPARAM lParam) {
    std::unique_ptr<SshDonePayload> payload(reinterpret_cast<SshDonePayload*>(lParam));
    sshRunning_.store(false);
    if (sshWorker_.joinable()) sshWorker_.join();
    if (!payload) return;
    if (!payload->error.empty()) {
        appendSshOutput(L"\r\n[" + core::toWide(payload->error) + L"]\r\n");
        showToast(L"SSH 命令失败" + core::toWide(payload->error));
    } else {
        appendSshOutput(L"\r\n[exit " + std::to_wstring(payload->exitCode) + L"]\r\n");
    }
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::onSshTest(LPARAM lParam) {
    std::unique_ptr<SshTestPayload> payload(reinterpret_cast<SshTestPayload*>(lParam));
    sshTestPending_ = false;
    if (!payload) return;
    if (payload->trust) {
        if (payload->result.connected) {
            sshTestFingerprint_.clear();
            sshTestHostId_.clear();
            showToast(L"主机指纹已保");
        } else {
            showToast(L"保存指纹失败" + core::toWide(payload->result.error));
        }
        return;
    }
        sshTestFingerprint_ = payload->result.fingerprint;
        sshTestHostId_ = payload->hostId;
        if (!payload->trust) {
            for (auto& host : settings_.sshHosts) {
                if (host.id != payload->hostId) continue;
                if (host.keyboardCache != payload->keyboardCache) {
                    host.keyboardCache = payload->keyboardCache;
                    ssh_.setKeyboardCache(host.id, host.keyboardCache);
                    controller_->saveSettings(settings_);
                }
                break;
            }
        }
    if (payload->result.connected && payload->result.authenticated &&
        payload->result.hostKnown) {
        showToast(L"SSH 连接成功，主机指纹已校验");
    } else if (payload->result.connected && payload->result.authenticated) {
        showToast(L"认证成功，但主机指纹未保存：" +
                  core::toWide(payload->result.fingerprint));
    } else if (payload->result.hostMismatch) {
        showToast(L"主机指纹不匹配，已拒绝连");
    } else {
        showToast(L"SSH 测试失败" + core::toWide(payload->result.error));
    }
}

void AppWindow::onPortForwardStarted(LPARAM lParam) {
    std::unique_ptr<PortForwardPayload> payload(
        reinterpret_cast<PortForwardPayload*>(lParam));
    if (!payload) return;
    if (!payload->ok) {
        showToast(L"端口转发失败：" + core::toWide(payload->error));
        return;
    }
    showToast(L"端口转发已启动：127.0.0.1:" +
              std::to_wstring(payload->localPort));
    openPortForward(payload->localPort);
    ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
}

void AppWindow::sshHistory(bool backward) {
    auto it = sshHistory_.find(sshPanelHostId_);
    if (it == sshHistory_.end() || it->second.empty() || edSshCommand_ == nullptr) return;
    auto& history = it->second;
    if (backward) {
        if (sshHistoryPos_ > 0) --sshHistoryPos_;
    } else if (sshHistoryPos_ < history.size()) {
        ++sshHistoryPos_;
    }
    const std::wstring text =
        sshHistoryPos_ < history.size() ? history[sshHistoryPos_] : std::wstring();
    ::SetWindowTextW(edSshCommand_, text.c_str());
    const int length = static_cast<int>(text.size());
    ::SendMessageW(edSshCommand_, EM_SETSEL, static_cast<WPARAM>(length),
                   static_cast<LPARAM>(length));
}

void AppWindow::loadConnectionState() {
    if (settings_.providers.empty()) {
        storage::ProviderProfile provider;
        provider.id = "default";
        provider.name = settings_.connection.name.empty() ||
                                settings_.connection.name == "default"
                            ? "默认供应"
                            : settings_.connection.name;
        provider.baseUrl = settings_.connection.baseUrl;
        provider.model = settings_.connection.model;
        provider.apiFormat = settings_.connection.apiFormat;
        provider.reasoningLevel = settings_.connection.reasoningLevel;
        provider.contextWindow = settings_.connection.contextWindow;
        settings_.providers.push_back(std::move(provider));
        settings_.activeProvider = "default";
    }
    if (activeProviderIndex() < 0) {
        settings_.activeProvider = settings_.providers.front().id;
    }
    const int index = activeProviderIndex();
    if (index >= 0) {
        const auto& provider = settings_.providers[static_cast<size_t>(index)];
        settings_.activeProvider = provider.id;
        settings_.connection.name = provider.name;
        settings_.connection.baseUrl = provider.baseUrl;
        settings_.connection.model = provider.model;
        settings_.connection.apiFormat = provider.apiFormat;
        settings_.connection.reasoningLevel = provider.reasoningLevel;
        settings_.connection.contextWindow = provider.contextWindow;
        apiKey_ = secrets_.load(providerSecretName(provider.id));
    }
    applyProviderModelOverrides();
}

domain::Connection AppWindow::currentConnection() const {
    domain::Connection connection;
    connection.baseUrl = settings_.connection.baseUrl;
    connection.apiKey = apiKey_;
    connection.model = settings_.connection.model;
    connection.apiFormat = settings_.connection.apiFormat;
    connection.reasoningLevel = settings_.connection.reasoningLevel;
    connection.contextWindow = settings_.connection.contextWindow;
    return connection;
}

std::wstring AppWindow::modelDisplayName() const {
    if (settings_.connection.model.empty()) return L"未连接模";
    return shortened(providerDisplayName() + L" · " +
                         core::toWide(settings_.connection.model),
                     22);
}

void AppWindow::updateContextUsage() {
    domain::ModelInfo info =
        domain::ModelRegistry::instance().resolve(settings_.connection.model);
    if (settings_.connection.contextWindow > 0) {
        info.contextWindow = settings_.connection.contextWindow;
    }
    domain::ContextUsage usage;
    usage.tokens = messageTokens_;
    usage.window = std::max<int64_t>(1, info.contextWindow);
    const domain::Persona* persona = activePersona();
    int64_t promptTokens = 0;
    if (persona != nullptr) {
        promptTokens += domain::estimateTextTokens(
            application::PromptBuilder::personaPrompt(*persona));
    }
    promptTokens += domain::estimateTextTokens(memory_.prompt());
    promptTokens += domain::estimateTextTokens(skills_.prompt());
    promptTokens += domain::estimateMessages(
        std::vector<domain::Message>{},
        agent::schemasForPolicy(persona == nullptr ? domain::PersonaToolPolicy{}
                                                  : persona->toolPolicy));
    usage.tokens += promptTokens;
    usage.percent = static_cast<int>(
        std::min<int64_t>(100, usage.tokens * 100 / std::max<int64_t>(1, usage.window)));
    contextTokens_ = usage.tokens;
    contextWindow_ = usage.window;
    contextPercent_ = usage.percent;
}

void AppWindow::layoutControls() {
    if (edComposer_ != nullptr) {
        RECT edit{};
        edit.left = composerField_.left + S(14);
        edit.right = composerField_.right - S(14);
        edit.top = composerField_.top + S(8);
        edit.bottom = composerField_.bottom - S(38);
        ::SetWindowPos(edComposer_, nullptr, edit.left, edit.top, edit.right - edit.left,
                       edit.bottom - edit.top, SWP_NOZORDER | SWP_NOACTIVATE);
        RECT format{};
        ::SendMessageW(edComposer_, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&format));
        RECT client{};
        ::GetClientRect(edComposer_, &client);
        const int topInset = S(2);
        const int bottomInset = S(2);
        LONG wantedBottom = client.bottom - bottomInset;
        if (wantedBottom < topInset + S(20)) wantedBottom = topInset + S(20);
        if (format.top != topInset || format.bottom != wantedBottom) {
            format.top = topInset;
            format.bottom = wantedBottom;
            ::SendMessageW(edComposer_, EM_SETRECT, 0,
                            reinterpret_cast<LPARAM>(&format));
        }
    }
    int lineHeight = S(20);
    if (editFont_ != nullptr) {
        HDC screen = ::GetDC(nullptr);
        if (screen != nullptr) {
            HGDIOBJ previous = ::SelectObject(screen, editFont_);
            TEXTMETRICW metrics{};
            if (::GetTextMetricsW(screen, &metrics)) lineHeight = metrics.tmHeight;
            if (previous != nullptr) ::SelectObject(screen, previous);
            ::ReleaseDC(nullptr, screen);
        }
    }
    const auto place = [&](HWND edit, const RECT& field) {
        if (edit == nullptr) return;
        RECT target = field;
        ::InflateRect(&target, -2, -2);
        const LONG style = ::GetWindowLongW(edit, GWL_STYLE);
        if ((style & ES_MULTILINE) == 0) {
            const int height = std::min(static_cast<int>(target.bottom - target.top),
                                        lineHeight + S(2));
            target.top += ((target.bottom - target.top) - height) / 2;
            target.bottom = target.top + height;
        }
        ::SetWindowPos(edit, nullptr, target.left, target.top, target.right - target.left,
                       target.bottom - target.top, SWP_NOZORDER | SWP_NOACTIVATE);
    };
    const auto placeCombo = [&](HWND combo, const RECT& field) {
        if (combo == nullptr) return;
        RECT target = field;
        ::InflateRect(&target, -2, -2);
        ::SetWindowPos(combo, nullptr, target.left, target.top, target.right - target.left,
                       target.bottom - target.top + S(180), SWP_NOZORDER | SWP_NOACTIVATE);
    };
    const auto placeList = [&](HWND list, const RECT& field) {
        if (list == nullptr) return;
        RECT target = field;
        ::InflateRect(&target, -2, -2);
        ::SetWindowPos(list, nullptr, target.left, target.top, target.right - target.left,
                       target.bottom - target.top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
    };
    place(edBase_, settingsBase_);
    place(edModel_, settingsModel_);
    placeCombo(comboProvider_, settingsProvider_);
    place(edProviderName_, settingsProviderName_);
    placeCombo(comboFormat_, settingsFormat_);
    placeCombo(comboReasoning_, settingsReasoning_);
    placeCombo(comboModelReasoning_, settingsModelReasoning_);
    place(edContext_, settingsContext_);
    place(edKey_, settingsKey_);
    placeCombo(comboPersona_, settingsPersonaCombo_);
    place(edPersonaName_, settingsPersonaName_);
    place(edPersonaTagline_, settingsPersonaTagline_);
    place(edPersonaAvatar_, settingsPersonaAvatar_);
    place(edPersonaColor_, settingsPersonaColor_);
    place(edPersonaGreeting_, settingsPersonaGreeting_);
    place(edPersonaPlanTools_, settingsPersonaPlanTools_);
    placeList(chkPersonaStream_, settingsPersonaStream_);
    placeList(chkPersonaSubagents_, settingsPersonaSubagents_);
    place(edPersonaTools_, settingsPersonaTools_);
    place(edPersonaSkills_, settingsPersonaSkills_);
    place(edPersonaMcp_, settingsPersonaMcp_);
    place(edPersonaPrompt_, settingsPersonaPrompt_);
    place(edPersonaRules_, settingsPersonaRules_);
    place(edTools_, settingsTools_);
    place(edSubagentJson_, settingsSubagentEditor_);
    placeList(listSubagentProfiles_, settingsSubagentProfiles_);
    placeList(chkSubagentAuto_, settingsSubagentCheckAuto_);
    placeList(chkSubagentHttp_, settingsSubagentCheckHttp_);
    placeList(chkSubagentSsh_, settingsSubagentCheckSsh_);
    placeList(chkSubagentApprove_, settingsSubagentCheckApprove_);
    placeList(chkSubagentWait_, settingsSubagentCheckWait_);
    placeList(chkSubagentPersist_, settingsSubagentCheckPersist_);
    placeList(chkSubagentProfileEnabled_, settingsSubagentProfileCheckEnabled_);
    placeList(chkSubagentProfileAuto_, settingsSubagentProfileCheckAuto_);
    placeList(chkSubagentProfileMenu_, settingsSubagentProfileCheckMenu_);
    place(edSubagentMaxConcurrent_, settingsSubagentMaxConcurrent_);
    place(edSubagentQueue_, settingsSubagentQueue_);
    place(edSubagentTimeout_, settingsSubagentTimeout_);
    place(edSubagentMaxSteps_, settingsSubagentMaxSteps_);
    place(edSubagentMaxFanout_, settingsSubagentMaxFanout_);
    placeCombo(comboSubagentContext_, settingsSubagentContext_);
    place(edSubagentProfileName_, settingsSubagentProfileName_);
    place(edSubagentProfileModel_, settingsSubagentProfileModel_);
    place(edSubagentProfileTimeout_, settingsSubagentProfileTimeout_);
    place(edSubagentProfileSteps_, settingsSubagentProfileSteps_);
    place(edSubagentProfilePrompt_, settingsSubagentProfilePrompt_);
    place(edToolList_, settingsTab_ == 3 ? settingsSkillDetail_ : settingsToolDetailBody_);
    place(edToolPreview_, settingsToolDetailBody_);
    placeCombo(comboPluginMode_, settingsPluginMode_);
    place(edPluginName_, settingsPluginName_);
    place(edPluginDescription_, settingsPluginDescription_);
    place(edPluginTimeout_, settingsPluginTimeout_);
    place(edPluginExec_, settingsPluginExec_);
    place(edPluginCommand_, settingsPluginCommand_);
    place(edPluginWorkingDir_, settingsPluginWorkingDir_);
    place(edPluginParams_, settingsPluginParams_);
    placeList(listTools_, settingsToolListBody_);
    placeList(listMcp_, settingsMcpList_);
    placeCombo(comboMcpEnabled_, settingsMcpEnabled_);
    place(edMcpName_, settingsMcpName_);
    place(edMcpCommand_, settingsMcpCommand_);
    place(edMcpArgs_, settingsMcpArgs_);
    place(edMcpEnv_, settingsMcpEnv_);
    place(edMcpCwd_, settingsMcpCwd_);
    placeCombo(comboMcpTransport_, settingsMcpTransport_);
    place(edMcpUrl_, settingsMcpUrl_);
    place(edMcpHeaders_, settingsMcpHeaders_);
    placeList(listMcpTools_, settingsMcpToolList_);
    place(edMcpToolDetail_, settingsMcpToolDetail_);
    place(edMemory_, settingsTools_);
    place(edSchedule_, scheduleJsonView_ ? settingsTools_ : settingsScheduleDetail_);
    placeList(listSchedules_, settingsScheduleList_);
    place(edScheduleTitle_, settingsScheduleTitle_);
    place(edSchedulePrompt_, settingsSchedulePrompt_);
    placeCombo(comboScheduleType_, settingsScheduleType_);
    place(edScheduleWhen_, settingsScheduleWhen_);
    place(edScheduleTools_, settingsScheduleTools_);
    placeCombo(comboScheduleApproval_, settingsScheduleApproval_);
    place(edLog_, settingsTools_);
    placeList(listModels_, settingsModelListBody_);
    place(edModelContext_, settingsModelContext_);
    place(edModelMaxOutput_, settingsModelMaxOutput_);
    placeCombo(comboSshHost_, settingsSshHost_);
    place(edSshName_, settingsSshName_);
    place(edSshHost_, settingsSshHostField_);
    place(edSshPort_, settingsSshPort_);
    place(edSshUser_, settingsSshUser_);
    placeCombo(comboSSHAuth_, settingsSshAuth_);
    place(edSshPassword_, settingsSshPassword_);
    place(edSshKeyPath_, settingsSshKey_);
    place(edSshPassphrase_, settingsSshPassphrase_);
    place(edSshJump_, settingsSshJump_);
    placeList(chkSshAgent_, settingsSshAgent_);
    placeList(chkSshRemember_, settingsSshRemember_);
    placeCombo(comboSshStrict_, settingsSshStrict_);
    placeCombo(comboSshPanelHost_, sshHost_);
    place(edSshOutput_, sshOutput_);
    place(edSshCommand_, sshCommand_);
    placeCombo(comboSftpHost_, sftpHost_);
    place(edSftpPath_, sftpPathField_);
    placeList(listSftp_, sftpList_);
    positionModelCellEditors();
}

void AppWindow::updateChildVisibility() {
    if (terminalFullscreen_) {
        const HWND controls[] = {edBase_,         edModel_,        listModels_,
                                 edModelContext_, edModelMaxOutput_, edProviderName_,
                                 comboProvider_,  comboPersona_,
                                 edPersonaName_,  edPersonaTagline_, edPersonaAvatar_,
                                 edPersonaColor_, edPersonaGreeting_, edPersonaPlanTools_,
                                 chkPersonaStream_, chkPersonaSubagents_, edPersonaTools_,
                                 edPersonaSkills_, edPersonaMcp_,
                                 edPersonaPrompt_, edPersonaRules_,
                                 comboFormat_,    comboReasoning_, comboModelReasoning_,
                                 edContext_,      edKey_,          edTools_,
                                 edToolList_,     edMemory_,       edSchedule_, edLog_,
                                 edComposer_,     edSidebarSearch_, listMcp_,
                                 comboMcpEnabled_, edMcpName_, edMcpCommand_,
                                 edMcpArgs_, edMcpEnv_, edMcpCwd_,
                                 comboSshHost_,   edSshName_,      edSshHost_,
                                 edSshPort_,      edSshUser_,      comboSSHAuth_,
                                 edSshPassword_,  edSshKeyPath_,   edSshPassphrase_,
                                 comboSshStrict_, comboSshPanelHost_, edSshOutput_,
                                 edSshCommand_,   comboSftpHost_,  edSftpPath_,
                                 listSftp_,       listTools_,      listSchedules_,
                                 edScheduleTitle_, edSchedulePrompt_, edScheduleWhen_,
                                 edScheduleTools_, comboScheduleType_,
                                 comboScheduleApproval_};
        for (HWND control : controls) {
            if (control != nullptr) ::ShowWindow(control, SW_HIDE);
        }
        return;
    }
    if (edComposer_ != nullptr) {
        ::ShowWindow(edComposer_,
                     (!settingsOpen_ && !closePrompt_ && !approvalOpen_ &&
                      !imageViewerOpen_ && !remoteFullscreen_)
                         ? SW_SHOW
                         : SW_HIDE);
    }
    if (edSidebarSearch_ != nullptr) {
        ::ShowWindow(edSidebarSearch_, SW_HIDE);
    }
    const bool showPersona = settingsOpen_ && !approvalOpen_ && settingsTab_ == 0;
    const bool showConnection = settingsOpen_ && !approvalOpen_ && settingsTab_ == 1;
    const bool showTools = settingsOpen_ && !approvalOpen_ && settingsTab_ == 2;
    const bool showSubagent = settingsOpen_ && !approvalOpen_ && settingsTab_ == 10;
    const bool showPluginForm =
        showTools && pluginToolIndex_ >= 0 && !toolJsonView_;
    const bool showToolDetail =
        showTools && pluginToolIndex_ < 0 && !toolJsonView_;
    const bool showToolPreview = showTools && toolJsonView_;
    const bool showMcp = settingsOpen_ && !approvalOpen_ && settingsTab_ == 4;
    const bool showMemory = settingsOpen_ && !approvalOpen_ && settingsTab_ == 5;
    const bool showSchedule = settingsOpen_ && !approvalOpen_ && settingsTab_ == 6;
    const bool showLog = settingsOpen_ && !approvalOpen_ && settingsTab_ == 8;
    const bool showModel = showConnection;
    const bool showSsh = settingsOpen_ && !approvalOpen_ && settingsTab_ == 7;
    const bool showSkills = settingsOpen_ && !approvalOpen_ && settingsTab_ == 3;
    const bool showSshPanel = false;
    const bool showRemoteHost = remoteWorkspaceOpen_ && !settingsOpen_ &&
                                !closePrompt_ && !approvalOpen_ && !imageViewerOpen_ &&
                                remoteTab_ != RemoteTab::Execution;
    const bool showRemoteFiles = showRemoteHost && remoteTab_ == RemoteTab::Files;
    const bool showSftpPanel = !remoteWorkspaceOpen_ && !settingsOpen_ &&
                               !closePrompt_ && !approvalOpen_ &&
                               !imageViewerOpen_ && !inspectorCollapsed_ &&
                               activeTab_ == Hit::Tab7;
    const bool showSubagentVisual = showSubagent && !subagentJsonView_;
    if (edSubagentJson_ != nullptr) {
        ::ShowWindow(edSubagentJson_,
                     showSubagent && subagentJsonView_ ? SW_SHOW : SW_HIDE);
    }
    const HWND subagentControls[] = {
        listSubagentProfiles_,
        chkSubagentAuto_, chkSubagentHttp_, chkSubagentSsh_, chkSubagentApprove_,
        chkSubagentWait_, chkSubagentPersist_, chkSubagentProfileEnabled_,
        chkSubagentProfileAuto_, chkSubagentProfileMenu_,
        edSubagentMaxConcurrent_, edSubagentQueue_, edSubagentTimeout_,
        edSubagentMaxSteps_, edSubagentMaxFanout_, comboSubagentContext_,
        edSubagentProfileName_, edSubagentProfileModel_,
        edSubagentProfileTimeout_, edSubagentProfileSteps_,
        edSubagentProfilePrompt_};
    for (HWND control : subagentControls) {
        if (control != nullptr) {
            ::ShowWindow(control, showSubagentVisual ? SW_SHOW : SW_HIDE);
        }
    }
    if (edBase_ != nullptr) ::ShowWindow(edBase_, showConnection ? SW_SHOW : SW_HIDE);
    if (edModel_ != nullptr) ::ShowWindow(edModel_, showConnection ? SW_SHOW : SW_HIDE);
    if (comboProvider_ != nullptr) {
        ::ShowWindow(comboProvider_, showConnection ? SW_SHOW : SW_HIDE);
    }
    if (edProviderName_ != nullptr) {
        ::ShowWindow(edProviderName_, showConnection ? SW_SHOW : SW_HIDE);
    }
    if (comboFormat_ != nullptr) {
        ::ShowWindow(comboFormat_, showConnection ? SW_SHOW : SW_HIDE);
    }
    if (comboReasoning_ != nullptr) {
        ::ShowWindow(comboReasoning_, showConnection ? SW_SHOW : SW_HIDE);
    }
    if (edContext_ != nullptr) ::ShowWindow(edContext_, showConnection ? SW_SHOW : SW_HIDE);
    if (edKey_ != nullptr) ::ShowWindow(edKey_, showConnection ? SW_SHOW : SW_HIDE);
    if (comboPersona_ != nullptr) {
        ::ShowWindow(comboPersona_, showPersona ? SW_SHOW : SW_HIDE);
    }
    const HWND personaEdits[] = {edPersonaName_,    edPersonaTagline_,
                                 edPersonaAvatar_,  edPersonaColor_,
                                 edPersonaGreeting_, edPersonaPlanTools_,
                                 chkPersonaStream_, chkPersonaSubagents_, edPersonaTools_,
                                 edPersonaSkills_,  edPersonaMcp_,
                                 edPersonaPrompt_,  edPersonaRules_};
    for (HWND control : personaEdits) {
        if (control != nullptr) {
            ::ShowWindow(control, showPersona ? SW_SHOW : SW_HIDE);
        }
    }
    if (edTools_ != nullptr) ::ShowWindow(edTools_, SW_HIDE);
    if (edToolPreview_ != nullptr) {
        ::ShowWindow(edToolPreview_, showToolPreview ? SW_SHOW : SW_HIDE);
    }
    if (comboPluginMode_ != nullptr) {
        ::ShowWindow(comboPluginMode_, showPluginForm ? SW_SHOW : SW_HIDE);
    }
    const bool execMode =
        comboPluginMode_ != nullptr &&
        ::SendMessageW(comboPluginMode_, CB_GETCURSEL, 0, 0) == 0;
    const HWND pluginCommon[] = {edPluginName_, edPluginDescription_,
                                 edPluginTimeout_, edPluginWorkingDir_,
                                 edPluginParams_};
    for (HWND control : pluginCommon) {
        if (control != nullptr) {
            ::ShowWindow(control, showPluginForm ? SW_SHOW : SW_HIDE);
        }
    }
    if (edPluginExec_ != nullptr) {
        ::ShowWindow(edPluginExec_,
                     showPluginForm && execMode ? SW_SHOW : SW_HIDE);
    }
    if (edPluginCommand_ != nullptr) {
        ::ShowWindow(edPluginCommand_,
                     showPluginForm && !execMode ? SW_SHOW : SW_HIDE);
    }
    if (listMcp_ != nullptr) ::ShowWindow(listMcp_, showMcp ? SW_SHOW : SW_HIDE);
    const bool showMcpConfig = showMcp && !mcpToolsView_;
    const bool showMcpTools = showMcp && mcpToolsView_;
    if (comboMcpEnabled_ != nullptr) {
        ::ShowWindow(comboMcpEnabled_, showMcpConfig ? SW_SHOW : SW_HIDE);
    }
    if (comboMcpTransport_ != nullptr) {
        ::ShowWindow(comboMcpTransport_, showMcpConfig ? SW_SHOW : SW_HIDE);
    }
    const HWND mcpEdits[] = {edMcpName_, edMcpCommand_, edMcpArgs_, edMcpEnv_,
                             edMcpCwd_, edMcpUrl_, edMcpHeaders_};
    for (HWND control : mcpEdits) {
        if (control != nullptr) {
            ::ShowWindow(control, showMcpConfig ? SW_SHOW : SW_HIDE);
        }
    }
    if (listMcpTools_ != nullptr) {
        ::ShowWindow(listMcpTools_, showMcpTools ? SW_SHOW : SW_HIDE);
    }
    if (edMcpToolDetail_ != nullptr) {
        ::ShowWindow(edMcpToolDetail_, showMcpTools ? SW_SHOW : SW_HIDE);
    }
    if (edToolList_ != nullptr) {
        ::ShowWindow(edToolList_, (showToolDetail || showSkills) ? SW_SHOW
                                                                 : SW_HIDE);
    }
    if (listTools_ != nullptr) {
        ::ShowWindow(listTools_, showTools && !toolJsonView_ ? SW_SHOW : SW_HIDE);
    }
    if (edMemory_ != nullptr) ::ShowWindow(edMemory_, showMemory ? SW_SHOW : SW_HIDE);
    if (edSchedule_ != nullptr) {
        ::ShowWindow(edSchedule_,
                     showSchedule && scheduleJsonView_ ? SW_SHOW : SW_HIDE);
    }
    const bool showScheduleList = showSchedule && !scheduleJsonView_;
    const bool showScheduleEditor =
        showScheduleList && !scheduleSelectedId_.empty();
    if (listSchedules_ != nullptr) {
        ::ShowWindow(listSchedules_, showScheduleList ? SW_SHOW : SW_HIDE);
    }
    const HWND scheduleEdits[] = {edScheduleTitle_, edSchedulePrompt_,
                                  edScheduleWhen_, edScheduleTools_};
    for (HWND control : scheduleEdits) {
        if (control != nullptr) {
            ::ShowWindow(control, showScheduleEditor ? SW_SHOW : SW_HIDE);
        }
    }
    if (comboScheduleType_ != nullptr) {
        ::ShowWindow(comboScheduleType_, showScheduleEditor ? SW_SHOW : SW_HIDE);
    }
    if (comboScheduleApproval_ != nullptr) {
        ::ShowWindow(comboScheduleApproval_,
                     showScheduleEditor ? SW_SHOW : SW_HIDE);
    }
    if (edLog_ != nullptr) ::ShowWindow(edLog_, showLog ? SW_SHOW : SW_HIDE);
    if (listModels_ != nullptr) {
        ::ShowWindow(listModels_, showModel ? SW_SHOW : SW_HIDE);
    }
    if (edModelContext_ != nullptr) {
        ::ShowWindow(edModelContext_, showModel ? SW_SHOW : SW_HIDE);
    }
    if (edModelMaxOutput_ != nullptr) {
        ::ShowWindow(edModelMaxOutput_, showModel ? SW_SHOW : SW_HIDE);
    }
    if (comboModelReasoning_ != nullptr) {
        ::ShowWindow(comboModelReasoning_, SW_HIDE);
    }
    if (comboSshHost_ != nullptr) {
        ::ShowWindow(comboSshHost_, showSsh ? SW_SHOW : SW_HIDE);
    }
    const bool sshKeyAuth = comboSSHAuth_ != nullptr &&
                            static_cast<int>(::SendMessageW(comboSSHAuth_, CB_GETCURSEL,
                                                            0, 0)) == 2;
    const HWND sshSettings[] = {edSshName_, edSshHost_, edSshPort_, edSshUser_};
    for (HWND control : sshSettings) {
        if (control != nullptr) ::ShowWindow(control, showSsh ? SW_SHOW : SW_HIDE);
    }
    if (edSshPassword_ != nullptr) {
        ::ShowWindow(edSshPassword_, showSsh && !sshKeyAuth ? SW_SHOW : SW_HIDE);
    }
    if (edSshKeyPath_ != nullptr) {
        ::ShowWindow(edSshKeyPath_, showSsh && sshKeyAuth ? SW_SHOW : SW_HIDE);
    }
    if (edSshPassphrase_ != nullptr) {
        ::ShowWindow(edSshPassphrase_, showSsh && sshKeyAuth ? SW_SHOW : SW_HIDE);
    }
    if (comboSSHAuth_ != nullptr) {
        ::ShowWindow(comboSSHAuth_, showSsh ? SW_SHOW : SW_HIDE);
    }
    if (edSshJump_ != nullptr) {
        ::ShowWindow(edSshJump_, showSsh ? SW_SHOW : SW_HIDE);
    }
    if (chkSshAgent_ != nullptr) {
        ::ShowWindow(chkSshAgent_, showSsh ? SW_SHOW : SW_HIDE);
    }
    if (chkSshRemember_ != nullptr) {
        ::ShowWindow(chkSshRemember_, showSsh ? SW_SHOW : SW_HIDE);
    }
    if (comboSshStrict_ != nullptr) {
        ::ShowWindow(comboSshStrict_, showSsh ? SW_SHOW : SW_HIDE);
    }
    if (comboSshPanelHost_ != nullptr) {
        ::ShowWindow(comboSshPanelHost_, showSshPanel ? SW_SHOW : SW_HIDE);
    }
    if (edSshOutput_ != nullptr) {
        ::ShowWindow(edSshOutput_, showSshPanel ? SW_SHOW : SW_HIDE);
    }
    if (edSshCommand_ != nullptr) {
        ::ShowWindow(edSshCommand_, showSshPanel ? SW_SHOW : SW_HIDE);
    }
    if (comboSftpHost_ != nullptr) {
        ::ShowWindow(comboSftpHost_,
                     (showSftpPanel || showRemoteHost) ? SW_SHOW : SW_HIDE);
    }
    if (edSftpPath_ != nullptr) {
        ::ShowWindow(edSftpPath_,
                     (showSftpPanel || showRemoteFiles) ? SW_SHOW : SW_HIDE);
    }
    if (listSftp_ != nullptr) {
        const bool showList = !remoteWorkspaceOpen_ && showSftpPanel &&
                              !sftpResizeSnapshot_;
        ::ShowWindow(listSftp_, showList ? SW_SHOW : SW_HIDE);
    }
}

void AppWindow::layout() {
    ::GetClientRect(hwnd_, &client_);
    const int width = client_.right;
    const int height = client_.bottom;
    const int topHeight = S(38);
    const int pad = S(16);
    const int sidebarRail = S(24);
    const int inspectorRail = S(24);
    const int sidebarMin = S(200);
    const int inspectorMin = S(280);
    const int centerMin = S(380);
    int leftWidth = sidebarCollapsed_
                        ? sidebarRail
                        : std::clamp(S(sidebarWidthDip_), sidebarMin, S(420));
    int rightWidth = inspectorCollapsed_
                         ? inspectorRail
                         : std::clamp(S(inspectorWidthDip_), inspectorMin, S(600));
    int overflow = leftWidth + rightWidth + centerMin - width;
    if (overflow > 0 && !inspectorCollapsed_) {
        const int cut = std::min(overflow, rightWidth - inspectorMin);
        rightWidth -= cut;
        overflow -= cut;
    }
    if (overflow > 0 && !sidebarCollapsed_) {
        const int cut = std::min(overflow, leftWidth - sidebarMin);
        leftWidth -= cut;
    }

    topbar_ = R(0, 0, width, topHeight);
    sidebar_ = R(0, topHeight, leftWidth, height);
    inspector_ = R(width - rightWidth, topHeight, width, height);
    center_ = R(leftWidth, topHeight, width - rightWidth, height);
    sidebarSplitter_ =
        sidebarCollapsed_ ? RECT{}
                          : R(leftWidth - S(4), topHeight, leftWidth + S(4), height);
    inspectorSplitter_ =
        inspectorCollapsed_ ? RECT{}
                            : R(width - rightWidth - S(4), topHeight,
                                width - rightWidth + S(4), height);
    const int toggleY = topHeight + (height - topHeight) / 2 - S(16);
    sidebarToggle_ =
        sidebarCollapsed_ ? RECT{}
                          : R(leftWidth - S(10), toggleY, leftWidth + S(10),
                              toggleY + S(32));
    inspectorToggle_ =
        inspectorCollapsed_ ? RECT{}
                            : R(width - rightWidth - S(10), toggleY,
                                width - rightWidth + S(10), toggleY + S(32));

    btnAddWorkspace_ = RECT{};
    sidebarSearch_ = RECT{};
    if (!sidebarCollapsed_) {
        btnNewChat_ =
            R(pad, sidebar_.top + pad, leftWidth - pad, sidebar_.top + pad + S(40));
        const int sidebarBottom = sidebar_.bottom - S(4);
        btnSettings_ = R(pad, sidebarBottom - S(48), pad + S(52), sidebarBottom);
        connectCard_ = R(pad, btnSettings_.top - S(10) - S(62), leftWidth - pad,
                         btnSettings_.top - S(10));
    } else {
        btnNewChat_ = RECT{};
        btnSettings_ = RECT{};
        connectCard_ = RECT{};
    }

    personaRows_.clear();
    workspaceRows_.clear();
    sidebarSessionRects_.assign(sessionList_.size(), RECT{});
    if (!sidebarCollapsed_ && controller_ != nullptr) {
        sidebarScrollY_ = std::clamp(sidebarScrollY_, 0, sidebarMaxScroll_);
        int y = btnNewChat_.bottom + S(10) - sidebarScrollY_;
        const auto& allPersonas = controller_->personas();
        for (size_t pi = 0; pi < allPersonas.size(); ++pi) {
            const auto& persona = allPersonas[pi];
            const bool activePersona = persona.id == controller_->activePersonaId();
            personaRows_.push_back(R(pad, y, sidebar_.right - pad, y + S(40)));
            y += S(46);
            if (collapsedPersonas_.count(persona.id) != 0) {
                y += S(4);
                continue;
            }
            for (const auto& workspace : persona.workspaces) {
                WorkspaceRowInfo row;
                row.rect = R(pad + S(20), y, sidebar_.right - pad, y + S(28));
                row.personaId = persona.id;
                row.workspaceId = workspace.id;
                row.name = workspace.name;
                row.path = workspace.path;
                row.activePersona = activePersona;
                workspaceRows_.push_back(std::move(row));
                y += S(30);
                if (!activePersona) continue;
                if (collapsedWorkspaces_.count(
                        workspaceCollapseKey(persona.id, workspace.id)) != 0) {
                    continue;
                }
                for (size_t si = 0; si < sessionList_.size(); ++si) {
                    if (sessionList_[si].workspaceId != workspace.id &&
                        sessionList_[si].workspace != workspace.path) {
                        continue;
                    }
                    sidebarSessionRects_[si] =
                        R(pad + S(34), y, sidebar_.right - pad, y + S(46));
                    y += S(50);
                }
            }
            y += S(4);
        }
        const int contentBottom = y + sidebarScrollY_;
        const int viewBottom = btnSettings_.top - S(8);
        sidebarMaxScroll_ = std::max(0, contentBottom - viewBottom + S(12));
        if (sidebarScrollY_ > sidebarMaxScroll_) {
            const int delta = sidebarScrollY_ - sidebarMaxScroll_;
            sidebarScrollY_ = sidebarMaxScroll_;
            const auto shift = [&](RECT& rect) {
                if (!empty(rect)) ::OffsetRect(&rect, 0, -delta);
            };
            for (RECT& rect : personaRows_) shift(rect);
            for (WorkspaceRowInfo& row : workspaceRows_) shift(row.rect);
            for (RECT& rect : sidebarSessionRects_) shift(rect);
        }
    } else {
        sidebarScrollY_ = 0;
        sidebarMaxScroll_ = 0;
    }
    updateSidebarScrollbar();

    centerCard_ = center_;
    const int cardPad = S(18);
    const int transcriptPadX = S(9);
    const int composerBottom = centerCard_.bottom;
    const int centerHeight =
        static_cast<int>(centerCard_.bottom - centerCard_.top);
    const int maxComposerHeight =
        std::max(S(96), std::min(S(280), centerHeight - S(160)));
    int composerHeight = S(96);
    bool composerScrollbar = false;
    if (edComposer_ != nullptr) {
        const std::wstring draft = composerText();
        if (!draft.empty()) {
            int editWidth =
                std::max(S(80),
                         static_cast<int>(centerCard_.right - centerCard_.left) -
                             S(44));
            D2D1_SIZE_F size =
                renderer_.measure(draft, static_cast<float>(editWidth),
                                  static_cast<float>(S(13)), false, 400);
            int wantedHeight =
                static_cast<int>(std::ceil(size.height)) + S(56);
            if (wantedHeight > maxComposerHeight) {
                composerScrollbar = true;
                editWidth = std::max(S(80), editWidth - S(17));
                size = renderer_.measure(draft, static_cast<float>(editWidth),
                                         static_cast<float>(S(13)), false, 400);
                wantedHeight =
                    static_cast<int>(std::ceil(size.height)) + S(56);
            }
            composerHeight = std::max(composerHeight, wantedHeight);
        }
    }
    composerHeight = std::min(composerHeight, maxComposerHeight);
    if (edComposer_ != nullptr) {
        ::ShowScrollBar(edComposer_, SB_VERT, composerScrollbar ? TRUE : FALSE);
    }
    composerField_ = R(centerCard_.left, composerBottom - composerHeight,
                       centerCard_.right, composerBottom);
    imageStrip_ = RECT{};
    if (!pendingImages_.empty()) {
        imageStrip_ = R(composerField_.left, composerField_.top - S(52),
                        composerField_.right, composerField_.top - S(10));
    }
    const int contentTop =
        pendingImages_.empty() ? composerField_.top : imageStrip_.top;
    const bool showContextInfo =
        !session_.uuid.empty() || !messages_.empty() || streaming_ ||
        !streamingContent_.empty();
    const int contextHeight = S(16);
    const int contextBottom = contentTop - S(6);
    const int contextTop = contextBottom - contextHeight;
    contextInfo_ = showContextInfo
                       ? R(centerCard_.left + transcriptPadX, contextTop,
                           centerCard_.right - transcriptPadX, contextBottom)
                       : RECT{};
    if (showContextInfo) {
        const int barWidth = S(52);
        const int barHeight = S(4);
        const int barCenterY = (contextInfo_.top + contextInfo_.bottom) / 2;
        contextBar_ = R(contextInfo_.left, barCenterY - barHeight / 2,
                        contextInfo_.left + barWidth,
                        barCenterY + barHeight / 2);
    } else {
        contextBar_ = RECT{};
    }
    const int transcriptBottom =
        (showContextInfo ? contextTop : contentTop) - S(8);
    transcript_ = R(centerCard_.left + transcriptPadX, centerCard_.top + cardPad,
                    centerCard_.right - transcriptPadX, transcriptBottom);

    const int actionBottom = composerField_.bottom - S(4);
    const int sendSize = S(30);
    const int sendTop = actionBottom - sendSize;
    const int rowCenter = sendTop + sendSize / 2;
    const int toolbarHeight = S(28);
    const int toolbarTop = rowCenter - toolbarHeight / 2;
    btnSend_ = R(composerField_.right - S(10) - sendSize, sendTop,
                 composerField_.right - S(10), actionBottom);
    btnImage_ = R(composerField_.left + S(12), toolbarTop,
                  composerField_.left + S(12) + toolbarHeight,
                  toolbarTop + toolbarHeight);
    btnComposerMode_ =
        R(btnImage_.right + S(8), toolbarTop,
          btnImage_.right + S(8) + S(72), toolbarTop + toolbarHeight);
    btnComposerApproval_ =
        R(btnComposerMode_.right + S(8), toolbarTop,
          btnComposerMode_.right + S(8) + S(124), toolbarTop + toolbarHeight);
    btnCompact_ = R(btnComposerApproval_.right + S(8), toolbarTop,
                    btnComposerApproval_.right + S(8) + S(64),
                    toolbarTop + toolbarHeight);
    btnUndo_ = R(btnCompact_.right + S(8), toolbarTop,
                 btnCompact_.right + S(8) + S(64), toolbarTop + toolbarHeight);

    const int captionWidth = S(46);
    const int captionHeight = S(32);
    const int captionTop = topbar_.top + (topHeight - captionHeight) / 2;
    btnWindowClose_ = R(width - captionWidth, captionTop, width,
                        captionTop + captionHeight);
    btnWindowMax_ = R(width - captionWidth * 2, captionTop,
                      width - captionWidth, captionTop + captionHeight);
    btnWindowMin_ = R(width - captionWidth * 3, captionTop,
                      width - captionWidth * 2, captionTop + captionHeight);

    const int inspectorPad = S(16);
    const int tabTop = inspector_.top + inspectorPad;
    const int tabWidth =
        (inspector_.right - inspector_.left - inspectorPad * 2) / kInspectorTabSlots;
    for (int slot = 0; slot < kInspectorTabSlots; ++slot) {
        const int i = inspectorTabForSlot(slot);
        const int left = inspector_.left + inspectorPad + tabWidth * slot;
        tabs_[i] = R(left, tabTop, left + tabWidth, tabTop + S(32));
    }
    tabs_[3] = RECT{};
    const int memoryTop = tabs_[0].bottom + S(28) + S(136);
    btnMemoryEdit_ = R(inspector_.left + S(18), memoryTop, inspector_.right - S(18),
                       memoryTop + S(36));
    const int todoButtonTop = inspector_.bottom - S(52);
    todoOpenTemp_ = R(inspector_.left + S(16), todoButtonTop,
                      inspector_.left + S(132), todoButtonTop + S(34));
    todoClear_ = R(inspector_.left + S(140), todoButtonTop,
                   inspector_.left + S(208), todoButtonTop + S(34));
    todoStart_ = R(inspector_.right - S(112), todoButtonTop,
                   inspector_.right - S(16), todoButtonTop + S(34));
    todoList_ = R(inspector_.left + S(16), memoryTop,
                  inspector_.right - S(16), todoButtonTop - S(12));
    subagentNew_ = R(inspector_.left + S(16), todoButtonTop,
                     inspector_.left + S(104), todoButtonTop + S(34));
    subagentCancel_ = R(inspector_.left + S(112), todoButtonTop,
                        inspector_.left + S(178), todoButtonTop + S(34));
    subagentClear_ = R(inspector_.left + S(186), todoButtonTop,
                       inspector_.left + S(252), todoButtonTop + S(34));
    subagentList_ = R(inspector_.left + S(16), memoryTop,
                      inspector_.right - S(16), todoButtonTop - S(12));

    sshHost_ = R(inspector_.left + S(52), tabs_[0].bottom + S(12),
                 inspector_.right - S(84), tabs_[0].bottom + S(50));
    btnSshMode_ = R(inspector_.right - S(78), sshHost_.top, inspector_.right - S(16),
                    sshHost_.bottom);
    sshOutput_ = R(inspector_.left + S(16), sshHost_.bottom + S(8),
                   inspector_.right - S(16), inspector_.bottom - S(96));
    sshCommand_ = R(inspector_.left + S(16), inspector_.bottom - S(88),
                    inspector_.right - S(74), inspector_.bottom - S(54));
    btnSshRun_ = R(inspector_.right - S(66), sshCommand_.top, inspector_.right - S(16),
                   sshCommand_.bottom);
    btnSshStop_ = R(inspector_.left + S(16), inspector_.bottom - S(46),
                    inspector_.left + S(78), inspector_.bottom - S(14));
    btnSshClear_ = R(inspector_.left + S(86), inspector_.bottom - S(46),
                     inspector_.left + S(150), inspector_.bottom - S(14));
    btnSshTerminal_ = R(inspector_.left + S(158), inspector_.bottom - S(46),
                        inspector_.left + S(222), inspector_.bottom - S(14));
    if (terminalOpen_) {
        if (terminalFullscreen_) {
            terminalPanel_ = client_;
            terminalHeader_ = R(S(24), S(8), client_.right - S(24), S(56));
            terminalHost_ = R(S(24), S(8), client_.right - S(168), S(56));
            terminalFullscreenButton_ =
                R(client_.right - S(160), S(16), client_.right - S(64), S(48));
            terminalClose_ =
                R(client_.right - S(56), S(16), client_.right - S(24), S(48));
            terminalScreen_ =
                R(S(24), S(64), client_.right - S(24), client_.bottom - S(24));
        } else {
            terminalPanel_ =
                R(inspector_.left + S(8), tabs_[0].bottom + S(12),
                  inspector_.right - S(8), inspector_.bottom - S(8));
            terminalHeader_ =
                R(terminalPanel_.left, terminalPanel_.top, terminalPanel_.right,
                  terminalPanel_.top + S(36));
            terminalClose_ =
                R(terminalHeader_.right - S(34), terminalHeader_.top + S(5),
                  terminalHeader_.right - S(6), terminalHeader_.top + S(31));
            terminalFullscreenButton_ =
                R(terminalClose_.left - S(52), terminalHeader_.top + S(5),
                  terminalClose_.left - S(6), terminalHeader_.top + S(31));
            terminalHost_ =
                R(terminalHeader_.left + S(10), terminalHeader_.top,
                  terminalFullscreenButton_.left - S(8), terminalHeader_.bottom);
            terminalScreen_ =
                R(terminalPanel_.left, terminalHeader_.bottom + S(2),
                  terminalPanel_.right, terminalPanel_.bottom);
        }
    } else {
        terminalPanel_ = RECT{};
        terminalHeader_ = RECT{};
        terminalHost_ = RECT{};
        terminalFullscreenButton_ = RECT{};
        terminalScreen_ = RECT{};
        terminalClose_ = RECT{};
    }
    if (terminalHostMenuOpen_) {
        updateTerminalHostMenuLayout();
    } else {
        terminalHostMenu_ = RECT{};
        terminalHostMenuItems_.clear();
    }

    sftpHost_ = R(inspector_.left + S(52), tabs_[0].bottom + S(12),
                  inspector_.right - S(16), tabs_[0].bottom + S(50));
    sftpPathField_ = R(inspector_.left + S(16), sftpHost_.bottom + S(8),
                  inspector_.right - S(118), sftpHost_.bottom + S(44));
    btnSftpRefresh_ = R(inspector_.right - S(112), sftpPathField_.top,
                        inspector_.right - S(62), sftpPathField_.bottom);
    btnSftpUp_ = R(inspector_.right - S(56), sftpPathField_.top, inspector_.right - S(16),
                   sftpPathField_.bottom);
    sftpList_ = R(inspector_.left + S(16), sftpPathField_.bottom + S(8),
                  inspector_.right - S(16), inspector_.bottom - S(92));
    btnSftpUpload_ = R(inspector_.left + S(16), inspector_.bottom - S(84),
                       inspector_.left + S(76), inspector_.bottom - S(52));
    btnSftpDownload_ = R(inspector_.left + S(84), inspector_.bottom - S(84),
                         inspector_.left + S(146), inspector_.bottom - S(52));
    btnSftpDelete_ = R(inspector_.left + S(154), inspector_.bottom - S(84),
                       inspector_.left + S(216), inspector_.bottom - S(52));
    btnSftpMkdir_ = R(inspector_.left + S(16), inspector_.bottom - S(46),
                      inspector_.left + S(76), inspector_.bottom - S(14));
    btnSftpRename_ = R(inspector_.left + S(84), inspector_.bottom - S(46),
                       inspector_.left + S(146), inspector_.bottom - S(14));
    sftpStatus_ = R(inspector_.left + S(154), inspector_.bottom - S(46),
                    inspector_.right - S(16), inspector_.bottom - S(14));
    layoutRemoteWorkspace();

    const int settingsWidth = width;
    const int settingsHeight = height;
    settingsCard_ = R(0, 0, settingsWidth, settingsHeight);
    const int settingsTabLeft = settingsCard_.left + S(28);
    const int settingsTabWidth = S(176);
    const int settingsTabHeight = S(40);
    const int settingsTabGap = S(4);
    const int contentAreaLeft = settingsTabLeft + settingsTabWidth + S(32);
    const int contentAreaRight = settingsCard_.right - S(24);
    const int fieldLeft = contentAreaLeft;
    const int fieldRight = contentAreaRight;
    int settingsTabTop = settingsCard_.top + S(84);
    settingsTabPersona_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabConnection_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabTools_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabSkills_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabMcp_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabMemory_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabSchedule_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabSsh_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabLog_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabAppearance_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsTabTop += settingsTabHeight + settingsTabGap;
    settingsTabSubagent_ =
        R(settingsTabLeft, settingsTabTop, settingsTabLeft + settingsTabWidth,
          settingsTabTop + settingsTabHeight);
    settingsThemeCards_.clear();
    const auto& themeDefinitions = themeCatalog();
    const int themeCardGap = S(12);
    const int themeCardWidth =
        (fieldRight - fieldLeft - themeCardGap) / 2;
    const int themeCardHeight = S(84);
    const int themeCardTop = settingsCard_.top + S(92);
    for (size_t i = 0; i < themeDefinitions.size(); ++i) {
        const int column = static_cast<int>(i % 2);
        const int row = static_cast<int>(i / 2);
        const int left = fieldLeft + column * (themeCardWidth + themeCardGap);
        const int top = themeCardTop + row * (themeCardHeight + themeCardGap);
        settingsThemeCards_.push_back(
            R(left, top, left + themeCardWidth, top + themeCardHeight));
    }
    const int subagentBottom = settingsCard_.bottom - S(26) - S(38);
    const int subagentTop = settingsCard_.top + S(116);
    const int globalRight = fieldLeft + (fieldRight - fieldLeft) * 46 / 100;
    const int globalMid = fieldLeft + (globalRight - fieldLeft) / 2;
    const int profileLeft = globalRight + S(18);
    const int profileMid = profileLeft + (fieldRight - profileLeft) / 2;
    settingsSubagentHint_ = R(fieldLeft, settingsCard_.top + S(64), fieldRight,
                              settingsCard_.top + S(108));
    settingsSubagentEditor_ = R(fieldLeft, subagentTop, fieldRight,
                                subagentBottom - S(12));
    int y = subagentTop;
    settingsSubagentCheckAuto_ = R(fieldLeft, y, globalRight, y + S(24));
    y += S(28);
    settingsSubagentCheckHttp_ = R(fieldLeft, y, globalRight, y + S(24));
    y += S(28);
    settingsSubagentCheckSsh_ = R(fieldLeft, y, globalRight, y + S(24));
    y += S(28);
    settingsSubagentCheckApprove_ = R(fieldLeft, y, globalRight, y + S(24));
    y += S(28);
    settingsSubagentCheckWait_ = R(fieldLeft, y, globalRight, y + S(24));
    y += S(28);
    settingsSubagentCheckPersist_ = R(fieldLeft, y, globalRight, y + S(24));
    y += S(60);
    settingsSubagentMaxConcurrent_ = R(fieldLeft, y, globalMid - S(6), y + S(30));
    settingsSubagentQueue_ = R(globalMid + S(6), y, globalRight, y + S(30));
    y += S(52);
    settingsSubagentTimeout_ = R(fieldLeft, y, globalMid - S(6), y + S(30));
    settingsSubagentMaxSteps_ = R(globalMid + S(6), y, globalRight, y + S(30));
    y += S(52);
    settingsSubagentMaxFanout_ = R(fieldLeft, y, globalMid - S(6), y + S(30));
    settingsSubagentContext_ = R(globalMid + S(6), y, globalRight, y + S(30));
    y += S(52);

    settingsSubagentProfiles_ = R(profileLeft, subagentTop, fieldRight,
                                  subagentTop + S(132));
    settingsSubagentProfileNew_ = R(profileLeft, subagentTop + S(140),
                                    profileLeft + S(76), subagentTop + S(172));
    settingsSubagentProfileDelete_ = R(profileLeft + S(84), subagentTop + S(140),
                                       profileLeft + S(150), subagentTop + S(172));
    settingsSubagentProfileTools_ = R(profileLeft + S(158), subagentTop + S(140),
                                      profileLeft + S(258), subagentTop + S(172));
    settingsSubagentProfileCheckEnabled_ =
        R(profileLeft, subagentTop + S(180), fieldRight - S(10),
          subagentTop + S(204));
    settingsSubagentProfileCheckAuto_ =
        R(profileLeft, subagentTop + S(208), profileLeft + S(220),
          subagentTop + S(232));
    settingsSubagentProfileCheckMenu_ =
        R(profileLeft + S(228), subagentTop + S(208), fieldRight,
          subagentTop + S(232));
    settingsSubagentProfileName_ =
        R(profileLeft, subagentTop + S(252), fieldRight, subagentTop + S(282));
    settingsSubagentProfileModel_ =
        R(profileLeft, subagentTop + S(304), fieldRight, subagentTop + S(334));
    settingsSubagentProfileTimeout_ =
        R(profileLeft, subagentTop + S(356), profileMid - S(6),
          subagentTop + S(386));
    settingsSubagentProfileSteps_ =
        R(profileMid + S(6), subagentTop + S(356), fieldRight,
          subagentTop + S(386));
    settingsSubagentProfilePrompt_ =
        R(profileLeft, subagentTop + S(404), fieldRight, subagentBottom - S(12));

    settingsSubagentEnable_ = R(fieldLeft, subagentBottom, fieldLeft + S(120),
                                subagentBottom + S(38));
    settingsSubagentReload_ = R(fieldLeft + S(128), subagentBottom,
                                fieldLeft + S(228), subagentBottom + S(38));
    settingsSubagentJsonToggle_ = R(fieldLeft + S(236), subagentBottom,
                                    fieldLeft + S(332), subagentBottom + S(38));
    settingsSubagentSave_ = R(fieldRight - S(100), subagentBottom, fieldRight,
                              subagentBottom + S(38));
    settingsPersonaCombo_ = R(fieldLeft, settingsCard_.top + S(84),
                              fieldRight - S(300), settingsCard_.top + S(122));
    settingsPersonaNew_ = R(fieldRight - S(288), settingsCard_.top + S(84),
                            fieldRight - S(194), settingsCard_.top + S(122));
    settingsPersonaDelete_ = R(fieldRight - S(186), settingsCard_.top + S(84),
                               fieldRight - S(92), settingsCard_.top + S(122));
    settingsPersonaReset_ = R(fieldRight - S(84), settingsCard_.top + S(84),
                              fieldRight, settingsCard_.top + S(122));
    settingsPersonaName_ = R(fieldLeft, settingsCard_.top + S(146),
                             fieldLeft + (fieldRight - fieldLeft) / 2 - S(12),
                             settingsCard_.top + S(184));
    settingsPersonaTagline_ =
        R(fieldLeft + (fieldRight - fieldLeft) / 2 + S(12),
          settingsCard_.top + S(146), fieldRight, settingsCard_.top + S(184));
    settingsPersonaAvatar_ = R(fieldLeft, settingsCard_.top + S(206),
                               fieldLeft + S(100), settingsCard_.top + S(244));
    settingsPersonaColor_ = R(fieldLeft + S(112), settingsCard_.top + S(206),
                              fieldLeft + S(214), settingsCard_.top + S(244));
    settingsPersonaColorPick_ = R(fieldLeft + S(218), settingsCard_.top + S(206),
                                  fieldLeft + S(250), settingsCard_.top + S(244));
    settingsPersonaGreeting_ = R(fieldLeft + S(262), settingsCard_.top + S(206),
                                 fieldRight, settingsCard_.top + S(244));
    const int personaRowHeight = S(36);
    const int personaRowStep = S(60);
    const int personaPickWidth = S(48);
    int personaCapabilityTop = settingsCard_.top + S(278);
    const auto personaCapabilityRow = [&](RECT& field, RECT& pick) {
        field = R(fieldLeft, personaCapabilityTop,
                  fieldRight - personaPickWidth - S(8),
                  personaCapabilityTop + personaRowHeight);
        pick = R(fieldRight - personaPickWidth, personaCapabilityTop, fieldRight,
                 personaCapabilityTop + personaRowHeight);
        personaCapabilityTop += personaRowStep;
    };
    personaCapabilityRow(settingsPersonaPlanTools_, settingsPersonaPlanToolsPick_);
    personaCapabilityRow(settingsPersonaTools_, settingsPersonaToolsPick_);
    personaCapabilityRow(settingsPersonaSkills_, settingsPersonaSkillsPick_);
    personaCapabilityRow(settingsPersonaMcp_, settingsPersonaMcpPick_);
    const int personaToggleTop = personaCapabilityTop;
    const int personaToggleMid = fieldLeft + (fieldRight - fieldLeft) / 2 - S(8);
    settingsPersonaStream_ = R(fieldLeft, personaToggleTop, personaToggleMid,
                               personaToggleTop + S(28));
    settingsPersonaSubagents_ = R(personaToggleMid + S(16), personaToggleTop,
                                  fieldRight, personaToggleTop + S(28));
    const int personaPromptTop = settingsCard_.top + S(580);
    const int personaPromptBottom = settingsCard_.bottom - S(84);
    const int personaPromptMid =
        personaPromptTop + (personaPromptBottom - personaPromptTop) / 2 - S(10);
    settingsPersonaPrompt_ = R(fieldLeft, personaPromptTop, fieldRight,
                               personaPromptMid);
    settingsPersonaRules_ = R(fieldLeft, personaPromptMid + S(32), fieldRight,
                              personaPromptBottom);
    settingsProvider_ = R(fieldLeft, settingsCard_.top + S(84), fieldRight,
                          settingsCard_.top + S(122));
    settingsProviderName_ = R(fieldLeft, settingsCard_.top + S(146),
                              fieldRight - S(176), settingsCard_.top + S(184));
    settingsNewProvider_ = R(fieldRight - S(160), settingsCard_.top + S(146),
                             fieldRight - S(84), settingsCard_.top + S(184));
    settingsDeleteProvider_ = R(fieldRight - S(76), settingsCard_.top + S(146),
                                fieldRight, settingsCard_.top + S(184));
    const int buttonHeight = S(38);
    const int buttonTop = settingsCard_.bottom - S(26) - buttonHeight;
    const int connectionLeftWidth = (fieldRight - fieldLeft) * 46 / 100;
    const int leftRight = fieldLeft + connectionLeftWidth;
    const int rightLeft = leftRight + S(28);
    settingsBase_ = R(fieldLeft, settingsCard_.top + S(206), leftRight,
                      settingsCard_.top + S(244));
    settingsFormat_ = R(rightLeft, settingsCard_.top + S(206), fieldRight,
                        settingsCard_.top + S(244));
    settingsKey_ = R(fieldLeft, settingsCard_.top + S(266), leftRight,
                     settingsCard_.top + S(304));
    settingsContext_ = R(rightLeft, settingsCard_.top + S(266), fieldRight,
                         settingsCard_.top + S(304));
    settingsReasoning_ = R(fieldLeft, settingsCard_.top + S(326), leftRight,
                           settingsCard_.top + S(364));
    settingsModel_ = R(rightLeft, settingsCard_.top + S(326), fieldRight,
                       settingsCard_.top + S(364));
    const int modelTop = settingsCard_.top + S(390);
    const int modelBottom = buttonTop - S(20);
    settingsModelFetch_ =
        R(fieldRight - S(100), modelTop, fieldRight, modelTop + S(32));
    settingsUseModel_ = R(fieldRight - S(228), modelTop, fieldRight - S(112),
                          modelTop + S(32));
    const int listTop = modelTop + S(56);
    settingsModelList_ = R(fieldLeft, listTop, fieldRight, modelBottom);
    settingsModelListBody_ =
        R(settingsModelList_.left, settingsModelList_.top + S(22),
          settingsModelList_.right, settingsModelList_.bottom);
    settingsModelContext_ = RECT{};
    settingsModelMaxOutput_ = RECT{};
    settingsModelReasoning_ = RECT{};
    settingsFetchModels_ = RECT{};
    settingsSshHost_ = R(fieldLeft, settingsCard_.top + S(84), fieldRight,
                         settingsCard_.top + S(122));
    settingsSshName_ = R(fieldLeft, settingsCard_.top + S(146),
                         fieldRight - S(176), settingsCard_.top + S(184));
    settingsSshNew_ = R(fieldRight - S(160), settingsCard_.top + S(146),
                        fieldRight - S(84), settingsCard_.top + S(184));
    settingsSshDelete_ = R(fieldRight - S(76), settingsCard_.top + S(146), fieldRight,
                           settingsCard_.top + S(184));
    settingsSshHostField_ =
        R(fieldLeft, settingsCard_.top + S(206), leftRight,
          settingsCard_.top + S(244));
    settingsSshPort_ = R(rightLeft, settingsCard_.top + S(206), fieldRight,
                         settingsCard_.top + S(244));
    settingsSshUser_ = R(fieldLeft, settingsCard_.top + S(266), leftRight,
                         settingsCard_.top + S(304));
    settingsSshAuth_ = R(rightLeft, settingsCard_.top + S(266), fieldRight,
                         settingsCard_.top + S(304));
    settingsSshPassword_ = R(fieldLeft, settingsCard_.top + S(326), leftRight,
                             settingsCard_.top + S(364));
    settingsSshKey_ = R(fieldLeft, settingsCard_.top + S(326), leftRight - S(88),
                        settingsCard_.top + S(364));
    settingsSshKeyBrowse_ = R(leftRight - S(80), settingsCard_.top + S(326),
                              leftRight, settingsCard_.top + S(364));
    settingsSshPassphrase_ = R(rightLeft, settingsCard_.top + S(326), fieldRight,
                               settingsCard_.top + S(364));
    settingsSshJump_ = R(fieldLeft, settingsCard_.top + S(386), fieldRight,
                         settingsCard_.top + S(424));
    settingsSshAgent_ = R(fieldLeft, settingsCard_.top + S(446), leftRight,
                          settingsCard_.top + S(470));
    settingsSshRemember_ = R(rightLeft, settingsCard_.top + S(446), fieldRight,
                             settingsCard_.top + S(470));
    settingsSshStrict_ = R(fieldLeft, settingsCard_.top + S(506), leftRight,
                           settingsCard_.top + S(544));
    const int saveWidth = S(112);
    const int cancelWidth = S(76);
    settingsSshTest_ = R(rightLeft, settingsCard_.top + S(506),
                         rightLeft + S(92), settingsCard_.top + S(544));
    settingsSshTrust_ = R(rightLeft + S(100), settingsCard_.top + S(506),
                          rightLeft + S(192), settingsCard_.top + S(544));
    settingsSshForget_ = R(rightLeft + S(200), settingsCard_.top + S(506),
                           rightLeft + S(292), settingsCard_.top + S(544));
    settingsToolList_ = RECT{};
    settingsToolDetail_ = RECT{};
    settingsToolApprovalLabel_ = RECT{};
    settingsToolModeStrict_ = RECT{};
    settingsToolModeStandard_ = RECT{};
    settingsToolModeFull_ = RECT{};
    settingsToolModeCustom_ = RECT{};
    settingsSkillList_ = RECT{};
    settingsSkillDetail_ = RECT{};
    if (settingsTab_ == 2) {
        const int toolListWidth = (fieldRight - fieldLeft) * 44 / 100;
        const int toolBottom = buttonTop - S(20);
        const int approvalTop = settingsCard_.top + S(64);
        settingsToolApprovalLabel_ =
            R(fieldLeft, approvalTop, fieldLeft + S(72), approvalTop + S(18));
        int modeLeft = fieldLeft;
        const int modeTop = approvalTop + S(18);
        const int modeWidth = S(92);
        const int modeHeight = S(30);
        settingsToolModeStrict_ =
            R(modeLeft, modeTop, modeLeft + modeWidth, modeTop + modeHeight);
        modeLeft += modeWidth + S(6);
        settingsToolModeStandard_ =
            R(modeLeft, modeTop, modeLeft + modeWidth, modeTop + modeHeight);
        modeLeft += modeWidth + S(6);
        settingsToolModeFull_ =
            R(modeLeft, modeTop, modeLeft + modeWidth, modeTop + modeHeight);
        modeLeft += modeWidth + S(6);
        settingsToolModeCustom_ =
            R(modeLeft, modeTop, modeLeft + modeWidth, modeTop + modeHeight);
        settingsToolList_ =
            R(fieldLeft, settingsCard_.top + S(116), fieldLeft + toolListWidth,
              toolBottom);
        settingsToolListBody_ =
            R(settingsToolList_.left, settingsToolList_.top + S(22),
              settingsToolList_.right, settingsToolList_.bottom);
        settingsToolDetail_ =
            R(settingsToolList_.right + S(10), settingsToolListBody_.top, fieldRight,
              toolBottom);
        settingsToolDetailBody_ =
            R(settingsToolDetail_.left, settingsToolDetail_.top,
              settingsToolDetail_.right, settingsToolDetail_.bottom - S(50));
        settingsTools_ = R(fieldLeft, settingsCard_.top + S(116), fieldRight,
                           toolBottom);
        const RECT detail = settingsToolDetail_;
        settingsPluginName_ = R(detail.left, detail.top, detail.right,
                                detail.top + S(38));
        settingsPluginDescription_ = R(detail.left, detail.top + S(58), detail.right,
                                       detail.top + S(96));
        settingsPluginMode_ = R(detail.left, detail.top + S(116),
                                detail.left + (detail.right - detail.left) * 55 / 100,
                                detail.top + S(154));
        settingsPluginTimeout_ = R(detail.left + (detail.right - detail.left) * 55 / 100 +
                                       S(12), detail.top + S(116), detail.right,
                                   detail.top + S(154));
        settingsPluginExec_ = R(detail.left, detail.top + S(176), detail.right,
                                detail.top + S(306));
        settingsPluginCommand_ = settingsPluginExec_;
        settingsPluginWorkingDir_ = R(detail.left, detail.top + S(326), detail.right,
                                      detail.top + S(364));
        settingsPluginParams_ = R(detail.left, detail.top + S(386), detail.right,
                                  detail.bottom - S(52));
        settingsToolNew_ = R(detail.left, detail.bottom - S(40), detail.left + S(64),
                             detail.bottom - S(6));
        settingsToolDelete_ = R(detail.left + S(70), detail.bottom - S(40),
                                detail.left + S(134), detail.bottom - S(6));
        settingsToolSave_ = R(detail.left + S(140), detail.bottom - S(40),
                              detail.left + S(204), detail.bottom - S(6));
        settingsToolPreview_ = R(detail.right - S(84), detail.bottom - S(40),
                                 detail.right, detail.bottom - S(6));
    } else {
        settingsTools_ = R(fieldLeft, settingsCard_.top + S(116), fieldRight,
                           settingsCard_.bottom - S(116));
    }
    if (settingsTab_ == 6) {
        const int scheduleBottom = buttonTop - S(20);
        const int listWidth = (fieldRight - fieldLeft) * 36 / 100;
        settingsScheduleList_ =
            R(fieldLeft, settingsCard_.top + S(126), fieldLeft + listWidth,
              scheduleBottom);
        const int detailLeft = settingsScheduleList_.right + S(14);
        settingsScheduleDetail_ =
            R(detailLeft, settingsCard_.top + S(126), fieldRight, scheduleBottom);
        settingsScheduleTitle_ =
            R(detailLeft, settingsCard_.top + S(144), fieldRight,
              settingsCard_.top + S(176));
        settingsSchedulePrompt_ =
            R(detailLeft, settingsCard_.top + S(204), fieldRight,
              settingsCard_.top + S(276));
        const int halfWidth = (fieldRight - detailLeft - S(10)) / 2;
        settingsScheduleType_ =
            R(detailLeft, settingsCard_.top + S(308), detailLeft + halfWidth,
              settingsCard_.top + S(340));
        settingsScheduleWhen_ =
            R(detailLeft + halfWidth + S(10), settingsCard_.top + S(308), fieldRight,
              settingsCard_.top + S(340));
        settingsScheduleTools_ =
            R(detailLeft, settingsCard_.top + S(370), fieldRight - S(84),
              settingsCard_.top + S(402));
        settingsScheduleToolsPick_ =
            R(fieldRight - S(78), settingsCard_.top + S(370), fieldRight,
              settingsCard_.top + S(402));
        settingsScheduleApproval_ =
            R(detailLeft, settingsCard_.top + S(432), detailLeft + S(180),
              settingsCard_.top + S(464));
        settingsScheduleInfo_ =
            R(detailLeft, settingsCard_.top + S(484), fieldRight, scheduleBottom);
        settingsScheduleNew_ =
            R(fieldLeft, settingsCard_.top + S(64), fieldLeft + S(72),
              settingsCard_.top + S(98));
        settingsScheduleDelete_ =
            R(fieldLeft + S(78), settingsCard_.top + S(64),
              fieldLeft + S(150), settingsCard_.top + S(98));
        settingsScheduleSave_ =
            R(fieldLeft + S(156), settingsCard_.top + S(64),
              fieldLeft + S(228), settingsCard_.top + S(98));
        settingsScheduleRun_ =
            R(fieldLeft + S(234), settingsCard_.top + S(64),
              fieldLeft + S(306), settingsCard_.top + S(98));
        settingsScheduleJson_ =
            R(fieldRight - S(88), settingsCard_.top + S(64), fieldRight,
              settingsCard_.top + S(98));
        settingsTools_ = R(fieldLeft, settingsCard_.top + S(116), fieldRight,
                           scheduleBottom);
    }
    if (settingsTab_ == 3) {
        const int skillListWidth = (fieldRight - fieldLeft) * 44 / 100;
        const int skillBottom = buttonTop - S(20);
        settingsSkillList_ =
            R(fieldLeft, settingsCard_.top + S(116), fieldLeft + skillListWidth,
              skillBottom);
        settingsSkillDetail_ =
            R(settingsSkillList_.right + S(10), settingsCard_.top + S(116),
              fieldRight, skillBottom);
        settingsTools_ = R(fieldLeft, settingsCard_.top + S(116), fieldRight,
                           skillBottom);
    }
    if (settingsTab_ == 4) {
        settingsMcpHint_ = R(fieldLeft, settingsCard_.top + S(64),
                             fieldRight - S(396), settingsCard_.top + S(104));
        settingsMcpNew_ = R(fieldRight - S(384), settingsCard_.top + S(66),
                            fieldRight - S(302), settingsCard_.top + S(102));
        settingsMcpDelete_ = R(fieldRight - S(294), settingsCard_.top + S(66),
                               fieldRight - S(212), settingsCard_.top + S(102));
        settingsMcpTest_ = R(fieldRight - S(204), settingsCard_.top + S(66),
                             fieldRight - S(122), settingsCard_.top + S(102));
        settingsMcpReload_ = R(fieldRight - S(114), settingsCard_.top + S(66),
                               fieldRight, settingsCard_.top + S(102));
        settingsMcpViewConfig_ =
            R(fieldLeft, settingsCard_.top + S(116), fieldLeft + S(82),
              settingsCard_.top + S(152));
        settingsMcpViewTools_ =
            R(fieldLeft + S(90), settingsCard_.top + S(116),
              fieldLeft + S(172), settingsCard_.top + S(152));
        settingsMcpList_ = R(fieldLeft, settingsCard_.top + S(158),
                             fieldLeft + S(300), settingsCard_.bottom - S(24));
        const int mcpLeft = settingsMcpList_.right + S(18);
        settingsMcpName_ = R(mcpLeft, settingsCard_.top + S(158),
                             fieldRight - S(132), settingsCard_.top + S(196));
        settingsMcpEnabled_ = R(fieldRight - S(124), settingsCard_.top + S(158),
                                fieldRight, settingsCard_.top + S(196));
        settingsMcpTransport_ = R(mcpLeft, settingsCard_.top + S(220),
                                  mcpLeft + S(130), settingsCard_.top + S(258));
        settingsMcpUrl_ = R(mcpLeft + S(138), settingsCard_.top + S(220),
                            fieldRight, settingsCard_.top + S(258));
        settingsMcpCommand_ = R(mcpLeft, settingsCard_.top + S(284), fieldRight,
                                settingsCard_.top + S(322));
        const int mcpCwdBottom = buttonTop - S(16);
        const int mcpCwdTop = mcpCwdBottom - S(38);
        const int mcpHeadersBottom = mcpCwdTop - S(32);
        const int mcpArgsTopNominal = settingsCard_.top + S(346);
        const int mcpBlockHeight = std::clamp(
            (mcpHeadersBottom - mcpArgsTopNominal - S(48)) / 3, S(30), S(180));
        const int mcpHeadersTop = mcpHeadersBottom - mcpBlockHeight;
        const int mcpEnvBottom = mcpHeadersTop - S(24);
        const int mcpEnvTop = mcpEnvBottom - mcpBlockHeight;
        const int mcpArgsBottom = mcpEnvTop - S(24);
        const int mcpArgsTop = mcpArgsBottom - mcpBlockHeight;
        settingsMcpArgs_ = R(mcpLeft, mcpArgsTop, fieldRight, mcpArgsBottom);
        settingsMcpEnv_ = R(mcpLeft, mcpEnvTop, fieldRight, mcpEnvBottom);
        settingsMcpHeaders_ =
            R(mcpLeft, mcpHeadersTop, fieldRight, mcpHeadersBottom);
        settingsMcpCwd_ = R(mcpLeft, mcpCwdTop, fieldRight - S(90), mcpCwdBottom);
        settingsMcpCwdBrowse_ = R(fieldRight - S(84), mcpCwdTop, fieldRight,
                                  mcpCwdBottom);
        settingsMcpToolList_ = R(mcpLeft, settingsCard_.top + S(146), fieldRight,
                                 settingsCard_.top + S(360));
        settingsMcpToolDetail_ =
            R(mcpLeft, settingsCard_.top + S(368), fieldRight, buttonTop - S(16));
    }
    settingsSave_ = R(fieldRight - saveWidth, buttonTop, fieldRight, buttonTop + buttonHeight);
    settingsCancel_ = R(settingsSave_.left - S(8) - cancelWidth, buttonTop,
                        settingsSave_.left - S(8), buttonTop + buttonHeight);
    settingsClose_ =
        R(settingsCard_.right - S(28) - S(38), settingsCard_.top + S(18),
          settingsCard_.right - S(28), settingsCard_.top + S(56));
    settingsSample_ = R(fieldLeft, buttonTop, fieldLeft + S(100), buttonTop + buttonHeight);

    const int approvalWidth = S(620);
    const int approvalHeight = S(470);
    const int approvalLeft = (width - approvalWidth) / 2;
    const int approvalTop = (height - approvalHeight) / 2;
    approvalCard_ = R(approvalLeft, approvalTop, approvalLeft + approvalWidth,
                      approvalTop + approvalHeight);
    approvalDetailBox_ = R(approvalCard_.left + S(28), approvalCard_.top + S(112),
                          approvalCard_.right - S(28),
                          approvalCard_.bottom - S(112));
    const int approvalButtonTop = approvalCard_.bottom - S(26) - buttonHeight;
    int approvalRight = approvalCard_.right - S(28);
    approvalAllow_ = R(approvalRight - S(104), approvalButtonTop, approvalRight,
                       approvalButtonTop + buttonHeight);
    approvalRight -= S(112);
    approvalSession_ = R(approvalRight - S(136), approvalButtonTop, approvalRight,
                         approvalButtonTop + buttonHeight);
    approvalRight -= S(144);
    approvalDeny_ = R(approvalRight - S(80), approvalButtonTop, approvalRight,
                      approvalButtonTop + buttonHeight);

    const int closeWidth = S(440);
    const int closeHeight = S(242);
    const int closeLeft = (width - closeWidth) / 2;
    const int closeTop = (height - closeHeight) / 2;
    closeCard_ = R(closeLeft, closeTop, closeLeft + closeWidth, closeTop + closeHeight);
    const int closePad = S(22);
    const int closeButtonHeight = S(36);
    const int gap = S(8);
    const int exitWidth = S(72);
    const int trayWidth = S(132);
    const int cancelWidth2 = S(72);
    int x = closeCard_.right - closePad;
    closeExit_ = R(x - exitWidth, closeCard_.bottom - closePad - closeButtonHeight, x,
                   closeCard_.bottom - closePad);
    x -= exitWidth + gap;
    closeTray_ = R(x - trayWidth, closeExit_.top, x, closeExit_.bottom);
    x -= trayWidth + gap;
    closeCancel_ = R(x - cancelWidth2, closeExit_.top, x, closeExit_.bottom);
    closeCheck_ = R(closeCard_.left + closePad, closeTray_.top - S(36),
                    closeCard_.left + closePad + S(160), closeTray_.top - S(14));
}

void AppWindow::layoutRemoteWorkspace() {
    if (!remoteWorkspaceOpen_) {
        remoteWorkspace_ = RECT{};
        remoteHeader_ = RECT{};
        remoteTerminalTab_ = RECT{};
        remoteFilesTab_ = RECT{};
        remoteExecutionTab_ = RECT{};
        remoteConsole_ = RECT{};
        remoteConsoleClear_ = RECT{};
        remoteConsoleFollow_ = RECT{};
        remoteConsoleScrollbar_ = RECT{};
        remoteConsoleThumb_ = RECT{};
        remoteBackButton_ = RECT{};
        remoteForwardButton_ = RECT{};
        remoteFullscreenButton_ = RECT{};
        remoteClose_ = RECT{};
        remoteDetails_ = RECT{};
        remoteTable_ = RECT{};
        remoteTableHeader_ = RECT{};
        remoteTransferBar_ = RECT{};
        btnSftpMore_ = RECT{};
        btnSftpFollow_ = RECT{};
        return;
    }
    remoteWorkspace_ = remoteFullscreen_ ? client_ : inspector_;
    const int pad = S(remoteFullscreen_ ? 20 : 10);
    const int inner = S(10);
    const int buttonH = S(30);
    const int headerH = S(88);
    remoteHeader_ = R(remoteWorkspace_.left + pad, remoteWorkspace_.top + pad,
                      remoteWorkspace_.right - pad,
                      remoteWorkspace_.top + pad + headerH);

    const int top = remoteHeader_.top + inner;
    remoteClose_ = R(remoteHeader_.right - inner - S(32), top,
                     remoteHeader_.right - inner, top + buttonH);
    remoteFullscreenButton_ = R(remoteClose_.left - S(6) - S(52), top,
                                remoteClose_.left - S(6), top + buttonH);
    remoteBackButton_ = R(remoteFullscreenButton_.left - S(6) - S(52), top,
                          remoteFullscreenButton_.left - S(6), top + buttonH);
    const int tabsLeft = remoteHeader_.left + inner;
    const int tabsAvailable = remoteBackButton_.left - S(8) - tabsLeft;
    const int tabW = std::clamp((tabsAvailable - S(8)) / 3, S(40), S(64));
    remoteTerminalTab_ = R(tabsLeft, top, tabsLeft + tabW, top + buttonH);
    remoteFilesTab_ = R(remoteTerminalTab_.right + S(4), top,
                        remoteTerminalTab_.right + S(4) + tabW, top + buttonH);
    remoteExecutionTab_ =
        R(remoteFilesTab_.right + S(4), top,
          remoteFilesTab_.right + S(4) + tabW, top + buttonH);
    remoteForwardButton_ =
        R(remoteHeader_.right - inner - S(64), top + buttonH + S(8),
          remoteHeader_.right - inner, top + buttonH + S(8) + buttonH);
    sftpHost_ = R(remoteHeader_.left + inner, top + buttonH + S(8),
                  remoteForwardButton_.left - S(8),
                  top + buttonH + S(8) + buttonH);

    const int contentTop = remoteHeader_.bottom + S(8);
    const int contentBottom = remoteWorkspace_.bottom - pad;
    const int contentLeft = remoteWorkspace_.left + pad;
    const int contentRight = remoteWorkspace_.right - pad;

    terminalPanel_ = RECT{};
    terminalHeader_ = RECT{};
    terminalHost_ = RECT{};
    terminalFullscreenButton_ = RECT{};
    terminalClose_ = RECT{};
    sftpPathField_ = RECT{};
    btnSftpRefresh_ = RECT{};
    btnSftpUp_ = RECT{};
    btnSftpFollow_ = RECT{};
    btnSftpUpload_ = RECT{};
    btnSftpDownload_ = RECT{};
    btnSftpDelete_ = RECT{};
    btnSftpMkdir_ = RECT{};
    btnSftpRename_ = RECT{};
    btnSftpMore_ = RECT{};
    remoteTable_ = RECT{};
    remoteTableHeader_ = RECT{};
    remoteDetails_ = RECT{};
    remoteTransferBar_ = RECT{};
    remoteConsole_ = RECT{};
    remoteConsoleClear_ = RECT{};
    remoteConsoleFollow_ = RECT{};
    remoteConsoleScrollbar_ = RECT{};
    remoteConsoleThumb_ = RECT{};

    if (remoteTab_ == RemoteTab::Terminal) {
        terminalOpen_ = true;
        terminalPanel_ = R(contentLeft, contentTop, contentRight, contentBottom);
        terminalScreen_ = R(terminalPanel_.left + S(10), terminalPanel_.top + S(10),
                            terminalPanel_.right - S(10),
                            terminalPanel_.bottom - S(10));
        return;
    }

    if (remoteTab_ == RemoteTab::Execution) {
        remoteConsole_ = R(contentLeft, contentTop, contentRight, contentBottom);
        const int controlTop = top + buttonH + S(8);
        remoteConsoleFollow_ = R(remoteHeader_.left + inner, controlTop,
                                 remoteHeader_.left + inner + S(92),
                                 controlTop + buttonH);
        remoteConsoleClear_ = R(remoteConsoleFollow_.right + S(8), controlTop,
                                remoteConsoleFollow_.right + S(8) + S(64),
                                controlTop + buttonH);
        remoteConsoleScrollbar_ =
            R(remoteConsole_.right - S(8), remoteConsole_.top + S(4),
              remoteConsole_.right - S(3), remoteConsole_.bottom - S(4));
        ensureRemoteConsole();
        return;
    }

    const int pathTop = contentTop;
    const int navW = S(46);
    const int navGap = S(6);
    btnSftpFollow_ = R(contentRight - navW, pathTop, contentRight,
                       pathTop + S(32));
    btnSftpRefresh_ = R(btnSftpFollow_.left - navGap - navW, pathTop,
                        btnSftpFollow_.left - navGap, pathTop + S(32));
    btnSftpUp_ = R(btnSftpRefresh_.left - navGap - navW, pathTop,
                   btnSftpRefresh_.left - navGap, pathTop + S(32));
    sftpPathField_ = R(contentLeft, pathTop, btnSftpUp_.left - S(8),
                       pathTop + S(32));
    remoteTransferBar_ = RECT{};
    const int actionH = S(32);
    const int actionTop = contentBottom - actionH;
    const bool compactActions = contentRight - contentLeft < S(500);
    if (compactActions) {
        const int gap = S(6);
        const int actionW =
            (contentRight - contentLeft - gap * 3) / 4;
        btnSftpUpload_ = R(contentLeft, actionTop, contentLeft + actionW,
                           actionTop + actionH);
        btnSftpDownload_ = R(btnSftpUpload_.right + gap, actionTop,
                             btnSftpUpload_.right + gap + actionW,
                             actionTop + actionH);
        btnSftpMkdir_ = R(btnSftpDownload_.right + gap, actionTop,
                          btnSftpDownload_.right + gap + actionW,
                          actionTop + actionH);
        btnSftpMore_ = R(btnSftpMkdir_.right + gap, actionTop,
                         btnSftpMkdir_.right + gap + actionW, actionTop + actionH);
    } else {
        btnSftpUpload_ = R(contentLeft, actionTop, contentLeft + S(72),
                           actionTop + actionH);
        btnSftpDownload_ = R(btnSftpUpload_.right + S(8), actionTop,
                             btnSftpUpload_.right + S(8) + S(72),
                             actionTop + actionH);
        btnSftpMkdir_ = R(btnSftpDownload_.right + S(8), actionTop,
                          btnSftpDownload_.right + S(8) + S(84),
                          actionTop + actionH);
        btnSftpRename_ = R(btnSftpMkdir_.right + S(8), actionTop,
                           btnSftpMkdir_.right + S(8) + S(76),
                           actionTop + actionH);
        btnSftpDelete_ = R(btnSftpRename_.right + S(8), actionTop,
                           btnSftpRename_.right + S(8) + S(64),
                           actionTop + actionH);
    }
    sftpStatus_ = compactActions
                      ? RECT{}
                      : R(btnSftpDelete_.right + S(12), actionTop, contentRight,
                          actionTop + actionH);
    const int tableTop = sftpPathField_.bottom + S(8);
    const int tableBottom = actionTop - S(8);
    const bool showDetails =
        sftpDetailsVisible_ && contentRight - contentLeft >= S(760);
    if (showDetails) {
        const int detailsW = S(270);
        remoteDetails_ = R(contentRight - detailsW, tableTop, contentRight, tableBottom);
        remoteTable_ = R(contentLeft, tableTop, remoteDetails_.left - S(10), tableBottom);
    } else {
        remoteTable_ = R(contentLeft, tableTop, contentRight, tableBottom);
    }
    remoteTableHeader_ = R(remoteTable_.left, remoteTable_.top, remoteTable_.right,
                           remoteTable_.top + S(30));
    sftpList_ = RECT{};
}

void AppWindow::toggleSidebar() {
    sidebarCollapsed_ = !sidebarCollapsed_;
    layout();
    layoutControls();
    updateChildVisibility();
    savePanelState();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::toggleInspector() {
    inspectorCollapsed_ = !inspectorCollapsed_;
    layout();
    layoutControls();
    updateChildVisibility();
    savePanelState();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::beginPanelResize(int panel, POINT point) {
    draggingPanel_ = panel;
    dragStartX_ = point.x;
    dragStartWidthPx_ =
        panel == 1 ? sidebar_.right : client_.right - inspector_.left;
    if (panel == 2 && activeTab_ == Hit::Tab7 && listSftp_ != nullptr &&
        ::IsWindowVisible(listSftp_)) {
        sftpResizeTopIndex_ = static_cast<int>(
            ::SendMessageW(listSftp_, LB_GETTOPINDEX, 0, 0));
        sftpResizeSnapshot_ = true;
        ::ShowWindow(listSftp_, SW_HIDE);
    }
    ::SetCapture(hwnd_);
}

void AppWindow::updatePanelResize(POINT point) {
    if (draggingPanel_ == 0) return;
    ::SetCursor(::LoadCursorW(nullptr, IDC_SIZEWE));
    const int delta = point.x - dragStartX_;
    int width = draggingPanel_ == 1 ? dragStartWidthPx_ + delta
                                    : dragStartWidthPx_ - delta;
    const int minPx = draggingPanel_ == 1 ? S(200) : S(280);
    const int maxPx = draggingPanel_ == 1 ? S(420) : S(600);
    const int otherWidth =
        draggingPanel_ == 1 ? inspector_.right - inspector_.left : sidebar_.right;
    const int allowedMax =
        std::max(minPx, std::min(maxPx, static_cast<int>(client_.right) -
                                             otherWidth - S(380)));
    width = std::clamp(width, minPx, allowedMax);
    const int dip = ::MulDiv(width, 96, dpi_);
    if (draggingPanel_ == 1) {
        sidebarWidthDip_ = std::clamp(dip, 200, 420);
    } else {
        inspectorWidthDip_ = std::clamp(dip, 280, 600);
    }
    layout();
    layoutControls();
    updateChildVisibility();
    if (terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    }
    if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Execution) {
        ensureRemoteConsole();
    }
    ::RedrawWindow(hwnd_, nullptr, nullptr,
                   RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
}

void AppWindow::endPanelResize() {
    if (draggingPanel_ == 0) return;
    draggingPanel_ = 0;
    if (::GetCapture() == hwnd_) ::ReleaseCapture();
    if (sftpResizeSnapshot_) {
        sftpResizeSnapshot_ = false;
        updateChildVisibility();
        if (listSftp_ != nullptr) {
            ::InvalidateRect(listSftp_, nullptr, TRUE);
            ::UpdateWindow(listSftp_);
        }
    }
    savePanelState();
}

void AppWindow::savePanelState() {
    settings_.window.sidebarWidth = std::clamp(sidebarWidthDip_, 200, 420);
    settings_.window.sidebarCollapsed = sidebarCollapsed_;
    settings_.window.inspectorWidth = std::clamp(inspectorWidthDip_, 280, 600);
    settings_.window.inspectorCollapsed = inspectorCollapsed_;
    controller_->saveSettings(settings_);
}

void AppWindow::onPaint() {
    PAINTSTRUCT ps{};
    ::BeginPaint(hwnd_, &ps);
    if (renderer_.beginDraw()) {
        paint(ps.rcPaint);
        renderer_.endDraw();
    }
    ::EndPaint(hwnd_, &ps);
}

void AppWindow::onSize(int width, int height) {
    selectionAnchor_ = SelectionPos{};
    selectionFocus_ = SelectionPos{};
    selecting_ = false;
    if (width <= 0 || height <= 0) return;
    renderer_.resize(static_cast<UINT>(width), static_cast<UINT>(height));
    layout();
    layoutControls();
    if (terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    }
    if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Execution) {
        ensureRemoteConsole();
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::onDpiChanged(WPARAM wParam, LPARAM lParam) {
    selectionAnchor_ = SelectionPos{};
    selectionFocus_ = SelectionPos{};
    selecting_ = false;
    dpi_ = HIWORD(wParam);
    const auto* suggested = reinterpret_cast<const RECT*>(lParam);
    ::SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                   suggested->right - suggested->left, suggested->bottom - suggested->top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
    renderer_.clearFormats();
    recreateFonts();
    layout();
    layoutControls();
    if (terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    }
    if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Execution) {
        ensureRemoteConsole();
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::onMouseMove(POINT point) {
    mousePoint_ = point;
    if (draggingPanel_ != 0) {
        updatePanelResize(point);
        return;
    }
    if (remoteConsoleScrollDragging_) {
        updateRemoteConsoleScroll(point);
        return;
    }
    if (terminalHostMenuOpen_) {
        const int index = terminalHostMenuIndexAt(point);
        if (index != terminalHostMenuHot_) {
            terminalHostMenuHot_ = index;
            ::InvalidateRect(hwnd_, &terminalHostMenu_, FALSE);
        }
    }
    if (terminalVisible() && terminalSelecting_) {
        updateTerminalSelection(point, false);
        return;
    }
    if (remoteWorkspaceOpen_ && !settingsOpen_ && !closePrompt_ &&
        inRect(remoteWorkspace_, point) &&
        !(remoteTab_ == RemoteTab::Terminal && inRect(terminalPanel_, point))) {
        const Hit remoteHit = hitTest(point);
        if (hot_ != remoteHit) {
            hot_ = remoteHit;
            ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
        }
        const int row = remoteTab_ == RemoteTab::Files ? sftpRowAt(point) : -1;
        if (sftpHoverRow_ != row) {
            sftpHoverRow_ = row;
            ::InvalidateRect(hwnd_, &remoteTable_, FALSE);
        }
        if (row >= 0 || remoteHit != Hit::None) {
            ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
        } else {
            ::SetCursor(::LoadCursorW(nullptr, IDC_ARROW));
        }
        return;
    }
    if (selecting_) {
        updateSelection(point);
        return;
    }
    if (sidebarScrollbarDragging_) {
        dragSidebarScrollbar(point);
        return;
    }
    if (downPersona_ >= 0 && (::GetCapture() == hwnd_)) {
        if (std::abs(point.y - personaDragStartY_) > S(8)) {
            personaDragging_ = true;
        }
        return;
    }
    if (downWorkspace_ >= 0 && (::GetCapture() == hwnd_)) {
        if (std::abs(point.y - workspaceDragStartY_) > S(8)) {
            workspaceDragging_ = true;
        }
        return;
    }
    if (!trackingMouse_) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd_, 0};
        ::TrackMouseEvent(&track);
        trackingMouse_ = true;
    }
    const int removeIndex = pendingImageRemoveAt(point);
    if (removeIndex != hotImageRemove_) {
        hotImageRemove_ = removeIndex;
        if (!empty(imageStrip_)) {
            ::InvalidateRect(hwnd_, &imageStrip_, FALSE);
        }
        updateCursor(point);
    }
    const int personaIndex = personaIndexAt(point);
    if (personaIndex != hoverPersona_) {
        hoverPersona_ = personaIndex;
        ::InvalidateRect(hwnd_, &sidebar_, FALSE);
    }
    const int sessionIndex = sessionIndexAt(point);
    if (sessionIndex != hoverSession_) {
        hoverSession_ = sessionIndex;
        ::InvalidateRect(hwnd_, &sidebar_, FALSE);
    }
    const Hit hit = hitTest(point);
    if (hit != hot_) {
        const RECT combined = unite(hitRect(hot_), hitRect(hit));
        hot_ = hit;
        if (!empty(combined)) {
            RECT inflated = combined;
            ::InflateRect(&inflated, S(4), S(4));
            ::InvalidateRect(hwnd_, &inflated, FALSE);
        }
        updateCursor(point);
    }
}

void AppWindow::onLeftDown(POINT point) {
    mousePoint_ = point;
    if (remoteWorkspaceOpen_ && !settingsOpen_ && !closePrompt_ &&
        inRect(remoteWorkspace_, point) &&
        !(remoteTab_ == RemoteTab::Terminal && inRect(terminalPanel_, point))) {
        if (inRect(remoteTerminalTab_, point)) {
            setRemoteTab(RemoteTab::Terminal);
            return;
        }
        if (inRect(remoteFilesTab_, point)) {
            setRemoteTab(RemoteTab::Files);
            return;
        }
        if (inRect(remoteExecutionTab_, point)) {
            setRemoteTab(RemoteTab::Execution);
            return;
        }
        if (remoteTab_ == RemoteTab::Execution) {
            if (inRect(remoteConsoleScrollbar_, point)) {
                SessionRuntime* runtime = activeRuntime();
                if (runtime != nullptr && runtime->remoteConsole &&
                    runtime->remoteConsole->historySize() > 0) {
                    const int thumbHeight =
                        std::max(S(18), static_cast<int>(remoteConsoleThumb_.bottom -
                                                         remoteConsoleThumb_.top));
                    remoteConsoleScrollDragOffset_ =
                        inRect(remoteConsoleThumb_, point)
                            ? point.y - remoteConsoleThumb_.top
                            : thumbHeight / 2;
                    remoteConsoleScrollDragging_ = true;
                    updateRemoteConsoleScroll(point);
                    ::SetCapture(hwnd_);
                }
                return;
            }
            if (inRect(remoteConsoleFollow_, point)) {
                if (SessionRuntime* runtime = activeRuntime()) {
                    runtime->remoteConsoleFollow = true;
                    if (runtime->remoteConsole) runtime->remoteConsole->scrollToBottom();
                }
                ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
                return;
            }
            if (inRect(remoteConsoleClear_, point)) {
                if (SessionRuntime* runtime = activeRuntime()) {
                    if (runtime->remoteConsole) runtime->remoteConsole->reset();
                    runtime->remoteToolBytes.clear();
                    runtime->remoteToolProgress.clear();
                    runtime->remoteStreamedTools.clear();
                    runtime->remoteConsoleFollow = true;
                    runtime->remoteConsoleLastCr = false;
                    runtime->remoteConsoleHasOutput = false;
                }
                ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
                return;
            }
        }
        if (inRect(remoteBackButton_, point)) {
            collapseRemoteWorkspace();
            return;
        }
        if (inRect(remoteFullscreenButton_, point)) {
            toggleRemoteFullscreen();
            return;
        }
        if (inRect(remoteClose_, point)) {
            closeRemoteWorkspace();
            return;
        }
        if (remoteTab_ == RemoteTab::Files) {
            const Hit hit = hitTest(point);
            switch (hit) {
                case Hit::SftpRefresh: loadSftpList(); return;
                case Hit::SftpFollow: followTerminalDirectory(); return;
                case Hit::SftpUp: {
                    std::string path = sftpCurrentPath();
                    const size_t slash = path.find_last_of('/');
                    if (slash == std::string::npos || slash == 0) {
                        path = "/";
                    } else {
                        path.erase(slash);
                    }
                    if (edSftpPath_ != nullptr) {
                        ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
                    }
                    loadSftpList();
                    return;
                }
                case Hit::SftpUpload: uploadSftpFile(); return;
                case Hit::SftpDownload: downloadSftpFile(); return;
                case Hit::SftpDelete: deleteSftpEntry(); return;
                case Hit::SftpMkdir: newSftpFolder(); return;
                case Hit::SftpRename: renameSftpEntry(); return;
                case Hit::RemoteMore: showSftpMoreMenu(point); return;
                default: break;
            }
            const int row = sftpRowAt(point);
            if (row >= 0) {
                const bool toggle = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool range = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
                selectSftpRow(row, toggle, range);
            } else if (inRect(remoteTable_, point)) {
                sftpSelection_.clear();
                ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
            }
            return;
        }
    }
    if (terminalVisible()) {
        if (terminalHostMenuOpen_) {
            const int index = terminalHostMenuIndexAt(point);
            if (index >= 0 && index < static_cast<int>(terminalHostMenuItems_.size())) {
                const std::string hostId = terminalHostMenuItems_[index].second;
                closeTerminalHostMenu();
                switchTerminalHost(hostId);
            } else {
                closeTerminalHostMenu();
            }
            down_ = Hit::None;
            return;
        }
        if (inRect(terminalClose_, point)) {
            closeTerminal();
        } else if (inRect(terminalFullscreenButton_, point)) {
            toggleTerminalFullscreen();
        } else if (inRect(terminalHost_, point)) {
            showTerminalHostMenu();
        } else if (inRect(terminalScreen_, point)) {
            focusTerminal();
            updateTerminalSelection(point, true);
            ::SetCapture(hwnd_);
        } else if (inRect(terminalPanel_, point)) {
            focusTerminal();
        } else if (terminalFullscreen_) {
            focusTerminal();
        } else {
            blurTerminal();
        }
        down_ = Hit::None;
        if (terminalFullscreen_ || inRect(terminalPanel_, point)) return;
    }
    if (imageViewerOpen_) {
        imageViewerOpen_ = false;
        viewerImage_.clear();
        viewerImageKey_ = 0;
        updateChildVisibility();
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (!settingsOpen_ && !closePrompt_ && !approvalOpen_) {
        const int removeIndex = pendingImageRemoveAt(point);
        if (removeIndex >= 0) {
            const size_t index = static_cast<size_t>(removeIndex);
            if (index < pendingImages_.size()) {
                pendingImages_.erase(pendingImages_.begin() +
                                     static_cast<std::ptrdiff_t>(index));
            }
            if (index < pendingImageBytes_.size()) {
                pendingImageBytes_.erase(pendingImageBytes_.begin() +
                                         static_cast<std::ptrdiff_t>(index));
            }
            if (index < pendingImageKeys_.size()) {
                pendingImageKeys_.erase(pendingImageKeys_.begin() +
                                        static_cast<std::ptrdiff_t>(index));
            }
            hotImageRemove_ = -1;
            layout();
            layoutControls();
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }

    if (!settingsOpen_ && !closePrompt_ && !approvalOpen_) {
        const Hit panelHit = hitTest(point);
        if (panelHit == Hit::SidebarToggle) {
            down_ = Hit::None;
            toggleSidebar();
            return;
        }
        if (panelHit == Hit::InspectorToggle) {
            down_ = Hit::None;
            toggleInspector();
            return;
        }
        if (panelHit == Hit::SidebarSplitter) {
            beginPanelResize(1, point);
            down_ = Hit::None;
            return;
        }
        if (panelHit == Hit::InspectorSplitter) {
            beginPanelResize(2, point);
            down_ = Hit::None;
            return;
        }
        if (panelHit == Hit::SidebarRail) {
            down_ = Hit::None;
            toggleSidebar();
            return;
        }
        if (panelHit == Hit::InspectorRail) {
            down_ = Hit::None;
            toggleInspector();
            return;
        }
    }

    if (settingsOpen_ && settingsTab_ == 9) {
        const auto& definitions = themeCatalog();
        for (size_t i = 0; i < settingsThemeCards_.size() &&
                           i < definitions.size();
             ++i) {
            if (!inRect(settingsThemeCards_[i], point)) continue;
            applyThemeById(definitions[i].id);
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }

    if (settingsOpen_ && settingsTab_ == 3 && inRect(settingsSkillList_, point)) {
        const int headerBottom = settingsSkillList_.top + S(24);
        const int firstRow = headerBottom + S(6);
        const int rowHeight = S(52);
        if (point.y >= firstRow && point.y < settingsSkillList_.bottom - S(6)) {
            const int index = (point.y - firstRow) / rowHeight;
            if (index >= 0 && index < static_cast<int>(skills_.size())) {
                settingsSkillIndex_ = index;
                refreshSkillDetail();
                ::InvalidateRect(hwnd_, &settingsSkillList_, FALSE);
            }
        }
        return;
    }

    if (settingsOpen_ && !approvalOpen_ && focusFormFieldAt(point)) {
        return;
    }

    if (!settingsOpen_ && !closePrompt_ && !approvalOpen_) {
        if (!empty(sidebarScrollbar_) && inRect(sidebarScrollbar_, point)) {
            sidebarScrollbarDragging_ = true;
            sidebarScrollbarDragOffset_ =
                inRect(sidebarScrollbarThumb_, point)
                    ? point.y - sidebarScrollbarThumb_.top
                    : (sidebarScrollbarThumb_.bottom -
                       sidebarScrollbarThumb_.top) /
                          2;
            dragSidebarScrollbar(point);
            ::SetCapture(hwnd_);
            return;
        }
        const int personaIndex = personaIndexAt(point);
        if (personaIndex >= 0) {
            downPersona_ = personaIndex;
            personaDragStartY_ = point.y;
            personaDragging_ = false;
            down_ = Hit::PersonaRow;
            setFocusItem(FocusItem{Hit::PersonaRow, personaIndex, nullptr});
            ::SetCapture(hwnd_);
            return;
        }
        const int workspaceIndex = workspaceIndexAt(point);
        if (workspaceIndex >= 0) {
            downWorkspace_ = workspaceIndex;
            workspaceDragStartY_ = point.y;
            workspaceDragging_ = false;
            down_ = Hit::WorkspaceRow;
            ::SetCapture(hwnd_);
            return;
        }
        const int index = sessionIndexAt(point);
        if (index >= 0) {
            setFocusItem(FocusItem{Hit::SessionRow, index, nullptr});
        } else {
    const Hit hit = hitTest(point);
            if (hit != Hit::None && hit != Hit::Overlay &&
                hit != Hit::SettingsOverlay) {
                setFocusItem(FocusItem{hit, -1, nullptr});
            } else if (hit == Hit::None) {
                focusHit_ = Hit::None;
                focusSession_ = -1;
                ::SetFocus(hwnd_);
                ::InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }
    } else if (!approvalOpen_) {
        const Hit hit = hitTest(point);
        if (hit != Hit::None && hit != Hit::Overlay && hit != Hit::SettingsOverlay) {
            setFocusItem(FocusItem{hit, -1, nullptr});
        }
    }

    if (!settingsOpen_ && !closePrompt_ && !approvalOpen_) {
        for (const auto& hit : imageHits_) {
            if (inRect(hit.rect, point)) {
                viewerImage_ = hit.dataUrl;
                viewerImageKey_ = hit.key;
                imageViewerOpen_ = true;
                clearSelection();
                updateChildVisibility();
                ::InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }
        }
    }
    if (!settingsOpen_ && !closePrompt_ && !approvalOpen_ && activeTab_ == Hit::Tab0) {
        for (const auto& hit : sshConnectionHits_) {
            if (inRect(hit.terminal, point)) {
                down_ = Hit::None;
                activateSshConnection(hit.hostId, 1);
                return;
            }
            if (inRect(hit.files, point)) {
                down_ = Hit::None;
                activateSshConnection(hit.hostId, 2);
                return;
            }
            if (inRect(hit.close, point)) {
                down_ = Hit::None;
                disconnectSshConnection(hit.hostId);
                return;
            }
        }
    }
    if (!settingsOpen_ && !closePrompt_ && !approvalOpen_ && activeTab_ == Hit::Tab5) {
        for (const auto& action : scheduleActions_) {
            if (!inRect(action.rect, point)) continue;
            down_ = Hit::None;
            if (action.action == 1) {
                toggleScheduleTask(action.taskId);
            } else if (action.action == 2) {
                editScheduleTask(action.taskId);
            } else if (action.action == 3) {
                deleteScheduleTask(action.taskId);
            }
            return;
        }
        for (const auto& [rect, id] : scheduleCardRects_) {
            if (inRect(rect, point)) {
                down_ = Hit::None;
                editScheduleTask(id);
                return;
            }
        }
    }
    if (!settingsOpen_ && !closePrompt_ && !approvalOpen_ && activeTab_ == Hit::Tab2) {
        for (const auto& entry : jobStopRects_) {
            if (inRect(entry.first, point)) {
                std::string error;
                agent::JobManager::instance().kill(entry.second, error);
                ::InvalidateRect(hwnd_, &inspector_, FALSE);
                return;
            }
        }
        for (const auto& entry : remoteJobStopRects_) {
            if (inRect(entry.first, point)) {
                const HWND target = hwnd_;
                const std::string id = entry.second;
                std::thread([this, target, id]() {
                    std::string error;
                    agent::killRemoteJob(id, ssh_, error);
                    if (target != nullptr) {
                        ::PostMessageW(target, kSshConnectionsMessage, 0, 0);
                    }
                }).detach();
                ::InvalidateRect(hwnd_, &inspector_, FALSE);
                return;
            }
        }
    }
    if (!settingsOpen_ && !closePrompt_ && !approvalOpen_ &&
        inRect(transcript_, point) && toolCallHitAt(point) == nullptr &&
        thinkingHitAt(point) == nullptr && compactHitAt(point) == nullptr &&
        markdownHitAt(point) == nullptr) {
        int block = 0;
        int offset = 0;
        if (blockAtPoint(point, block, offset)) {
            startSelection(point);
            downSession_ = -1;
            down_ = Hit::None;
            return;
        }
        clearSelection();
    }
    downSession_ = settingsOpen_ || closePrompt_ ? -1 : sessionIndexAt(point);
    if (downSession_ >= 0) {
        down_ = Hit::SessionRow;
        ::SetCapture(hwnd_);
        return;
    }
    down_ = hitTest(point);
    if (down_ != Hit::None && down_ != Hit::Overlay && down_ != Hit::SettingsOverlay) {
        ::SetCapture(hwnd_);
    }
}

void AppWindow::onLeftUp(POINT point) {
    if (draggingPanel_ != 0) {
        endPanelResize();
        down_ = Hit::None;
        return;
    }
    if (remoteConsoleScrollDragging_) {
        updateRemoteConsoleScroll(point);
        remoteConsoleScrollDragging_ = false;
        if (::GetCapture() == hwnd_) ::ReleaseCapture();
        down_ = Hit::None;
        return;
    }
    if (terminalVisible() && terminalSelecting_) {
        updateTerminalSelection(point, false);
        terminalSelecting_ = false;
        if (::GetCapture() == hwnd_) ::ReleaseCapture();
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (selecting_) {
        selecting_ = false;
        if (::GetCapture() == hwnd_) ::ReleaseCapture();
        return;
    }
    if (sidebarScrollbarDragging_) {
        sidebarScrollbarDragging_ = false;
        if (::GetCapture() == hwnd_) ::ReleaseCapture();
        ::InvalidateRect(hwnd_, &sidebar_, FALSE);
        return;
    }
    if (!settingsOpen_ && !closePrompt_) {
        if (const CompactHit* hit = compactHitAt(point)) {
            executeCompactHit(*hit);
            downSession_ = -1;
            down_ = Hit::None;
            if (::GetCapture() == hwnd_) ::ReleaseCapture();
            return;
        }
        if (const ThinkingHit* hit = thinkingHitAt(point)) {
            toggleThinking(hit->index, hit->streaming);
            downSession_ = -1;
            down_ = Hit::None;
            if (::GetCapture() == hwnd_) ::ReleaseCapture();
            return;
        }
        if (const ToolHit* hit = toolCallHitAt(point)) {
            toggleToolCall(hit->key);
            downSession_ = -1;
            down_ = Hit::None;
            if (::GetCapture() == hwnd_) ::ReleaseCapture();
            return;
        }
        if (const MarkdownHit* hit = markdownHitAt(point)) {
            executeMarkdownHit(*hit);
            downSession_ = -1;
            down_ = Hit::None;
            if (::GetCapture() == hwnd_) ::ReleaseCapture();
            return;
        }
    }
    if (down_ == Hit::PersonaRow) {
        const int index = personaIndexAt(point);
        if (personaDragging_ && index >= 0 && index != downPersona_) {
            const std::string id =
                controller_->personas()[static_cast<size_t>(downPersona_)].id;
            std::string error;
            if (!controller_->movePersona(id, index - downPersona_, error)) {
                showToast(L"移动人设失败" + core::toWide(error));
            }
            refreshPersonaView();
        } else if (!personaDragging_ && index == downPersona_) {
            switchPersona(index);
        }
        downPersona_ = -1;
        personaDragging_ = false;
        down_ = Hit::None;
        if (::GetCapture() == hwnd_) ::ReleaseCapture();
        return;
    }
    if (down_ == Hit::WorkspaceRow) {
        const int index = workspaceIndexAt(point);
        if (index >= 0 && downWorkspace_ >= 0 &&
            downWorkspace_ < static_cast<int>(workspaceRows_.size())) {
            const WorkspaceRowInfo source = workspaceRows_[downWorkspace_];
            const WorkspaceRowInfo target = workspaceRows_[index];
            if (workspaceDragging_ && source.activePersona &&
                target.activePersona && source.personaId == target.personaId) {
                std::string error;
                if (!controller_->moveWorkspace(source.workspaceId,
                                                index - downWorkspace_, error)) {
                    showToast(L"移动工作空间失败" + core::toWide(error));
                }
            } else if (!workspaceDragging_ && index == downWorkspace_) {
                const std::string key = workspaceCollapseKey(
                    target.personaId, target.workspaceId);
                if (!target.activePersona ||
                    target.path != activeWorkspacePath()) {
                    collapsedWorkspaces_.erase(key);
                    persistCollapsedWorkspaces();
                    if (!target.activePersona) {
                        const auto& personas = controller_->personas();
                        for (size_t pi = 0; pi < personas.size(); ++pi) {
                            if (personas[pi].id != target.personaId) continue;
                            switchPersona(static_cast<int>(pi));
                            break;
                        }
                    }
                    if (target.path != activeWorkspacePath()) {
                        switchWorkspace(target.path);
                    }
                    recentWorkspaceActivation_ = target.path;
                    recentWorkspaceActivationAt_ = ::GetTickCount64();
                }
            }
        }
        downWorkspace_ = -1;
        workspaceDragging_ = false;
        down_ = Hit::None;
        layout();
        layoutControls();
        ::InvalidateRect(hwnd_, &sidebar_, FALSE);
        if (::GetCapture() == hwnd_) ReleaseCapture();
        return;
    }
    if (down_ == Hit::SessionRow) {
        const int index = sessionIndexAt(point);
        if (index == downSession_) openSession(index);
        downSession_ = -1;
        down_ = Hit::None;
        if (::GetCapture() == hwnd_) ::ReleaseCapture();
        return;
    }
    const Hit hit = hitTest(point);
    if (hit == down_) activate(hit);
    down_ = Hit::None;
    if (::GetCapture() == hwnd_) ::ReleaseCapture();
}

void AppWindow::onTrayEvent(WPARAM wParam, LPARAM lParam) {
    (void)wParam;
    const UINT event = LOWORD(lParam);
    if (event == WM_LBUTTONUP || event == WM_LBUTTONDBLCLK) {
        restoreFromTray();
        return;
    }
    if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) {
        POINT point{};
        ::GetCursorPos(&point);
        const int command = tray_.popupMenu(hwnd_, point);
        if (command == platform::TrayIcon::kShow) {
            restoreFromTray();
        } else if (command == platform::TrayIcon::kNewChat) {
            restoreFromTray();
            startNewChat();
        } else if (command == platform::TrayIcon::kExit) {
            saveWindowState();
            controller_->saveSettings(settings_);
            exitApp();
        }
    }
}

void AppWindow::drawTextIn(const std::wstring& text, int sizePx, bool mono, const RECT& box,
                           D2D1_COLOR_F color, HAlign align, VAlign valign, bool wrap,
                           int weight) {
    renderer_.text(text, static_cast<float>(S(sizePx)), mono, rectF(box), color, align,
                   valign, wrap, weight);
}

void AppWindow::drawButton(const RECT& box, const std::wstring& label, int kind, bool enabled,
                           bool hot) {
    const float radius = static_cast<float>(squareButtons_ ? 0 : S(8));
    D2D1_COLOR_F fill = theme_.surfaceAlt;
    D2D1_COLOR_F textColor = theme_.subtext;
    switch (kind) {
        case 0:
            fill = enabled ? (hot ? theme_.accentHover : theme_.accent) : theme_.surfaceAlt;
            textColor = enabled ? theme_.onAccent : theme_.faint;
            break;
        case 1:
            fill = hot && enabled ? theme_.hover : theme_.surface;
            textColor = enabled ? theme_.text : theme_.faint;
            break;
        case 2:
            fill = hot && enabled ? theme_.hover : D2D1::ColorF(0, 0, 0, 0);
            textColor = enabled ? theme_.text : theme_.faint;
            break;
        case 3:
            fill = enabled ? (hot ? theme_.dangerHover : theme_.danger) : theme_.surfaceAlt;
            textColor = enabled ? theme_.onAccent : theme_.faint;
            break;
        default:
            break;
    }
    if (kind != 2) renderer_.fillRound(rectF(box), radius, fill);
    if (kind == 1) renderer_.strokeRound(rectF(box), radius, theme_.border, 1.0f);
    drawTextIn(label, 13, false, box, textColor, HAlign::Center, VAlign::Middle, false,
               kind == 0 ? 600 : 400);
}

void AppWindow::paint(const RECT& dirty) {
    const bool forceFull = renderer_.takeFullPaint();
    if (empty(dirty) && !forceFull) return;

    const bool overlays = closePrompt_ || settingsOpen_ || approvalOpen_ ||
                          imageViewerOpen_ || terminalFullscreen_ ||
                          remoteFullscreen_ || terminalHostMenuOpen_ ||
                          !toast_.empty();
    const bool full = forceFull || overlays || containsRect(dirty, client_);
    const RECT clip = full ? client_ : dirty;
    if (full) {
        renderer_.clear(theme_.bg);
    } else {
        if (empty(clip)) return;
        renderer_.fill(rectF(clip), theme_.bg);
        renderer_.pushClip(rectF(clip));
    }

    const auto touches = [&](const RECT& rect) { return full || intersects(clip, rect); };
    if (touches(topbar_)) paintTopbar();
    if (touches(sidebar_)) paintSidebar();
    if (remoteWorkspaceOpen_ && remoteFullscreen_) {
        paintRemoteWorkspace();
    } else {
        if (full) {
            paintCenter();
        } else {
            if (touches(centerCard_)) paintCenterBackground();
            if (touches(transcript_)) paintTranscript();
            if (touches(composerField_) || touches(imageStrip_) ||
                touches(contextBar_) || touches(contextInfo_) ||
                touches(btnSend_) || touches(btnImage_) ||
                touches(btnComposerMode_) || touches(btnComposerApproval_) ||
                touches(btnCompact_) || touches(btnUndo_)) {
                paintComposer();
            }
        }
        if (touches(inspector_)) paintInspector();
        if (remoteWorkspaceOpen_) paintRemoteWorkspace();
    }
    if (closePrompt_) paintClosePrompt();
    if (settingsOpen_) paintSettings();
    if (approvalOpen_) paintApproval();
    if (imageViewerOpen_) paintImageViewer();
    if (!remoteWorkspaceOpen_ && terminalVisible() && touches(terminalPanel_)) {
        paintTerminal();
    }
    paintFocusRing();
    if (!toast_.empty()) paintToast();

    if (!full) renderer_.popClip();
}
void AppWindow::paintTopbar() {
    renderer_.fill(rectF(topbar_), theme_.surface);
    renderer_.line(D2D1::Point2F(0.0f, static_cast<float>(topbar_.bottom)),
                   D2D1::Point2F(static_cast<float>(client_.right),
                                 static_cast<float>(topbar_.bottom)),
                   theme_.border, 1.0f);

    const RECT logo = R(S(16), topbar_.top + S(7), S(40), topbar_.top + S(31));
    renderer_.fillRound(rectF(logo), static_cast<float>(S(6)), theme_.accent);
    drawTextIn(L"B", 13, false, logo, theme_.onAccent, HAlign::Center, VAlign::Middle,
               false, 700);

    drawTextIn(L"Benben Agent", 13, false,
               R(S(48), topbar_.top, btnWindowMin_.left - S(12), topbar_.bottom),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);

    const auto paintCaptionButton = [&](const RECT& box, Hit hit, bool close) {
        const bool hot = hot_ == hit;
        const D2D1_COLOR_F hoverColor = close ? theme_.windowCloseHover : theme_.hover;
        const D2D1_COLOR_F iconColor =
            close && hot ? theme_.windowCloseText : (hot ? theme_.text : theme_.subtext);
        if (hot) {
            renderer_.fillRound(rectF(box), static_cast<float>(S(4)), hoverColor);
        }
        const int cx = (box.left + box.right) / 2;
        const int cy = (box.top + box.bottom) / 2;
        if (hit == Hit::WindowMin) {
            renderer_.line(D2D1::Point2F(static_cast<float>(cx - S(5)),
                                         static_cast<float>(cy)),
                           D2D1::Point2F(static_cast<float>(cx + S(5)),
                                         static_cast<float>(cy)),
                           iconColor, 1.2f);
        } else if (hit == Hit::WindowMax) {
            const auto rectIcon = [&](int left, int top, int right, int bottom) {
                renderer_.line(D2D1::Point2F(static_cast<float>(left),
                                             static_cast<float>(top)),
                               D2D1::Point2F(static_cast<float>(right),
                                             static_cast<float>(top)),
                               iconColor, 1.2f);
                renderer_.line(D2D1::Point2F(static_cast<float>(right),
                                             static_cast<float>(top)),
                               D2D1::Point2F(static_cast<float>(right),
                                             static_cast<float>(bottom)),
                               iconColor, 1.2f);
                renderer_.line(D2D1::Point2F(static_cast<float>(right),
                                             static_cast<float>(bottom)),
                               D2D1::Point2F(static_cast<float>(left),
                                             static_cast<float>(bottom)),
                               iconColor, 1.2f);
                renderer_.line(D2D1::Point2F(static_cast<float>(left),
                                             static_cast<float>(bottom)),
                               D2D1::Point2F(static_cast<float>(left),
                                             static_cast<float>(top)),
                               iconColor, 1.2f);
            };
            if (::IsZoomed(hwnd_)) {
                rectIcon(cx - S(6), cy - S(6), cx + S(3), cy + S(3));
                rectIcon(cx - S(3), cy - S(3), cx + S(6), cy + S(6));
            } else {
                rectIcon(cx - S(5), cy - S(5), cx + S(5), cy + S(5));
            }
        } else {
            renderer_.line(D2D1::Point2F(static_cast<float>(cx - S(5)),
                                         static_cast<float>(cy - S(5))),
                           D2D1::Point2F(static_cast<float>(cx + S(5)),
                                         static_cast<float>(cy + S(5))),
                           iconColor, 1.2f);
            renderer_.line(D2D1::Point2F(static_cast<float>(cx + S(5)),
                                         static_cast<float>(cy - S(5))),
                           D2D1::Point2F(static_cast<float>(cx - S(5)),
                                         static_cast<float>(cy + S(5))),
                           iconColor, 1.2f);
        }
    };
    paintCaptionButton(btnWindowMin_, Hit::WindowMin, false);
    paintCaptionButton(btnWindowMax_, Hit::WindowMax, false);
    paintCaptionButton(btnWindowClose_, Hit::WindowClose, true);
}

void AppWindow::paintSidebar() {
    renderer_.fill(rectF(sidebar_), theme_.surface);
    renderer_.line(D2D1::Point2F(static_cast<float>(sidebar_.right),
                                 static_cast<float>(sidebar_.top)),
                   D2D1::Point2F(static_cast<float>(sidebar_.right),
                                 static_cast<float>(sidebar_.bottom)),
                   theme_.border, 1.0f);
    if (sidebarCollapsed_) {
        if (hot_ == Hit::SidebarRail) {
            renderer_.fill(rectF(sidebar_), theme_.hover);
        }
        const int arrowTop = sidebar_.top + S(10);
        drawTextIn(L"\u203A", 18, false,
                   R(sidebar_.left, arrowTop, sidebar_.right, arrowTop + S(32)),
                   hot_ == Hit::SidebarRail ? theme_.accent : theme_.subtext,
                   HAlign::Center, VAlign::Middle, false, 600);
        return;
    }
    if (hot_ == Hit::SidebarSplitter || draggingPanel_ == 1) {
        renderer_.fill(rectF(sidebarSplitter_), theme_.accentSoft);
    }
    drawButton(sidebarToggle_, L"\u2039", 1, true, hot_ == Hit::SidebarToggle);

    renderer_.fillRound(rectF(btnNewChat_), static_cast<float>(S(9)),
                        hot_ == Hit::NewChat ? theme_.accentHover : theme_.accent);
    drawTextIn(L"+  新建对话", 13, false, btnNewChat_, theme_.onAccent, HAlign::Center,
               VAlign::Middle, false, 600);

    const RECT sidebarContentClip =
        R(sidebar_.left, btnNewChat_.bottom + S(6), sidebar_.right,
          btnSettings_.top - S(6));
    renderer_.pushClip(rectF(sidebarContentClip));
    static const std::vector<domain::Persona> kNoPersonas;
    const auto& allPersonas =
        controller_ == nullptr ? kNoPersonas : controller_->personas();
    for (size_t pi = 0; pi < personaRows_.size() && pi < allPersonas.size(); ++pi) {
        const RECT row = personaRows_[pi];
        const auto& persona = allPersonas[pi];
        const bool active = persona.id == controller_->activePersonaId();
        const bool hover = hoverPersona_ == static_cast<int>(pi);
        if (active) {
            renderer_.fillRound(rectF(row), static_cast<float>(S(8)), theme_.accentSoft);
        } else if (hover) {
            renderer_.fillRound(rectF(row), static_cast<float>(S(8)), theme_.hover);
        }
        const RECT avatarBox =
            R(row.left + S(6), row.top + S(7), row.left + S(32), row.top + S(33));
        const D2D1_COLOR_F avatarColor =
            colorFromHex(persona.color, theme_.accent);
        renderer_.fillRound(rectF(avatarBox), static_cast<float>(S(7)), avatarColor);
        const std::wstring avatar =
            core::toWide(persona.avatar.empty() ? persona.name : persona.avatar);
        drawTextIn(avatar.empty() ? L"B" : avatar.substr(0, 1), 12, false, avatarBox,
                   theme_.onAccent, HAlign::Center, VAlign::Middle, false, 700);
        drawTextIn(core::toWide(persona.name), 12, false,
                   R(row.left + S(40), row.top + S(3), row.right - S(18),
                     row.top + S(23)),
                   active ? theme_.accent : theme_.text, HAlign::Left, VAlign::Middle,
                   false, active ? 600 : 500);
        std::wstring subtitle = core::toWide(persona.tagline);
        if (!subtitle.empty()) subtitle += L"  ·  ";
        subtitle += std::to_wstring(persona.workspaces.size()) + L" 空间";
        drawTextIn(shortened(subtitle, 28), 10, false,
                   R(row.left + S(40), row.top + S(22), row.right - S(18),
                     row.bottom - S(2)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        drawTextIn(collapsedPersonas_.count(persona.id) != 0 ? L"\u25B8" : L"\u25BE",
                   9, false,
                   R(row.right - S(20), row.top, row.right - S(4), row.bottom),
                   theme_.faint, HAlign::Center, VAlign::Middle);
        if (personaBusy(persona.id)) {
            renderer_.circle(
                D2D1::Point2F(static_cast<float>(row.right - S(28)),
                              static_cast<float>(row.top + S(18))),
                static_cast<float>(S(3.5)), theme_.accent, true);
        }
    }

    for (const auto& workspaceRow : workspaceRows_) {
        const RECT row = workspaceRow.rect;
        const bool activePersona = workspaceRow.activePersona;
        const bool active =
            activePersona && workspaceRow.path == activeWorkspacePath();
        const bool collapsed =
            activePersona &&
            collapsedWorkspaces_.count(workspaceCollapseKey(
                workspaceRow.personaId, workspaceRow.workspaceId)) != 0;
        const int guideX = row.left - S(10);
        renderer_.line(D2D1::Point2F(static_cast<float>(guideX),
                                     static_cast<float>(row.top - S(4))),
                       D2D1::Point2F(static_cast<float>(guideX),
                                     static_cast<float>(row.bottom + S(2))),
                       theme_.border, 1.0f);
        renderer_.line(D2D1::Point2F(static_cast<float>(guideX),
                                     static_cast<float>((row.top + row.bottom) / 2)),
                       D2D1::Point2F(static_cast<float>(row.left),
                                     static_cast<float>((row.top + row.bottom) / 2)),
                       theme_.border, 1.0f);
        if (active) {
            renderer_.fillRound(rectF(row), static_cast<float>(S(7)),
                                theme_.accentSoft);
        }
        if (activePersona) {
            drawTextIn(collapsed ? L"\u25B8" : L"\u25BE", 9, false,
                       R(row.left + S(2), row.top, row.left + S(16), row.bottom),
                       theme_.faint, HAlign::Center, VAlign::Middle);
        } else {
            renderer_.circle(
                D2D1::Point2F(static_cast<float>(row.left + S(7)),
                              static_cast<float>((row.top + row.bottom) / 2)),
                static_cast<float>(S(2.5)), theme_.faint, false, 1.0f);
        }
        drawTextIn(core::toWide(workspaceRow.name.empty() ? workspaceRow.path
                                                          : workspaceRow.name),
                   11, false,
                   R(row.left + S(18), row.top, row.right - S(10), row.bottom),
                   active ? theme_.accent
                          : (activePersona ? theme_.text : theme_.subtext),
                   HAlign::Left, VAlign::Middle, false, active ? 600 : 400);
    }

    for (size_t i = 0; i < sessionList_.size(); ++i) {
        const RECT row = sessionRowRect(static_cast<int>(i));
        if (empty(row)) continue;
        const bool active = static_cast<int>(i) == activeSession_;
        const bool hover = static_cast<int>(i) == hoverSession_;
        if (active) {
            renderer_.fillRound(rectF(row), static_cast<float>(S(8)), theme_.accentSoft);
        } else if (hover) {
            renderer_.fillRound(rectF(row), static_cast<float>(S(8)), theme_.hover);
        }
        SessionRuntime* runtime = runtimeFor(sessionList_[i].uuid);
        const bool running = runtime != nullptr && runtime->service->turnActive();
        const bool waiting = runtime != nullptr && runtime->waitingApproval;
        const bool unread = runtime != nullptr && runtime->unread;
        const bool failed = runtime != nullptr && runtime->failed;
        const int dotCx = row.left + S(11);
        const int dotCy = row.top + S(16);
        if (running || waiting) {
            static constexpr float kPulse[4] = {0.35f, 0.65f, 1.0f, 0.65f};
            D2D1_COLOR_F dotColor = waiting ? theme_.warning : theme_.accent;
            dotColor.a = kPulse[sessionPulsePhase_ & 3];
            renderer_.circle(
                D2D1::Point2F(static_cast<float>(dotCx), static_cast<float>(dotCy)),
                static_cast<float>(S(3.5)), dotColor, true);
        } else if (unread || failed) {
            renderer_.circle(
                D2D1::Point2F(static_cast<float>(dotCx), static_cast<float>(dotCy)),
                static_cast<float>(S(3.5)),
                failed ? theme_.danger : theme_.accent, true);
        } else {
            renderer_.circle(
                D2D1::Point2F(static_cast<float>(dotCx), static_cast<float>(dotCy)),
                static_cast<float>(S(3)), theme_.faint, false, 1.0f);
        }
        const std::wstring title = core::toWide(sessionList_[i].title);
        drawTextIn(title.empty() ? L"对话" : title, 12, false,
                   R(row.left + S(24), row.top + S(6), row.right - S(10),
                     row.top + S(26)),
                   failed ? theme_.danger
                          : (active ? theme_.accent : theme_.text),
                   HAlign::Left, VAlign::Middle, false,
                   (active || running || unread) ? 600 : 400);
        const std::wstring time = sessionTimestamp(sessionList_[i].created);
        std::wstring status = running
                                  ? L"运行"
                                  : (waiting
                                         ? L"等待审批"
                                         : (failed ? L"失败"
                                                   : (unread ? L"已完" : L"")));
        if (!status.empty()) status += L" · ";
        status += shortened(time, 26);
        drawTextIn(status, 10, false,
                   R(row.left + S(24), row.top + S(26), row.right - S(10),
                     row.top + S(44)),
                   waiting ? theme_.warning
                           : (running || unread
                                  ? theme_.accent
                                  : (failed ? theme_.danger : theme_.subtext)),
                   HAlign::Left, VAlign::Middle);
    }

    renderer_.popClip();
    if (!empty(sidebarScrollbar_) && !empty(sidebarScrollbarThumb_)) {
        renderer_.fillRound(rectF(sidebarScrollbar_), static_cast<float>(S(3)),
                            theme_.surfaceAlt);
        const D2D1_COLOR_F thumbColor =
            sidebarScrollbarDragging_ ? theme_.accent : theme_.borderStrong;
        renderer_.fillRound(rectF(sidebarScrollbarThumb_), static_cast<float>(S(3)),
                            thumbColor);
    }
    renderer_.line(D2D1::Point2F(static_cast<float>(S(16)),
                                 static_cast<float>(btnSettings_.top - S(8))),
                   D2D1::Point2F(static_cast<float>(sidebar_.right - S(16)),
                                 static_cast<float>(btnSettings_.top - S(8))),
                   theme_.border, 1.0f);
    if (hot_ == Hit::Settings) {
        renderer_.fillRound(rectF(btnSettings_), static_cast<float>(S(8)), theme_.hover);
    }
    drawTextIn(L"\u2699", 14, false,
               R(btnSettings_.left, btnSettings_.top + S(2), btnSettings_.right,
                 btnSettings_.top + S(25)),
               hot_ == Hit::Settings ? theme_.accent : theme_.faint, HAlign::Center,
               VAlign::Middle);
    drawTextIn(L"设置", 10, false,
               R(btnSettings_.left, btnSettings_.top + S(25), btnSettings_.right,
                 btnSettings_.bottom - S(2)),
               hot_ == Hit::Settings ? theme_.accent : theme_.faint, HAlign::Center,
               VAlign::Middle, false, 500);
}

RECT AppWindow::pendingImageRect(size_t index) const {
    if (index >= 4 || empty(imageStrip_)) return RECT{};
    const int thumb = imageStrip_.bottom - imageStrip_.top;
    const int left = imageStrip_.left + static_cast<int>(index) * (thumb + S(6));
    return R(left, imageStrip_.top, left + thumb, imageStrip_.bottom);
}

RECT AppWindow::pendingImageCloseRect(size_t index) const {
    const RECT box = pendingImageRect(index);
    if (empty(box)) return box;
    const int size = S(16);
    return R(box.right - size - S(2), box.top + S(2), box.right - S(2),
             box.top + S(2) + size);
}

int AppWindow::pendingImageRemoveAt(POINT point) const {
    if (settingsOpen_ || closePrompt_ || approvalOpen_ || empty(imageStrip_)) {
        return -1;
    }
    const size_t count = std::min<size_t>(pendingImageBytes_.size(), 4);
    for (size_t i = 0; i < count; ++i) {
        if (inRect(pendingImageCloseRect(i), point)) return static_cast<int>(i);
    }
    return -1;
}

void AppWindow::paintCenter() {
    paintCenterBackground();
    paintTranscript();
    paintComposer();
}

void AppWindow::paintCenterBackground() {
    renderer_.setSquareMode(true);
    renderer_.fillRound(rectF(centerCard_), static_cast<float>(S(12)), theme_.surface);
    renderer_.strokeRound(rectF(centerCard_), static_cast<float>(S(12)), theme_.border,
                          1.0f);
    renderer_.setSquareMode(false);
}

void AppWindow::paintComposer() {
    renderer_.fillRound(rectF(composerField_), static_cast<float>(S(14)), theme_.surface);
    renderer_.strokeRound(rectF(composerField_), static_cast<float>(S(14)),
                          turnActive_ ? theme_.accent : theme_.border, 1.0f);

    const bool hasText =
        edComposer_ != nullptr && ::GetWindowTextLengthW(edComposer_) > 0;
    const bool hasContent = hasText || !pendingImages_.empty();
    const bool sendHot = hot_ == Hit::Send;
    const float sendRadius =
        static_cast<float>((btnSend_.right - btnSend_.left) / 2);
    const D2D1_POINT_2F sendCenter =
        D2D1::Point2F(static_cast<float>((btnSend_.left + btnSend_.right) / 2),
                      static_cast<float>((btnSend_.top + btnSend_.bottom) / 2));
    D2D1_COLOR_F sendFill = theme_.surface;
    D2D1_COLOR_F sendIcon = theme_.faint;
    float sendBorder = 1.2f;
    if (turnActive_) {
        sendFill = sendHot ? theme_.dangerHover : theme_.danger;
        sendIcon = theme_.onAccent;
        sendBorder = 0.0f;
    } else if (hasContent) {
        sendFill = sendHot ? theme_.accentHover : theme_.accent;
        sendIcon = theme_.onAccent;
        sendBorder = 0.0f;
    }
    renderer_.circle(sendCenter, sendRadius, sendFill, true);
    if (sendBorder > 0.0f) {
        renderer_.circle(sendCenter, sendRadius, theme_.border, false, sendBorder);
    }
    if (turnActive_) {
        const int cx = (btnSend_.left + btnSend_.right) / 2;
        const int cy = (btnSend_.top + btnSend_.bottom) / 2;
        renderer_.fill(rectF(R(cx - S(5), cy - S(5), cx + S(5), cy + S(5))),
                       theme_.onAccent);
    } else {
        drawTextIn(L"\u2191", 15, false, btnSend_, sendIcon, HAlign::Center,
                   VAlign::Middle, false, 600);
    }

    const bool canAddImage = pendingImages_.size() < 4;
    const bool attachHot = canAddImage && hot_ == Hit::Attach;
    const int imageCx = (btnImage_.left + btnImage_.right) / 2;
    const int imageCy = (btnImage_.top + btnImage_.bottom) / 2;
    if (attachHot) {
        renderer_.fillRound(rectF(btnImage_), static_cast<float>(S(8)),
                            theme_.hover);
    }
    const D2D1_COLOR_F imageColor =
        canAddImage ? (attachHot ? theme_.text : theme_.subtext) : theme_.faint;
    const RECT imageFrame =
        R(imageCx - S(7), imageCy - S(5), imageCx + S(7), imageCy + S(5));
    renderer_.strokeRound(rectF(imageFrame), static_cast<float>(S(2)), imageColor,
                          1.4f);
    renderer_.circle(
        D2D1::Point2F(static_cast<float>(imageCx + S(2)),
                      static_cast<float>(imageCy - S(2))),
        static_cast<float>(S(1.3)), imageColor, true);
    renderer_.line(
        D2D1::Point2F(static_cast<float>(imageCx - S(5)),
                      static_cast<float>(imageCy + S(3))),
        D2D1::Point2F(static_cast<float>(imageCx - S(1)),
                      static_cast<float>(imageCy - S(1))),
        imageColor, 1.3f);
    renderer_.line(
        D2D1::Point2F(static_cast<float>(imageCx - S(1)),
                      static_cast<float>(imageCy - S(1))),
        D2D1::Point2F(static_cast<float>(imageCx + S(5)),
                      static_cast<float>(imageCy + S(3))),
        imageColor, 1.3f);

    const bool modeEnabled = !turnActive_;
    const bool planMode = session_.mode == domain::ChatMode::Plan;
    const bool modeHot = modeEnabled && hot_ == Hit::ComposerMode;
    D2D1_COLOR_F modeFill = planMode ? theme_.accentSoft : theme_.surfaceAlt;
    D2D1_COLOR_F modeBorder = planMode ? theme_.accent : theme_.border;
    D2D1_COLOR_F modeText = planMode ? theme_.accent : theme_.subtext;
    if (modeHot) {
        modeFill = planMode ? theme_.accentSoft : theme_.hover;
        modeBorder = planMode ? theme_.accent : theme_.borderStrong;
        modeText = planMode ? theme_.accent : theme_.text;
    }
    if (!modeEnabled) {
        modeFill = theme_.surfaceAlt;
        modeBorder = theme_.border;
        modeText = theme_.faint;
    }
    const float modeRadius = static_cast<float>(S(8));
    renderer_.fillRound(rectF(btnComposerMode_), modeRadius, modeFill);
    renderer_.strokeRound(rectF(btnComposerMode_), modeRadius, modeBorder, 1.0f);
    RECT modeLabel = btnComposerMode_;
    modeLabel.left += S(12);
    modeLabel.right -= S(16);
    drawTextIn(chatModeLabel(session_.mode), 10, false, modeLabel, modeText,
               HAlign::Left, VAlign::Middle, false, 600);
    RECT modeArrow = btnComposerMode_;
    modeArrow.left = modeArrow.right - S(14);
    drawTextIn(L"\u25BE", 8, false, modeArrow, modeText, HAlign::Center,
               VAlign::Middle);

    const domain::ApprovalMode approvalMode = settings_.approvalMode;
    const bool approvalEnabled = !turnActive_;
    const bool approvalHot =
        approvalEnabled && hot_ == Hit::ComposerApproval;
    D2D1_COLOR_F approvalFill = approvalHot ? theme_.hover : theme_.surfaceAlt;
    D2D1_COLOR_F approvalBorder =
        approvalHot ? theme_.borderStrong : theme_.border;
    D2D1_COLOR_F approvalText = approvalHot ? theme_.text : theme_.subtext;
    if (approvalMode == domain::ApprovalMode::FullAccess) {
        approvalFill = theme_.dangerSoft;
        approvalBorder = approvalHot ? theme_.danger : theme_.dangerBorder;
        approvalText = theme_.danger;
    } else if (approvalMode == domain::ApprovalMode::Strict) {
        approvalText = theme_.warning;
    } else if (approvalMode == domain::ApprovalMode::Custom) {
        approvalFill = theme_.accentSoft;
        D2D1_COLOR_F customBorder = theme_.accent;
        customBorder.a = approvalHot ? 1.0f : 0.40f;
        approvalBorder = customBorder;
        approvalText = theme_.accent;
    }
    if (!approvalEnabled) {
        approvalFill = theme_.surfaceAlt;
        approvalBorder = theme_.border;
        approvalText = theme_.faint;
    }
    const float approvalRadius = static_cast<float>(S(8));
    renderer_.fillRound(rectF(btnComposerApproval_), approvalRadius, approvalFill);
    renderer_.strokeRound(rectF(btnComposerApproval_), approvalRadius,
                          approvalBorder, 1.0f);
    const float shieldCx = static_cast<float>(btnComposerApproval_.left + S(15));
    const float shieldCy = static_cast<float>(
        (btnComposerApproval_.top + btnComposerApproval_.bottom) / 2);
    renderer_.line(D2D1::Point2F(shieldCx - S(4), shieldCy - S(5)),
                   D2D1::Point2F(shieldCx + S(4), shieldCy - S(5)), approvalText,
                   1.2f);
    renderer_.line(D2D1::Point2F(shieldCx + S(4), shieldCy - S(5)),
                   D2D1::Point2F(shieldCx + S(4), shieldCy + S(1)), approvalText,
                   1.2f);
    renderer_.line(D2D1::Point2F(shieldCx + S(4), shieldCy + S(1)),
                   D2D1::Point2F(shieldCx, shieldCy + S(5)), approvalText, 1.2f);
    renderer_.line(D2D1::Point2F(shieldCx, shieldCy + S(5)),
                   D2D1::Point2F(shieldCx - S(4), shieldCy + S(1)), approvalText,
                   1.2f);
    renderer_.line(D2D1::Point2F(shieldCx - S(4), shieldCy + S(1)),
                   D2D1::Point2F(shieldCx - S(4), shieldCy - S(5)), approvalText,
                   1.2f);
    RECT approvalLabel = btnComposerApproval_;
    approvalLabel.left += S(28);
    approvalLabel.right -= S(18);
    drawTextIn(approvalModeLabel(approvalMode), 10, false, approvalLabel,
               approvalText, HAlign::Left, VAlign::Middle, false, 500);
    RECT approvalArrow = btnComposerApproval_;
    approvalArrow.left = approvalArrow.right - S(15);
    drawTextIn(L"\u25BE", 8, false, approvalArrow, approvalText, HAlign::Center,
               VAlign::Middle);

    if (!pendingImageBytes_.empty() && !empty(imageStrip_)) {
        ensurePendingImageKeys();
        for (size_t i = 0; i < pendingImageBytes_.size() && i < 4; ++i) {
            const RECT box = pendingImageRect(i);
            renderer_.fillRound(rectF(box), static_cast<float>(S(8)),
                                theme_.surfaceAlt);
            renderer_.strokeRound(rectF(box), static_cast<float>(S(8)),
                                  theme_.border, 1.0f);
            renderer_.image(pendingImageKeys_[i], pendingImageBytes_[i],
                            rectF(static_cast<float>(box.left + 2),
                                  static_cast<float>(box.top + 2),
                                  static_cast<float>(box.right - 2),
                                  static_cast<float>(box.bottom - 2)));
            const RECT close = pendingImageCloseRect(i);
            const int closeCx = (close.left + close.right) / 2;
            const int closeCy = (close.top + close.bottom) / 2;
            renderer_.circle(
                D2D1::Point2F(static_cast<float>(closeCx), static_cast<float>(closeCy)),
                static_cast<float>(S(8)),
                hotImageRemove_ == static_cast<int>(i) ? theme_.danger : theme_.toast,
                true);
            drawTextIn(L"\u00D7", 10, false, close, theme_.onAccent, HAlign::Center,
                       VAlign::Middle);
        }
    }

    if (!messages_.empty() || streaming_ || !streamingContent_.empty()) {
        const int percent = std::clamp(contextPercent_, 0, 100);
        const D2D1_COLOR_F contextColor =
            percent >= 95 ? theme_.danger
                          : (percent >= 80 ? theme_.warning : theme_.subtext);
        const float barRadius = static_cast<float>(S(2));
        renderer_.fillRound(rectF(contextBar_), barRadius, theme_.border);
        if (!empty(contextBar_) && percent > 0) {
            RECT fill = contextBar_;
            const int barWidth = contextBar_.right - contextBar_.left;
            fill.right = fill.left +
                         std::max(S(2), barWidth * percent / 100);
            renderer_.fillRound(rectF(fill), barRadius, contextColor);
        }
        std::wstring contextText;
        if (contextWindow_ > 0) {
            contextText = L"上下文 " + std::to_wstring(percent) + L"% · " +
                          shortTokenCount(contextTokens_) + L" / " +
                          shortTokenCount(contextWindow_);
            if (contextWindow_ > contextTokens_) {
                contextText += L" · 剩余 " +
                               shortTokenCount(contextWindow_ - contextTokens_);
            }
        } else {
            contextText = L"上下文未配置";
        }
        if (lastPromptTokens_ > 0 || lastCompletionTokens_ > 0) {
            contextText += L" · 本轮输入 " + shortTokenCount(lastPromptTokens_) +
                           L" · 输出 " + shortTokenCount(lastCompletionTokens_);
        }
        if (lastCachedTokens_ > 0 && lastPromptTokens_ > 0) {
            const int hitPercent = static_cast<int>(
                std::clamp<int64_t>(lastCachedTokens_ * 100 / lastPromptTokens_,
                                    0, 100));
            contextText += L" · 缓存命中 " + shortTokenCount(lastCachedTokens_) +
                           L" (" + std::to_wstring(hitPercent) + L"%)";
        }
        if (percent >= 95) {
            contextText += L" · 建议立即压缩";
        } else if (percent >= 80) {
            contextText += L" · 建议压缩";
        }
        RECT contextTextRect = contextInfo_;
        contextTextRect.left = contextBar_.right + S(8);
        drawTextIn(contextText, 10, false, contextTextRect, contextColor,
                   HAlign::Left, VAlign::Middle);
    }
    if (!empty(btnCompact_)) {
        const bool canCompact =
            messages_.size() >= 2 && !turnActive_ && !streaming_ && !compacting_;
        const bool compactHot = canCompact && hot_ == Hit::Compact;
        const float compactRadius = static_cast<float>(S(14));
        if (compacting_) {
            renderer_.fillRound(rectF(btnCompact_), compactRadius,
                                theme_.accentSoft);
        } else if (compactHot) {
            renderer_.fillRound(rectF(btnCompact_), compactRadius, theme_.hover);
        }
        const D2D1_COLOR_F compactColor =
            compacting_ ? theme_.accent
                        : (canCompact ? (compactHot ? theme_.text : theme_.subtext)
                                      : theme_.faint);
        const int compactCx = btnCompact_.left + S(13);
        const int compactCy = (btnCompact_.top + btnCompact_.bottom) / 2;
        renderer_.line(D2D1::Point2F(static_cast<float>(compactCx),
                                     static_cast<float>(compactCy - S(5))),
                       D2D1::Point2F(static_cast<float>(compactCx),
                                     static_cast<float>(compactCy + S(3))),
                       compactColor, 1.2f);
        renderer_.line(D2D1::Point2F(static_cast<float>(compactCx - S(3)),
                                     static_cast<float>(compactCy)),
                       D2D1::Point2F(static_cast<float>(compactCx),
                                     static_cast<float>(compactCy + S(3))),
                       compactColor, 1.2f);
        renderer_.line(D2D1::Point2F(static_cast<float>(compactCx + S(3)),
                                     static_cast<float>(compactCy)),
                       D2D1::Point2F(static_cast<float>(compactCx),
                                     static_cast<float>(compactCy + S(3))),
                       compactColor, 1.2f);
        drawTextIn(compacting_ ? L"压缩中" : L"压缩", 10, false,
                   R(btnCompact_.left + S(23), btnCompact_.top,
                     btnCompact_.right - S(8), btnCompact_.bottom),
                   compactColor, HAlign::Left, VAlign::Middle, false, 500);
    }
    if (!empty(btnUndo_) && !session_.uuid.empty()) {
        const bool canUndo = undoAvailable_ && !turnActive_ && !streaming_;
        const bool undoHot = canUndo && hot_ == Hit::UndoEdit;
        const float undoRadius = static_cast<float>(S(14));
        if (undoHot) {
            renderer_.fillRound(rectF(btnUndo_), undoRadius, theme_.hover);
        }
        const D2D1_COLOR_F undoColor =
            canUndo ? (undoHot ? theme_.text : theme_.subtext) : theme_.faint;
        const int undoLeft = btnUndo_.left + S(12);
        const int undoCenterY = (btnUndo_.top + btnUndo_.bottom) / 2;
        renderer_.line(
            D2D1::Point2F(static_cast<float>(undoLeft + S(2)),
                          static_cast<float>(undoCenterY - S(4))),
            D2D1::Point2F(static_cast<float>(undoLeft + S(8)),
                          static_cast<float>(undoCenterY - S(4))),
            undoColor, 1.2f);
        renderer_.line(
            D2D1::Point2F(static_cast<float>(undoLeft + S(2)),
                          static_cast<float>(undoCenterY - S(4))),
            D2D1::Point2F(static_cast<float>(undoLeft + S(2)),
                          static_cast<float>(undoCenterY + S(2))),
            undoColor, 1.2f);
        renderer_.line(
            D2D1::Point2F(static_cast<float>(undoLeft + S(2)),
                          static_cast<float>(undoCenterY + S(2))),
            D2D1::Point2F(static_cast<float>(undoLeft + S(7)),
                          static_cast<float>(undoCenterY + S(2))),
            undoColor, 1.2f);
        drawTextIn(L"撤销", 10, false,
                   R(btnUndo_.left + S(22), btnUndo_.top,
                     btnUndo_.right - S(8), btnUndo_.bottom),
                   undoColor, HAlign::Left, VAlign::Middle, false, 500);
    }
}

void AppWindow::paintTranscript() {
    markdownHits_.clear();
    thinkingHits_.clear();
    toolHits_.clear();
    compactHits_.clear();
    selectableBlocks_.clear();
    imageHits_.clear();
    toolResults_.clear();
    consumedToolResults_.clear();
    for (const auto& message : messages_) {
        if (message.role == "tool" && !message.toolCallId.empty()) {
            toolResults_[message.toolCallId] = &message;
        }
    }
    for (const auto& message : messages_) {
        if (message.role != "assistant") continue;
        for (const auto& call : message.toolCalls) {
            if (!call.id.empty()) consumedToolResults_.insert(call.id);
        }
    }
    renderer_.pushClip(rectF(transcript_));

    if (messages_.empty() && !streaming_ && lastError_.empty()) {
        const domain::Persona* persona = activePersona();
        const int centerX = (transcript_.left + transcript_.right) / 2;
        const int contentHeight = S(220);
        int y = transcript_.top +
                std::max(0, static_cast<int>((transcript_.bottom - transcript_.top -
                                              contentHeight) / 2));
        const float radius = static_cast<float>(S(32));
        const float logoX = static_cast<float>(centerX);
        const float logoY = static_cast<float>(y + S(30));
        const D2D1_COLOR_F avatarColor =
            persona == nullptr ? theme_.accent
                               : colorFromHex(persona->color, theme_.accent);
        renderer_.circle(D2D1::Point2F(logoX, logoY), radius, avatarColor, true);
        const std::wstring avatar = persona == nullptr
                                        ? L"B"
                                        : core::toWide(persona->avatar.empty()
                                                           ? persona->name
                                                           : persona->avatar);
        drawTextIn(avatar.empty() ? L"B" : avatar.substr(0, 1), 22, false,
                   R(centerX - S(32), y - S(2), centerX + S(32), y + S(62)),
                   theme_.onAccent, HAlign::Center, VAlign::Middle, false, 700);
        const std::wstring title =
            persona == nullptr ? L"开始新的对" : core::toWide(persona->name);
        drawTextIn(title, 22, false,
                   R(transcript_.left, y + S(76), transcript_.right, y + S(108)),
                   theme_.text, HAlign::Center, VAlign::Middle, false, 600);
        const std::wstring greeting =
            persona == nullptr || persona->greeting.empty()
                ? L"描述任务，Agent 会读取文件、运行命令并给出结果"
                : core::toWide(persona->greeting);
        drawTextIn(greeting, 13, false,
                   R(transcript_.left + S(40), y + S(112), transcript_.right - S(40),
                     y + S(140)),
                   theme_.subtext, HAlign::Center, VAlign::Top);
        std::wstring subtitle =
            persona == nullptr ? std::wstring() : core::toWide(persona->tagline);
        if (!subtitle.empty()) {
            drawTextIn(shortened(subtitle, 48), 11, false,
                       R(transcript_.left + S(40), y + S(140), transcript_.right - S(40),
                         y + S(164)),
                       theme_.faint, HAlign::Center, VAlign::Top);
        }
        const wchar_t* hints[3] = {L"Ctrl+K 命令面板", L"拖入图片", L"Enter 发"};
        const int hintWidths[3] = {S(128), S(84), S(92)};
        const int gap = S(8);
        const int total = hintWidths[0] + hintWidths[1] + hintWidths[2] + gap * 2;
        int chipX = centerX - total / 2;
        for (int i = 0; i < 3; ++i) {
            const RECT chip = R(chipX, y + S(174), chipX + hintWidths[i],
                                y + S(202));
            renderer_.fillRound(rectF(chip), static_cast<float>(S(7)), theme_.surfaceAlt);
            renderer_.strokeRound(rectF(chip), static_cast<float>(S(7)), theme_.border, 1.0f);
            drawTextIn(hints[i], 11, false, chip, theme_.subtext, HAlign::Center,
                       VAlign::Middle);
            chipX += hintWidths[i] + gap;
        }
        maxScroll_ = 0;
        scrollY_ = 0;
        renderer_.popClip();
        return;
    }

    const int top = transcript_.top - scrollY_;
    int y = top;
    const int width = transcript_.right - transcript_.left;
    if (messageMetrics_.size() != messages_.size()) messageMetrics_.resize(messages_.size());
    if (thinkingExpanded_.size() != messages_.size()) {
        thinkingExpanded_.resize(messages_.size(), false);
    }
    const auto estimateMessageHeight = [&](const domain::Message& message) {
        if (message.compact) return S(92);
        if (message.role == "tool") return S(104);
        const size_t chars = message.content.size() / 2 + message.reasoning.size() / 2;
        const int perLine = std::max(1, (width - S(96)) / S(9));
        const int lines =
            static_cast<int>(std::clamp<size_t>(chars / perLine + 1, 1, 60));
        return S(48) + lines * S(20);
    };
    for (size_t index = 0; index < messages_.size(); ++index) {
        domain::Message& message = messages_[index];
        ensureImageKeys(message);
        if (message.role == "tool" && !message.toolCallId.empty() &&
            consumedToolResults_.count(message.toolCallId) != 0) {
            continue;
        }
        MessageMetric& metric = messageMetrics_[index];
        const size_t key = static_cast<size_t>(metricsGeneration_) ^
                           (static_cast<size_t>(width) * 0x9e3779b1ull) ^
                           (static_cast<size_t>(dpi_) << 40) ^
                           (settings_.showThinking ? 0x5bd1e995ull : 0ull);
        const bool cached = metric.valid && metric.key == key;
        if (!cached && metric.height <= 0) metric.height = estimateMessageHeight(message);
        const bool visible = y + metric.height > transcript_.top &&
                             y < transcript_.bottom;
        if (visible) {
            const int height = paintMessage(message, y, width, false, static_cast<int>(index));
            metric.key = key;
            metric.height = height;
            metric.valid = true;
            y += height;
        } else {
            y += metric.height;
        }
    }
    if (streaming_ || !streamingContent_.empty() || !streamingThinking_.empty()) {
        domain::Message message;
        message.role = "assistant";
        message.content = streamingContent_;
        message.reasoning = streamingThinking_;
        y += paintMessage(message, y, width, streaming_, -1);
    }
    if (!lastError_.empty()) {
        const std::wstring text = L"错误" + core::toWide(lastError_);
        const D2D1_SIZE_F size = renderer_.measure(text, static_cast<float>(width - S(24)),
                                                   static_cast<float>(S(12)), false, 400);
        const int boxHeight = static_cast<int>(size.height) + S(20);
        const RECT box = R(transcript_.left, y, transcript_.right, y + boxHeight);
        renderer_.fillRound(rectF(box), static_cast<float>(S(10)), theme_.dangerSoft);
        renderer_.strokeRound(rectF(box), static_cast<float>(S(10)), theme_.dangerBorder, 1.0f);
        drawTextIn(text, 12, false, inset(box, S(10)), theme_.danger, HAlign::Left,
                   VAlign::Top, true);
        y += boxHeight + S(12);
    }

    const int total = y - top + S(12);
    maxScroll_ = std::max(0, total - static_cast<int>(transcript_.bottom - transcript_.top));
    if (stickToBottom_) {
        if (scrollY_ != maxScroll_) {
            scrollY_ = maxScroll_;
            if (!streaming_) ::InvalidateRect(hwnd_, &transcript_, FALSE);
        }
    } else {
        scrollY_ = std::max(0, std::min(scrollY_, maxScroll_));
    }
    paintSelection();
    renderer_.popClip();
}

int AppWindow::paintCompactCard(const domain::Message& message, int top, int width,
                                 int messageIndex) {
    const int startTop = top;
    const int padX = S(12);
    const int headerHeight = S(48);
    const int previewHeight = S(54);
    const int innerWidth = std::max(1, width - padX * 2);
    std::string raw = message.content;
    const size_t prefixLength = sizeof(domain::kCompactSummaryPrefix) - 1;
    if (raw.rfind(domain::kCompactSummaryPrefix, 0) == 0) {
        raw.erase(0, prefixLength);
    }
    const std::wstring body = core::toWide(raw);
    const bool expanded =
        messageIndex >= 0 &&
        compactExpanded_.count(static_cast<size_t>(messageIndex)) != 0;
    const int bodyHeight =
        expanded ? std::max(S(24), measureMarkdownHeight(body, innerWidth))
                 : previewHeight;
    const int boxHeight = headerHeight + bodyHeight + S(12);
    const RECT box = R(transcript_.left, top, transcript_.left + width, top + boxHeight);
    renderer_.fillRound(rectF(box), static_cast<float>(S(10)), theme_.surfaceAlt);
    renderer_.strokeRound(rectF(box), static_cast<float>(S(10)), theme_.border, 1.0f);
    renderer_.fill(rectF(R(box.left, box.top, box.left + S(3), box.bottom)),
                   theme_.accent);

    const float iconX = static_cast<float>(box.left + S(18));
    const float iconY = static_cast<float>(box.top + S(17));
    renderer_.circle(D2D1::Point2F(iconX, iconY), static_cast<float>(S(9)),
                     theme_.accentSoft, true);
    drawTextIn(L"\u25A3", 10, false,
               R(box.left + S(9), box.top + S(4), box.left + S(27), box.top + S(28)),
               theme_.accent, HAlign::Center, VAlign::Middle, false, 600);
    drawTextIn(L"上下文已压缩", 12, false,
               R(box.left + S(34), box.top + S(4), box.right - S(72), box.top + S(28)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);

    std::wstring stats;
    if (message.compactInfo.trigger == "manual") {
        stats = L"手动";
    } else if (message.compactInfo.trigger == "auto") {
        stats = L"自动";
    }
    if (message.compactInfo.beforeMessages > 0 ||
        message.compactInfo.afterMessages > 0) {
        if (!stats.empty()) stats += L" · ";
        stats += std::to_wstring(message.compactInfo.beforeMessages) + L"" +
                 std::to_wstring(message.compactInfo.afterMessages) + L" ";
    }
    if (message.compactInfo.beforeTokens > 0 ||
        message.compactInfo.afterTokens > 0) {
        if (!stats.empty()) stats += L" · ";
        stats += shortTokenCount(message.compactInfo.beforeTokens) + L"" +
                 shortTokenCount(message.compactInfo.afterTokens) + L" tokens";
    }
    if (!stats.empty()) {
        drawTextIn(stats, 10, false,
                   R(box.left + S(34), box.top + S(25), box.right - S(72),
                     box.top + S(43)),
                   theme_.subtext, HAlign::Left, VAlign::Middle);
    }

    const RECT copy = R(box.right - S(66), box.top + S(10), box.right - S(36),
                        box.top + S(30));
    renderer_.fillRound(rectF(copy), static_cast<float>(S(5)), theme_.surface);
    renderer_.strokeRound(rectF(copy), static_cast<float>(S(5)), theme_.border, 1.0f);
    drawTextIn(L"复制", 10, false, copy, theme_.subtext, HAlign::Center, VAlign::Middle);
    drawTextIn(expanded ? L"\u25BE" : L"\u25B8", 11, false,
               R(box.right - S(32), box.top + S(8), box.right - S(10), box.top + S(32)),
               theme_.subtext, HAlign::Center, VAlign::Middle);

    const RECT toggle = R(box.left, box.top, box.right - S(72), box.top + headerHeight);
    compactHits_.push_back(CompactHit{toggle, static_cast<size_t>(std::max(0, messageIndex)),
                                       false});
    compactHits_.push_back(
        CompactHit{copy, static_cast<size_t>(std::max(0, messageIndex)), true});

    const int bodyTop = box.top + headerHeight;
    if (expanded) {
        renderer_.line(D2D1::Point2F(static_cast<float>(box.left + S(12)),
                                     static_cast<float>(bodyTop)),
                       D2D1::Point2F(static_cast<float>(box.right - S(12)),
                                     static_cast<float>(bodyTop)),
                       theme_.border, 1.0f);
        paintMarkdown(body, bodyTop + S(6), box.left + padX, innerWidth, false);
    } else {
        std::wstring preview;
        bool lineStart = true;
        for (const wchar_t c : body) {
            if (c == L'\r') continue;
            if (c == L'\n') {
                if (!preview.empty() && preview.back() != L' ') preview.push_back(L' ');
                lineStart = true;
                continue;
            }
            if (lineStart &&
                (c == L' ' || c == L'#' || c == L'-' || c == L'*' || c == L'>')) {
                continue;
            }
            if (c == L' ' && (preview.empty() || preview.back() == L' ')) continue;
            preview.push_back(c);
            lineStart = false;
        }
        if (preview.empty()) preview = L"摘要为空";
        const RECT previewBox =
            R(box.left + padX, bodyTop + S(4), box.right - padX,
              bodyTop + previewHeight - S(2));
        renderer_.pushClip(rectF(previewBox));
        drawTextIn(shortened(preview, 240), 12, false, previewBox, theme_.text,
                   HAlign::Left, VAlign::Top, true);
        renderer_.popClip();
        addSelectable(shortened(preview, 240), previewBox, 12, false, 400);
    }
    return box.bottom + S(14) - startTop;
}

int AppWindow::paintMessage(const domain::Message& message, int top, int width, bool streaming,
                             int messageIndex) {
    const int startTop = top;
    if (message.compact) {
        return paintCompactCard(message, top, width, messageIndex);
    }
    if (message.role == "user") {
        std::wstring text = core::toWide(message.content);
        if (!message.images.empty()) {
            const std::wstring prefix =
                L"[图片 ×" + std::to_wstring(message.images.size()) + L"]";
            text = text.empty() ? prefix : prefix + L"\n" + text;
        }
        const float padX = static_cast<float>(S(12));
        const float padY = static_cast<float>(S(9));
        const float maxBubble = static_cast<float>(width) * 0.72f;
        const int imageCount = std::min<int>(4, static_cast<int>(message.images.size()));
        const int thumb = S(56);
        const float gallery = imageCount > 0 ? static_cast<float>(S(64)) : 0.0f;
        const D2D1_SIZE_F size =
            renderer_.measure(text, maxBubble - padX * 2, static_cast<float>(S(14)), false, 400);
        const float galleryWidth = imageCount > 0
                                       ? static_cast<float>(imageCount * (thumb + S(4)))
                                       : 0.0f;
        const float bubbleWidth =
            std::min(maxBubble,
                     std::max(size.width + padX * 2.0f + S(2), galleryWidth + padX * 2));
        const float bubbleHeight = size.height + padY * 2.0f + S(2) + gallery;
        const RECT bubble = R(transcript_.right - static_cast<int>(bubbleWidth), top,
                              transcript_.right, top + static_cast<int>(bubbleHeight));
        renderer_.fillRound(rectF(bubble), static_cast<float>(S(12)), theme_.accent);
        int imageX = bubble.left + static_cast<int>(padX);
        for (int i = 0; i < imageCount; ++i) {
            const size_t imageIndex = static_cast<size_t>(i);
            const std::string& dataUrl = message.images[imageIndex];
            const uint64_t key =
                imageIndex < message.imageKeys.size() ? message.imageKeys[imageIndex]
                                                      : imageKey(dataUrl);
            const RECT imageBox = R(imageX, bubble.top + static_cast<int>(padY),
                                    imageX + thumb,
                                    bubble.top + static_cast<int>(padY) + thumb);
            renderer_.image(key, imageBytes(key, dataUrl),
                            rectF(static_cast<float>(imageBox.left),
                                  static_cast<float>(imageBox.top),
                                  static_cast<float>(imageBox.right),
                                  static_cast<float>(imageBox.bottom)));
            imageHits_.push_back(ImageHit{imageBox, dataUrl, key});
            imageX += thumb + S(4);
        }
        const RECT textBox =
            R(bubble.left + static_cast<int>(padX),
              bubble.top + static_cast<int>(padY + gallery),
              bubble.right - static_cast<int>(padX),
              bubble.bottom - static_cast<int>(padY));
        drawTextIn(text, 14, false, textBox, theme_.onAccent, HAlign::Left, VAlign::Top,
                   true);
        addSelectable(text, textBox, 14, false, 400);
        top = bubble.bottom + S(14);
        return top - startTop;
    }

    if (message.role == "tool") {
        const int pad = S(10);
        const int headerHeight = S(28);
        const int textLeft = transcript_.left + S(34);
        const int boxWidth = width - S(34);
        std::wstring header = L"工具结果";
        D2D1_COLOR_F headerColor = theme_.subtext;
        if (!message.toolName.empty()) {
            header += L" · " + core::toWide(message.toolName);
        }
        std::string display = message.content;
        constexpr size_t kToolDisplayBytes = 32u * 1024u;
        if (display.size() > kToolDisplayBytes) {
            size_t cut = display.rfind('\n', kToolDisplayBytes);
            if (cut == std::string::npos) cut = kToolDisplayBytes;
            display.resize(cut);
            display += "\n...(truncated)";
        }
        std::wstring body = core::toWide(display);
        if (message.toolName == "run_command") {
            const size_t newline = body.find(L'\n');
            const std::wstring first = newline == std::wstring::npos
                                             ? body
                                             : body.substr(0, newline);
            if (first.rfind(L"exit code: ", 0) == 0) {
                const std::wstring code = first.substr(11);
                header += L" · exit " + code;
                if (code != L"0") headerColor = theme_.danger;
                body = newline == std::wstring::npos ? L"" : body.substr(newline + 1);
                if (body.empty()) body = L"(无输出)";
            }
        }
        const D2D1_SIZE_F size =
            body.empty() ? D2D1::SizeF(0.0f, static_cast<float>(S(16)))
                         : renderer_.measure(body,
                                             static_cast<float>(boxWidth - pad * 2),
                                             static_cast<float>(S(11)), true, 400);
        const int textHeight = std::min(static_cast<int>(size.height), S(200));
        const int boxHeight = headerHeight + textHeight + pad * 2;
        const RECT box = R(textLeft, top, textLeft + boxWidth, top + boxHeight);
        renderer_.fillRound(rectF(box), static_cast<float>(S(9)), theme_.surfaceAlt);
        renderer_.strokeRound(rectF(box), static_cast<float>(S(9)), theme_.border, 1.0f);
        drawTextIn(header, 11, false,
                   R(box.left + S(12), top, box.right - S(12), top + headerHeight),
                   headerColor, HAlign::Left, VAlign::Middle, false, 600);
        renderer_.line(D2D1::Point2F(static_cast<float>(box.left),
                                     static_cast<float>(top + headerHeight)),
                       D2D1::Point2F(static_cast<float>(box.right),
                                     static_cast<float>(top + headerHeight)),
                       theme_.border, 1.0f);
        renderer_.pushClip(rectF(R(box.left + pad, top + headerHeight + pad,
                                   box.right - pad, box.bottom - pad)));
        drawTextIn(body, 11, true,
                   R(box.left + pad, top + headerHeight + pad, box.right - pad,
                     box.bottom - pad),
                   theme_.text, HAlign::Left, VAlign::Top, true);
        renderer_.popClip();
        addSelectable(body,
                      R(box.left + pad, top + headerHeight + pad, box.right - pad,
                        box.bottom - pad),
                      11, true, 400);
        return box.bottom + S(14) - startTop;
    }

    const int avatarSize = S(24);
    const int textLeft = transcript_.left + S(34);
    const int textWidth = width - S(34);
    const int nestedLeft = textLeft;
    const int nestedWidth = textWidth;
    const float avatarX = static_cast<float>(transcript_.left + S(11));
    const float avatarY = static_cast<float>(top + S(11));
    renderer_.circle(D2D1::Point2F(avatarX, avatarY), static_cast<float>(S(11)),
                     theme_.accentSoft, true);
    drawTextIn(L"B", 11, false,
               R(transcript_.left, top, transcript_.left + avatarSize, top + avatarSize),
               theme_.accent, HAlign::Center, VAlign::Middle, false, 700);

    int cursor = top + S(2);
    if (settings_.showThinking && !message.reasoning.empty()) {
        const bool expanded =
            streaming
                ? streamingThinkingExpanded_
                : (messageIndex >= 0 &&
                   static_cast<size_t>(messageIndex) < thinkingExpanded_.size() &&
                   thinkingExpanded_[static_cast<size_t>(messageIndex)]);
        const int headerHeight = S(24);
        int textHeight = 0;
        if (expanded) {
            const std::wstring thinking = core::toWide(message.reasoning);
            const D2D1_SIZE_F size =
                renderer_.measure(thinking, static_cast<float>(nestedWidth - S(20)),
                                  static_cast<float>(S(12)), false, 400);
            textHeight = static_cast<int>(size.height);
        }
        const int boxHeight = expanded ? headerHeight + textHeight + S(18)
                                       : headerHeight + S(8);
        const RECT box = R(nestedLeft, cursor, nestedLeft + nestedWidth, cursor + boxHeight);
        renderer_.fillRound(rectF(box), static_cast<float>(S(8)), theme_.surfaceAlt);
        renderer_.fill(rectF(R(box.left, box.top, box.left + S(3), box.bottom)),
                       theme_.borderStrong);
        renderer_.circle(D2D1::Point2F(static_cast<float>(box.left + S(13)),
                                       static_cast<float>(box.top + S(12))),
                         static_cast<float>(S(4)), theme_.accentSoft, true);
        drawTextIn(streaming ? L"思考中" : L"思考过程", 10, false,
                   R(box.left + S(22), box.top, box.right - S(30), box.top + headerHeight),
                   theme_.subtext, HAlign::Left, VAlign::Middle, false, 600);
        drawTextIn(expanded ? L"\u25BE" : L"\u25B8", 11, false,
                   R(box.right - S(24), box.top, box.right - S(8), box.top + headerHeight),
                   theme_.subtext, HAlign::Center, VAlign::Middle);
        thinkingHits_.push_back(ThinkingHit{
            R(box.left, box.top, box.right, box.top + headerHeight),
            static_cast<size_t>(messageIndex < 0 ? 0 : messageIndex), streaming});
        if (expanded) {
            const std::wstring thinkingText = core::toWide(message.reasoning);
            const RECT thinkingBox =
                R(box.left + S(12), box.top + headerHeight + S(2), box.right - S(8),
                  box.bottom - S(8));
            drawTextIn(thinkingText, 12, false, thinkingBox, theme_.subtext,
                       HAlign::Left, VAlign::Top, true);
            addSelectable(thinkingText, thinkingBox, 12, false, 400);
        }
        cursor = box.bottom + S(8);
    }

    if (!message.toolCalls.empty()) {
        const std::wstring toolKey = L"toolgroup:" + std::to_wstring(messageIndex);
        cursor += paintToolCard(message.toolCalls, toolKey, cursor, nestedLeft, nestedWidth);
    }
    if (!message.content.empty()) {
        cursor += paintMarkdown(core::toWide(message.content), cursor, textLeft, textWidth,
                                streaming);
    } else if (streaming) {
        cursor += paintMarkdown(L"", cursor, textLeft, textWidth, true);
    }
    if (cursor == top + S(2)) cursor += S(20);
    return cursor + S(16) - startTop;
}

AppWindow::MarkdownTableLayout AppWindow::layoutMarkdownTable(const markdown::Block& block,
                                                               int width) {
    MarkdownTableLayout layout;
    size_t columns = 0;
    for (const auto& row : block.table) columns = std::max(columns, row.size());
    if (columns == 0 || width <= 0) return layout;

    const int padX = S(10);
    const int padY = S(7);
    const int minColumnWidth = S(48);
    const int maxDesiredWidth = std::max(minColumnWidth, width / 2);
    std::vector<int> desired(columns, minColumnWidth);
    for (size_t rowIndex = 0; rowIndex < block.table.size(); ++rowIndex) {
        const bool header = rowIndex == 0;
        const int weight = header ? 600 : 400;
        for (size_t col = 0; col < block.table[rowIndex].size(); ++col) {
            std::wstring text = block.table[rowIndex][col];
            if (rowIndex < block.tableRuns.size() &&
                col < block.tableRuns[rowIndex].size()) {
                const std::wstring runs = runsText(block.tableRuns[rowIndex][col]);
                if (!runs.empty()) text = runs;
            }
            const float textWidth =
                renderer_.measure(text, 1000000.0f, static_cast<float>(S(11)), false,
                                  weight)
                    .width;
            const int needed = static_cast<int>(std::ceil(textWidth)) + padX * 2;
            desired[col] = std::min(maxDesiredWidth, std::max(desired[col], needed));
        }
    }

    long long totalDesired = 0;
    for (const int desiredWidth : desired) totalDesired += desiredWidth;
    layout.widths.assign(columns, 0);
    int remainingWidth = width;
    if (remainingWidth >= static_cast<int>(columns)) {
        for (size_t col = 0; col < columns; ++col) {
            layout.widths[col] = 1;
            --remainingWidth;
        }
    }
    const int distributable = remainingWidth;
    int distributed = 0;
    for (size_t col = 0; col < columns; ++col) {
        int extra = col + 1 == columns
                        ? distributable - distributed
                        : static_cast<int>(std::llround(
                              static_cast<long double>(distributable) *
                              desired[col] / totalDesired));
        extra = std::max(0, std::min(extra, distributable - distributed));
        layout.widths[col] += extra;
        distributed += extra;
    }

    layout.heights.reserve(block.table.size());
    for (size_t rowIndex = 0; rowIndex < block.table.size(); ++rowIndex) {
        const bool header = rowIndex == 0;
        const int weight = header ? 600 : 400;
        int rowHeight = S(30);
        for (size_t col = 0; col < layout.widths.size(); ++col) {
            if (layout.widths[col] <= 0) continue;
            const int textWidth = std::max(1, layout.widths[col] - padX * 2);
            float textHeight = 0.0f;
            const bool hasRuns =
                rowIndex < block.tableRuns.size() &&
                col < block.tableRuns[rowIndex].size() &&
                !block.tableRuns[rowIndex][col].empty();
            if (hasRuns) {
                textHeight =
                    renderer_
                        .measureRich(block.tableRuns[rowIndex][col],
                                     static_cast<float>(textWidth),
                                     static_cast<float>(S(11)), weight)
                        .height;
            } else if (col < block.table[rowIndex].size()) {
                textHeight =
                    renderer_
                        .measure(block.table[rowIndex][col],
                                 static_cast<float>(textWidth),
                                 static_cast<float>(S(11)), false, weight)
                        .height;
            }
            rowHeight =
                std::max(rowHeight,
                         static_cast<int>(std::ceil(textHeight)) + padY * 2);
        }
        layout.heights.push_back(rowHeight);
        layout.height += rowHeight;
    }
    return layout;
}

int AppWindow::measureMarkdownBlock(const markdown::Block& block, int width) {
    switch (block.type) {
        case markdown::Block::Type::Paragraph: {
            if (block.runs.empty()) return 0;
            return static_cast<int>(renderer_.measureRich(
                       block.runs, static_cast<float>(width), static_cast<float>(S(14)), 400)
                       .height) +
                   S(10);
        }
        case markdown::Block::Type::Heading: {
            if (block.runs.empty()) return 0;
            const int sizePx = block.level <= 1 ? 21 : (block.level == 2 ? 18 : 16);
            return static_cast<int>(renderer_.measureRich(
                       block.runs, static_cast<float>(width), static_cast<float>(S(sizePx)),
                       600)
                       .height) +
                   S(12);
        }
        case markdown::Block::Type::Bullet: {
            if (block.runs.empty()) return 0;
            const int indent = block.level * S(14);
            const int markerWidth = block.task ? S(26) : S(16);
            const int textWidth = width - indent - markerWidth;
            return static_cast<int>(renderer_.measureRich(
                       block.runs, static_cast<float>(textWidth), static_cast<float>(S(14)),
                       400)
                       .height) +
                   S(7);
        }
        case markdown::Block::Type::Numbered: {
            if (block.runs.empty()) return 0;
            const int indent = block.level * S(14);
            const int textWidth = width - indent - S(28);
            return static_cast<int>(renderer_.measureRich(
                       block.runs, static_cast<float>(textWidth), static_cast<float>(S(14)),
                       400)
                       .height) +
                   S(7);
        }
        case markdown::Block::Type::Quote: {
            if (block.runs.empty()) return 0;
            return static_cast<int>(renderer_.measureRich(
                       block.runs, static_cast<float>(width - S(28)),
                       static_cast<float>(S(13)), 400)
                       .height) +
                   S(26);
        }
        case markdown::Block::Type::Code: {
            const int headerHeight = S(30);
            const int pad = S(10);
            const int textHeight =
                block.code.empty()
                    ? S(18)
                    : static_cast<int>(renderer_.measure(
                                             block.code, static_cast<float>(width - pad * 2),
                                             static_cast<float>(S(12)), true, 400)
                                             .height);
            return headerHeight + textHeight + pad * 2 + S(14);
        }
        case markdown::Block::Type::Table:
            return layoutMarkdownTable(block, width).height + S(14);
        case markdown::Block::Type::Image: {
            const std::string url = core::toUtf8(block.url);
            ensureMarkdownImage(url);
            const auto found = markdownImages_.find(url);
            int imageWidth = std::min(width, S(600));
            int imageHeight = S(160);
            if (found != markdownImages_.end() && found->second.state == 1) {
                const D2D1_SIZE_F size = renderer_.imageSize(
                    found->second.key, found->second.bytes);
                if (size.width > 0.0f && size.height > 0.0f) {
                    imageHeight = std::clamp(
                        static_cast<int>(imageWidth * size.height / size.width),
                        S(80), S(420));
                }
            }
            return imageHeight + S(14);
        }
        case markdown::Block::Type::Rule:
            return S(18);
    }
    return 0;
}
void AppWindow::refreshMarkdownEntry(MarkdownEntry& entry, int width) {
    entry.width = width;
    entry.dpi = dpi_;
    entry.heights.resize(entry.blocks.size());
    entry.tables.assign(entry.blocks.size(), MarkdownTableLayout{});
    for (size_t i = 0; i < entry.blocks.size(); ++i) {
        if (entry.blocks[i].type == markdown::Block::Type::Table) {
            entry.tables[i] = layoutMarkdownTable(entry.blocks[i], width);
            entry.heights[i] = entry.tables[i].height + S(14);
        } else {
            entry.heights[i] = measureMarkdownBlock(entry.blocks[i], width);
        }
    }
}

int AppWindow::measureMarkdownHeight(const std::wstring& text, int width) {
    if (text.empty() || width <= 0) return 0;
    const size_t key = std::hash<std::wstring>{}(text) ^
                       (text.size() * 0x9e3779b97f4a7c15ull);
    auto found = markdownCache_.find(key);
    if (found == markdownCache_.end()) {
        if (markdownCache_.size() > 128) markdownCache_.clear();
        found = markdownCache_.emplace(key, MarkdownEntry{}).first;
        found->second.blocks = markdown::parse(text);
    }
    MarkdownEntry& cached = found->second;
    if (cached.width != width || cached.dpi != dpi_ ||
        cached.heights.size() != cached.blocks.size()) {
        refreshMarkdownEntry(cached, width);
    }
    int height = 0;
    for (const int blockHeight : cached.heights) height += blockHeight;
    return height;
}

int AppWindow::paintMarkdown(const std::wstring& text, int top, int left, int width,
                             bool streaming) {
    const int startTop = top;
    if (!text.empty()) {
        std::vector<markdown::Block> parsed;
        MarkdownEntry* cached = nullptr;
        if (!streaming) {
            const size_t key = std::hash<std::wstring>{}(text) ^
                               (text.size() * 0x9e3779b97f4a7c15ull);
            auto found = markdownCache_.find(key);
            if (found == markdownCache_.end()) {
                if (markdownCache_.size() > 128) markdownCache_.clear();
                found = markdownCache_.emplace(key, MarkdownEntry{}).first;
                found->second.blocks = markdown::parse(text);
            }
            cached = &found->second;
            if (cached->width != width || cached->dpi != dpi_ ||
                cached->heights.size() != cached->blocks.size()) {
                refreshMarkdownEntry(*cached, width);
            }
        } else {
            const bool reset = streamingMarkdown_.width != width ||
                               streamingMarkdown_.dpi != dpi_;
            if (!reset && text == streamingMarkdownSource_ &&
                !streamingMarkdown_.blocks.empty()) {
                cached = &streamingMarkdown_;
            } else {
                if (reset) {
                    streamingMarkdown_ = {};
                    streamingMarkdownSource_.clear();
                }
                bool appended = false;
                size_t reusedCount = 0;
                if (!reset && !streamingMarkdownSource_.empty() &&
                    text.size() > streamingMarkdownSource_.size() &&
                    text.compare(0, streamingMarkdownSource_.size(),
                                 streamingMarkdownSource_) == 0 &&
                    !streamingMarkdown_.blocks.empty()) {
                    const size_t boundary =
                        streamingMarkdown_.blocks.back().sourceStart;
                    if (boundary > 0 && boundary < text.size()) {
                        while (reusedCount < streamingMarkdown_.blocks.size() &&
                               streamingMarkdown_.blocks[reusedCount].sourceEnd <=
                                   boundary) {
                            ++reusedCount;
                        }
                        if (reusedCount > 0 &&
                            reusedCount <= streamingMarkdown_.signatures.size() &&
                            reusedCount <= streamingMarkdown_.heights.size() &&
                            reusedCount <= streamingMarkdown_.tables.size()) {
                            parsed.reserve(streamingMarkdown_.blocks.size() -
                                           reusedCount + 8);
                            for (size_t i = 0; i < reusedCount; ++i) {
                                parsed.push_back(
                                    std::move(streamingMarkdown_.blocks[i]));
                            }
                            std::vector<markdown::Block> tail =
                                markdown::parse(text.substr(boundary));
                            for (auto& block : tail) {
                                block.sourceStart += boundary;
                                block.sourceEnd += boundary;
                                parsed.push_back(std::move(block));
                            }
                            appended = true;
                        }
                    }
                }
                if (!appended) {
                    parsed = markdown::parse(text);
                    reusedCount = 0;
                }
                std::vector<size_t> signatures;
                std::vector<int> heights;
                std::vector<MarkdownTableLayout> tables(parsed.size());
                if (appended) {
                    signatures = std::move(streamingMarkdown_.signatures);
                    heights = std::move(streamingMarkdown_.heights);
                    tables = std::move(streamingMarkdown_.tables);
                    signatures.resize(parsed.size());
                    heights.resize(parsed.size());
                    tables.resize(parsed.size());
                } else {
                    signatures.reserve(parsed.size());
                    heights.reserve(parsed.size());
                }
                for (size_t i = reusedCount; i < parsed.size(); ++i) {
                    const size_t signature = hashBlock(parsed[i]);
                    if (i < signatures.size()) {
                        signatures[i] = signature;
                    } else {
                        signatures.push_back(signature);
                    }
                    int height = 0;
                    if (parsed[i].type == markdown::Block::Type::Table) {
                        if (i < tables.size()) {
                            tables[i] = layoutMarkdownTable(parsed[i], width);
                        } else {
                            tables.push_back(layoutMarkdownTable(parsed[i], width));
                        }
                        height = (i < tables.size() ? tables[i].height
                                                    : layoutMarkdownTable(parsed[i], width).height) +
                                 S(14);
                    } else {
                        height = measureMarkdownBlock(parsed[i], width);
                    }
                    if (i < heights.size()) {
                        heights[i] = height;
                    } else {
                        heights.push_back(height);
                    }
                }
                streamingMarkdown_.width = width;
                streamingMarkdown_.dpi = dpi_;
                streamingMarkdown_.blocks = std::move(parsed);
                streamingMarkdown_.signatures = std::move(signatures);
                streamingMarkdown_.heights = std::move(heights);
                streamingMarkdown_.tables = std::move(tables);
                streamingMarkdownSource_ = text;
                cached = &streamingMarkdown_;
            }
        }
        const auto& blocks = cached != nullptr ? cached->blocks : parsed;
        for (size_t index = 0; index < blocks.size(); ++index) {
            const auto& block = blocks[index];
            const int blockStart = top;
            const int cachedHeight = cached != nullptr ? cached->heights[index] : 0;
            if (cachedHeight > 0 &&
                (blockStart + cachedHeight <= transcript_.top ||
                 blockStart >= transcript_.bottom)) {
                top += cachedHeight;
                continue;
            }
            switch (block.type) {
                case markdown::Block::Type::Paragraph: {
                    if (block.runs.empty()) break;
                    const int textHeight =
                        cachedHeight > 0
                            ? std::max(0, cachedHeight - S(10))
                            : static_cast<int>(renderer_.measureRich(
                                                  block.runs, static_cast<float>(width),
                                                  static_cast<float>(S(14)), 400)
                                                  .height);
                    std::vector<std::pair<std::wstring, RECT>> links;
                    renderer_.drawRich(
                        block.runs,
                        rectF(R(left, top, left + width, top + textHeight + S(2))),
                        static_cast<float>(S(14)), theme_.text, theme_.link,
                        theme_.linkVisited, 400, &links);
                    for (const auto& link : links) {
                        markdownHits_.push_back(MarkdownHit{link.second, false, link.first});
                    }
                    addSelectable(
                        runsText(block.runs),
                        R(left, top, left + width, top + textHeight + S(2)),
                        14, false, 400);
                    top += textHeight + S(10);
                    break;
                }
                case markdown::Block::Type::Heading: {
                    if (block.runs.empty()) break;
                    const int sizePx = block.level <= 1 ? 21 : (block.level == 2 ? 18 : 16);
                    const int textHeight =
                        cachedHeight > 0
                            ? std::max(0, cachedHeight - S(12))
                            : static_cast<int>(renderer_.measureRich(
                                                  block.runs, static_cast<float>(width),
                                                  static_cast<float>(S(sizePx)), 600)
                                                  .height);
                    std::vector<std::pair<std::wstring, RECT>> links;
                    renderer_.drawRich(
                        block.runs,
                        rectF(R(left, top, left + width, top + textHeight + S(4))),
                        static_cast<float>(S(sizePx)), theme_.text, theme_.link,
                        theme_.linkVisited, 600, &links);
                    for (const auto& link : links) {
                        markdownHits_.push_back(MarkdownHit{link.second, false, link.first});
                    }
                    addSelectable(
                        runsText(block.runs),
                        R(left, top, left + width, top + textHeight + S(4)),
                        sizePx, false, 600);
                    top += textHeight + S(12);
                    break;
                }
                case markdown::Block::Type::Bullet: {
                    if (block.runs.empty()) break;
                    const int indent = block.level * S(14);
                    const int markerLeft = left + indent;
                    const int markerWidth = block.task ? S(26) : S(16);
                    if (block.task) {
                        const RECT box = R(markerLeft, top + S(2),
                                           markerLeft + S(14), top + S(16));
                        if (block.checked) {
                            renderer_.fillRound(rectF(box), static_cast<float>(S(3)),
                                                theme_.accent);
                            drawTextIn(L"\u2713", 9, false, box, theme_.onAccent,
                                       HAlign::Center, VAlign::Middle, false, 700);
                        } else {
                            renderer_.fillRound(rectF(box), static_cast<float>(S(3)),
                                                theme_.surface);
                            renderer_.strokeRound(rectF(box), static_cast<float>(S(3)),
                                                  theme_.borderStrong, 1.0f);
                        }
                    } else {
                        drawTextIn(L"\u2022", 14, false,
                                   R(markerLeft, top + S(1), markerLeft + S(14),
                                     top + S(20)),
                                   theme_.accent, HAlign::Left, VAlign::Top);
                    }
                    const int textLeft = markerLeft + markerWidth;
                    const int textWidth = width - indent - markerWidth;
                    const int textHeight =
                        cachedHeight > 0
                            ? std::max(0, cachedHeight - S(7))
                            : static_cast<int>(renderer_.measureRich(
                                                  block.runs, static_cast<float>(textWidth),
                                                  static_cast<float>(S(14)), 400)
                                                  .height);
                    std::vector<std::pair<std::wstring, RECT>> links;
                    renderer_.drawRich(
                        block.runs,
                        rectF(R(textLeft, top, textLeft + textWidth,
                                 top + textHeight + S(2))),
                        static_cast<float>(S(14)), theme_.text, theme_.link,
                        theme_.linkVisited, 400, &links);
                    for (const auto& link : links) {
                        markdownHits_.push_back(MarkdownHit{link.second, false, link.first});
                    }
                    addSelectable(
                        runsText(block.runs),
                        R(textLeft, top, textLeft + textWidth, top + textHeight + S(2)),
                        14, false, 400);
                    top += textHeight + S(7);
                    break;
                }
                case markdown::Block::Type::Numbered: {
                    if (block.runs.empty()) break;
                    const int indent = block.level * S(14);
                    const int markerLeft = left + indent;
                    drawTextIn(block.marker, 13, false,
                               R(markerLeft, top, markerLeft + S(26), top + S(20)),
                               theme_.subtext, HAlign::Left, VAlign::Top, false, 500);
                    const int textLeft = markerLeft + S(28);
                    const int textWidth = width - indent - S(28);
                    const int textHeight =
                        cachedHeight > 0
                            ? std::max(0, cachedHeight - S(7))
                            : static_cast<int>(renderer_.measureRich(
                                                  block.runs, static_cast<float>(textWidth),
                                                  static_cast<float>(S(14)), 400)
                                                  .height);
                    std::vector<std::pair<std::wstring, RECT>> links;
                    renderer_.drawRich(
                        block.runs,
                        rectF(R(textLeft, top, textLeft + textWidth,
                                 top + textHeight + S(2))),
                        static_cast<float>(S(14)), theme_.text, theme_.link,
                        theme_.linkVisited, 400, &links);
                    for (const auto& link : links) {
                        markdownHits_.push_back(MarkdownHit{link.second, false, link.first});
                    }
                    addSelectable(
                        runsText(block.runs),
                        R(textLeft, top, textLeft + textWidth, top + textHeight + S(2)),
                        14, false, 400);
                    top += textHeight + S(7);
                    break;
                }
                case markdown::Block::Type::Quote: {
                    if (block.runs.empty()) break;
                    const int textHeight =
                        cachedHeight > 0
                            ? std::max(0, cachedHeight - S(26))
                            : static_cast<int>(renderer_.measureRich(
                                                  block.runs,
                                                  static_cast<float>(width - S(28)),
                                                  static_cast<float>(S(13)), 400)
                                                  .height);
                    const RECT box = R(left, top, left + width, top + textHeight + S(16));
                    renderer_.fillRound(rectF(box), static_cast<float>(S(8)), theme_.surfaceAlt);
                    renderer_.fill(rectF(R(left, top, left + S(3), box.bottom)), theme_.accent);
                    std::vector<std::pair<std::wstring, RECT>> links;
                    renderer_.drawRich(
                        block.runs,
                        rectF(R(left + S(14), top + S(8), left + width - S(12),
                                 box.bottom - S(8))),
                        static_cast<float>(S(13)), theme_.text, theme_.link,
                        theme_.linkVisited, 400, &links);
                    for (const auto& link : links) {
                        markdownHits_.push_back(MarkdownHit{link.second, false, link.first});
                    }
                    addSelectable(runsText(block.runs),
                                  R(left + S(14), top + S(8), left + width - S(12),
                                    box.bottom - S(8)),
                                  13, false, 400);
                    top = box.bottom + S(10);
                    break;
                }
                case markdown::Block::Type::Code: {
                    const std::wstring language =
                        block.language.empty() ? L"代码" : block.language;
                    const int headerHeight = S(30);
                    const int pad = S(10);
                    const int textHeight =
                        cachedHeight > 0
                            ? std::max(0, cachedHeight - headerHeight - pad * 2 - S(14))
                            : (block.code.empty()
                                   ? S(18)
                                   : static_cast<int>(renderer_.measure(
                                         block.code, static_cast<float>(width - pad * 2),
                                         static_cast<float>(S(12)), true, 400)
                                         .height));
                    const int bodyHeight = textHeight + pad * 2;
                    const RECT box =
                        R(left, top, left + width, top + headerHeight + bodyHeight);
                    renderer_.fillRound(rectF(box), static_cast<float>(S(10)),
                                        theme_.codeBg);
                    renderer_.strokeRound(rectF(box), static_cast<float>(S(10)),
                                          theme_.border, 1.0f);
                    drawTextIn(language, 10, true,
                               R(left + S(12), top, left + width - S(80), top + headerHeight),
                               theme_.subtext, HAlign::Left, VAlign::Middle);
                    const RECT copy =
                        R(box.right - S(58), top + S(5), box.right - S(10), top + S(25));
                    renderer_.fillRound(rectF(copy), static_cast<float>(S(6)), theme_.surface);
                    renderer_.strokeRound(rectF(copy), static_cast<float>(S(6)), theme_.border,
                                          1.0f);
                    drawTextIn(L"复制", 10, false, copy, theme_.subtext, HAlign::Center,
                               VAlign::Middle);
                    markdownHits_.push_back(MarkdownHit{copy, true, block.code});
                    renderer_.line(D2D1::Point2F(static_cast<float>(box.left),
                                                 static_cast<float>(top + headerHeight)),
                                   D2D1::Point2F(static_cast<float>(box.right),
                                                 static_cast<float>(top + headerHeight)),
                                   theme_.border, 1.0f);
                    const size_t codeKey = std::hash<std::wstring>{}(block.code);
                    auto codeCached = codeHighlightCache_.find(codeKey);
                    if (codeCached == codeHighlightCache_.end()) {
                        if (codeHighlightCache_.size() > 64) codeHighlightCache_.clear();
                        codeCached =
                            codeHighlightCache_.emplace(codeKey, highlightCode(block.code, theme_)).first;
                    }
                    const std::vector<RichRun>& codeRuns = codeCached->second;
                    renderer_.drawRich(codeRuns,
                                       rectF(static_cast<float>(box.left + pad),
                                             static_cast<float>(top + headerHeight + pad),
                                             static_cast<float>(box.right - pad),
                                             static_cast<float>(box.bottom - pad)),
                                       static_cast<float>(S(12)), theme_.text, theme_.link,
                                       theme_.text, 400, nullptr);
                    addSelectable(block.code,
                                  R(box.left + pad, top + headerHeight + pad,
                                    box.right - pad, box.bottom - pad),
                                  12, true, 400);
                    top = box.bottom + S(14);
                    break;
                }
                case markdown::Block::Type::Table: {
                    const bool cachedTable =
                        cached != nullptr && index < cached->tables.size() &&
                        cached->tables[index].height > 0;
                    const MarkdownTableLayout table =
                        cachedTable ? cached->tables[index]
                                    : layoutMarkdownTable(block, width);
                    if (table.height <= 0) break;
                    const int padX = S(10);
                    const int padY = S(7);
                    const float radius = static_cast<float>(S(8));
                    const RECT tableBox =
                        R(left, top, left + width, top + table.height);
                    renderer_.fillRound(rectF(tableBox), radius, theme_.surfaceAlt);
                    if (table.heights.empty()) break;
                    const RECT headerBox =
                        R(left, top, left + width, top + table.heights.front());
                    renderer_.fillRound(rectF(headerBox), radius, theme_.accentSoft);
                    renderer_.fill(rectF(R(left, top + S(8), left + width,
                                            headerBox.bottom)),
                                   theme_.accentSoft);
                    int separatorX = left;
                    for (size_t col = 1; col < table.widths.size(); ++col) {
                        separatorX += table.widths[col - 1];
                        renderer_.line(
                            D2D1::Point2F(static_cast<float>(separatorX),
                                          static_cast<float>(top)),
                            D2D1::Point2F(static_cast<float>(separatorX),
                                          static_cast<float>(tableBox.bottom)),
                            theme_.border, 1.0f);
                    }
                    int separatorY = top;
                    for (size_t rowIndex = 0;
                         rowIndex + 1 < table.heights.size(); ++rowIndex) {
                        separatorY += table.heights[rowIndex];
                        renderer_.line(
                            D2D1::Point2F(static_cast<float>(left),
                                          static_cast<float>(separatorY)),
                            D2D1::Point2F(static_cast<float>(left + width),
                                          static_cast<float>(separatorY)),
                            theme_.border, 1.0f);
                    }
                    int rowTop = top;
                    for (size_t rowIndex = 0; rowIndex < block.table.size();
                         ++rowIndex) {
                        const bool header = rowIndex == 0;
                        const int weight = header ? 600 : 400;
                        const D2D1_COLOR_F color =
                            header ? theme_.accent : theme_.text;
                        int cellLeft = left;
                        for (size_t col = 0; col < table.widths.size(); ++col) {
                            const int cellWidth = table.widths[col];
                            if (cellWidth > 0) {
                                RECT cellBox =
                                    R(cellLeft + padX, rowTop + padY,
                                      cellLeft + cellWidth - padX,
                                      rowTop + table.heights[rowIndex] - padY);
                                cellBox.right = std::max(cellBox.left, cellBox.right);
                                cellBox.bottom = std::max(cellBox.top, cellBox.bottom);
                                const int alignment =
                                    col < block.alignments.size()
                                        ? block.alignments[col]
                                        : 0;
                                const HAlign cellAlign =
                                    alignment == 1 ? HAlign::Center
                                    : alignment == 2 ? HAlign::Right
                                                     : HAlign::Left;
                                const bool hasRuns =
                                    rowIndex < block.tableRuns.size() &&
                                    col < block.tableRuns[rowIndex].size() &&
                                    !block.tableRuns[rowIndex][col].empty();
                                std::wstring cellText;
                                if (hasRuns) {
                                    cellText = runsText(
                                        block.tableRuns[rowIndex][col]);
                                } else if (col < block.table[rowIndex].size()) {
                                    cellText = block.table[rowIndex][col];
                                }
                                if (hasRuns) {
                                    std::vector<std::pair<std::wstring, RECT>> links;
                                    renderer_.drawRich(
                                        block.tableRuns[rowIndex][col],
                                        rectF(cellBox), static_cast<float>(S(11)),
                                        color, theme_.link, theme_.linkVisited,
                                        weight, &links, cellAlign);
                                    for (const auto& link : links) {
                                        markdownHits_.push_back(
                                            MarkdownHit{link.second, false,
                                                        link.first});
                                    }
                                    if (!cellText.empty()) {
                                        addSelectable(cellText, cellBox, 11, false,
                                                      weight);
                                    }
                                } else if (!cellText.empty()) {
                                    drawTextIn(cellText, 11, false, cellBox, color,
                                               cellAlign, VAlign::Top, true,
                                               weight);
                                    addSelectable(cellText, cellBox, 11, false,
                                                  weight);
                                }
                            }
                            cellLeft += cellWidth;
                        }
                        rowTop += table.heights[rowIndex];
                    }
                    renderer_.strokeRound(rectF(tableBox), radius, theme_.border,
                                          1.0f);
                    top = tableBox.bottom + S(14);
                    break;
                }
                case markdown::Block::Type::Image: {
                    const std::string url = core::toUtf8(block.url);
                    ensureMarkdownImage(url);
                    const auto found = markdownImages_.find(url);
                    const int imageWidth = std::min(width, S(600));
                    int imageHeight = S(160);
                    bool loaded = false;
                    if (found != markdownImages_.end() && found->second.state == 1) {
                        const D2D1_SIZE_F size = renderer_.imageSize(
                            found->second.key, found->second.bytes);
                        if (size.width > 0.0f && size.height > 0.0f) {
                            imageHeight = std::clamp(
                                static_cast<int>(imageWidth * size.height / size.width),
                                S(80), S(420));
                            loaded = true;
                        }
                    }
                    const RECT box = R(left, top, left + imageWidth,
                                       top + imageHeight);
                    renderer_.fillRound(rectF(box), static_cast<float>(S(9)),
                                        theme_.surfaceAlt);
                    renderer_.strokeRound(rectF(box), static_cast<float>(S(9)),
                                          theme_.border, 1.0f);
                    if (loaded) {
                        renderer_.image(found->second.key, found->second.bytes,
                                        rectF(box));
                        imageHits_.push_back(
                            ImageHit{box, found->second.dataUrl, found->second.key});
                    } else {
                        std::wstring message = block.alt;
                        if (found != markdownImages_.end() &&
                            found->second.state == 2) {
                            message = block.alt.empty() ? L"\u56FE\u7247\u52A0\u8F7D\u5931\u8D25"
                                                        : block.alt;
                        } else if (message.empty()) {
                            message = L"\u6B63\u5728\u52A0\u8F7D\u56FE\u7247\u2026";
                        }
                        drawTextIn(message, 12, false, box, theme_.subtext,
                                   HAlign::Center, VAlign::Middle, true);
                    }
                    top = box.bottom + S(14);
                    break;
                }
                case markdown::Block::Type::Rule: {
                    renderer_.line(D2D1::Point2F(static_cast<float>(left),
                                                 static_cast<float>(top + S(8))),
                                   D2D1::Point2F(static_cast<float>(left + width),
                                                 static_cast<float>(top + S(8))),
                                   theme_.border, 1.0f);
                    top += S(18);
                    break;
                }
            }
            if (cachedHeight > 0) top = blockStart + cachedHeight;
        }
    }
    if (streaming) {
        drawTextIn(L"\u258D", 14, false, R(left, top, left + S(14), top + S(18)),
                   theme_.accent, HAlign::Left, VAlign::Top, false, 600);
        top += S(18);
    }
    return top - startTop;
}

int AppWindow::paintToolCard(const std::vector<domain::ToolCall>& calls,
                             const std::wstring& key, int top, int left, int width) {
    if (calls.empty()) return 0;
    const int headerHeight = S(30);
    const int pad = S(10);

    std::wstring header;
    if (calls.size() == 1) {
        const std::string toolName = calls.front().name.empty() ? "tool" : calls.front().name;
        header = L"工具调用 · " + core::toWide(toolName);
    } else {
        header = L"工具调用 · " + std::to_wstring(calls.size()) + L" ";
    }

    int completed = 0;
    int failed = 0;
    const bool expanded = expandedToolCalls_.count(key) != 0;
    std::wstring body;
    for (size_t index = 0; index < calls.size(); ++index) {
        const domain::ToolCall& call = calls[index];
        const domain::Message* result = nullptr;
        if (!call.id.empty()) {
            const auto found = toolResults_.find(call.id);
            if (found != toolResults_.end()) result = found->second;
        }

        bool resultFailed = false;
        std::wstring resultBody;
        if (result != nullptr) {
            resultBody = core::toWide(result->content);
            if (call.name == "run_command") {
                const size_t newline = resultBody.find(L'\n');
                const std::wstring first = newline == std::wstring::npos
                                               ? resultBody
                                               : resultBody.substr(0, newline);
                if (first.rfind(L"exit code: ", 0) == 0) {
                    const std::wstring code = first.substr(11);
                    if (code != L"0") resultFailed = true;
                    resultBody = newline == std::wstring::npos ? L""
                                                               : resultBody.substr(newline + 1);
                }
            }
            if (resultBody.rfind(L"error:", 0) == 0) resultFailed = true;
            if (resultFailed) {
                ++failed;
            } else {
                ++completed;
            }
        }

        if (expanded) {
            if (calls.size() > 1) body += std::to_wstring(index + 1) + L". ";
            body += core::toWide(call.name.empty() ? std::string("tool") : call.name);
            body.push_back(L'\n');
            if (call.arguments.empty()) {
                body += L"{}";
            } else {
                std::string parseError;
                const core::Json parsed = core::Json::parse(call.arguments, &parseError);
                body += core::toWide(parseError.empty() ? parsed.dump(2) : call.arguments);
            }
            if (result != nullptr) {
                body += L"\n结果";
                if (resultFailed) body += L"（失败）";
                body += L"：\n";
                body += resultBody.empty() ? L"(无输出)" : resultBody;
            }
            if (index + 1 < calls.size()) body += L"\n\n";
        }

        }
    std::wstring status;
    D2D1_COLOR_F statusColor = theme_.subtext;
    if (failed > 0) {
        status = std::to_wstring(failed) + L" 失败";
        statusColor = theme_.danger;
    } else if (completed < static_cast<int>(calls.size())) {
        status = L"调用中";
        statusColor = theme_.accent;
    } else {
        status = L"已完";
        statusColor = theme_.success;
    }

    int textHeight = 0;
    if (expanded) {
        const D2D1_SIZE_F size =
            renderer_.measure(body, static_cast<float>(width - pad * 2),
                              static_cast<float>(S(11)), true, 400);
        textHeight = std::min(static_cast<int>(size.height), S(420));
    }
    const int boxHeight = headerHeight + (expanded ? textHeight + pad * 2 : S(8));
    const RECT box = R(left, top, left + width, top + boxHeight);
    renderer_.fillRound(rectF(box), static_cast<float>(S(8)), theme_.surfaceAlt);
    renderer_.strokeRound(rectF(box), static_cast<float>(S(8)), theme_.border, 1.0f);
    renderer_.fill(rectF(R(box.left, box.top, box.left + S(3), box.bottom)),
                   theme_.borderStrong);

    const float iconX = static_cast<float>(left + S(14));
    const float iconY = static_cast<float>(top + headerHeight / 2);
    renderer_.circle(D2D1::Point2F(iconX, iconY), static_cast<float>(S(7)),
                     theme_.accentSoft, true);
    drawTextIn(L"", 9, false,
               R(left + S(7), top, left + S(21), top + headerHeight), theme_.accent,
               HAlign::Center, VAlign::Middle);
    drawTextIn(header, 12, false,
               R(left + S(28), top, left + width - S(150), top + headerHeight),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);
    drawTextIn(status, 10, false,
               R(left + width - S(148), top, left + width - S(26), top + headerHeight),
               statusColor, HAlign::Right, VAlign::Middle);
    drawTextIn(expanded ? L"" : L"", 11, false,
               R(left + width - S(22), top, left + width - S(6), top + headerHeight),
               theme_.subtext, HAlign::Center, VAlign::Middle);
    toolHits_.push_back(ToolHit{R(left, top, left + width, top + headerHeight), key});

    if (expanded) {
    renderer_.line(D2D1::Point2F(static_cast<float>(box.left),
                                 static_cast<float>(top + headerHeight)),
                   D2D1::Point2F(static_cast<float>(box.right),
                                 static_cast<float>(top + headerHeight)),
                   theme_.border, 1.0f);
    }
    if (expanded) {
        renderer_.pushClip(rectF(R(box.left + pad, top + headerHeight + pad,
                                   box.right - pad, box.bottom - pad)));
        drawTextIn(body, 11, true,
                   R(box.left + pad, top + headerHeight + pad, box.right - pad,
                     box.bottom - pad),
                   theme_.text, HAlign::Left, VAlign::Top, true);
        renderer_.popClip();
        addSelectable(body,
                      R(box.left + pad, top + headerHeight + pad, box.right - pad,
                        box.bottom - pad),
                      11, true, 400);
    }
    return boxHeight + S(8);
}

const AppWindow::MarkdownHit* AppWindow::markdownHitAt(POINT point) const {
    if (!inRect(transcript_, point)) return nullptr;
    for (const auto& hit : markdownHits_) {
        if (!inRect(hit.rect, point)) continue;
        if (hit.rect.bottom <= transcript_.top || hit.rect.top >= transcript_.bottom) continue;
        return &hit;
    }
    return nullptr;
}

void AppWindow::executeMarkdownHit(const MarkdownHit& hit) {
    if (hit.copyCode) {
        copyTextToClipboard(hit.value);
    } else {
        openExternalLink(hit.value);
    }
}

void AppWindow::copyTextToClipboard(const std::wstring& text) {
    if (!::OpenClipboard(hwnd_)) {
        showToast(L"无法访问剪贴");
        return;
    }
    ::EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory != nullptr) {
        void* destination = ::GlobalLock(memory);
        if (destination != nullptr) {
            std::memcpy(destination, text.c_str(), bytes);
            ::GlobalUnlock(memory);
            if (::SetClipboardData(CF_UNICODETEXT, memory) == nullptr) {
                ::GlobalFree(memory);
                memory = nullptr;
            }
        } else {
            ::GlobalFree(memory);
            memory = nullptr;
        }
    }
    ::CloseClipboard();
    if (memory != nullptr || text.empty()) showToast(L"已复");
}

void AppWindow::openExternalLink(const std::wstring& url) {
    if (url.rfind(L"http://", 0) != 0 && url.rfind(L"https://", 0) != 0) {
        showToast(L"仅支持打开 http/https 链接");
        return;
    }
    ::ShellExecuteW(hwnd_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
const AppWindow::ThinkingHit* AppWindow::thinkingHitAt(POINT point) const {
    if (!inRect(transcript_, point)) return nullptr;
    for (const auto& hit : thinkingHits_) {
        if (!inRect(hit.rect, point)) continue;
        if (hit.rect.bottom <= transcript_.top || hit.rect.top >= transcript_.bottom) {
            continue;
        }
        return &hit;
    }
    return nullptr;
}

void AppWindow::toggleThinking(size_t index, bool streaming) {
    if (streaming) {
        streamingThinkingExpanded_ = !streamingThinkingExpanded_;
    } else if (index < thinkingExpanded_.size()) {
        thinkingExpanded_[index] = !thinkingExpanded_[index];
    } else {
        return;
    }
    ++metricsGeneration_;
    ::InvalidateRect(hwnd_, &transcript_, FALSE);
}

void AppWindow::addSelectable(const std::wstring& text, const RECT& rect, int sizePx,
                              bool mono, int weight) {
    if (text.empty() || rect.right <= rect.left || rect.bottom <= rect.top) return;
    selectableBlocks_.push_back(SelectableBlock{text, rect, sizePx, mono, weight});
}

bool AppWindow::blockAtPoint(POINT point, int& block, int& offset) {
    for (size_t i = 0; i < selectableBlocks_.size(); ++i) {
        const SelectableBlock& item = selectableBlocks_[i];
        if (point.y < item.rect.top || point.y >= item.rect.bottom) continue;
        const int clampedX =
            std::max(item.rect.left, std::min(point.x, item.rect.right - 1));
        offset = renderer_.hitTestTextIndex(
            item.text, static_cast<float>(item.rect.right - item.rect.left),
            static_cast<float>(S(item.sizePx)), item.mono, item.weight, true,
            D2D1::Point2F(static_cast<float>(clampedX - item.rect.left),
                          static_cast<float>(point.y - item.rect.top)));
        block = static_cast<int>(i);
        return true;
    }
    block = -1;
    offset = 0;
    return false;
}

void AppWindow::startSelection(POINT point) {
    int block = 0;
    int offset = 0;
    if (!blockAtPoint(point, block, offset)) {
        clearSelection();
        return;
    }
    selectionAnchor_ = SelectionPos{block, offset};
    selectionFocus_ = selectionAnchor_;
    selecting_ = true;
    ::SetCapture(hwnd_);
    ::SetFocus(hwnd_);
    ::InvalidateRect(hwnd_, &transcript_, FALSE);
}

void AppWindow::updateSelection(POINT point) {
    if (!selecting_) return;
    int block = 0;
    int offset = 0;
    if (!blockAtPoint(point, block, offset)) return;
    if (block == selectionFocus_.block && offset == selectionFocus_.offset) return;
    selectionFocus_ = SelectionPos{block, offset};
    ::InvalidateRect(hwnd_, &transcript_, FALSE);
}

void AppWindow::clearSelection() {
    const bool had = selectionAnchor_.block >= 0 || selectionFocus_.block >= 0;
    selectionAnchor_ = SelectionPos{};
    selectionFocus_ = SelectionPos{};
    selecting_ = false;
    if (had) ::InvalidateRect(hwnd_, &transcript_, FALSE);
}

bool AppWindow::hasSelection() const {
    if (selectionAnchor_.block < 0 || selectionFocus_.block < 0) return false;
    return selectionAnchor_.block != selectionFocus_.block ||
           selectionAnchor_.offset != selectionFocus_.offset;
}

std::wstring AppWindow::selectedText() const {
    if (!hasSelection()) return {};
    SelectionPos start = selectionAnchor_;
    SelectionPos end = selectionFocus_;
    if (end.block < start.block ||
        (end.block == start.block && end.offset < start.offset)) {
        std::swap(start, end);
    }
    std::wstring result;
    for (int index = start.block;
         index <= end.block && index < static_cast<int>(selectableBlocks_.size());
         ++index) {
        const SelectableBlock& item = selectableBlocks_[static_cast<size_t>(index)];
        int from = index == start.block ? start.offset : 0;
        int to = index == end.block ? end.offset : static_cast<int>(item.text.size());
        from = std::max(0, std::min(from, static_cast<int>(item.text.size())));
        to = std::max(0, std::min(to, static_cast<int>(item.text.size())));
        if (to <= from) continue;
        if (!result.empty() && result.back() != L'\n') result.push_back(L'\n');
        result.append(item.text, static_cast<size_t>(from),
                      static_cast<size_t>(to - from));
    }
    return result;
}

void AppWindow::paintSelection() {
    if (!hasSelection()) return;
    SelectionPos start = selectionAnchor_;
    SelectionPos end = selectionFocus_;
    if (end.block < start.block ||
        (end.block == start.block && end.offset < start.offset)) {
        std::swap(start, end);
    }
    const D2D1_COLOR_F highlight = D2D1::ColorF(0.18f, 0.47f, 0.96f, 0.22f);
    for (int index = start.block;
         index <= end.block && index < static_cast<int>(selectableBlocks_.size());
         ++index) {
        const SelectableBlock& item = selectableBlocks_[static_cast<size_t>(index)];
        int from = index == start.block ? start.offset : 0;
        int to = index == end.block ? end.offset : static_cast<int>(item.text.size());
        from = std::max(0, std::min(from, static_cast<int>(item.text.size())));
        to = std::max(0, std::min(to, static_cast<int>(item.text.size())));
        if (to <= from) continue;
        const auto rects = renderer_.textRangeRects(
            item.text, static_cast<float>(item.rect.right - item.rect.left),
            static_cast<float>(S(item.sizePx)), item.mono, item.weight, true, from,
            to - from);
        for (const auto& rect : rects) {
            RECT target{
                static_cast<LONG>(rect.left + item.rect.left),
                static_cast<LONG>(rect.top + item.rect.top),
                static_cast<LONG>(rect.right + item.rect.left),
                static_cast<LONG>(rect.bottom + item.rect.top)};
            RECT clipped{};
            if (::IntersectRect(&clipped, &target, &item.rect)) {
                renderer_.fill(rectF(clipped), highlight);
            }
    }
}

}
void AppWindow::copySelection() {
    const std::wstring text = selectedText();
    if (!text.empty()) copyTextToClipboard(text);
}

const AppWindow::ToolHit* AppWindow::toolCallHitAt(POINT point) const {
    if (!inRect(transcript_, point)) return nullptr;
    for (const auto& hit : toolHits_) {
        if (!inRect(hit.rect, point)) continue;
        if (hit.rect.bottom <= transcript_.top || hit.rect.top >= transcript_.bottom) {
            continue;
        }
        return &hit;
    }
    return nullptr;
}

void AppWindow::toggleToolCall(const std::wstring& key) {
    if (expandedToolCalls_.count(key) != 0) {
        expandedToolCalls_.erase(key);
    } else {
        expandedToolCalls_.insert(key);
    }
    ++metricsGeneration_;
    ::InvalidateRect(hwnd_, &transcript_, FALSE);
}

const AppWindow::CompactHit* AppWindow::compactHitAt(POINT point) const {
    if (!inRect(transcript_, point)) return nullptr;
    for (const auto& hit : compactHits_) {
        if (!inRect(hit.rect, point)) continue;
        if (hit.rect.bottom <= transcript_.top || hit.rect.top >= transcript_.bottom) {
            continue;
        }
        return &hit;
    }
    return nullptr;
}

void AppWindow::executeCompactHit(const CompactHit& hit) {
    if (hit.index >= messages_.size()) return;
    const domain::Message& message = messages_[hit.index];
    if (!message.compact) return;
    if (hit.copy) {
        std::string body = message.content;
        const size_t prefixLength = sizeof(domain::kCompactSummaryPrefix) - 1;
        if (body.rfind(domain::kCompactSummaryPrefix, 0) == 0) {
            body.erase(0, prefixLength);
        }
        copyTextToClipboard(core::toWide(body));
        return;
    }
    if (compactExpanded_.count(hit.index) != 0) {
        compactExpanded_.erase(hit.index);
    } else {
        compactExpanded_.insert(hit.index);
    }
    ++metricsGeneration_;
    ::InvalidateRect(hwnd_, &transcript_, FALSE);
}

void AppWindow::paintRemoteWorkspace() {
    if (!remoteWorkspaceOpen_) return;
    renderer_.fill(rectF(remoteWorkspace_), theme_.surface);
    paintRemoteHeader();
    if (remoteTab_ == RemoteTab::Terminal) {
        if (terminalOpen_ && terminal_) {
            paintTerminal(false);
        } else {
            drawTextIn(L"\u9009\u62E9\u4E3B\u673A\u540E\u5373\u53EF\u4F7F\u7528\u7EC8\u7AEF",
                       13, false, remoteWorkspace_, theme_.subtext, HAlign::Center,
                       VAlign::Middle);
        }
        return;
    }
    if (remoteTab_ == RemoteTab::Execution) {
        paintRemoteConsole();
        return;
    }
    paintRemoteFiles();
}

void AppWindow::paintRemoteHeader() {
    renderer_.fillRound(rectF(remoteHeader_), static_cast<float>(S(10)),
                        theme_.surfaceAlt);
    renderer_.strokeRound(rectF(remoteHeader_), static_cast<float>(S(10)),
                          theme_.border, 1.0f);
    const auto drawTab = [&](const RECT& box, bool active, const wchar_t* label) {
        renderer_.fillRound(rectF(box), static_cast<float>(S(7)),
                            active ? theme_.accentSoft : theme_.surface);
        if (active) {
            renderer_.strokeRound(rectF(box), static_cast<float>(S(7)), theme_.accent,
                                  1.0f);
        }
        drawTextIn(label, 11, false, box,
                   active ? theme_.accent : theme_.subtext, HAlign::Center,
                   VAlign::Middle, false, active ? 600 : 400);
    };
    drawTab(remoteTerminalTab_, remoteTab_ == RemoteTab::Terminal, L"\u7EC8\u7AEF");
    drawTab(remoteFilesTab_, remoteTab_ == RemoteTab::Files, L"\u6587\u4EF6");
    drawTab(remoteExecutionTab_, remoteTab_ == RemoteTab::Execution,
            L"\u6267\u884C");
    if (remoteTab_ == RemoteTab::Execution) {
        SessionRuntime* runtime = activeRuntime();
        const bool follow = runtime == nullptr || runtime->remoteConsoleFollow;
        drawButton(remoteConsoleFollow_,
                   follow ? L"\u8DDF\u968F\u5E95\u90E8" : L"\u6062\u590D\u8DDF\u968F",
                   1, true, hot_ == Hit::RemoteConsoleFollow);
        drawButton(remoteConsoleClear_, L"\u6E05\u7A7A", 1, true,
                   hot_ == Hit::RemoteConsoleClear);
    }
        drawButton(remoteForwardButton_, L"\u8F6C\u53D1", 1, true,
                   hot_ == Hit::RemoteForward);
        drawButton(remoteBackButton_, L"\u8FD4\u56DE", 1, true,
                   hot_ == Hit::RemoteBack);
    drawButton(remoteFullscreenButton_,
               remoteFullscreen_ ? L"\u9000\u51FA" : L"\u5168\u5C4F",
               1, true, hot_ == Hit::RemoteFullscreen);
    drawButton(remoteClose_, L"\u00D7", 1, true, hot_ == Hit::RemoteClose);
}

void AppWindow::paintRemoteFiles() {
    renderer_.fillRound(rectF(sftpPathField_), static_cast<float>(S(8)), theme_.input);
    renderer_.strokeRound(rectF(sftpPathField_), static_cast<float>(S(8)),
                          theme_.border, 1.0f);
    drawButton(btnSftpRefresh_, L"\u5237\u65B0", 1, !sftpBusy_,
               hot_ == Hit::SftpRefresh);
    drawButton(btnSftpUp_, L"\u4E0A\u7EA7", 1, !sftpBusy_, hot_ == Hit::SftpUp);
    drawButton(btnSftpFollow_, L"\u8DDF\u968F", 1,
               sshShellActive_ && !sftpBusy_ && !cwdProbeRunning_,
               hot_ == Hit::SftpFollow);

    renderer_.fillRound(rectF(remoteTable_), static_cast<float>(S(9)), theme_.surfaceAlt);
    renderer_.strokeRound(rectF(remoteTable_), static_cast<float>(S(9)),
                          theme_.border, 1.0f);
    renderer_.fillRound(rectF(remoteTableHeader_), static_cast<float>(S(8)),
                        theme_.surface);
    renderer_.line(D2D1::Point2F(static_cast<float>(remoteTableHeader_.left),
                                 static_cast<float>(remoteTableHeader_.bottom)),
                   D2D1::Point2F(static_cast<float>(remoteTableHeader_.right),
                                 static_cast<float>(remoteTableHeader_.bottom)),
                   theme_.border, 1.0f);
    const int tableWidth = remoteTable_.right - remoteTable_.left;
    const bool showTime = tableWidth > S(560);
    const bool showMode = tableWidth > S(700);
    const int sizeWidth = S(92);
    const int timeWidth = showTime ? S(146) : 0;
    const int modeWidth = showMode ? S(96) : 0;
    const int nameLeft = remoteTable_.left + S(46);
    const int nameRight = remoteTable_.right - S(14) - sizeWidth - timeWidth - modeWidth;
    const int sizeRight = nameRight + sizeWidth;
    const int timeRight = sizeRight + timeWidth;
    const int modeRight = timeRight + modeWidth;
    drawTextIn(L"\u540D\u79F0", 10, false,
               R(nameLeft, remoteTableHeader_.top, nameRight, remoteTableHeader_.bottom),
               theme_.faint, HAlign::Left, VAlign::Middle, false, 600);
    drawTextIn(L"\u5927\u5C0F", 10, false,
               R(nameRight, remoteTableHeader_.top, sizeRight, remoteTableHeader_.bottom),
               theme_.faint, HAlign::Right, VAlign::Middle, false, 600);
    if (showTime) {
        drawTextIn(L"\u4FEE\u6539\u65F6\u95F4", 10, false,
                   R(sizeRight, remoteTableHeader_.top, timeRight,
                     remoteTableHeader_.bottom),
                   theme_.faint, HAlign::Left, VAlign::Middle, false, 600);
    }
    if (showMode) {
        drawTextIn(L"\u6743\u9650", 10, false,
                   R(timeRight, remoteTableHeader_.top, modeRight,
                     remoteTableHeader_.bottom),
                   theme_.faint, HAlign::Left, VAlign::Middle, false, 600);
    }

    const int hostIndex = comboSftpHost_ != nullptr
                              ? static_cast<int>(::SendMessageW(comboSftpHost_,
                                                                CB_GETCURSEL, 0, 0))
                              : -1;
    if (hostIndex < 0) {
        drawTextIn(L"\u9009\u62E9 SSH \u4E3B\u673A\u540E\u5F00\u59CB\u6D4F\u89C8\u8FDC\u7A0B\u6587\u4EF6",
                   13, false, remoteTable_, theme_.subtext, HAlign::Center,
                   VAlign::Middle);
    } else if (sftpEntries_.empty()) {
        drawTextIn(sftpBusy_ ? L"\u6B63\u5728\u8BFB\u53D6\u2026"
                             : L"\u6B64\u6587\u4EF6\u5939\u4E3A\u7A7A",
                   13, false, remoteTable_, theme_.subtext, HAlign::Center,
                   VAlign::Middle);
    } else {
        renderer_.pushClip(rectF(R(remoteTable_.left + S(4),
                                   remoteTableHeader_.bottom + S(2),
                                   remoteTable_.right - S(4),
                                   remoteTable_.bottom - S(4))));
        const int rowHeight = S(38);
        for (int i = 0; i < static_cast<int>(sftpEntries_.size()); ++i) {
            const RECT row = sftpRowRect(i);
            if (row.bottom <= remoteTableHeader_.bottom ||
                row.top >= remoteTable_.bottom) {
                continue;
            }
            const auto& entry = sftpEntries_[static_cast<size_t>(i)];
            const bool selected = sftpSelection_.count(i) != 0;
            const bool hot = sftpHoverRow_ == i;
            if (selected) {
                renderer_.fillRound(rectF(row), static_cast<float>(S(7)),
                                    theme_.accentSoft);
                renderer_.fill(rectF(R(row.left, row.top + S(6), row.left + S(3),
                                      row.bottom - S(6))),
                               theme_.accent);
            } else if (hot) {
                renderer_.fillRound(rectF(row), static_cast<float>(S(7)), theme_.hover);
            }
            const int iconX = row.left + S(14);
            const int iconY = row.top + (rowHeight - S(18)) / 2;
            if (entry.directory) {
                renderer_.fillRound(rectF(R(iconX, iconY + S(4), iconX + S(18),
                                           iconY + S(18))),
                                    static_cast<float>(S(3)), theme_.accentSoft);
                renderer_.fillRound(rectF(R(iconX + S(2), iconY, iconX + S(12),
                                           iconY + S(7))),
                                    static_cast<float>(S(2)), theme_.accentSoft);
            } else {
                D2D1_COLOR_F tint = fileTint(entry.name);
                tint.a = 0.20f;
                renderer_.fillRound(rectF(R(iconX + S(2), iconY, iconX + S(18),
                                           iconY + S(18))),
                                    static_cast<float>(S(3)), tint);
                renderer_.line(D2D1::Point2F(static_cast<float>(iconX + S(12)),
                                              static_cast<float>(iconY)),
                               D2D1::Point2F(static_cast<float>(iconX + S(18)),
                                              static_cast<float>(iconY + S(6))),
                               fileTint(entry.name), 1.2f);
            }
            const RECT name = R(nameLeft, row.top, nameRight, row.bottom);
            drawTextIn(core::toWide(entry.name), 12, false, name, theme_.text,
                       HAlign::Left, VAlign::Middle, false, selected ? 600 : 400);
            drawTextIn(formatBytes(entry.size), 11, false,
                       R(nameRight, row.top, sizeRight, row.bottom), theme_.subtext,
                       HAlign::Right, VAlign::Middle);
            if (showTime) {
                drawTextIn(formatSftpTime(entry.mtime), 10, false,
                           R(sizeRight, row.top, timeRight, row.bottom), theme_.faint,
                           HAlign::Left, VAlign::Middle);
            }
            if (showMode) {
                drawTextIn(formatSftpMode(entry.permissions, entry.directory), 10, true,
                           R(timeRight, row.top, modeRight, row.bottom), theme_.faint,
                           HAlign::Left, VAlign::Middle);
            }
        }
        renderer_.popClip();
    }

    if (remoteTable_.bottom > remoteTable_.top) {
        const int totalHeight = sftpEntries_.empty() ? 0 : static_cast<int>(sftpEntries_.size()) * S(38);
        const int viewHeight = remoteTable_.bottom - remoteTableHeader_.bottom - S(6);
        if (totalHeight > viewHeight) {
            const float track = static_cast<float>(viewHeight);
            const float thumb = std::max(static_cast<float>(S(24)),
                                         track * viewHeight / std::max(1, totalHeight));
            const float ratio = static_cast<float>(sftpScrollY_) /
                                std::max(1, totalHeight - viewHeight);
            const float top = static_cast<float>(remoteTableHeader_.bottom) +
                              (track - thumb) * ratio;
            renderer_.fillRound(rectF(R(remoteTable_.right - S(8),
                                        remoteTableHeader_.bottom + S(2),
                                        remoteTable_.right - S(3), remoteTable_.bottom - S(2))),
                                static_cast<float>(S(2)), theme_.border);
            renderer_.fillRound(rectF(R(remoteTable_.right - S(8), static_cast<int>(top),
                                        remoteTable_.right - S(3),
                                        static_cast<int>(top + thumb))),
                                static_cast<float>(S(2)), theme_.subtext);
        }
    }

    if (!empty(remoteDetails_)) paintRemoteDetails();
    if (!empty(btnSftpUpload_)) {
        drawButton(btnSftpUpload_, L"\u4E0A\u4F20", 1, !sftpBusy_,
                   hot_ == Hit::SftpUpload);
    }
    if (!empty(btnSftpDownload_)) {
        drawButton(btnSftpDownload_, L"\u4E0B\u8F7D", 1,
                   !sftpBusy_ && !sftpSelectedEntries().empty(),
                   hot_ == Hit::SftpDownload);
    }
    if (!empty(btnSftpMkdir_)) {
        drawButton(btnSftpMkdir_, L"\u65B0\u5EFA", 1, !sftpBusy_,
                   hot_ == Hit::SftpMkdir);
    }
    if (!empty(btnSftpRename_)) {
        drawButton(btnSftpRename_, L"\u91CD\u547D\u540D", 1,
                   !sftpBusy_ && sftpSelectedEntries().size() == 1,
                   hot_ == Hit::SftpRename);
    }
    if (!empty(btnSftpDelete_)) {
        drawButton(btnSftpDelete_, L"\u5220\u9664", 3,
                   !sftpBusy_ && !sftpSelectedEntries().empty(),
                   hot_ == Hit::SftpDelete);
    }
    if (!empty(btnSftpMore_)) {
        drawButton(btnSftpMore_, L"\u66F4\u591A", 1, !sftpBusy_,
                   hot_ == Hit::RemoteMore);
    }
    paintRemoteTransferBar();
}

void AppWindow::ensureRemoteConsole() {
    SessionRuntime* runtime = activeRuntime();
    if (runtime == nullptr) return;
    if (!runtime->remoteConsole) {
        runtime->remoteConsole = std::make_unique<TerminalBuffer>(100, 30);
        runtime->remoteConsole->setPalette(theme_.terminal);
    }
    if (!empty(remoteConsole_)) {
        const D2D1_SIZE_F cell = terminalCellSize();
        const int textWidth = (remoteConsole_.right - remoteConsole_.left) - S(10);
        const int textHeight = (remoteConsole_.bottom - remoteConsole_.top) - S(8);
        const int columns =
            std::max(20, static_cast<int>(textWidth / std::max(1.0f, cell.width)));
        const int rows =
            std::max(5, static_cast<int>(textHeight / std::max(1.0f, cell.height)));
        if (runtime->remoteConsole->columns() != columns ||
            runtime->remoteConsole->rows() != rows) {
            runtime->remoteConsole->setSize(columns, rows);
        }
    }
    if (runtime->remoteConsoleFollow) runtime->remoteConsole->scrollToBottom();
}

void AppWindow::feedRemoteConsole(SessionRuntime& runtime,
                                  const std::string& bytes) {
    if (bytes.empty()) return;
    if (!runtime.remoteConsole) {
        runtime.remoteConsole = std::make_unique<TerminalBuffer>(100, 30);
        runtime.remoteConsole->setPalette(theme_.terminal);
    }
    std::string normalized;
    normalized.reserve(bytes.size() + 16);
    for (const char c : bytes) {
        if (c == '\n' && !runtime.remoteConsoleLastCr) normalized.push_back('\r');
        normalized.push_back(c);
        runtime.remoteConsoleLastCr = c == '\r';
    }
    runtime.remoteConsole->feed(normalized);
    if (runtime.remoteConsoleFollow) runtime.remoteConsole->scrollToBottom();
    if (&runtime == activeRuntime() && remoteWorkspaceOpen_ &&
        remoteTab_ == RemoteTab::Execution) {
        ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
    }
}

void AppWindow::updateRemoteConsoleScroll(POINT point) {
    SessionRuntime* runtime = activeRuntime();
    if (runtime == nullptr || !runtime->remoteConsole) return;
    const int history = runtime->remoteConsole->historySize();
    if (history <= 0 || empty(remoteConsoleScrollbar_)) return;
    const int trackTop = remoteConsoleScrollbar_.top;
    const int trackBottom = remoteConsoleScrollbar_.bottom;
    const int trackHeight = trackBottom - trackTop;
    const int rows = runtime->remoteConsole->rows();
    const int thumbHeight =
        std::min(trackHeight,
                 std::max(S(18), trackHeight * rows / std::max(1, rows + history)));
    const int maxThumb = trackHeight - thumbHeight;
    if (maxThumb <= 0) return;
    const int thumbTop =
        std::clamp(static_cast<int>(point.y) - remoteConsoleScrollDragOffset_,
                   trackTop, trackBottom - thumbHeight);
    const float ratio =
        static_cast<float>(trackBottom - thumbHeight - thumbTop) /
        static_cast<float>(maxThumb);
    const int offset = std::clamp(
        static_cast<int>(std::lround(ratio * history)), 0, history);
    runtime->remoteConsole->setScrollOffset(offset);
    runtime->remoteConsoleFollow = offset == 0;
    ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
}

void AppWindow::appendRemoteToolStarted(SessionRuntime& runtime,
                                        const app::ChatEvent& event) {
    std::wstring detail = core::toWide(event.toolDetail);
    std::wstring clean;
    for (const wchar_t ch : detail) {
        if (ch == L'\r') continue;
        if (ch == L'\n') {
            clean += L"\r\n";
        } else {
            clean.push_back(ch);
        }
    }
    std::wstring host;
    std::wstring command;
    const size_t hostStart = clean.find(L"host: ");
    if (hostStart != std::wstring::npos) {
        const size_t end = clean.find(L"\r\n", hostStart);
        host = clean.substr(hostStart + 6,
                            end == std::wstring::npos ? std::wstring::npos
                                                      : end - hostStart - 6);
    }
    const size_t commandStart = clean.find(L"command: ");
    if (commandStart != std::wstring::npos) {
        command = clean.substr(commandStart + 9);
        while (!command.empty() && (command.back() == L'\r' || command.back() == L'\n')) {
            command.pop_back();
        }
    }
    if (!host.empty()) {
        for (const auto& configured : settings_.sshHosts) {
            if (host != core::toWide(configured.id)) continue;
            host = core::toWide(configured.name.empty() ? configured.host
                                                        : configured.name);
            break;
        }
    }
    std::wstring text = L"\r\n\x1b[1;36m[model]\x1b[0m ";
    if (!host.empty()) text += L"\x1b[90m" + host + L"\x1b[0m ";
    text += L"\x1b[1;33m" + core::toWide(event.toolName) + L"\x1b[0m\r\n";
    if (!command.empty()) {
        text += L"\x1b[1;32m$\x1b[0m " + command + L"\r\n";
    } else if (!clean.empty()) {
        text += L"\x1b[90m" + clean + L"\x1b[0m\r\n";
    }
    runtime.remoteToolBytes[event.toolCallId] = 0;
    runtime.remoteToolProgress.erase(event.toolCallId);
    runtime.remoteStreamedTools.erase(event.toolCallId);
    runtime.remoteConsoleFollow = true;
    runtime.remoteConsoleHasOutput = true;
    runtime.remoteConsoleLastCr = false;
    feedRemoteConsole(runtime, core::toUtf8(text));
}

void AppWindow::appendRemoteToolOutput(SessionRuntime& runtime,
                                       const app::ChatEvent& event) {
    if (event.toolOutput.empty()) return;
    constexpr size_t kOutputLimit = 512u * 1024u;
    size_t& used = runtime.remoteToolBytes[event.toolCallId];
    runtime.remoteStreamedTools.insert(event.toolCallId);
    if (used >= kOutputLimit) return;
    const size_t remaining = kOutputLimit - used;
    if (event.toolOutput.size() > remaining) {
        feedRemoteConsole(runtime, event.toolOutput.substr(0, remaining));
        feedRemoteConsole(runtime,
                          "\r\n\x1b[33m[output truncated]\x1b[0m\r\n");
        used = kOutputLimit;
        return;
    }
    used += event.toolOutput.size();
    feedRemoteConsole(runtime, event.toolOutput);
}

void AppWindow::appendRemoteToolProgress(SessionRuntime& runtime,
                                         const app::ChatEvent& event) {
    const int percent = std::clamp(event.toolProgress, 0, 100);
    int& previous = runtime.remoteToolProgress[event.toolCallId];
    if (percent < 100 && percent / 10 == previous / 10) return;
    previous = percent;
    std::wstring text = L"\r\n\x1b[36m[progress]\x1b[0m " +
                        core::toWide(event.toolDetail) + L" " +
                        std::to_wstring(percent) + L"%\r\n";
    feedRemoteConsole(runtime, core::toUtf8(text));
}

void AppWindow::appendRemoteToolResult(SessionRuntime& runtime,
                                       const app::ChatEvent& event) {
    const std::string id = event.message.toolCallId;
    if (id.empty() || (runtime.remoteToolBytes.count(id) == 0 &&
                       runtime.remoteStreamedTools.count(id) == 0 &&
                       runtime.remoteToolProgress.count(id) == 0)) {
        return;
    }
    const bool streamed = runtime.remoteStreamedTools.count(id) != 0;
    std::wstring content = core::toWide(event.message.content);
    std::wstring clean;
    for (const wchar_t ch : content) {
        if (ch == L'\r') continue;
        if (ch == L'\n') {
            clean += L"\r\n";
        } else {
            clean.push_back(ch);
        }
    }
    std::wstring line;
    if (clean.rfind(L"error:", 0) == 0) {
        line = L"\x1b[31m[error]\x1b[0m " + clean + L"\r\n";
    } else {
        const size_t exitPos = clean.find(L"exit code: ");
        if (exitPos == 0) {
            const size_t end = clean.find(L"\r\n", exitPos);
            const std::wstring codeText = clean.substr(
                exitPos + 11, end == std::wstring::npos
                                   ? std::wstring::npos
                                   : end - exitPos - 11);
            line = std::wstring(L"\x1b[") + (codeText == L"0" ? L"32" : L"31") +
                   L"m[exit " + codeText + L"]\x1b[0m\r\n";
        } else if (!streamed && !clean.empty()) {
            if (clean.size() > 16000) {
                clean = clean.substr(0, 16000) +
                        L"\r\n\x1b[33m[output truncated]\x1b[0m";
            }
            line = L"\x1b[90m" + clean +
                   (clean.size() >= 2 && clean.substr(clean.size() - 2) == L"\r\n"
                        ? L""
                        : L"\r\n");
        } else {
            line = L"\x1b[32m[done]\x1b[0m\r\n";
        }
    }
    feedRemoteConsole(runtime, core::toUtf8(line));
    runtime.remoteToolBytes.erase(id);
    runtime.remoteToolProgress.erase(id);
    runtime.remoteStreamedTools.erase(id);
    runtime.remoteConsoleLastCr = false;
}

void AppWindow::paintRemoteConsole() {
    const TerminalPalette& palette = theme_.terminal;
    const auto color = [](uint32_t value) {
        return rgb((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF);
    };
    renderer_.fillRound(rectF(remoteConsole_), static_cast<float>(S(9)),
                        color(palette.bg));
    renderer_.strokeRound(rectF(remoteConsole_), static_cast<float>(S(9)),
                          theme_.border, 1.0f);
    SessionRuntime* runtime = activeRuntime();
    if (runtime == nullptr || !runtime->remoteConsole) {
        drawTextIn(L"\u6A21\u578B\u8FDC\u7A0B\u6267\u884C\u8F93\u51FA\u4F1A\u663E\u793A\u5728\u8FD9\u91CC",
                   12, true, remoteConsole_, theme_.subtext, HAlign::Center,
                   VAlign::Middle);
        return;
    }
    ensureRemoteConsole();
    TerminalBuffer& console = *runtime->remoteConsole;
    const D2D1_SIZE_F cell = terminalCellSize();
    const int width = remoteConsole_.right - remoteConsole_.left;
    const int height = remoteConsole_.bottom - remoteConsole_.top;
    if (width <= 0 || height <= 0) return;
    const int columns = std::max(
        20, static_cast<int>((width - S(10)) / std::max(1.0f, cell.width)));
    const int rows = std::max(
        5, static_cast<int>((height - S(8)) / std::max(1.0f, cell.height)));
    if (console.columns() != columns || console.rows() != rows) {
        console.setSize(columns, rows);
    }
    if (console.rows() <= 0) return;
    if (runtime->remoteConsoleFollow) console.scrollToBottom();
    bool drewText = false;
    renderer_.pushClip(rectF(remoteConsole_));
    for (int y = 0; y < rows; ++y) {
        std::wstring run;
        float runLeft = 0.0f;
        int runCells = 0;
        uint32_t runFg = 0;
        bool runBold = false;
        const auto flush = [&] {
            if (run.empty()) return;
            renderer_.text(run, static_cast<float>(S(12)), true,
                           rectF(runLeft, remoteConsole_.top + y * cell.height,
                                 runLeft + runCells * cell.width,
                                 remoteConsole_.top + (y + 1) * cell.height),
                           color(runFg), HAlign::Left, VAlign::Middle, false,
                           runBold ? 700 : 400);
            run.clear();
            runCells = 0;
        };
        for (int x = 0; x < columns; ++x) {
            const TerminalCell& value = console.viewCell(x, y);
            const float left = remoteConsole_.left + S(6) + x * cell.width;
            const float top = remoteConsole_.top + S(4) + y * cell.height;
            uint32_t fg = value.fg;
            uint32_t bg = value.bg;
            if (value.reverse) std::swap(fg, bg);
            if (bg != palette.bg) {
                renderer_.fill(rectF(left, top, left + cell.width, top + cell.height),
                               color(bg));
            }
            if (value.text.empty()) {
                flush();
                continue;
            }
            drewText = true;
            if (run.empty() || runFg != fg || runBold != value.bold) {
                flush();
                runLeft = left;
                runFg = fg;
                runBold = value.bold;
            }
            run += value.text;
            runCells += value.wide ? 2 : 1;
        }
        flush();
    }
    renderer_.popClip();
    if (!drewText) {
        drawTextIn(L"\u6A21\u578B\u8FDC\u7A0B\u6267\u884C\u8F93\u51FA\u4F1A\u663E\u793A\u5728\u8FD9\u91CC",
                   12, true, remoteConsole_, theme_.subtext, HAlign::Center,
                   VAlign::Middle);
        return;
    }
    if (!empty(remoteConsoleScrollbar_)) {
        renderer_.fillRound(rectF(remoteConsoleScrollbar_),
                            static_cast<float>(S(2)), theme_.border);
        remoteConsoleThumb_ = RECT{};
        const int history = console.historySize();
        if (history > 0) {
            const int total = history + rows;
            const int trackHeight =
                remoteConsoleScrollbar_.bottom - remoteConsoleScrollbar_.top;
            const int thumbHeight = std::min(
                trackHeight,
                std::max(S(18), trackHeight * rows / std::max(1, total)));
            const int maxThumb = trackHeight - thumbHeight;
            const float ratio = static_cast<float>(console.scrollOffset()) /
                                std::max(1, history);
            const int thumbTop =
                remoteConsoleScrollbar_.bottom - thumbHeight -
                static_cast<int>(maxThumb * ratio);
            remoteConsoleThumb_ =
                R(remoteConsoleScrollbar_.left, thumbTop,
                  remoteConsoleScrollbar_.right, thumbTop + thumbHeight);
            renderer_.fillRound(rectF(remoteConsoleThumb_),
                                static_cast<float>(S(2)), theme_.subtext);
        }
    }
}

void AppWindow::paintRemoteDetails() {
    renderer_.fillRound(rectF(remoteDetails_), static_cast<float>(S(9)), theme_.surfaceAlt);
    renderer_.strokeRound(rectF(remoteDetails_), static_cast<float>(S(9)),
                          theme_.border, 1.0f);
    const auto selected = sftpSelectedEntries();
    const int left = remoteDetails_.left + S(14);
    const int right = remoteDetails_.right - S(14);
    int y = remoteDetails_.top + S(14);
    drawTextIn(L"\u8BE6\u7EC6\u4FE1\u606F", 12, false,
               R(left, y, right, y + S(20)), theme_.text, HAlign::Left,
               VAlign::Middle, false, 600);
    y += S(32);
    if (selected.empty()) {
        drawTextIn(L"\u672A\u9009\u62E9\u6587\u4EF6", 11, false,
                   R(left, y, right, y + S(20)), theme_.subtext, HAlign::Left,
                   VAlign::Middle);
        return;
    }
    const auto& entry = selected.front();
    const auto row = [&](const wchar_t* label, const std::wstring& value) {
        drawTextIn(label, 10, false, R(left, y, left + S(52), y + S(20)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        drawTextIn(value, 11, false, R(left + S(56), y, right, y + S(20)),
                   theme_.text, HAlign::Left, VAlign::Middle, false, 400);
        y += S(24);
    };
    row(L"\u540D\u79F0", core::toWide(entry.name));
    row(L"\u7C7B\u578B", entry.directory ? L"\u6587\u4EF6\u5939" : L"\u6587\u4EF6");
    row(L"\u5927\u5C0F", entry.directory ? L"—" : formatBytes(entry.size));
    row(L"\u4FEE\u6539", formatSftpTime(entry.mtime));
    row(L"\u6743\u9650", formatSftpMode(entry.permissions, entry.directory));
    row(L"\u8DEF\u5F84", core::toWide(sftpJoinRemote(sftpCurrentPath(), entry.name)));
}

void AppWindow::paintRemoteTransferBar() {
    std::wstring status;
    if (sftpBusy_) {
        status = sftpAction_.empty() ? L"\u5904\u7406\u4E2D\u2026" : core::toWide(sftpAction_);
        if (sftpProgress_ >= 0) status += L" " + std::to_wstring(sftpProgress_) + L"%";
    } else if (!sftpSelectedEntries().empty()) {
        status = L"\u5DF2\u9009 " + std::to_wstring(sftpSelectedEntries().size()) +
                 L" \u9879";
    }
    if (!status.empty() && !empty(sftpStatus_)) {
        drawTextIn(status, 10, false, sftpStatus_, theme_.subtext, HAlign::Left,
                   VAlign::Middle);
    }
    if (sftpBusy_ && sftpProgress_ >= 0 && remoteTable_.bottom > remoteTable_.top) {
        const int barLeft = remoteTable_.left + S(4);
        const int barRight = remoteTable_.right - S(8);
        const int barTop = remoteTable_.bottom - S(4);
        renderer_.fillRound(rectF(R(barLeft, barTop, barRight, barTop + S(3))),
                            static_cast<float>(S(2)), theme_.border);
        RECT fill = R(barLeft, barTop,
                      barLeft + (barRight - barLeft) * sftpProgress_ / 100,
                      barTop + S(3));
        renderer_.fillRound(rectF(fill), static_cast<float>(S(2)), theme_.accent);
    }
}

int AppWindow::sftpRowAt(POINT point) const {
    if (remoteTab_ != RemoteTab::Files || !inRect(remoteTable_, point) ||
        point.y < remoteTableHeader_.bottom) {
        return -1;
    }
    const int index = (point.y - remoteTableHeader_.bottom + sftpScrollY_) / S(38);
    return index >= 0 && index < static_cast<int>(sftpEntries_.size()) ? index : -1;
}

RECT AppWindow::sftpRowRect(int index) const {
    const int rowHeight = S(38);
    const int top = remoteTableHeader_.bottom + index * rowHeight - sftpScrollY_;
    return R(remoteTable_.left + S(6), top, remoteTable_.right - S(12),
             top + rowHeight - S(2));
}

void AppWindow::selectSftpRow(int index, bool toggle, bool range) {
    if (index < 0 || index >= static_cast<int>(sftpEntries_.size())) return;
    if (range && sftpAnchorRow_ >= 0) {
        sftpSelection_.clear();
        const int start = std::min(sftpAnchorRow_, index);
        const int end = std::max(sftpAnchorRow_, index);
        for (int i = start; i <= end; ++i) sftpSelection_.insert(i);
    } else if (toggle) {
        if (sftpSelection_.count(index) != 0) {
            sftpSelection_.erase(index);
        } else {
            sftpSelection_.insert(index);
        }
        sftpAnchorRow_ = index;
    } else {
        sftpSelection_.clear();
        sftpSelection_.insert(index);
        sftpAnchorRow_ = index;
    }
    ensureSftpSelectionVisible();
    ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
}

void AppWindow::openSftpRow(int index) {
    if (index < 0 || index >= static_cast<int>(sftpEntries_.size())) return;
    if (sftpEntries_[static_cast<size_t>(index)].directory) {
        openSftpEntry(index);
    } else {
        downloadSftpFile();
    }
}

void AppWindow::ensureSftpSelectionVisible() {
    if (sftpAnchorRow_ < 0) return;
    const int viewHeight = remoteTable_.bottom - remoteTableHeader_.bottom;
    const int top = sftpAnchorRow_ * S(38);
    const int bottom = top + S(38);
    if (top < sftpScrollY_) sftpScrollY_ = top;
    if (bottom > sftpScrollY_ + viewHeight) sftpScrollY_ = bottom - viewHeight;
    sftpScrollY_ = std::max(0, sftpScrollY_);
}

void AppWindow::showSftpContextMenu(POINT point) {
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const auto entry = sftpSelectedEntries();
    const bool hasSelection = !entry.empty();
    const bool one = entry.size() == 1;
    ::AppendMenuW(menu, MF_STRING | (one && entry.front().directory ? MF_ENABLED : MF_GRAYED),
                  1, L"\u6253\u5F00");
    ::AppendMenuW(menu, MF_STRING | (one && !entry.front().directory ? MF_ENABLED : MF_GRAYED),
                  2, L"\u4E0B\u8F7D");
    ::AppendMenuW(menu, MF_STRING | (one && entry.front().directory ? MF_ENABLED : MF_GRAYED),
                  7, L"\u4E0B\u8F7D\u76EE\u5F55...");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING | (one ? MF_ENABLED : MF_GRAYED), 3,
                  L"\u91CD\u547D\u540D");
    ::AppendMenuW(menu, MF_STRING | (hasSelection ? MF_ENABLED : MF_GRAYED), 4,
                  L"\u5220\u9664");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 5, L"\u65B0\u5EFA\u6587\u4EF6\u5939");
    ::AppendMenuW(menu, MF_STRING, 6, L"\u5237\u65B0");
    ::AppendMenuW(menu, MF_STRING | (settings_.sftpShowHidden ? MF_CHECKED : 0),
                  8, L"\u663E\u793A\u9690\u85CF\u6587\u4EF6");
    POINT screen = point;
    ::ClientToScreen(hwnd_, &screen);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                          screen.x, screen.y, 0, hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    switch (command) {
        case 1: if (sftpAnchorRow_ >= 0) openSftpRow(sftpAnchorRow_); break;
        case 2: downloadSftpFile(); break;
        case 7: downloadSftpDirectory(); break;
        case 3: renameSftpEntry(); break;
        case 4: deleteSftpEntry(); break;
        case 5: newSftpFolder(); break;
        case 6: loadSftpList(); break;
        case 8: toggleSftpHidden(); break;
        default: break;
    }
}

void AppWindow::showSftpMoreMenu(POINT point) {
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const auto entries = sftpSelectedEntries();
    const bool one = entries.size() == 1;
    const bool hasSelection = !entries.empty();
    ::AppendMenuW(menu, MF_STRING, 1, L"\u4E0A\u4F20\u6587\u4EF6");
    ::AppendMenuW(menu, MF_STRING, 6, L"\u4E0A\u4F20\u76EE\u5F55...");
    ::AppendMenuW(menu, MF_STRING | (one ? MF_ENABLED : MF_GRAYED), 7,
                  L"\u4E0B\u8F7D\u76EE\u5F55...");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 8, L"\u540C\u6B65\u5230\u8FDC\u7A0B...");
    ::AppendMenuW(menu, MF_STRING, 9, L"\u4ECE\u8FDC\u7A0B\u540C\u6B65...");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING | (one ? MF_ENABLED : MF_GRAYED), 2,
                  L"\u91CD\u547D\u540D");
    ::AppendMenuW(menu, MF_STRING | (hasSelection ? MF_ENABLED : MF_GRAYED), 3,
                  L"\u5220\u9664");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 4, L"\u65B0\u5EFA\u6587\u4EF6\u5939");
    ::AppendMenuW(menu, MF_STRING, 5, L"\u5237\u65B0");
    ::AppendMenuW(menu, MF_STRING | (settings_.sftpShowHidden ? MF_CHECKED : 0),
                  10, L"\u663E\u793A\u9690\u85CF\u6587\u4EF6");
    POINT screen = point;
    ::ClientToScreen(hwnd_, &screen);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                          screen.x, screen.y, 0, hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    switch (command) {
        case 1: uploadSftpFile(); break;
        case 6: uploadSftpDirectory(); break;
        case 7: downloadSftpDirectory(); break;
        case 8: syncSftpUpload(); break;
        case 9: syncSftpDownload(); break;
        case 2: renameSftpEntry(); break;
        case 3: deleteSftpEntry(); break;
        case 4: newSftpFolder(); break;
        case 5: loadSftpList(); break;
        case 10: toggleSftpHidden(); break;
        default: break;
    }
}

void AppWindow::paintInspector() {
    renderer_.fill(rectF(inspector_), theme_.surface);
    renderer_.line(D2D1::Point2F(static_cast<float>(inspector_.left),
                                 static_cast<float>(inspector_.top)),
                   D2D1::Point2F(static_cast<float>(inspector_.left),
                                 static_cast<float>(inspector_.bottom)),
                   theme_.border, 1.0f);
    if (inspectorCollapsed_) {
        if (hot_ == Hit::InspectorRail) {
            renderer_.fill(rectF(inspector_), theme_.hover);
        }
        const int arrowTop = inspector_.top + S(10);
        drawTextIn(L"\u2039", 18, false,
                   R(inspector_.left, arrowTop, inspector_.right, arrowTop + S(32)),
                   hot_ == Hit::InspectorRail ? theme_.accent : theme_.subtext,
                   HAlign::Center, VAlign::Middle, false, 600);
        return;
    }
    if (hot_ == Hit::InspectorSplitter || draggingPanel_ == 2) {
        renderer_.fill(rectF(inspectorSplitter_), theme_.accentSoft);
    }
    drawButton(inspectorToggle_, L"\u203A", 1, true, hot_ == Hit::InspectorToggle);

    for (int slot = 0; slot < kInspectorTabSlots; ++slot) {
        const int i = inspectorTabForSlot(slot);
        const bool active =
            (static_cast<int>(activeTab_) - static_cast<int>(Hit::Tab0)) == i;
        drawTextIn(kTabLabels[i], 11, false, tabs_[i],
                   active ? theme_.accent
                          : (hot_ == static_cast<Hit>(static_cast<int>(Hit::Tab0) + i)
                                 ? theme_.text
                                 : theme_.subtext),
                   HAlign::Center, VAlign::Middle, false, active ? 600 : 400);
        if (active) {
            const int underlineWidth = S(20);
            const int cx = (tabs_[i].left + tabs_[i].right) / 2;
            renderer_.fill(rectF(R(cx - underlineWidth / 2, tabs_[i].bottom - S(2),
                                   cx + underlineWidth / 2, tabs_[i].bottom)),
                           theme_.accent);
        }
    }

    if (activeTab_ == Hit::Tab7) {
        renderer_.fillRound(rectF(sftpList_), static_cast<float>(S(8)),
                            theme_.surfaceAlt);
        renderer_.strokeRound(rectF(sftpList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        if (sftpResizeSnapshot_) {
            const int rowHeight = S(28);
            const int rowRight = sftpList_.right - S(26);
            int rowTop = sftpList_.top + S(2);
            for (size_t i = static_cast<size_t>(std::max(0, sftpResizeTopIndex_));
                 i < sftpEntries_.size() &&
                 rowTop + rowHeight <= sftpList_.bottom - S(2);
                 ++i, rowTop += rowHeight) {
                const auto& entry = sftpEntries_[i];
                const std::wstring label =
                    (entry.directory ? L"D  " : L"   ") + core::toWide(entry.name);
                drawTextIn(label, 11, false,
                           R(sftpList_.left + S(8), rowTop, rowRight,
                             rowTop + rowHeight),
                           theme_.text, HAlign::Left, VAlign::Middle);
                if (!entry.directory) {
                    drawTextIn(std::to_wstring(entry.size), 10, false,
                               R(sftpList_.left + S(8), rowTop, rowRight,
                                 rowTop + rowHeight),
                               theme_.faint, HAlign::Right, VAlign::Middle);
                }
            }
        }
        drawTextIn(L"主机", 11, false,
                   R(inspector_.left + S(16), tabs_[0].bottom + S(12),
                     inspector_.left + S(48), tabs_[0].bottom + S(50)),
                   theme_.subtext, HAlign::Left, VAlign::Middle);
        renderer_.fillRound(rectF(sftpPathField_), static_cast<float>(S(8)),
                            theme_.input);
        renderer_.strokeRound(rectF(sftpPathField_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        drawButton(btnSftpRefresh_, L"刷新", 1, !sftpBusy_, hot_ == Hit::SftpRefresh);
        drawButton(btnSftpUp_, L"上级", 1, !sftpBusy_, hot_ == Hit::SftpUp);
        drawButton(btnSftpUpload_, L"上传", 1, !sftpBusy_, hot_ == Hit::SftpUpload);
        drawButton(btnSftpDownload_, L"下载", 1, !sftpBusy_, hot_ == Hit::SftpDownload);
        drawButton(btnSftpDelete_, L"删除", 3, !sftpBusy_, hot_ == Hit::SftpDelete);
        drawButton(btnSftpMkdir_, L"新建", 1, !sftpBusy_, hot_ == Hit::SftpMkdir);
        drawButton(btnSftpRename_, L"重命", 1, !sftpBusy_ && !sftpSelectedName().empty(),
                   hot_ == Hit::SftpRename);
        const int sftpHostIndex = static_cast<int>(
            comboSftpHost_ != nullptr
                ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                : -1);
        std::wstring sftpStatus =
            sftpHostIndex >= 0 ? L"就绪" : L"未选择主机";
        if (sftpBusy_) {
            sftpStatus = sftpAction_.empty() ? L"处理中" : core::toWide(sftpAction_);
            if (sftpProgress_ >= 0) {
                sftpStatus += L" " + std::to_wstring(sftpProgress_) + L"%";
            } else {
                sftpStatus += L"";
            }
        }
        drawTextIn(sftpStatus, 10, false, sftpStatus_, theme_.faint, HAlign::Right,
                   VAlign::Middle);
        return;
    }

    if (activeTab_ == Hit::Tab6) {
        return;
    }

    const int tabIndex = static_cast<int>(activeTab_) - static_cast<int>(Hit::Tab0);
    const int contentTop = tabs_[0].bottom + S(28);
    const int contentLeft = inspector_.left + S(16);
    const int contentRight = inspector_.right - S(16);
    const int iconSize = S(36);

    renderer_.fillRound(rectF(R(contentLeft, contentTop, contentLeft + iconSize,
                                contentTop + iconSize)),
                        static_cast<float>(S(10)), theme_.accentSoft);
    drawTextIn(L"\u25C6", 14, false,
               R(contentLeft, contentTop, contentLeft + iconSize, contentTop + iconSize),
               theme_.accent, HAlign::Center, VAlign::Middle);

    drawTextIn(std::wstring(kTabLabels[tabIndex]) + L" 面板", 14, false,
               R(contentLeft, contentTop + S(48), contentRight, contentTop + S(72)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);
    drawTextIn(kTabMessages[tabIndex], 12, false,
               R(contentLeft, contentTop + S(76), contentRight, contentTop + S(126)),
               theme_.subtext, HAlign::Left, VAlign::Top, true);

    if (activeTab_ == Hit::Tab0) {
        paintActivityPanel(contentTop, contentLeft, contentRight);
    }
    if (activeTab_ == Hit::Tab8) {
        paintTodoPanel(contentTop, contentLeft, contentRight);
    }
    if (activeTab_ == Hit::Tab9) {
        paintSubagentPanel(contentTop, contentLeft, contentRight);
    }
    if (activeTab_ == Hit::Tab2) {
        paintJobsPanel(contentTop, contentLeft, contentRight);
    }

    if (activeTab_ == Hit::Tab4) {
        paintMemoryPanel(contentTop, contentLeft, contentRight);
    }
    if (activeTab_ == Hit::Tab5) {
        paintSchedulePanel(contentTop, contentLeft, contentRight);
    }

    if (activeTab_ == Hit::Tab3) {
        int y = contentTop + S(136);
        drawTextIn(L"已发现 " + std::to_wstring(skills_.size()) + L" 个技能",
                   11, false, R(contentLeft, y, contentRight, y + S(20)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        y += S(24);
        const int rowHeight = S(52);
        const int badgeTop = inspector_.bottom - S(34);
        for (const auto& skill : skills_.all()) {
            if (y + rowHeight > badgeTop) break;
            renderer_.fillRound(rectF(R(contentLeft, y, contentRight, y + rowHeight - S(6))),
                                static_cast<float>(S(8)), theme_.surfaceAlt);
            drawTextIn(core::toWide(skill.name), 12, false,
                       R(contentLeft + S(10), y + S(4), contentRight - S(10),
                         y + S(24)),
                       theme_.text, HAlign::Left, VAlign::Middle, false, 600);
            const std::wstring detail =
                L"[" + core::toWide(skill.source) + L"] " +
                shortened(core::toWide(skill.description), 34);
            drawTextIn(detail, 10, false,
                       R(contentLeft + S(10), y + S(24), contentRight - S(10),
                         y + rowHeight - S(8)),
                       theme_.faint, HAlign::Left, VAlign::Middle);
            y += rowHeight;
        }
    }

}

void AppWindow::ensureMarkdownImage(const std::string& url) {
    if (url.empty()) return;
    const auto existing = markdownImages_.find(url);
    if (existing != markdownImages_.end() && existing->second.state != 0) return;
    if (markdownImagePending_.count(url) != 0) return;
    if (url.rfind("data:image/", 0) == 0) {
        if (url.size() > 12u * 1024u * 1024u) {
            MarkdownImage image;
            image.state = 2;
            image.error = "image data exceeds 8MB";
            markdownImages_[url] = std::move(image);
            return;
        }
        MarkdownImage image;
        image.dataUrl = url;
        image.bytes = decodeImageDataUrl(url);
        if (image.bytes.empty() || image.bytes.size() > 8u * 1024u * 1024u) {
            image.state = 2;
            image.error = "invalid image data";
        } else {
            image.state = 1;
            image.key = imageKey(image.dataUrl);
        }
        markdownImages_[url] = std::move(image);
        return;
    }
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
        MarkdownImage image;
        image.state = 2;
        image.error = "unsupported image URL";
        markdownImages_[url] = std::move(image);
        return;
    }
    markdownImagePending_.insert(url);
    const HWND target = hwnd_;
    std::thread([url, target]() {
        platform::WinHttpTransport transport;
        api::HttpRequest request;
        request.url = core::toWide(url);
        request.method = "GET";
        request.timeoutMs = 15000;
        request.followRedirects = true;
        api::HttpResponse response;
        std::string error;
        const bool ok = transport.send(request, response, error);
        auto* payload = new MarkdownImagePayload{url, {}, {}, {}};
        if (!ok) {
            payload->error = error.empty() ? "image download failed" : error;
        } else if (response.status < 200 || response.status >= 300) {
            payload->error = "image HTTP " + std::to_string(response.status);
        } else if (response.contentType.rfind("image/", 0) != 0) {
            payload->error = "URL is not an image";
        } else if (response.body.empty()) {
            payload->error = "empty image";
        } else if (response.body.size() > 8u * 1024u * 1024u) {
            payload->error = "image exceeds 8MB";
        } else {
            payload->bytes.assign(response.body.begin(), response.body.end());
            payload->dataUrl = imageDataUrlFromBytes(payload->bytes,
                                                     response.contentType);
        }
        if (!::PostMessageW(target, kMarkdownImageMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void AppWindow::onMarkdownImage(LPARAM lParam) {
    std::unique_ptr<MarkdownImagePayload> payload(
        reinterpret_cast<MarkdownImagePayload*>(lParam));
    if (!payload) return;
    markdownImagePending_.erase(payload->url);
    MarkdownImage image;
    if (payload->error.empty() && !payload->bytes.empty()) {
        image.state = 1;
        image.dataUrl = std::move(payload->dataUrl);
        image.bytes = std::move(payload->bytes);
        image.key = imageKey(image.dataUrl);
    } else {
        image.state = 2;
        image.error = payload->error.empty() ? "image load failed" : payload->error;
    }
    markdownImages_[payload->url] = std::move(image);
    markdownImageLru_.push_back(payload->url);
    constexpr size_t kMaxMarkdownImages = 32;
    while (markdownImageLru_.size() > kMaxMarkdownImages) {
        const std::string oldest = markdownImageLru_.front();
        markdownImageLru_.pop_front();
        if (oldest != payload->url) markdownImages_.erase(oldest);
    }
    markdownCache_.clear();
    streamingMarkdown_ = {}; streamingMarkdownSource_.clear();
    messageMetrics_.clear();
    ++metricsGeneration_;
    ::InvalidateRect(hwnd_, &transcript_, FALSE);
}

uint64_t AppWindow::imageKey(const std::string& dataUrl) {
    return static_cast<uint64_t>(std::hash<std::string>{}(dataUrl));
}

void AppWindow::ensureImageKeys(domain::Message& message) {
    if (message.imageKeys.size() == message.images.size()) return;
    message.imageKeys.resize(message.images.size());
    for (size_t i = 0; i < message.images.size(); ++i) {
        message.imageKeys[i] = imageKey(message.images[i]);
    }
}

void AppWindow::ensurePendingImageKeys() {
    if (pendingImageKeys_.size() == pendingImages_.size()) return;
    pendingImageKeys_.resize(pendingImages_.size());
    for (size_t i = 0; i < pendingImages_.size(); ++i) {
        if (pendingImageKeys_[i] == 0) pendingImageKeys_[i] = imageKey(pendingImages_[i]);
    }
}

const std::vector<uint8_t>& AppWindow::imageBytes(uint64_t key,
                                                  const std::string& dataUrl) {
    const size_t cacheKey = static_cast<size_t>(key);
    auto found = imageBytesCache_.find(cacheKey);
    if (found == imageBytesCache_.end()) {
        found = imageBytesCache_.emplace(cacheKey, decodeImageDataUrl(dataUrl)).first;
        imageBytesLru_.push_back(cacheKey);
        constexpr size_t kMaxCachedImageBytes = 64;
        while (imageBytesLru_.size() > kMaxCachedImageBytes) {
            const size_t oldest = imageBytesLru_.front();
            imageBytesLru_.pop_front();
            if (oldest != cacheKey) imageBytesCache_.erase(oldest);
        }
    } else {
        const auto touch = std::find(imageBytesLru_.begin(), imageBytesLru_.end(),
                                     cacheKey);
        if (touch != imageBytesLru_.end()) imageBytesLru_.erase(touch);
        imageBytesLru_.push_back(cacheKey);
    }
    return found->second;
}

void AppWindow::addActivity(const std::wstring& title, const std::wstring& detail,
                            int kind) {
    SYSTEMTIME time{};
    ::GetLocalTime(&time);
    wchar_t buffer[16];
    std::swprintf(buffer, 16, L"%02u:%02u:%02u", time.wHour, time.wMinute,
                  time.wSecond);
    activity_.insert(activity_.begin(), ActivityItem{buffer, title, detail, kind});
    if (activity_.size() > 80) activity_.resize(80);
}

void AppWindow::paintTodoPanel(int contentTop, int contentLeft, int contentRight) {
    todoRowHits_.clear();
    const auto& todos = session_.todos;
    int completed = 0;
    for (const auto& todo : todos.items) {
        if (todo.status == "completed") ++completed;
    }
    std::wstring summary = core::toWide(todos.summary);
    if (summary.empty()) summary = L"当前待办";
    drawTextIn(summary, 12, false,
               R(contentLeft, contentTop + S(136), contentRight,
                 contentTop + S(158)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);
    const std::wstring progress =
        std::to_wstring(completed) + L" / " +
        std::to_wstring(todos.items.size());
    drawTextIn(progress, 10, false,
               R(contentLeft, contentTop + S(136), contentRight,
                 contentTop + S(158)),
               completed == static_cast<int>(todos.items.size()) && !todos.items.empty()
                   ? theme_.success
                   : theme_.subtext,
               HAlign::Right, VAlign::Middle);

    if (todos.items.empty()) {
        drawTextIn(L"暂无待办。计划模式下确认计划后生成；执行模式复杂任务会自动生成。",
                   11, false,
                   R(contentLeft, contentTop + S(176), contentRight,
                     contentTop + S(240)),
                   theme_.faint, HAlign::Left, VAlign::Top, true);
    } else {
        int top = contentTop + S(166);
        const int rowGap = S(6);
        const int rowHeight = S(58);
        for (size_t i = 0; i < todos.items.size(); ++i) {
            if (top + rowHeight > todoList_.bottom) break;
            const RECT row = R(contentLeft, top, contentRight, top + rowHeight);
            const bool hotRow =
                hot_ == Hit::TodoRow && inRect(row, mousePoint_);
            renderer_.fillRound(rectF(row), static_cast<float>(S(8)),
                                hotRow ? theme_.hover : theme_.surfaceAlt);
            renderer_.strokeRound(rectF(row), static_cast<float>(S(8)),
                                  theme_.border, 1.0f);
            const int cx = row.left + S(16);
            const int cy = row.top + S(18);
            const auto& todo = todos.items[i];
            D2D1_COLOR_F statusColor = theme_.faint;
            std::wstring icon = L"\u25CB";
            if (todo.status == "completed") {
                statusColor = theme_.success;
                icon = L"\u2713";
            } else if (todo.status == "in_progress") {
                statusColor = theme_.accent;
                icon = L"\u25CF";
            } else if (todo.status == "cancelled") {
                statusColor = theme_.danger;
                icon = L"\u00D7";
            }
            drawTextIn(icon, 12, false,
                       R(cx - S(10), cy - S(10), cx + S(10), cy + S(10)),
                       statusColor, HAlign::Center, VAlign::Middle, false, 600);
            RECT content = R(row.left + S(32), row.top + S(7),
                             row.right - S(10), row.top + S(28));
            drawTextIn(shortened(core::toWide(todo.content), 54), 11, false, content,
                       todo.status == "completed" ? theme_.subtext : theme_.text,
                       HAlign::Left, VAlign::Middle, false,
                       todo.status == "in_progress" ? 600 : 400);
            std::wstring meta = core::toWide(todo.status);
            if (!todo.priority.empty()) meta += L" · " + core::toWide(todo.priority);
            if (!todo.evidence.empty()) meta += L" · " + core::toWide(todo.evidence);
            drawTextIn(shortened(meta, 72), 9, false,
                       R(row.left + S(32), row.top + S(30), row.right - S(10),
                         row.bottom - S(4)),
                       todo.status == "completed" ? theme_.faint : theme_.subtext,
                       HAlign::Left, VAlign::Middle);
            todoRowHits_.push_back(TodoRowHit{row, static_cast<int>(i)});
            top += rowHeight + rowGap;
        }
    }

    const bool hasTodos = !todos.items.empty();
    drawButton(todoOpenTemp_, L"临时目录", 1, true,
               hot_ == Hit::TodoOpenTemp);
    drawButton(todoClear_, L"清空", 2, hasTodos && !turnActive_,
               hot_ == Hit::TodoClear);
    const bool canStart = session_.mode == domain::ChatMode::Plan && !turnActive_;
    drawButton(todoStart_,
               session_.mode != domain::ChatMode::Plan
                   ? L"执行模式"
                   : (hasTodos ? L"开始执行" : L"确认计划"),
               0, canStart, hot_ == Hit::TodoStart);
}

void AppWindow::paintSubagentPanel(int contentTop, int contentLeft, int contentRight) {
    subagentRowHits_.clear();
    const bool personaAllowed = personaAllowsSubagent(activePersona());
    drawButton(subagentNew_, L"新建", 1,
               subagents_ && subagents_->available() && personaAllowed &&
                   !session_.uuid.empty(),
               hot_ == Hit::SubagentNew);
    const auto snapshots = subagents_ ? subagents_->list(session_.uuid)
                                      : std::vector<domain::SubagentSnapshot>{};
    int running = 0;
    int completed = 0;
    for (const auto& snapshot : snapshots) {
        if (snapshot.status == domain::SubagentStatus::Running ||
            snapshot.status == domain::SubagentStatus::Queued) {
            ++running;
        } else if (snapshot.status == domain::SubagentStatus::Completed) {
            ++completed;
        }
    }
    drawTextIn(L"调研代理", 12, false,
               R(contentLeft, contentTop + S(136), contentRight,
                 contentTop + S(158)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);
    drawTextIn(std::to_wstring(running) + L" 运行 · " +
                   std::to_wstring(completed) + L" 完成",
               10, false,
               R(contentLeft, contentTop + S(136), contentRight,
                 contentTop + S(158)),
               theme_.subtext, HAlign::Right, VAlign::Middle);
    if (!subagents_ || !subagents_->available()) {
        drawTextIn(L"子代理未启用。请到 设置 → 子代理 启用子代理、代理工具和至少一个 Profile。",
                   11, false,
                   R(contentLeft, contentTop + S(176), contentRight,
                     contentTop + S(230)),
                   theme_.faint, HAlign::Left, VAlign::Top, true);
    } else if (!personaAllowed) {
        drawTextIn(L"当前人设未允许子代理工具。请在 设置 → 人设 中放开 delegate。",
                   11, false,
                   R(contentLeft, contentTop + S(176), contentRight,
                     contentTop + S(230)),
                   theme_.faint, HAlign::Left, VAlign::Top, true);
    } else if (snapshots.empty()) {
        drawTextIn(L"暂无调研代理。父代理会在必要时自动派发，也可以手动新建。",
                   11, false,
                   R(contentLeft, contentTop + S(176), contentRight,
                     contentTop + S(230)),
                   theme_.faint, HAlign::Left, VAlign::Top, true);
    } else {
        int top = contentTop + S(166);
        const int rowHeight = S(66);
        const int gap = S(6);
        for (const auto& snapshot : snapshots) {
            if (top + rowHeight > subagentList_.bottom) break;
            const RECT row = R(contentLeft, top, contentRight, top + rowHeight);
            const bool selected = snapshot.id == subagentSelectedId_;
            renderer_.fillRound(rectF(row), static_cast<float>(S(8)),
                                selected ? theme_.accentSoft : theme_.surfaceAlt);
            renderer_.strokeRound(rectF(row), static_cast<float>(S(8)),
                                  selected ? theme_.accent : theme_.border, 1.0f);
            D2D1_COLOR_F statusColor = theme_.subtext;
            switch (snapshot.status) {
                case domain::SubagentStatus::Completed: statusColor = theme_.success; break;
                case domain::SubagentStatus::Failed: statusColor = theme_.danger; break;
                case domain::SubagentStatus::Running: statusColor = theme_.accent; break;
                case domain::SubagentStatus::Cancelled: statusColor = theme_.faint; break;
                default: statusColor = theme_.warning; break;
            }
            drawTextIn(shortened(core::toWide(snapshot.name), 24), 11, false,
                       R(row.left + S(10), row.top + S(5), row.right - S(96),
                         row.top + S(25)),
                       theme_.text, HAlign::Left, VAlign::Middle, false, 600);
            drawTextIn(core::toWide(domain::subagentStatusName(snapshot.status)),
                       9, false,
                       R(row.right - S(92), row.top + S(5), row.right - S(10),
                         row.top + S(25)),
                       statusColor, HAlign::Right, VAlign::Middle);
            std::wstring detail = core::toWide(snapshot.task);
            if (!snapshot.currentTool.empty()) {
                detail += L" · " + core::toWide(snapshot.currentTool);
            }
            drawTextIn(shortened(detail, 64), 9, false,
                       R(row.left + S(10), row.top + S(26), row.right - S(10),
                         row.top + S(44)),
                       theme_.subtext, HAlign::Left, VAlign::Middle);
            const std::wstring preview = snapshot.report.empty()
                                             ? core::toWide(snapshot.error)
                                             : core::toWide(snapshot.report);
            drawTextIn(shortened(preview, 78), 9, false,
                       R(row.left + S(10), row.top + S(44), row.right - S(10),
                         row.bottom - S(3)),
                       theme_.faint, HAlign::Left, VAlign::Middle);
            subagentRowHits_.push_back(SubagentRowHit{row, snapshot.id});
            top += rowHeight + gap;
        }
    }
    bool selectedRunning = false;
    for (const auto& snapshot : snapshots) {
        if (snapshot.id == subagentSelectedId_ &&
            (snapshot.status == domain::SubagentStatus::Queued ||
             snapshot.status == domain::SubagentStatus::Running)) {
            selectedRunning = true;
        }
    }
    drawButton(subagentCancel_, L"取消", 2, selectedRunning,
               hot_ == Hit::SubagentCancel);
    drawButton(subagentClear_, L"清理", 2, !snapshots.empty(),
               hot_ == Hit::SubagentClear);
}

void AppWindow::paintActivityPanel(int contentTop, int contentLeft, int contentRight) {
    sshConnectionHits_.clear();
    int y = contentTop + S(136);
    const auto connections = ssh_.connections();
    if (!connections.empty()) {
        drawTextIn(L"SSH 连接 · " + std::to_wstring(connections.size()), 11, false,
                   R(contentLeft, y, contentRight, y + S(20)), theme_.faint,
                   HAlign::Left, VAlign::Middle);
        y += S(24);
        const int rowHeight = S(86);
        const int bottomLimit = inspector_.bottom - S(38);
        for (const auto& connection : connections) {
            if (y + rowHeight > bottomLimit) break;
            const RECT row = R(contentLeft, y, contentRight, y + rowHeight - S(6));
            renderer_.fillRound(rectF(row), static_cast<float>(S(8)), theme_.surfaceAlt);
            const std::wstring status =
                connection.busy
                    ? L"执行中"
                    : connection.shellActive
                          ? L"终端已连"
                          : connection.connected ? L"已连接" : L"已断开";
            const D2D1_COLOR_F statusColor =
                connection.busy
                    ? theme_.accent
                    : connection.connected ? theme_.success : theme_.danger;
            renderer_.circle(
                D2D1::Point2F(static_cast<float>(row.left + S(10)),
                              static_cast<float>(row.top + S(12))),
                static_cast<float>(S(3)), statusColor, true);
            drawTextIn(shortened(core::toWide(connection.name), 18), 11, false,
                       R(row.left + S(18), row.top + S(3), row.right - S(76),
                         row.top + S(23)),
                       statusColor, HAlign::Left, VAlign::Middle, false, 600);
            drawTextIn(status, 9, false,
                       R(row.right - S(74), row.top + S(3), row.right - S(10),
                         row.top + S(23)),
                       statusColor, HAlign::Right, VAlign::Middle);
            const std::wstring detail =
                core::toWide(connection.user + "@" + connection.host + ":" +
                             std::to_string(connection.port));
            const int detailRight = row.right - S(116);
            drawTextIn(shortened(detail, 22), 9, true,
                       R(row.left + S(10), row.top + S(24), detailRight,
                         row.top + S(42)),
                       theme_.subtext, HAlign::Left, VAlign::Middle);
            const std::wstring source =
                connection.manualUsed && connection.modelUsed
                    ? L"手动+自动"
                    : connection.manualUsed ? L"手动"
                                            : connection.modelUsed ? L"自动" : L"未访问";
            const std::wstring meta =
                source + L" · " + formatSshAccessTime(connection.lastUsedAt);
            drawTextIn(shortened(meta, 22), 9, false,
                       R(detailRight + S(4), row.top + S(24), row.right - S(10),
                         row.top + S(42)),
                       theme_.faint, HAlign::Right, VAlign::Middle);
            const int gap = S(4);
            const int available = (row.right - row.left) - S(20);
            const int buttonWidth = std::max(S(36), (available - gap * 2) / 3);
            const int buttonTop = row.bottom - S(26);
            const int buttonHeight = S(20);
            const RECT terminal =
                R(row.left + S(10), buttonTop, row.left + S(10) + buttonWidth,
                  buttonTop + buttonHeight);
            const RECT files = R(terminal.right + gap, buttonTop,
                                 terminal.right + gap + buttonWidth,
                                 buttonTop + buttonHeight);
            const RECT close = R(files.right + gap, buttonTop,
                                 files.right + gap + buttonWidth,
                                 buttonTop + buttonHeight);
            const auto drawAction = [&](const RECT& box, const wchar_t* label,
                                        D2D1_COLOR_F color) {
                renderer_.fillRound(rectF(box), static_cast<float>(S(5)),
                                    theme_.surface);
                renderer_.strokeRound(rectF(box), static_cast<float>(S(5)),
                                      theme_.border, 1.0f);
                drawTextIn(label, 9, false, box, color, HAlign::Center,
                           VAlign::Middle);
            };
            drawAction(terminal, L"终端", theme_.text);
            drawAction(files, L"文件", theme_.text);
            drawAction(close, L"关闭", theme_.danger);
            sshConnectionHits_.push_back(SshConnectionHit{terminal, files, close,
                                                          connection.hostId});
            y += rowHeight;
        }
        y += S(4);
        if (y + S(24) > inspector_.bottom - S(38)) return;
    }
    drawTextIn(L"最近活动 · " + std::to_wstring(activity_.size()), 11, false,
               R(contentLeft, y, contentRight, y + S(20)), theme_.faint, HAlign::Left,
               VAlign::Middle);
    y += S(24);
    if (activity_.empty()) {
        drawTextIn(L"暂无活动。工具调用、定时任务和错误会显示在这里", 11, false,
                   R(contentLeft, y, contentRight, y + S(40)), theme_.faint, HAlign::Left,
                   VAlign::Top, true);
        return;
    }
    const int rowHeight = S(56);
    for (const auto& item : activity_) {
        if (y + rowHeight > inspector_.bottom - S(38)) break;
        renderer_.fillRound(rectF(R(contentLeft, y, contentRight, y + rowHeight - S(6))),
                            static_cast<float>(S(8)), theme_.surfaceAlt);
        drawTextIn(item.time, 9, true,
                   R(contentLeft + S(10), y + S(4), contentLeft + S(64), y + S(22)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        const D2D1_COLOR_F color = item.kind == 1 ? theme_.danger
                                    : item.kind == 2 ? theme_.success
                                                     : theme_.text;
        drawTextIn(shortened(item.title, 22), 11, false,
                   R(contentLeft + S(70), y + S(4), contentRight - S(10), y + S(22)),
                   color, HAlign::Left, VAlign::Middle, false, 600);
        drawTextIn(shortened(item.detail, 40), 10, false,
                   R(contentLeft + S(10), y + S(24), contentRight - S(10), y + S(48)),
                   theme_.subtext, HAlign::Left, VAlign::Top);
        y += rowHeight;
    }
}

void AppWindow::activateSshConnection(const std::string& hostId, int action) {
    if (hostId.empty()) return;
    if (action == 1) {
        openTerminal(hostId);
        openRemoteWorkspace(RemoteTab::Terminal);
        return;
    }
    if (action != 2) return;
    int index = -1;
    for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
        if (settings_.sshHosts[i].id == hostId) {
            index = static_cast<int>(i);
            break;
        }
    }
    if (index < 0 || comboSftpHost_ == nullptr) {
        showToast(L"SSH 主机配置已不存在");
        return;
    }
    sshComboUpdating_ = true;
    ::SendMessageW(comboSftpHost_, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    sshComboUpdating_ = false;
    if (remoteWorkspaceOpen_) {
        setRemoteTab(RemoteTab::Files);
    } else {
        openRemoteWorkspace(RemoteTab::Files);
    }
    if (!sftpBusy_) loadSftpList();
}

void AppWindow::disconnectSshConnection(const std::string& hostId) {
    if (hostId.empty()) return;
    agent::SshConnectionInfo target;
    bool found = false;
    for (const auto& connection : ssh_.connections()) {
        if (connection.hostId == hostId) {
            target = connection;
            found = true;
            break;
        }
    }
    if (!found) return;
    if (target.busy || target.shellActive) {
        const std::wstring message =
            L"该 SSH 连接正在执行远程操作或终端仍已连接。\n确定要关闭这个连接吗？";
        if (::MessageBoxW(hwnd_, message.c_str(), L"关闭 SSH 连接",
                          MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
            return;
        }
    }
    std::string error;
    ssh_.disconnectHost(hostId, error);
    if (!error.empty()) {
        showToast(L"关闭 SSH 连接失败" + core::toWide(error));
        return;
    }
    if (target.shellActive) {
        ssh_.stopShell();
        sshShellActive_ = false;
    }
    if (sshPanelHostId_ == hostId) {
        const bool terminalShowing =
            remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Terminal && terminalOpen_;
        if (terminalShowing) {
            closeTerminal();
        } else {
            sshShellActive_ = false;
            terminalOpen_ = false;
            terminalFullscreen_ = false;
            terminal_ = nullptr;
            sshPanelHostId_.clear();
            sftpEntries_.clear();
            sftpSelection_.clear();
            sftpAnchorRow_ = -1;
            sftpHoverRow_ = -1;
            sftpScrollY_ = 0;
            if (comboSftpHost_ != nullptr) {
                sshComboUpdating_ = true;
                ::SendMessageW(comboSftpHost_, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
                sshComboUpdating_ = false;
            }
        }
    }
    sshConnectionHits_.clear();
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::paintJobsPanel(int contentTop, int contentLeft, int contentRight) {
    jobStopRects_.clear();
    remoteJobStopRects_.clear();
    const auto jobs = agent::JobManager::instance().list();
    const auto remoteJobs = agent::remoteJobSnapshots();
    bool anyRunning = !remoteJobs.empty();
    for (const auto& job : jobs) {
        if (job.running) {
            anyRunning = true;
            break;
        }
    }
    if (anyRunning && jobsTimer_ == 0) {
        jobsTimer_ = ::SetTimer(hwnd_, kJobsTimerId, 700, nullptr);
    } else if (!anyRunning && jobsTimer_ != 0) {
        ::KillTimer(hwnd_, kJobsTimerId);
        jobsTimer_ = 0;
    }

    int y = contentTop + S(136);
    drawTextIn(L"后台任务 · " + std::to_wstring(jobs.size() + remoteJobs.size()), 11,
               false, R(contentLeft, y, contentRight, y + S(20)), theme_.faint,
               HAlign::Left, VAlign::Middle);
    y += S(24);
    if (jobs.empty() && remoteJobs.empty()) {
        drawTextIn(L"暂无后台任务。模型可用 run_in_background 启动长命令", 11, false,
                   R(contentLeft, y, contentRight, y + S(40)), theme_.faint, HAlign::Left,
                   VAlign::Top, true);
        return;
    }

    const int cardHeight = S(80);
    for (auto it = jobs.rbegin(); it != jobs.rend(); ++it) {
        const agent::JobSnapshot& job = *it;
        if (y + cardHeight > inspector_.bottom - S(38)) break;
        renderer_.fillRound(rectF(R(contentLeft, y, contentRight, y + cardHeight - S(8))),
                            static_cast<float>(S(8)), theme_.surfaceAlt);
        drawTextIn(core::toWide(job.id), 12, false,
                   R(contentLeft + S(10), y + S(4), contentRight - S(168), y + S(24)),
                   theme_.text, HAlign::Left, VAlign::Middle, false, 600);
        const D2D1_COLOR_F statusColor =
            job.running ? theme_.accent
                        : (job.status == "completed" ? theme_.success : theme_.danger);
        drawTextIn(jobStatusLabel(job.status), 10, false,
                   R(contentLeft + S(10), y + S(24), contentLeft + S(90), y + S(40)),
                   statusColor, HAlign::Left, VAlign::Middle, false, 600);
        drawTextIn(jobElapsed(job), 10, false,
                   R(contentRight - S(154), y + S(4), contentRight - S(66), y + S(24)),
                   theme_.faint, HAlign::Right, VAlign::Middle);
        drawTextIn(shortened(core::toWide(job.command), 36), 10, true,
                   R(contentLeft + S(10), y + S(40), contentRight - S(10), y + S(58)),
                   theme_.subtext, HAlign::Left, VAlign::Middle);
        drawTextIn(jobOutputPreview(job.output, 46), 10, false,
                   R(contentLeft + S(10), y + S(58), contentRight - S(10), y + S(72)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        if (job.running) {
            RECT stop = R(contentRight - S(60), y + S(2), contentRight - S(10),
                          y + S(24));
            drawButton(stop, L"停止", 3, true, false);
            jobStopRects_.emplace_back(stop, job.id);
        }
        y += cardHeight;
    }
    for (const auto& job : remoteJobs) {
        if (y + cardHeight > inspector_.bottom - S(38)) break;
        renderer_.fillRound(rectF(R(contentLeft, y, contentRight, y + cardHeight - S(8))),
                            static_cast<float>(S(8)), theme_.surfaceAlt);
        drawTextIn(core::toWide(job.id), 12, false,
                   R(contentLeft + S(10), y + S(4), contentRight - S(168), y + S(24)),
                   theme_.text, HAlign::Left, VAlign::Middle, false, 600);
        drawTextIn(job.running ? L"远程运行" : L"远程结束", 10, false,
                   R(contentLeft + S(10), y + S(24), contentLeft + S(90), y + S(40)),
                   job.running ? theme_.accent : theme_.faint, HAlign::Left,
                   VAlign::Middle, false, 600);
        drawTextIn(core::toWide(job.hostId), 10, false,
                   R(contentRight - S(184), y + S(4), contentRight - S(66), y + S(24)),
                   theme_.faint, HAlign::Right, VAlign::Middle);
        drawTextIn(shortened(core::toWide(job.command), 36), 10, true,
                   R(contentLeft + S(10), y + S(40), contentRight - S(10), y + S(58)),
                   theme_.subtext, HAlign::Left, VAlign::Middle);
        drawTextIn(L"日志: " + shortened(core::toWide(job.logPath), 42), 10, false,
                   R(contentLeft + S(10), y + S(58), contentRight - S(10), y + S(72)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        if (job.running) {
            RECT stop = R(contentRight - S(60), y + S(2), contentRight - S(10),
                          y + S(24));
            drawButton(stop, L"停止", 3, true, false);
            remoteJobStopRects_.emplace_back(stop, job.id);
        }
        y += cardHeight;
    }
}

void AppWindow::paintMemoryPanel(int contentTop, int contentLeft, int contentRight) {
    drawButton(btnMemoryEdit_, L"编辑记忆", 1, true, hot_ == Hit::MemoryEdit);
    int y = contentTop + S(180);
    const size_t kb = (memory_.memoryBytes() + 1023) / 1024;
    drawTextIn(L"记忆 · " + std::to_wstring(memory_.entryCount()) + L" 条 · " +
                   std::to_wstring(kb) + L" KB",
               11, false, R(contentLeft, y, contentRight, y + S(20)), theme_.faint,
               HAlign::Left, VAlign::Middle);
    y += S(24);

    std::wstring files = L"项目说明：未发现 AGENTS.md / CLAUDE.md";
    if (!memory_.instructionFiles().empty()) {
        files = L"项目说明";
        for (size_t i = 0; i < memory_.instructionFiles().size(); ++i) {
            if (i != 0) files += L" / ";
            files += core::toWide(memory_.instructionFiles()[i]);
        }
    }
    drawTextIn(shortened(files, 40), 10, false,
               R(contentLeft, y, contentRight, y + S(18)), theme_.faint, HAlign::Left,
               VAlign::Middle);
    y += S(26);

    const int cardBottom = inspector_.bottom - S(70);
    if (cardBottom <= y) return;
    renderer_.fillRound(rectF(R(contentLeft, y, contentRight, cardBottom)),
                        static_cast<float>(S(8)), theme_.surfaceAlt);
    renderer_.pushClip(rectF(R(contentLeft + S(8), y + S(6), contentRight - S(8),
                              cardBottom - S(6))));
    if (memory_.memory().empty()) {
        drawTextIn(L"暂无长期记忆。\n\n模型可通过 save_memory 写入，或在设置-记忆中编辑",
                   10, false, R(contentLeft + S(10), y + S(8), contentRight - S(10),
                                cardBottom - S(8)),
                   theme_.faint, HAlign::Left, VAlign::Top, true);
    } else {
        std::wstring text = core::toWide(memory_.memory());
        if (text.size() > 2400) text = text.substr(text.size() - 2400);
        drawTextIn(text, 10, true,
                   R(contentLeft + S(10), y + S(8), contentRight - S(10),
                     cardBottom - S(8)),
                   theme_.subtext, HAlign::Left, VAlign::Bottom, true);
    }
    renderer_.popClip();
    drawTextIn(shortened(memory_.memoryPath(), 42), 9, true,
               R(contentLeft, cardBottom + S(4), contentRight, cardBottom + S(20)),
               theme_.faint, HAlign::Left, VAlign::Middle);
}

void AppWindow::paintSchedulePanel(int contentTop, int contentLeft, int contentRight) {
    scheduleCardRects_.clear();
    scheduleActions_.clear();
    std::vector<storage::ScheduleTask> tasks;
    if (scheduleService_) {
        const std::string personaId = controller_->activePersonaId();
        for (const auto& task : scheduleService_->tasks()) {
            if (task.personaId.empty() || task.personaId == personaId) {
                tasks.push_back(task);
            }
        }
    }
    int y = contentTop + S(136);
    drawTextIn(L"定时任务 · " + std::to_wstring(tasks.size()), 11, false,
               R(contentLeft, y, contentRight, y + S(20)), theme_.faint, HAlign::Left,
               VAlign::Middle);
    y += S(24);
    if (tasks.empty()) {
        drawTextIn(L"暂无定时任务。在设置-定时中编辑 tasks.json", 11, false,
                   R(contentLeft, y, contentRight, y + S(40)), theme_.faint, HAlign::Left,
                   VAlign::Top, true);
        return;
    }
    const int cardHeight = S(116);
    for (const auto& task : tasks) {
        if (y + cardHeight > inspector_.bottom - S(38)) break;
        const RECT card = R(contentLeft, y, contentRight, y + cardHeight - S(8));
        renderer_.fillRound(rectF(card), static_cast<float>(S(8)),
                            theme_.surfaceAlt);
        scheduleCardRects_.emplace_back(card, task.id);
        drawTextIn(shortened(core::toWide(task.title.empty() ? task.id : task.title), 24),
                   12, false, R(contentLeft + S(10), y + S(4), contentRight - S(86),
                                y + S(24)),
                   theme_.text, HAlign::Left, VAlign::Middle, false, 600);
        drawTextIn(task.enabled ? L"启用" : L"停用", 10, false,
                   R(contentRight - S(66), y + S(4), contentRight - S(10), y + S(24)),
                   task.enabled ? theme_.success : theme_.faint, HAlign::Right,
                   VAlign::Middle, false, 600);
        std::wstring when = scheduleWhenText(task);
        when += L" · ";
        when += taskApprovalLabel(task.approvalMode);
        drawTextIn(when, 10, false,
                   R(contentLeft + S(10), y + S(24), contentRight - S(10), y + S(42)),
                   theme_.subtext, HAlign::Left, VAlign::Middle);
        std::wstring toolLine = L"工具  ";
        if (!task.lastUsedTools.empty()) {
            toolLine += L"上次 ";
            for (size_t i = 0; i < task.lastUsedTools.size() && i < 4; ++i) {
                if (i != 0) toolLine += L"";
                toolLine += core::toWide(task.lastUsedTools[i]);
            }
        } else if (task.allowedTools.empty()) {
            toolLine += L"继承人设 · 尚未运行";
        } else {
            for (size_t i = 0; i < task.allowedTools.size() && i < 4; ++i) {
                if (i != 0) toolLine += L"";
                toolLine += core::toWide(task.allowedTools[i]);
            }
        }
        drawTextIn(shortened(toolLine, 44), 10, false,
                   R(contentLeft + S(10), y + S(42), contentRight - S(10), y + S(58)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        const std::wstring result =
            task.lastResult.empty() ? L"尚未运行"
                                    : shortened(core::toWide(task.lastResult), 34);
        drawTextIn(result, 10, false,
                   R(contentLeft + S(10), y + S(58), contentRight - S(10), y + S(74)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        const int buttonTop = y + S(80);
        const int buttonHeight = S(26);
        RECT toggle = R(contentLeft + S(10), buttonTop, contentLeft + S(72),
                        buttonTop + buttonHeight);
        RECT edit = R(contentLeft + S(80), buttonTop, contentLeft + S(132),
                      buttonTop + buttonHeight);
        RECT remove = R(contentLeft + S(140), buttonTop, contentLeft + S(196),
                        buttonTop + buttonHeight);
        drawButton(toggle, task.enabled ? L"停用" : L"启用", 1, true, false);
        drawButton(edit, L"编辑", 1, true, false);
        drawButton(remove, L"删除", 2, true, false);
        scheduleActions_.push_back({toggle, task.id, 1});
        scheduleActions_.push_back({edit, task.id, 2});
        scheduleActions_.push_back({remove, task.id, 3});
        y += cardHeight;
    }
}

void AppWindow::paintImageViewer() {
    renderer_.fill(rectF(client_), D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.78f));
    if (viewerImageKey_ == 0) viewerImageKey_ = imageKey(viewerImage_);
    const auto& bytes = imageBytes(viewerImageKey_, viewerImage_);
    const D2D1_SIZE_F size = renderer_.imageSize(viewerImageKey_, bytes);
    if (size.width <= 0.0f || size.height <= 0.0f) return;
    const float maxW = static_cast<float>(client_.right) * 0.86f;
    const float maxH = static_cast<float>(client_.bottom) * 0.86f;
    const float scale = std::min(maxW / size.width, maxH / size.height);
    const float w = size.width * scale;
    const float h = size.height * scale;
    const float left = (client_.right - w) * 0.5f;
    const float top = (client_.bottom - h) * 0.5f;
    renderer_.image(viewerImageKey_, bytes,
                    D2D1::RectF(left, top, left + w, top + h));
    drawTextIn(L"点击任意位置关闭", 11, false,
               R(0, client_.bottom - S(36), client_.right, client_.bottom - S(12)),
               D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.75f), HAlign::Center, VAlign::Middle);
}

void AppWindow::paintSettings() {
    squareButtons_ = true;
    renderer_.setSquareMode(true);
    renderer_.fill(rectF(client_), theme_.overlay);
    renderer_.fillRound(rectF(settingsCard_), static_cast<float>(S(14)), theme_.surface);
    renderer_.strokeRound(rectF(settingsCard_), static_cast<float>(S(14)), theme_.border,
                          1.0f);

    const int pad = S(28);
    const int contentAreaLeft = settingsCard_.left + pad + S(176) + S(32);
    const int contentAreaRight = settingsCard_.right - S(24);
    const int fieldLeft = contentAreaLeft;
    const int fieldRight = contentAreaRight;
    const int connectionLeftWidth = (fieldRight - fieldLeft) * 46 / 100;
    const int leftRight = fieldLeft + connectionLeftWidth;
    const int rightLeft = leftRight + S(28);
    const RECT navPanel =
        R(settingsCard_.left + S(12), settingsCard_.top + S(12),
          settingsCard_.left + pad + S(176) + S(20), settingsCard_.bottom - S(12));
    renderer_.fillRound(rectF(navPanel), static_cast<float>(S(12)),
                        theme_.surface);
    renderer_.strokeRound(rectF(navPanel), static_cast<float>(S(12)),
                          theme_.border, 1.0f);
    drawTextIn(L"设置", 18, false,
               R(settingsCard_.left + pad, settingsCard_.top + S(22),
                 navPanel.right - S(16), settingsCard_.top + S(50)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);
    renderer_.fillRound(rectF(settingsClose_), static_cast<float>(S(8)),
                        hot_ == Hit::SettingsClose ? theme_.hover : theme_.surface);
    drawTextIn(L"\u00D7", 18, false, settingsClose_,
               hot_ == Hit::SettingsClose ? theme_.text : theme_.subtext,
               HAlign::Center, VAlign::Middle);

    const auto drawTab = [&](const RECT& tab, const wchar_t* label, bool active,
                             bool hover) {
        if (hover && !active) {
            renderer_.fillRound(rectF(tab), static_cast<float>(S(8)), theme_.hover);
        }
        if (active) {
            renderer_.fillRound(rectF(tab), static_cast<float>(S(8)), theme_.accentSoft);
            renderer_.fill(rectF(R(tab.left, tab.top + S(7), tab.left + S(3),
                                   tab.bottom - S(7))),
                           theme_.accent);
        }
        drawTextIn(label, 13, false,
                   R(tab.left + S(14), tab.top, tab.right - S(14), tab.bottom),
                   active ? theme_.accent : theme_.text, HAlign::Left, VAlign::Middle,
                   false, active ? 600 : 400);
    };
    drawTab(settingsTabPersona_, L"人设", settingsTab_ == 0,
            hot_ == Hit::SettingsTab0);
    drawTab(settingsTabConnection_, L"连接", settingsTab_ == 1,
            hot_ == Hit::SettingsTab1);
    drawTab(settingsTabTools_, L"工具", settingsTab_ == 2,
            hot_ == Hit::SettingsTab2);
    drawTab(settingsTabSkills_, L"技能", settingsTab_ == 3,
            hot_ == Hit::SettingsTab3);
    drawTab(settingsTabMcp_, L"MCP", settingsTab_ == 4,
            hot_ == Hit::SettingsTab4);
    drawTab(settingsTabMemory_, L"记忆", settingsTab_ == 5,
            hot_ == Hit::SettingsTab5);
    drawTab(settingsTabSchedule_, L"定时", settingsTab_ == 6,
            hot_ == Hit::SettingsTab6);
    drawTab(settingsTabSsh_, L"SSH", settingsTab_ == 7,
            hot_ == Hit::SettingsTab7);
    drawTab(settingsTabLog_, L"日志", settingsTab_ == 8,
            hot_ == Hit::SettingsTab8);
    drawTab(settingsTabAppearance_, L"外观", settingsTab_ == 9,
            hot_ == Hit::SettingsTab9);
    drawTab(settingsTabSubagent_, L"子代理", settingsTab_ == 10,
            hot_ == Hit::SettingsTab10);

    const wchar_t* tabTitles[] = {L"人设",         L"连接与模型", L"工具与插件",
                                  L"技能",         L"MCP 服务",   L"记忆",
                                  L"定时任务",     L"SSH 主机",   L"运行日志",
                                  L"外观",         L"子代理"};
    const int tabIndex = std::clamp(settingsTab_, 0, 10);
    drawTextIn(tabTitles[tabIndex], 18, false,
               R(fieldLeft, settingsCard_.top + S(20), fieldRight,
                 settingsCard_.top + S(52)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);

    const auto fieldLabelText = [&](const RECT& field, const wchar_t* label) {
        drawTextIn(label, 11, false,
                   R(field.left, field.top - S(22), field.right, field.top - S(4)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, false, 600);
    };
    const auto fieldLabel = [&](const RECT& field, const wchar_t* label) {
        fieldLabelText(field, label);
        renderer_.fillRound(rectF(field), static_cast<float>(S(8)), theme_.surface);
        renderer_.strokeRound(rectF(field), static_cast<float>(S(8)), theme_.border, 1.0f);
    };
    const auto fieldBox = [&](const RECT& field) {
        renderer_.fillRound(rectF(field), static_cast<float>(S(8)), theme_.surface);
        renderer_.strokeRound(rectF(field), static_cast<float>(S(8)), theme_.border, 1.0f);
    };

    if (settingsTab_ == 9) {
        drawTextIn(L"点击主题立即预览，保存后写入配置", 11, false,
                   R(fieldLeft, settingsCard_.top + S(60), fieldRight,
                     settingsCard_.top + S(82)),
                   theme_.subtext, HAlign::Left, VAlign::Middle);
        const auto& definitions = themeCatalog();
        const std::string selectedId =
            themeDraftId_.empty() ? settings_.themeId : themeDraftId_;
        for (size_t i = 0; i < definitions.size() &&
                           i < settingsThemeCards_.size();
             ++i) {
            const ThemeDefinition& definition = definitions[i];
            const Theme& colors = definition.colors;
            const RECT card = settingsThemeCards_[i];
            const bool selected = definition.id == selectedId;
            renderer_.fillRound(rectF(card), static_cast<float>(S(10)),
                                colors.surface);
            renderer_.strokeRound(rectF(card), static_cast<float>(S(10)),
                                  selected ? theme_.accent : colors.border,
                                  selected ? 2.0f : 1.0f);
            drawTextIn(definition.name, 14, false,
                       R(card.left + S(14), card.top + S(10), card.right - S(14),
                         card.top + S(34)),
                       colors.text, HAlign::Left, VAlign::Middle, false, 600);
            drawTextIn(definition.dark ? L"深色" : L"浅色", 10, false,
                       R(card.left + S(14), card.top + S(34), card.right - S(14),
                         card.top + S(54)),
                       colors.subtext, HAlign::Left, VAlign::Middle);
            const int swatchTop = card.bottom - S(30);
            const int swatchSize = S(18);
            const int swatchLeft = card.left + S(14);
            renderer_.fillRound(rectF(R(swatchLeft, swatchTop,
                                        swatchLeft + swatchSize,
                                        swatchTop + swatchSize)),
                                static_cast<float>(S(4)), colors.bg);
            renderer_.strokeRound(rectF(R(swatchLeft, swatchTop,
                                          swatchLeft + swatchSize,
                                          swatchTop + swatchSize)),
                                  static_cast<float>(S(4)), colors.border, 1.0f);
            renderer_.fillRound(rectF(R(swatchLeft + S(24), swatchTop,
                                        swatchLeft + S(24) + swatchSize,
                                        swatchTop + swatchSize)),
                                static_cast<float>(S(4)), colors.accent);
            renderer_.fillRound(rectF(R(swatchLeft + S(48), swatchTop,
                                        swatchLeft + S(48) + swatchSize,
                                        swatchTop + swatchSize)),
                                static_cast<float>(S(4)), colors.surfaceAlt);
            if (selected) {
                drawTextIn(L"当前", 10, false,
                           R(card.right - S(58), card.top + S(10),
                             card.right - S(14), card.top + S(30)),
                           theme_.accent, HAlign::Right, VAlign::Middle, false,
                           600);
            }
        }
    } else if (settingsTab_ == 10) {
        drawTextIn(L"这里配置全局 Profile 与运行参数；是否允许子代理在「人设」中勾选。启用推荐只打开 explore/review。",
                   11, false, settingsSubagentHint_, theme_.subtext,
                   HAlign::Left, VAlign::Middle);
        drawButton(settingsSubagentEnable_, L"推荐 Profile", 0, true,
                   hot_ == Hit::SettingsSubagentEnable);
        drawButton(settingsSubagentReload_, L"重新加载", 1, true,
                   hot_ == Hit::SettingsSubagentReload);
        drawButton(settingsSubagentJsonToggle_,
                   subagentJsonView_ ? L"可视化" : L"高级 JSON", 1, true,
                   hot_ == Hit::SettingsSubagentJsonToggle);
        drawButton(settingsSubagentSave_, L"保存", 0, true,
                   hot_ == Hit::SettingsSubagentSave);
        if (subagentJsonView_) {
            renderer_.fillRound(rectF(settingsSubagentEditor_),
                                static_cast<float>(S(8)), theme_.surfaceAlt);
            renderer_.strokeRound(rectF(settingsSubagentEditor_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
        } else {
            fieldLabelText(settingsSubagentMaxConcurrent_, L"并发");
            fieldLabelText(settingsSubagentQueue_, L"队列");
            fieldLabelText(settingsSubagentTimeout_, L"超时秒");
            fieldLabelText(settingsSubagentMaxSteps_, L"最大步数");
            fieldLabelText(settingsSubagentMaxFanout_, L"单轮派发");
            fieldLabelText(settingsSubagentContext_, L"上下文");
            fieldLabelText(settingsSubagentProfiles_, L"Profile 列表");
            fieldLabelText(settingsSubagentProfileName_, L"Profile 名称");
            fieldLabelText(settingsSubagentProfileModel_, L"模型覆盖");
            fieldLabelText(settingsSubagentProfileTimeout_, L"超时秒");
            fieldLabelText(settingsSubagentProfileSteps_, L"最大步数");
            fieldLabelText(settingsSubagentProfilePrompt_, L"Profile 提示词");
            drawButton(settingsSubagentProfileNew_, L"新建", 1, true,
                       hot_ == Hit::SettingsSubagentProfileNew);
            drawButton(settingsSubagentProfileDelete_, L"删除", 2,
                       subagentProfileIndex_ >= 0 &&
                           subagentProfileIndex_ <
                               static_cast<int>(subagentDraft_.profiles.size()),
                       hot_ == Hit::SettingsSubagentProfileDelete);
            drawButton(settingsSubagentProfileTools_, L"只读工具", 1,
                       subagentProfileIndex_ >= 0 &&
                           subagentProfileIndex_ <
                               static_cast<int>(subagentDraft_.profiles.size()),
                       hot_ == Hit::SettingsSubagentProfileTools);
        }
    } else if (settingsTab_ == 0) {
        fieldLabelText(settingsPersonaCombo_, L"人设");
        drawButton(settingsPersonaNew_, L"新建", 1, true,
                   hot_ == Hit::SettingsNewPersona);
        drawButton(settingsPersonaDelete_, L"删除", 2,
                   activePersona() != nullptr &&
                       activePersona()->kind != domain::PersonaKind::Default,
                   hot_ == Hit::SettingsDeletePersona);
        drawButton(settingsPersonaReset_, L"恢复默认", 2,
                   activePersona() != nullptr &&
                       activePersona()->kind == domain::PersonaKind::Default,
                   hot_ == Hit::SettingsResetPersona);
        fieldLabel(settingsPersonaName_, L"名称");
        fieldLabel(settingsPersonaTagline_, L"说明");
        fieldLabel(settingsPersonaAvatar_, L"头像");
        fieldLabel(settingsPersonaColor_, L"颜色");
        drawButton(settingsPersonaColorPick_, L"", 1, true,
                   hot_ == Hit::SettingsPersonaColorPick);
        fieldLabel(settingsPersonaGreeting_, L"开场白");
        fieldLabel(settingsPersonaPlanTools_, L"计划模式工具（空=默认只读）");
        fieldLabel(settingsPersonaTools_, L"工具选择（点击选择）");
        fieldLabel(settingsPersonaSkills_, L"技能白名单（空=全部）");
        fieldLabel(settingsPersonaMcp_, L"MCP 白名单（空=全部）");
        drawButton(settingsPersonaPlanToolsPick_, L"选择", 1, true,
                   hot_ == Hit::SettingsPersonaPlanToolsPick);
        drawButton(settingsPersonaToolsPick_, L"选择", 1, true,
                   hot_ == Hit::SettingsPersonaToolsPick);
        drawButton(settingsPersonaSkillsPick_, L"选择", 1, true,
                   hot_ == Hit::SettingsPersonaSkillsPick);
        drawButton(settingsPersonaMcpPick_, L"选择", 1, true,
                   hot_ == Hit::SettingsPersonaMcpPick);
        fieldLabel(settingsPersonaPrompt_, L"System Prompt");
        fieldLabel(settingsPersonaRules_, L"行为规则");
    } else if (settingsTab_ == 1) {
        fieldLabelText(settingsProvider_, L"供应商");
        fieldLabelText(settingsProviderName_, L"名称");
        fieldBox(settingsProviderName_);
        drawButton(settingsNewProvider_, L"新增", 1, true,
                   hot_ == Hit::SettingsNewProvider);
        drawButton(settingsDeleteProvider_, L"删除", 2,
                   settings_.providers.size() > 1,
                   hot_ == Hit::SettingsDeleteProvider);
        fieldLabel(settingsBase_, L"Base URL");
        fieldLabelText(settingsFormat_, L"协议");
        fieldLabel(settingsKey_, L"API Key");
        fieldLabelText(settingsReasoning_, L"推理");
        fieldLabel(settingsContext_, L"上下文窗口（tokens，留空自动）");
        fieldLabel(settingsModel_, L"当前模型");

        drawButton(settingsUseModel_, L"设为当前", 1, true,
                   hot_ == Hit::SettingsUseModel);
        drawButton(settingsModelFetch_, L"获取模型", 1, true,
                   hot_ == Hit::SettingsFetchModelList);
        renderer_.fillRound(rectF(settingsModelList_), static_cast<float>(S(8)),
                            theme_.surfaceAlt);
        renderer_.strokeRound(rectF(settingsModelList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        RECT header{};
        POINT listLeft{0, 0};
        POINT listRight{0, 0};
        RECT listClient{};
        if (listModels_ != nullptr) {
            ::GetClientRect(listModels_, &listClient);
            listRight.x = listClient.right;
            ::ClientToScreen(listModels_, &listLeft);
            ::ClientToScreen(listModels_, &listRight);
            ::ScreenToClient(hwnd_, &listLeft);
            ::ScreenToClient(hwnd_, &listRight);
            header = R(listLeft.x, settingsModelList_.top, listRight.x,
                       settingsModelListBody_.top);
        } else {
            header = R(settingsModelListBody_.left, settingsModelList_.top,
                       settingsModelListBody_.right, settingsModelListBody_.top);
        }
        RECT check{};
        RECT name{};
        RECT context{};
        RECT max{};
        RECT reasoning{};
        modelColumnRects(header, check, name, context, max, reasoning);
        drawTextIn(L"模型", 9, false, name, theme_.faint, HAlign::Left, VAlign::Middle);
        drawTextIn(L"上下文", 9, false, context, theme_.faint, HAlign::Left,
                   VAlign::Middle);
        drawTextIn(L"最大输出", 9, false, max, theme_.faint, HAlign::Left,
                   VAlign::Middle);
        drawTextIn(L"推理", 9, false, reasoning, theme_.faint, HAlign::Left,
                   VAlign::Middle);
        renderer_.line(
            D2D1::Point2F(static_cast<float>(settingsModelList_.left + S(2)),
                          static_cast<float>(settingsModelListBody_.top)),
            D2D1::Point2F(static_cast<float>(settingsModelList_.right - S(2)),
                          static_cast<float>(settingsModelListBody_.top)),
            theme_.border, 1.0f);
    } else if (settingsTab_ == 2) {
        const domain::ApprovalMode mode = activeApprovalMode();
        drawTextIn(L"审批等级", 10, false, settingsToolApprovalLabel_, theme_.subtext,
                   HAlign::Left, VAlign::Middle);
        drawButton(settingsToolModeStrict_, L"严格",
                   mode == domain::ApprovalMode::Strict ? 0 : 1, true,
                   hot_ == Hit::SettingsApprovalStrict);
        drawButton(settingsToolModeStandard_, L"标准",
                   mode == domain::ApprovalMode::Standard ? 0 : 1, true,
                   hot_ == Hit::SettingsApprovalStandard);
        drawButton(settingsToolModeFull_, L"全权",
                   mode == domain::ApprovalMode::FullAccess ? 3 : 1, true,
                   hot_ == Hit::SettingsApprovalFull);
        drawButton(settingsToolModeCustom_, L"自定",
                   mode == domain::ApprovalMode::Custom ? 0 : 1, true,
                   hot_ == Hit::SettingsApprovalCustom);
        std::wstring hint;
        D2D1_COLOR_F hintColor = theme_.faint;
        if (mode == domain::ApprovalMode::Strict) {
            hint = L"所有工具调用都需要确认";
        } else if (mode == domain::ApprovalMode::FullAccess) {
            hint = L"跳过所有审批；命令、写入、SSH/SFTP、MCP 仍受工具策略和沙箱限制";
            hintColor = theme_.danger;
        } else if (mode == domain::ApprovalMode::Custom) {
            hint = L"自定义：按下方每个工具的审批开关执行";
        } else {
            hint = L"只读自动；写入、命令、SSH/SFTP、网络和插件需要确认";
        }
        drawTextIn(hint, 10, false,
                   R(settingsToolModeCustom_.right + S(12), settingsToolModeCustom_.top,
                     fieldRight, settingsToolModeCustom_.bottom),
                   hintColor, HAlign::Left, VAlign::Middle, true);
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)), theme_.border,
                              1.0f);
        drawTextIn(toolsConfigPath(), 10, true,
                   R(settingsTools_.left + S(2), settingsTools_.bottom + S(4),
                     settingsTools_.right, settingsTools_.bottom + S(22)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        renderer_.fillRound(rectF(settingsToolList_), static_cast<float>(S(8)),
                            theme_.surfaceAlt);
        renderer_.strokeRound(rectF(settingsToolList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        if (!toolJsonView_) {
            POINT listLeft{0, 0};
            POINT listRight{0, 0};
            RECT listClient{};
            if (listTools_ != nullptr) {
                ::GetClientRect(listTools_, &listClient);
                listRight.x = listClient.right;
                ::ClientToScreen(listTools_, &listLeft);
                ::ClientToScreen(listTools_, &listRight);
                ::ScreenToClient(hwnd_, &listLeft);
                ::ScreenToClient(hwnd_, &listRight);
            } else {
                listLeft.x = settingsToolListBody_.left;
                listRight.x = settingsToolListBody_.right;
            }
            const int headerTop = settingsToolList_.top;
            const int headerBottom = settingsToolListBody_.top;
            drawTextIn(L"启用", 9, false,
                       R(listLeft.x, headerTop, listLeft.x + S(30), headerBottom),
                       theme_.faint, HAlign::Center, VAlign::Middle);
            drawTextIn(L"工具", 9, false,
                       R(listLeft.x + S(30), headerTop, listRight.x - S(34),
                         headerBottom),
                       theme_.faint, HAlign::Left, VAlign::Middle);
            drawTextIn(L"审批", 9, false,
                       R(listRight.x - S(34), headerTop, listRight.x, headerBottom),
                       theme_.faint, HAlign::Center, VAlign::Middle);
            renderer_.line(
                D2D1::Point2F(static_cast<float>(settingsToolList_.left + S(2)),
                              static_cast<float>(headerBottom)),
                D2D1::Point2F(static_cast<float>(settingsToolList_.right - S(2)),
                              static_cast<float>(headerBottom)),
                theme_.border, 1.0f);
        }
        if (!toolJsonView_) {
            renderer_.fillRound(rectF(settingsToolDetail_), static_cast<float>(S(8)),
                                theme_.surface);
            renderer_.strokeRound(rectF(settingsToolDetail_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
        }

        if (!toolJsonView_ && pluginToolIndex_ >= 0) {
            fieldLabel(settingsPluginName_, L"名称");
            fieldLabel(settingsPluginDescription_, L"说明");
            fieldLabelText(settingsPluginMode_, L"执行方式");
            fieldLabel(settingsPluginTimeout_, L"超时（秒）");
            const bool execMode =
                comboPluginMode_ != nullptr &&
                ::SendMessageW(comboPluginMode_, CB_GETCURSEL, 0, 0) == 0;
            if (execMode) {
                fieldLabel(settingsPluginExec_, L"exec 参数（每行一个）");
            } else {
                fieldLabel(settingsPluginCommand_, L"command");
            }
            fieldLabel(settingsPluginWorkingDir_, L"工作目录");
            fieldLabel(settingsPluginParams_, L"参数 JSON Schema");
        }
        drawButton(settingsToolNew_, L"新建", 1, true,
                   hot_ == Hit::SettingsToolNew);
        drawButton(settingsToolDelete_, L"删除", 2,
                   pluginToolIndex_ >= 0, hot_ == Hit::SettingsToolDelete);
        drawButton(settingsToolSave_, L"保存工具", 0,
                   pluginToolIndex_ >= 0, hot_ == Hit::SettingsToolSave);
        drawButton(settingsToolPreview_,
                   toolJsonView_ ? L"编辑工具" : L"预览 JSON", 1, true,
                   hot_ == Hit::SettingsToolPreview);
    } else if (settingsTab_ == 4) {
        drawTextIn(L"可视化编辑 MCP 服务；保存后自动重载。参数每行一个，环境变量使用 KEY=VALUE",
                   11, false, settingsMcpHint_, theme_.subtext, HAlign::Left,
                   VAlign::Middle, true);
        const bool mcpBusy = mcpLoading_ || mcpTestPending_;
        drawButton(settingsMcpNew_, L"新增", 1, !mcpTestPending_ && !mcpToolsView_,
                   hot_ == Hit::SettingsMcpNew);
        drawButton(settingsMcpDelete_, L"删除", 2,
                   !mcpTestPending_ && !mcpToolsView_ && mcpIndex_ >= 0 &&
                       mcpIndex_ < static_cast<int>(mcpServers_.size()),
                   hot_ == Hit::SettingsMcpDelete);
        drawButton(settingsMcpTest_, mcpTestPending_ ? L"测试中" : L"测试", 1,
                   !mcpBusy && mcpIndex_ >= 0 &&
                       mcpIndex_ < static_cast<int>(mcpServers_.size()),
                   hot_ == Hit::SettingsMcpTest);
        drawButton(settingsMcpReload_, mcpLoading_ ? L"连接中" : L"重载", 1,
                   !mcpBusy, hot_ == Hit::SettingsMcpReload);
        drawButton(settingsMcpViewConfig_, L"配置", mcpToolsView_ ? 1 : 0, true,
                   hot_ == Hit::SettingsMcpViewConfig);
        drawButton(settingsMcpViewTools_, L"工具", mcpToolsView_ ? 0 : 1, true,
                   hot_ == Hit::SettingsMcpViewTools);
        renderer_.fillRound(rectF(settingsMcpList_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsMcpList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        if (mcpToolsView_) {
            const int mcpLeft = settingsMcpToolList_.left;
            drawTextIn(L"工具 · " + std::to_wstring(mcpVisibleTools_.size()), 12,
                       false,
                       R(mcpLeft, settingsCard_.top + S(116), fieldRight - S(120),
                         settingsCard_.top + S(144)),
                       theme_.text, HAlign::Left, VAlign::Middle, false, 600);
            drawTextIn(mcpToolsSourceLabel_, 10, false,
                       R(fieldRight - S(116), settingsCard_.top + S(116), fieldRight,
                         settingsCard_.top + S(144)),
                       theme_.faint, HAlign::Right, VAlign::Middle);
            renderer_.fillRound(rectF(settingsMcpToolList_),
                                static_cast<float>(S(8)), theme_.surfaceAlt);
            renderer_.strokeRound(rectF(settingsMcpToolList_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
            renderer_.fillRound(rectF(settingsMcpToolDetail_),
                                static_cast<float>(S(8)), theme_.surface);
            renderer_.strokeRound(rectF(settingsMcpToolDetail_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
        } else {
            fieldLabel(settingsMcpName_, L"名称");
            fieldLabelText(settingsMcpEnabled_, L"状态");
            fieldLabelText(settingsMcpTransport_, L"传输");
            fieldLabel(settingsMcpUrl_, L"URL（http/sse）");
            fieldLabel(settingsMcpCommand_, L"命令（stdio）");
            fieldLabel(settingsMcpArgs_, L"参数（每行一个）");
            fieldLabel(settingsMcpEnv_, L"环境变量（KEY=VALUE）");
            fieldLabel(settingsMcpHeaders_, L"请求头（Header: value）");
            fieldLabel(settingsMcpCwd_, L"工作目录");
            drawButton(settingsMcpCwdBrowse_, L"浏览", 1, true,
                       hot_ == Hit::SettingsMcpBrowseCwd);
        }
    } else if (settingsTab_ == 5) {
        drawTextIn(L"编辑 MEMORY.md。项目 AGENTS.md / CLAUDE.md 只读，会自动注入每次请求",
                   12, false,
                   R(fieldLeft, settingsCard_.top + S(64),
                     fieldRight, settingsCard_.top + S(106)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, true);
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)), theme_.border,
                              1.0f);
        drawTextIn(memory_.memoryPath(), 10, true,
                   R(settingsTools_.left + S(2), settingsTools_.bottom + S(4),
                     settingsTools_.right, settingsTools_.bottom + S(22)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
    } else if (settingsTab_ == 6) {
        if (scheduleJsonView_) {
            drawTextIn(L"JSON 定时任务：type 支持 every / daily / once，保存后立即重载"
                       L"无人值守任务遇到需审批工具会自动拒绝",
                       12, false,
                       R(fieldLeft, settingsCard_.top + S(64), fieldRight,
                         settingsCard_.top + S(106)),
                       theme_.subtext, HAlign::Left, VAlign::Middle, true);
            renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                                theme_.surface);
            renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)),
                                  theme_.border, 1.0f);
            drawTextIn(scheduleService_ != nullptr ? scheduleService_->path() : std::wstring(),
                       10, true,
                       R(settingsTools_.left + S(2), settingsTools_.bottom + S(4),
                         settingsTools_.right, settingsTools_.bottom + S(22)),
                       theme_.faint, HAlign::Left, VAlign::Middle);
            drawButton(settingsScheduleNew_, L"新建", 1, true,
                       hot_ == Hit::SettingsNewSchedule);
            drawButton(settingsScheduleJson_, L"可视", 1, true,
                       hot_ == Hit::SettingsScheduleJson);
        } else {
            const bool hasSelection = !scheduleSelectedId_.empty();
            drawButton(settingsScheduleNew_, L"新建", 1, true,
                       hot_ == Hit::SettingsNewSchedule);
            drawButton(settingsScheduleDelete_, L"删除", 2, hasSelection,
                       hot_ == Hit::SettingsScheduleDelete);
            drawButton(settingsScheduleSave_, L"保存", 0, hasSelection,
                       hot_ == Hit::SettingsScheduleSave);
            drawButton(settingsScheduleRun_, L"立即运行", 1, hasSelection,
                       hot_ == Hit::SettingsScheduleRun);
            drawButton(settingsScheduleJson_, L"JSON", 1, true,
                       hot_ == Hit::SettingsScheduleJson);
            renderer_.fillRound(rectF(settingsScheduleList_), static_cast<float>(S(8)),
                                theme_.surfaceAlt);
            renderer_.strokeRound(rectF(settingsScheduleList_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
            renderer_.fillRound(rectF(settingsScheduleDetail_),
                                static_cast<float>(S(8)), theme_.surface);
            renderer_.strokeRound(rectF(settingsScheduleDetail_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
            if (!hasSelection) {
                drawTextIn(L"选择左侧任务，或点击“新建”创建定时任务", 11, false,
                           settingsScheduleDetail_, theme_.faint, HAlign::Center,
                           VAlign::Middle, true);
            } else {
                fieldLabel(settingsScheduleTitle_, L"任务标题");
                fieldLabel(settingsSchedulePrompt_, L"Prompt");
                fieldLabelText(settingsScheduleType_, L"频率");
                fieldLabel(settingsScheduleWhen_, L"时间 / 间隔");
                fieldLabel(settingsScheduleTools_, L"允许工具（空 = 继承人设）");
                fieldLabelText(settingsScheduleApproval_, L"审批等级");
                drawButton(settingsScheduleToolsPick_, L"选择", 1, true,
                           hot_ == Hit::SettingsScheduleTools);
                const storage::ScheduleTask* selected = nullptr;
                for (const auto& task : scheduleTasks_) {
                    if (task.id == scheduleSelectedId_) {
                        selected = &task;
                        break;
                    }
                }
                if (selected != nullptr) {
                    std::wstring info;
                    info += L"上次运行  ";
                    info += selected->lastRun.empty() ? L"尚未运行"
                                                      : core::toWide(selected->lastRun);
                    info += L"\n";
                    info += L"\u5BA1\u6279  ";
                    info += selected->lastResult.empty()
                                ? L""
                                : shortened(core::toWide(selected->lastResult), 400);
                    info += L"\n";
                    info += L"实际使用  ";
                    if (selected->lastUsedTools.empty()) {
                        info += L"";
                    } else {
                        for (size_t i = 0; i < selected->lastUsedTools.size(); ++i) {
                            if (i != 0) info += L"";
                            info += core::toWide(selected->lastUsedTools[i]);
                        }
                    }
                    info += L"\n";
                    info += L"任务路径  ";
                    info += selected->workspace.empty() ? L"继承人设默认工作空间"
                                                        : core::toWide(selected->workspace);
                    if (selected->approvalMode != domain::TaskApprovalMode::FullAccess) {
                        info += L"\n提示  无人值守任务遇到需审批工具时会被自动拒绝";
                    }
                    drawTextIn(info, 10, false, settingsScheduleInfo_, theme_.subtext,
                               HAlign::Left, VAlign::Top, true);
                }
            }
        }
    } else if (settingsTab_ == 7) {
        fieldLabelText(settingsSshHost_, L"主机");
        fieldLabelText(settingsSshName_, L"名称");
        drawButton(settingsSshNew_, L"新增", 1, true,
                   hot_ == Hit::SettingsNewSshHost);
        drawButton(settingsSshDelete_, L"删除", 2, !settings_.sshHosts.empty(),
                   hot_ == Hit::SettingsDeleteSshHost);
        fieldLabelText(settingsSshHostField_, L"主机地址");
        fieldLabelText(settingsSshPort_, L"端口");
        fieldLabelText(settingsSshUser_, L"用户");
        fieldLabelText(settingsSshAuth_, L"认证方式");
        fieldBox(settingsSshName_);
        fieldBox(settingsSshHostField_);
        fieldBox(settingsSshPort_);
        fieldBox(settingsSshUser_);
        const bool sshKeyAuth =
            comboSSHAuth_ != nullptr &&
            static_cast<int>(::SendMessageW(comboSSHAuth_, CB_GETCURSEL, 0, 0)) == 2;
        if (sshKeyAuth) {
            fieldBox(settingsSshKey_);
            fieldBox(settingsSshPassphrase_);
            fieldLabelText(settingsSshKey_, L"私钥路径");
            fieldLabelText(settingsSshPassphrase_, L"私钥口令（可选）");
            drawButton(settingsSshKeyBrowse_, L"浏览", 1, true,
                       hot_ == Hit::SettingsBrowseSshKey);
        } else {
            fieldBox(settingsSshPassword_);
            fieldLabelText(settingsSshPassword_, L"密码");
            drawTextIn(L"密码保存在本机加密凭据中", 11, false,
                       R(rightLeft, settingsCard_.top + S(326), fieldRight,
                         settingsCard_.top + S(364)),
                       theme_.faint, HAlign::Left, VAlign::Middle);
        }
        fieldLabelText(settingsSshJump_, L"跳板机链（名称或 ID，逗号分隔）");
        fieldBox(settingsSshJump_);
        fieldLabelText(settingsSshStrict_, L"主机指纹");
        drawButton(settingsSshTest_, L"测试连接", 1, !sshTestPending_,
                   hot_ == Hit::SettingsTestSshHost);
        drawButton(settingsSshTrust_, L"信任指纹", 1, !sshTestFingerprint_.empty(),
                   hot_ == Hit::SettingsTrustSshHost);
        drawButton(settingsSshForget_, L"清除指纹", 3, !sshTestPending_,
                   hot_ == Hit::SettingsForgetSshHost);
    } else if (settingsTab_ == 3) {
        drawTextIn(L"从工作区与用户目录发现的技能", 12, false,
                   R(fieldLeft, settingsCard_.top + S(64), fieldRight,
                     settingsCard_.top + S(106)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, true);
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        renderer_.fillRound(rectF(settingsSkillList_), static_cast<float>(S(8)),
                            theme_.surfaceAlt);
        renderer_.strokeRound(rectF(settingsSkillList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        renderer_.fillRound(rectF(settingsSkillDetail_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsSkillDetail_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        const int headerBottom = settingsSkillList_.top + S(24);
        drawTextIn(L"技能", 10, false,
                   R(settingsSkillList_.left + S(12), settingsSkillList_.top,
                     settingsSkillList_.right - S(80), headerBottom),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        drawTextIn(std::to_wstring(skills_.size()) + L" ", 10, false,
                   R(settingsSkillList_.right - S(80), settingsSkillList_.top,
                     settingsSkillList_.right - S(12), headerBottom),
                   theme_.faint, HAlign::Right, VAlign::Middle);
        renderer_.line(
            D2D1::Point2F(static_cast<float>(settingsSkillList_.left + S(2)),
                          static_cast<float>(headerBottom)),
            D2D1::Point2F(static_cast<float>(settingsSkillList_.right - S(2)),
                          static_cast<float>(headerBottom)),
            theme_.border, 1.0f);
        int y = headerBottom + S(6);
        const int rowHeight = S(52);
        const auto& allSkills = skills_.all();
        for (size_t i = 0; i < allSkills.size(); ++i) {
            if (y + rowHeight > settingsSkillList_.bottom - S(6)) break;
            const bool selected = static_cast<int>(i) == settingsSkillIndex_;
            const RECT row = R(settingsSkillList_.left + S(6), y,
                               settingsSkillList_.right - S(6),
                               y + rowHeight - S(4));
            renderer_.fillRound(rectF(row), static_cast<float>(S(6)),
                                selected ? theme_.accentSoft : theme_.surface);
            const auto& skill = allSkills[i];
            drawTextIn(core::toWide(skill.name), 12, false,
                       R(row.left + S(10), row.top + S(3), row.right - S(10),
                         row.top + S(24)),
                       selected ? theme_.accent : theme_.text, HAlign::Left,
                       VAlign::Middle, false, 600);
            const std::wstring detail =
                L"[" + core::toWide(skill.source) + L"] " +
                shortened(core::toWide(skill.description), 40);
            drawTextIn(detail, 10, false,
                       R(row.left + S(10), row.top + S(24), row.right - S(10),
                         row.bottom - S(3)),
                       theme_.faint, HAlign::Left, VAlign::Middle);
            y += rowHeight;
        }
        if (allSkills.empty()) {
            drawTextIn(L"未发现技能", 12, false, settingsSkillList_, theme_.faint,
                       HAlign::Center, VAlign::Middle);
        }
    } else {
        drawTextIn(L"运行日志（只读）。点击“刷新日志”重新读取", 12, false,
                   R(fieldLeft, settingsCard_.top + S(64), fieldRight,
                     settingsCard_.top + S(106)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, true);
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)), theme_.border,
                              1.0f);
        drawTextIn(core::joinPath(controller_->settingsDirectory(), L"logs\\app.log"), 10, true,
                   R(settingsTools_.left + S(2), settingsTools_.bottom + S(4),
                     settingsTools_.right, settingsTools_.bottom + S(22)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
    }

    drawButton(settingsCancel_, L"取消", 2, true, hot_ == Hit::SettingsCancel);
    const wchar_t* saveLabel = settingsTab_ == 0 ? L"保存人设"
                              : settingsTab_ == 1 ? L"保存"
                              : settingsTab_ == 2 ? L"保存并重载"
                              : settingsTab_ == 3 ? L"重载技能"
                              : settingsTab_ == 4 ? L"保存 MCP"
                              : settingsTab_ == 5 ? L"保存记忆"
                              : settingsTab_ == 6 ? L"保存定时"
                              : settingsTab_ == 7 ? L"保存 SSH"
                              : settingsTab_ == 8 ? L"刷新日志"
                                                  : L"保存";
    drawButton(settingsSave_, saveLabel, 0, true, hot_ == Hit::SettingsSave);
    renderer_.setSquareMode(false);
    squareButtons_ = false;
}

void AppWindow::paintClosePrompt() {
    renderer_.fill(rectF(client_), theme_.overlay);

    RECT shadow = closeCard_;
    ::OffsetRect(&shadow, 0, S(6));
    renderer_.fillRound(rectF(shadow), static_cast<float>(S(16)),
                        D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.10f));

    renderer_.fillRound(rectF(closeCard_), static_cast<float>(S(14)), theme_.surface);
    renderer_.strokeRound(rectF(closeCard_), static_cast<float>(S(14)), theme_.border, 1.0f);

    const int pad = S(22);
    drawTextIn(L"关闭 Benben Agent", 17, false,
               R(closeCard_.left + pad, closeCard_.top + pad, closeCard_.right - pad,
                 closeCard_.top + pad + S(26)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);
    drawTextIn(L"可以最小化到托盘继续运行定时任务和后台任务，或直接退出应用", 12, false,
               R(closeCard_.left + pad, closeCard_.top + pad + S(34),
                 closeCard_.right - pad, closeCard_.top + pad + S(84)),
               theme_.subtext, HAlign::Left, VAlign::Top, true);

    const RECT box = R(closeCheck_.left, (closeCheck_.top + closeCheck_.bottom) / 2 - S(9),
                       closeCheck_.left + S(18), (closeCheck_.top + closeCheck_.bottom) / 2 + S(9));
    renderer_.fillRound(rectF(box), static_cast<float>(S(4)),
                        closeRemember_ ? theme_.accent : theme_.surface);
    renderer_.strokeRound(rectF(box), static_cast<float>(S(4)),
                          closeRemember_ ? theme_.accent : theme_.borderStrong, 1.0f);
    if (closeRemember_) {
        drawTextIn(L"\u2713", 11, false, box, theme_.onAccent, HAlign::Center, VAlign::Middle,
                   false, 700);
    }
    drawTextIn(L"记住我的选择", 12, false,
               R(box.right + S(8), closeCheck_.top, closeCheck_.right, closeCheck_.bottom),
               theme_.text, HAlign::Left, VAlign::Middle);

    drawButton(closeCancel_, L"取消", 2, true, hot_ == Hit::CloseCancel);
    drawButton(closeTray_, L"最小化到托", 1, true, hot_ == Hit::CloseTray);
    drawButton(closeExit_, L"退", 3, true, hot_ == Hit::CloseExit);
}

void AppWindow::paintToast() {
    if (toast_.empty()) return;
    const int padX = S(14);
    const int dot = S(8);
    const int gap = S(8);
    const int maxWidth = std::min(static_cast<int>(client_.right) - S(80), S(560));
    const int textLimit = std::max(S(80), maxWidth - padX * 2 - dot - gap);
    const D2D1_SIZE_F size =
        renderer_.measure(toast_, static_cast<float>(textLimit),
                          static_cast<float>(S(12)), false, 400);
    const int textWidth = std::min(static_cast<int>(size.width), textLimit);
    const int textHeight = std::min(static_cast<int>(size.height), S(48));
    const int width = std::min(maxWidth, textWidth + padX * 2 + dot + gap + S(2));
    const int height = std::max(S(34), textHeight + S(18));
    const int left = (client_.right - width) / 2;
    const int top = settingsOpen_ ? settingsCard_.top + S(12)
                                  : topbar_.bottom + S(14);
    const RECT shadow = R(left, top + S(3), left + width, top + height + S(3));
    renderer_.fillRound(rectF(shadow), static_cast<float>(S(10)),
                        D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.10f));
    const RECT box = R(left, top, left + width, top + height);
    renderer_.fillRound(rectF(box), static_cast<float>(S(10)), theme_.surface);
    renderer_.strokeRound(rectF(box), static_cast<float>(S(10)), theme_.border, 1.0f);
    renderer_.circle(D2D1::Point2F(static_cast<float>(left + padX + dot / 2),
                                   static_cast<float>(top + height / 2)),
                     static_cast<float>(dot / 2), theme_.accent, true);
    drawTextIn(toast_, 12, false,
               R(left + padX + dot + gap, top + S(6), left + width - padX,
                 top + height - S(6)),
               theme_.text, HAlign::Left, VAlign::Middle, true);
}

AppWindow::Hit AppWindow::hitTest(POINT point) const {
    if (remoteWorkspaceOpen_ && !settingsOpen_ && !closePrompt_ &&
        !approvalOpen_ && !imageViewerOpen_) {
        if (inRect(remoteTerminalTab_, point)) return Hit::RemoteTabTerminal;
        if (inRect(remoteFilesTab_, point)) return Hit::RemoteTabFiles;
        if (inRect(remoteExecutionTab_, point)) return Hit::RemoteTabExecution;
        if (inRect(remoteForwardButton_, point)) return Hit::RemoteForward;
        if (inRect(remoteBackButton_, point)) return Hit::RemoteBack;
        if (inRect(remoteFullscreenButton_, point)) return Hit::RemoteFullscreen;
        if (inRect(remoteClose_, point)) return Hit::RemoteClose;
        if (remoteTab_ == RemoteTab::Files) {
            if (inRect(btnSftpRefresh_, point)) return Hit::SftpRefresh;
            if (inRect(btnSftpUp_, point)) return Hit::SftpUp;
            if (inRect(btnSftpFollow_, point)) return Hit::SftpFollow;
            if (inRect(btnSftpUpload_, point)) return Hit::SftpUpload;
            if (inRect(btnSftpDownload_, point)) return Hit::SftpDownload;
            if (inRect(btnSftpDelete_, point)) return Hit::SftpDelete;
            if (inRect(btnSftpMkdir_, point)) return Hit::SftpMkdir;
            if (inRect(btnSftpRename_, point)) return Hit::SftpRename;
            if (inRect(btnSftpMore_, point)) return Hit::RemoteMore;
        } else if (remoteTab_ == RemoteTab::Execution) {
            if (inRect(remoteConsoleFollow_, point)) return Hit::RemoteConsoleFollow;
            if (inRect(remoteConsoleClear_, point)) return Hit::RemoteConsoleClear;
            if (inRect(remoteConsoleScrollbar_, point)) {
                return Hit::RemoteConsoleScrollbar;
            }
        }
        if (inRect(remoteWorkspace_, point)) return Hit::None;
    }
    if (approvalOpen_) {
        if (inRect(approvalAllow_, point)) return Hit::ApprovalAllow;
        if (inRect(approvalSession_, point)) return Hit::ApprovalSession;
        if (inRect(approvalDeny_, point)) return Hit::ApprovalDeny;
        return Hit::ApprovalOverlay;
    }
    if (closePrompt_) {
        if (inRect(closeCheck_, point)) return Hit::Remember;
        if (inRect(closeCancel_, point)) return Hit::CloseCancel;
        if (inRect(closeTray_, point)) return Hit::CloseTray;
        if (inRect(closeExit_, point)) return Hit::CloseExit;
        return Hit::CloseCancel;
    }
    if (settingsOpen_) {
        if (inRect(settingsTabPersona_, point)) return Hit::SettingsTab0;
        if (inRect(settingsTabConnection_, point)) return Hit::SettingsTab1;
        if (inRect(settingsTabTools_, point)) return Hit::SettingsTab2;
        if (inRect(settingsTabSkills_, point)) return Hit::SettingsTab3;
        if (inRect(settingsTabMcp_, point)) return Hit::SettingsTab4;
        if (inRect(settingsTabMemory_, point)) return Hit::SettingsTab5;
        if (inRect(settingsTabSchedule_, point)) return Hit::SettingsTab6;
        if (inRect(settingsTabSsh_, point)) return Hit::SettingsTab7;
        if (inRect(settingsTabLog_, point)) return Hit::SettingsTab8;
        if (inRect(settingsTabAppearance_, point)) return Hit::SettingsTab9;
        if (inRect(settingsTabSubagent_, point)) return Hit::SettingsTab10;
        if (settingsTab_ == 0 && inRect(settingsPersonaNew_, point)) {
            return Hit::SettingsNewPersona;
        }
        if (settingsTab_ == 0 && inRect(settingsPersonaDelete_, point)) {
            return Hit::SettingsDeletePersona;
        }
        if (settingsTab_ == 0 && inRect(settingsPersonaReset_, point)) {
            return Hit::SettingsResetPersona;
        }
        if (settingsTab_ == 0 && inRect(settingsPersonaColorPick_, point)) {
            return Hit::SettingsPersonaColorPick;
        }
        if (settingsTab_ == 0 && inRect(settingsPersonaPlanToolsPick_, point)) {
            return Hit::SettingsPersonaPlanToolsPick;
        }
        if (settingsTab_ == 0 && inRect(settingsPersonaToolsPick_, point)) {
            return Hit::SettingsPersonaToolsPick;
        }
        if (settingsTab_ == 0 && inRect(settingsPersonaSkillsPick_, point)) {
            return Hit::SettingsPersonaSkillsPick;
        }
        if (settingsTab_ == 0 && inRect(settingsPersonaMcpPick_, point)) {
            return Hit::SettingsPersonaMcpPick;
        }
        if (settingsTab_ == 1 && inRect(settingsNewProvider_, point)) {
            return Hit::SettingsNewProvider;
        }
        if (settingsTab_ == 1 && inRect(settingsDeleteProvider_, point)) {
            return Hit::SettingsDeleteProvider;
        }
        if (settingsTab_ == 1 && inRect(settingsModelFetch_, point)) {
            return Hit::SettingsFetchModelList;
        }
        if (settingsTab_ == 1 && inRect(settingsUseModel_, point)) {
            return Hit::SettingsUseModel;
        }
        if (settingsTab_ == 2 && inRect(settingsToolModeStrict_, point)) {
            return Hit::SettingsApprovalStrict;
        }
        if (settingsTab_ == 2 && inRect(settingsToolModeStandard_, point)) {
            return Hit::SettingsApprovalStandard;
        }
        if (settingsTab_ == 2 && inRect(settingsToolModeFull_, point)) {
            return Hit::SettingsApprovalFull;
        }
        if (settingsTab_ == 2 && inRect(settingsToolModeCustom_, point)) {
            return Hit::SettingsApprovalCustom;
        }
        if (settingsTab_ == 2 && inRect(settingsToolNew_, point)) {
            return Hit::SettingsToolNew;
        }
        if (settingsTab_ == 2 && inRect(settingsToolDelete_, point)) {
            return Hit::SettingsToolDelete;
        }
        if (settingsTab_ == 2 && inRect(settingsToolSave_, point)) {
            return Hit::SettingsToolSave;
        }
        if (settingsTab_ == 2 && inRect(settingsToolPreview_, point)) {
            return Hit::SettingsToolPreview;
        }
        if (settingsTab_ == 10 && inRect(settingsSubagentSave_, point)) {
            return Hit::SettingsSubagentSave;
        }
        if (settingsTab_ == 10 && inRect(settingsSubagentEnable_, point)) {
            return Hit::SettingsSubagentEnable;
        }
        if (settingsTab_ == 10 && inRect(settingsSubagentReload_, point)) {
            return Hit::SettingsSubagentReload;
        }
        if (settingsTab_ == 10 && inRect(settingsSubagentJsonToggle_, point)) {
            return Hit::SettingsSubagentJsonToggle;
        }
        if (settingsTab_ == 10 && inRect(settingsSubagentProfileNew_, point)) {
            return Hit::SettingsSubagentProfileNew;
        }
        if (settingsTab_ == 10 && inRect(settingsSubagentProfileDelete_, point)) {
            return Hit::SettingsSubagentProfileDelete;
        }
        if (settingsTab_ == 10 && inRect(settingsSubagentProfileTools_, point)) {
            return Hit::SettingsSubagentProfileTools;
        }
        if (settingsTab_ == 6 && inRect(settingsScheduleNew_, point)) {
            return Hit::SettingsNewSchedule;
        }
        if (settingsTab_ == 6 && inRect(settingsScheduleDelete_, point)) {
            return Hit::SettingsScheduleDelete;
        }
        if (settingsTab_ == 6 && inRect(settingsScheduleSave_, point)) {
            return Hit::SettingsScheduleSave;
        }
        if (settingsTab_ == 6 && inRect(settingsScheduleRun_, point)) {
            return Hit::SettingsScheduleRun;
        }
        if (settingsTab_ == 6 && inRect(settingsScheduleJson_, point)) {
            return Hit::SettingsScheduleJson;
        }
        if (settingsTab_ == 6 && inRect(settingsScheduleToolsPick_, point)) {
            return Hit::SettingsScheduleTools;
        }
        if (settingsTab_ == 4 && inRect(settingsMcpViewConfig_, point)) {
            return Hit::SettingsMcpViewConfig;
        }
        if (settingsTab_ == 4 && inRect(settingsMcpViewTools_, point)) {
            return Hit::SettingsMcpViewTools;
        }
        if (settingsTab_ == 4 && inRect(settingsMcpNew_, point)) {
            return Hit::SettingsMcpNew;
        }
        if (settingsTab_ == 4 && inRect(settingsMcpDelete_, point)) {
            return Hit::SettingsMcpDelete;
        }
        if (settingsTab_ == 4 && inRect(settingsMcpTest_, point)) {
            return Hit::SettingsMcpTest;
        }
        if (settingsTab_ == 4 && inRect(settingsMcpReload_, point)) {
            return Hit::SettingsMcpReload;
        }
        if (settingsTab_ == 4 && inRect(settingsMcpCwdBrowse_, point)) {
            return Hit::SettingsMcpBrowseCwd;
        }
        if (settingsTab_ == 7 && inRect(settingsSshNew_, point)) {
            return Hit::SettingsNewSshHost;
        }
        if (settingsTab_ == 7 && inRect(settingsSshDelete_, point)) {
            return Hit::SettingsDeleteSshHost;
        }
        if (settingsTab_ == 7 && comboSSHAuth_ != nullptr &&
            static_cast<int>(::SendMessageW(comboSSHAuth_, CB_GETCURSEL, 0, 0)) == 2 &&
            inRect(settingsSshKeyBrowse_, point)) {
            return Hit::SettingsBrowseSshKey;
        }
        if (settingsTab_ == 7 && inRect(settingsSshTest_, point)) {
            return Hit::SettingsTestSshHost;
        }
        if (settingsTab_ == 7 && inRect(settingsSshTrust_, point)) {
            return Hit::SettingsTrustSshHost;
        }
        if (settingsTab_ == 7 && inRect(settingsSshForget_, point)) {
            return Hit::SettingsForgetSshHost;
        }
        if (inRect(settingsSave_, point)) return Hit::SettingsSave;
        if (inRect(settingsCancel_, point)) return Hit::SettingsCancel;
        if (inRect(settingsClose_, point)) return Hit::SettingsClose;
        return Hit::None;
    }
    if (!terminalFullscreen_ && !imageViewerOpen_) {
        if (sidebarCollapsed_ && inRect(sidebar_, point)) return Hit::SidebarRail;
        if (inspectorCollapsed_ && inRect(inspector_, point)) return Hit::InspectorRail;
        if (!empty(sidebarToggle_) && inRect(sidebarToggle_, point)) {
            return Hit::SidebarToggle;
        }
        if (!empty(inspectorToggle_) && inRect(inspectorToggle_, point)) {
            return Hit::InspectorToggle;
        }
        if (!empty(sidebarSplitter_) && inRect(sidebarSplitter_, point)) {
            return Hit::SidebarSplitter;
        }
        if (!empty(inspectorSplitter_) && inRect(inspectorSplitter_, point)) {
            return Hit::InspectorSplitter;
        }
    }
    if (activeTab_ == Hit::Tab7) {
        if (inRect(btnSftpRefresh_, point)) return Hit::SftpRefresh;
        if (inRect(btnSftpUp_, point)) return Hit::SftpUp;
        if (inRect(btnSftpUpload_, point)) return Hit::SftpUpload;
        if (inRect(btnSftpDownload_, point)) return Hit::SftpDownload;
        if (inRect(btnSftpDelete_, point)) return Hit::SftpDelete;
        if (inRect(btnSftpMkdir_, point)) return Hit::SftpMkdir;
        if (inRect(btnSftpRename_, point)) return Hit::SftpRename;
    }
    if (activeTab_ == Hit::Tab8) {
        if (inRect(todoStart_, point)) return Hit::TodoStart;
        if (inRect(todoClear_, point)) return Hit::TodoClear;
        if (inRect(todoOpenTemp_, point)) return Hit::TodoOpenTemp;
        for (const auto& row : todoRowHits_) {
            if (inRect(row.rect, point)) return Hit::TodoRow;
        }
    }
    if (activeTab_ == Hit::Tab9) {
        if (inRect(subagentNew_, point)) return Hit::SubagentNew;
        if (inRect(subagentCancel_, point)) return Hit::SubagentCancel;
        if (inRect(subagentClear_, point)) return Hit::SubagentClear;
        for (const auto& row : subagentRowHits_) {
            if (inRect(row.rect, point)) return Hit::SubagentRow;
        }
    }
    if (terminalVisible() && inRect(terminalHost_, point)) return Hit::TerminalHost;
    if (terminalVisible() && inRect(terminalFullscreenButton_, point)) {
        return Hit::TerminalFullscreen;
    }
    if (terminalVisible() && inRect(terminalClose_, point)) return Hit::TerminalClose;
    if (!empty(sidebarScrollbar_) && inRect(sidebarScrollbar_, point)) {
        return Hit::SidebarScrollbar;
    }
    if (personaIndexAt(point) >= 0) return Hit::PersonaRow;
    if (workspaceIndexAt(point) >= 0) return Hit::WorkspaceRow;
    if (sessionIndexAt(point) >= 0) return Hit::SessionRow;
    if (inRect(btnNewChat_, point)) return Hit::NewChat;
    if (inRect(btnSettings_, point)) return Hit::Settings;
    if (!empty(btnWindowMin_) && inRect(btnWindowMin_, point)) return Hit::WindowMin;
    if (!empty(btnWindowClose_) && inRect(btnWindowClose_, point)) {
        return Hit::WindowClose;
    }
    for (int i = 0; i < 10; ++i) {
        if (inRect(tabs_[i], point)) {
            return static_cast<Hit>(static_cast<int>(Hit::Tab0) + i);
        }
    }
    if (activeTab_ == Hit::Tab4 && inRect(btnMemoryEdit_, point)) {
        return Hit::MemoryEdit;
    }
    if (!empty(btnCompact_) && inRect(btnCompact_, point)) return Hit::Compact;
    if (!empty(btnUndo_) && undoAvailable_ && inRect(btnUndo_, point)) {
        return Hit::UndoEdit;
    }
    if (inRect(btnComposerMode_, point)) return Hit::ComposerMode;
    if (inRect(btnComposerApproval_, point)) return Hit::ComposerApproval;
    if (inRect(btnImage_, point)) return Hit::Attach;
    if (inRect(btnSend_, point)) return Hit::Send;
    return Hit::None;
}

RECT AppWindow::hitRect(Hit hit) const {
    switch (hit) {
        case Hit::SidebarSplitter: return sidebarSplitter_;
        case Hit::InspectorSplitter: return inspectorSplitter_;
        case Hit::SidebarToggle: return sidebarToggle_;
        case Hit::InspectorToggle: return inspectorToggle_;
        case Hit::SidebarRail: return sidebarCollapsed_ ? sidebar_ : RECT{};
        case Hit::InspectorRail: return inspectorCollapsed_ ? inspector_ : RECT{};
        case Hit::NewChat: return btnNewChat_;
        case Hit::Settings: return btnSettings_;
        case Hit::WorkspaceAdd: return btnAddWorkspace_;
        case Hit::WindowMin: return btnWindowMin_;
        case Hit::WindowMax: return btnWindowMax_;
        case Hit::WindowClose: return btnWindowClose_;
        case Hit::Connect: return connectCard_;
        case Hit::Compact: return btnCompact_;
        case Hit::UndoEdit: return btnUndo_;
        case Hit::Attach: return btnImage_;
        case Hit::ComposerMode: return btnComposerMode_;
        case Hit::ComposerApproval: return btnComposerApproval_;
        case Hit::Send: return btnSend_;
        case Hit::SshMode: return btnSshMode_;
        case Hit::SshTerminal: return btnSshTerminal_;
        case Hit::TerminalHost: return terminalHost_;
        case Hit::TerminalFullscreen: return terminalFullscreenButton_;
        case Hit::TerminalClose: return terminalClose_;
        case Hit::SftpRefresh: return btnSftpRefresh_;
        case Hit::SftpUp: return btnSftpUp_;
        case Hit::SftpFollow: return btnSftpFollow_;
        case Hit::SftpUpload: return btnSftpUpload_;
        case Hit::SftpDownload: return btnSftpDownload_;
        case Hit::SftpDelete: return btnSftpDelete_;
        case Hit::SftpMkdir: return btnSftpMkdir_;
        case Hit::SftpRename: return btnSftpRename_;
        case Hit::RemoteMore: return btnSftpMore_;
        case Hit::RemoteConsoleClear: return remoteConsoleClear_;
        case Hit::RemoteConsoleFollow: return remoteConsoleFollow_;
        case Hit::RemoteConsoleScrollbar: return remoteConsoleScrollbar_;
        case Hit::RemoteBack: return remoteBackButton_;
        case Hit::RemoteForward: return remoteForwardButton_;
        case Hit::RemoteFullscreen: return remoteFullscreenButton_;
        case Hit::RemoteClose: return remoteClose_;
        case Hit::SshRun: return btnSshRun_;
        case Hit::SshStop: return btnSshStop_;
        case Hit::SshClear: return btnSshClear_;
        case Hit::MemoryEdit: return btnMemoryEdit_;
        case Hit::SettingsSave: return settingsSave_;
        case Hit::SettingsCancel: return settingsCancel_;
        case Hit::SettingsClose: return settingsClose_;
        case Hit::SettingsTab0: return settingsTabPersona_;
        case Hit::SettingsTab1: return settingsTabConnection_;
        case Hit::SettingsTab2: return settingsTabTools_;
        case Hit::SettingsTab3: return settingsTabSkills_;
        case Hit::SettingsTab4: return settingsTabMcp_;
        case Hit::SettingsTab5: return settingsTabMemory_;
        case Hit::SettingsTab6: return settingsTabSchedule_;
        case Hit::SettingsTab7: return settingsTabSsh_;
        case Hit::SettingsTab8: return settingsTabLog_;
        case Hit::SettingsTab9: return settingsTabAppearance_;
        case Hit::SettingsTab10: return settingsTabSubagent_;
        case Hit::SettingsSubagentSave: return settingsSubagentSave_;
        case Hit::SettingsSubagentEnable: return settingsSubagentEnable_;
        case Hit::SettingsSubagentReload: return settingsSubagentReload_;
        case Hit::SettingsSubagentJsonToggle: return settingsSubagentJsonToggle_;
        case Hit::SettingsSubagentProfileNew: return settingsSubagentProfileNew_;
        case Hit::SettingsSubagentProfileDelete: return settingsSubagentProfileDelete_;
        case Hit::SettingsSubagentProfileTools: return settingsSubagentProfileTools_;
        case Hit::SettingsMcpNew: return settingsMcpNew_;
        case Hit::SettingsMcpDelete: return settingsMcpDelete_;
        case Hit::SettingsMcpTest: return settingsMcpTest_;
        case Hit::SettingsMcpReload: return settingsMcpReload_;
        case Hit::SettingsMcpBrowseCwd: return settingsMcpCwdBrowse_;
        case Hit::SettingsMcpViewConfig: return settingsMcpViewConfig_;
        case Hit::SettingsMcpViewTools: return settingsMcpViewTools_;
        case Hit::SettingsNewPersona: return settingsPersonaNew_;
        case Hit::SettingsDeletePersona: return settingsPersonaDelete_;
        case Hit::SettingsResetPersona: return settingsPersonaReset_;
        case Hit::SettingsPersonaColorPick: return settingsPersonaColorPick_;
        case Hit::SettingsPersonaPlanToolsPick: return settingsPersonaPlanToolsPick_;
        case Hit::SettingsPersonaToolsPick: return settingsPersonaToolsPick_;
        case Hit::SettingsPersonaSkillsPick: return settingsPersonaSkillsPick_;
        case Hit::SettingsPersonaMcpPick: return settingsPersonaMcpPick_;
        case Hit::SettingsNewSchedule: return settingsScheduleNew_;
        case Hit::SettingsScheduleDelete: return settingsScheduleDelete_;
        case Hit::SettingsScheduleSave: return settingsScheduleSave_;
        case Hit::SettingsScheduleRun: return settingsScheduleRun_;
        case Hit::SettingsScheduleTools: return settingsScheduleToolsPick_;
        case Hit::SettingsScheduleJson: return settingsScheduleJson_;
        case Hit::SettingsNewSshHost: return settingsSshNew_;
        case Hit::SettingsDeleteSshHost: return settingsSshDelete_;
        case Hit::SettingsBrowseSshKey: return settingsSshKeyBrowse_;
        case Hit::SettingsTestSshHost: return settingsSshTest_;
        case Hit::SettingsTrustSshHost: return settingsSshTrust_;
        case Hit::SettingsForgetSshHost: return settingsSshForget_;
        case Hit::SettingsNewProvider: return settingsNewProvider_;
        case Hit::SettingsDeleteProvider: return settingsDeleteProvider_;
        case Hit::SettingsFetchModelList: return settingsModelFetch_;
        case Hit::SettingsUseModel: return settingsUseModel_;
        case Hit::SettingsApprovalStrict: return settingsToolModeStrict_;
        case Hit::SettingsApprovalStandard: return settingsToolModeStandard_;
        case Hit::SettingsApprovalFull: return settingsToolModeFull_;
        case Hit::SettingsApprovalCustom: return settingsToolModeCustom_;
        case Hit::SettingsToolNew: return settingsToolNew_;
        case Hit::SettingsToolDelete: return settingsToolDelete_;
        case Hit::SettingsToolSave: return settingsToolSave_;
        case Hit::SettingsToolPreview: return settingsToolPreview_;
        case Hit::SettingsFetchModels: return settingsFetchModels_;
        case Hit::SettingsOverlay: return settingsCard_;
        case Hit::ApprovalAllow: return approvalAllow_;
        case Hit::ApprovalSession: return approvalSession_;
        case Hit::ApprovalDeny: return approvalDeny_;
        case Hit::ApprovalOverlay: return approvalCard_;
        case Hit::Remember: return closeCheck_;
        case Hit::CloseCancel: return closeCancel_;
        case Hit::CloseTray: return closeTray_;
        case Hit::CloseExit: return closeExit_;
        case Hit::Overlay: return closeCard_;
        case Hit::Tab0: return tabs_[0];
        case Hit::Tab1: return tabs_[1];
        case Hit::Tab2: return tabs_[2];
        case Hit::Tab3: return tabs_[3];
        case Hit::Tab4: return tabs_[4];
        case Hit::Tab5: return tabs_[5];
        case Hit::Tab6: return tabs_[6];
        case Hit::Tab7: return tabs_[7];
        case Hit::Tab8: return tabs_[8];
        case Hit::Tab9: return tabs_[9];
        case Hit::TodoStart: return todoStart_;
        case Hit::TodoClear: return todoClear_;
        case Hit::TodoOpenTemp: return todoOpenTemp_;
        case Hit::SubagentNew: return subagentNew_;
        case Hit::SubagentCancel: return subagentCancel_;
        case Hit::SubagentClear: return subagentClear_;
        default: return RECT{};
    }
}

void AppWindow::invalidateHit(Hit hit) {
    if (hit == Hit::SessionRow || hit == Hit::PersonaRow) {
        ::InvalidateRect(hwnd_, &sidebar_, FALSE);
        return;
    }
    RECT r = hitRect(hit);
    if (empty(r)) return;
    ::InflateRect(&r, S(4), S(4));
    ::InvalidateRect(hwnd_, &r, FALSE);
}

void AppWindow::activate(Hit hit) {
    switch (hit) {
        case Hit::SidebarScrollbar:
        case Hit::PersonaRow:
        case Hit::WorkspaceRow:
        case Hit::RemoteDetails:
            return;
        case Hit::SidebarRail:
            toggleSidebar();
            return;
        case Hit::InspectorRail:
            toggleInspector();
            return;
        case Hit::SidebarToggle:
            toggleSidebar();
            return;
        case Hit::InspectorToggle:
            toggleInspector();
            return;
        case Hit::SidebarSplitter:
        case Hit::InspectorSplitter:
            return;
        case Hit::Compact:
            compactSessionAt(activeSession_);
            return;
        case Hit::UndoEdit:
            undoLastEdit();
            return;
        case Hit::NewChat:
            startNewChat();
            return;
        case Hit::WorkspaceAdd: {
            std::wstring folder;
            if (platform::pickFolder(hwnd_, core::toWide(activeWorkspacePath()), folder)) {
                addWorkspace(folder);
            }
            return;
        }
        case Hit::WindowMin:
            ::ShowWindow(hwnd_, SW_MINIMIZE);
            return;
        case Hit::WindowMax:
            toggleMaximize();
            return;
        case Hit::WindowClose:
            ::PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            return;
        case Hit::Settings:
        case Hit::Connect:
            openSettings();
            return;
        case Hit::ComposerMode:
            showChatModeMenu();
            return;
        case Hit::ComposerApproval:
            showApprovalMenu();
            return;
        case Hit::Attach: {
            if (pendingImages_.size() >= 4) {
                showToast(L"最多添加 4 张图");
                return;
            }
            std::vector<std::wstring> paths;
            if (!platform::pickImages(hwnd_, paths)) return;
            for (const auto& path : paths) {
                if (pendingImages_.size() >= 4) break;
                const std::string data = imageDataUrl(path);
                if (data.empty()) {
                    showToast(L"无法读取图片或超过 10MB");
                    continue;
                }
                pendingImages_.push_back(data);
                pendingImageBytes_.push_back(decodeImageDataUrl(data));
                pendingImageKeys_.push_back(imageKey(data));
            }
            layout();
            layoutControls();
            showToast(L"已添加 " + std::to_wstring(pendingImages_.size()) + L" 张图");
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        case Hit::Send:
            if (turnActive_) {
                stopCurrent();
            } else {
                sendCurrent();
            }
            return;
        case Hit::SshMode:
            toggleSshMode();
            return;
        case Hit::SshTerminal:
            openTerminal();
            return;
        case Hit::TerminalHost:
            showTerminalHostMenu();
            return;
        case Hit::TerminalFullscreen:
            toggleTerminalFullscreen();
            return;
        case Hit::TerminalClose:
            closeTerminal();
            return;
        case Hit::SshRun:
            runSshCommand();
            return;
        case Hit::SshStop:
            stopSshCommand();
            return;
        case Hit::SshClear:
            clearSshOutput();
            return;
        case Hit::SftpRefresh:
            loadSftpList();
            return;
        case Hit::SftpFollow:
            followTerminalDirectory();
            return;
        case Hit::SftpUp: {
            std::string path = sftpCurrentPath();
            while (path.size() > 1 && path.back() == '/') path.pop_back();
            const size_t slash = path.find_last_of('/');
            path = slash == std::string::npos ? "." : (slash == 0 ? "/" : path.substr(0, slash));
            if (edSftpPath_ != nullptr) {
                ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
            }
            loadSftpList();
            return;
        }
        case Hit::SftpUpload:
            uploadSftpFile();
            return;
        case Hit::SftpDownload:
            downloadSftpFile();
            return;
        case Hit::SftpDelete:
            deleteSftpEntry();
            return;
        case Hit::SftpMkdir:
            newSftpFolder();
            return;
        case Hit::SftpRename:
            renameSftpEntry();
            return;
        case Hit::RemoteMore:
            showSftpMoreMenu(POINT{(btnSftpMore_.left + btnSftpMore_.right) / 2,
                                   (btnSftpMore_.top + btnSftpMore_.bottom) / 2});
            return;
        case Hit::RemoteForward:
            showPortForwardMenu();
            return;
        case Hit::RemoteBack:
            collapseRemoteWorkspace();
            return;
        case Hit::RemoteFullscreen:
            toggleRemoteFullscreen();
            return;
        case Hit::RemoteClose:
            closeRemoteWorkspace();
            return;
        case Hit::RemoteTabTerminal:
            setRemoteTab(RemoteTab::Terminal);
            return;
        case Hit::RemoteTabFiles:
            setRemoteTab(RemoteTab::Files);
            return;
        case Hit::RemoteTabExecution:
            setRemoteTab(RemoteTab::Execution);
            return;
        case Hit::RemoteConsoleFollow:
            if (SessionRuntime* runtime = activeRuntime()) {
                runtime->remoteConsoleFollow = true;
                if (runtime->remoteConsole) runtime->remoteConsole->scrollToBottom();
            }
            ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
            return;
        case Hit::RemoteConsoleScrollbar:
            return;
        case Hit::RemoteConsoleClear:
            if (SessionRuntime* runtime = activeRuntime()) {
                if (runtime->remoteConsole) runtime->remoteConsole->reset();
                runtime->remoteToolBytes.clear();
                runtime->remoteToolProgress.clear();
                runtime->remoteStreamedTools.clear();
                runtime->remoteConsoleFollow = true;
                runtime->remoteConsoleLastCr = false;
                runtime->remoteConsoleHasOutput = false;
            }
            ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
            return;
        case Hit::MemoryEdit:
            openSettings();
            setSettingsTab(5);
            setFocusItem(FocusItem{Hit::None, -1, edMemory_});
            return;
        case Hit::Tab0:
        case Hit::Tab1:
        case Hit::Tab2:
        case Hit::Tab3:
        case Hit::Tab4:
        case Hit::Tab5:
        case Hit::Tab6:
        case Hit::Tab7:
        case Hit::Tab8:
        case Hit::Tab9:
            if (hit == Hit::Tab6) {
                activateSshTab();
                ::RedrawWindow(hwnd_, &inspector_, nullptr,
                               RDW_INVALIDATE | RDW_ALLCHILDREN);
                return;
            }
            if (activeTab_ == Hit::Tab6) blurTerminal();
            activeTab_ = hit;
            hot_ = Hit::None;
            updateChildVisibility();
            layoutControls();
            if (hit == Hit::Tab7) loadSftpList(false);
            ::RedrawWindow(hwnd_, &inspector_, nullptr,
                           RDW_INVALIDATE | RDW_ALLCHILDREN);
            return;
        case Hit::TodoStart:
            startPlanExecution();
            return;
        case Hit::TodoClear:
            clearTodos();
            return;
        case Hit::TodoOpenTemp:
            openScratchDirectory();
            return;
        case Hit::TodoRow: {
            POINT point = mousePoint_;
            for (const auto& row : todoRowHits_) {
                if (inRect(row.rect, point)) {
                    toggleTodoItem(row.index);
                    break;
                }
            }
            return;
        }
        case Hit::SubagentNew:
            createSubagentResearch();
            return;
        case Hit::SubagentCancel:
            cancelSelectedSubagent();
            return;
        case Hit::SubagentClear:
            clearSubagents();
            return;
        case Hit::SubagentRow: {
            POINT point = mousePoint_;
            for (const auto& row : subagentRowHits_) {
                if (inRect(row.rect, point)) {
                    selectSubagent(row.id);
                    break;
                }
            }
            return;
        }
        case Hit::SettingsSave:
            saveCurrentSettingsTab();
            return;
        case Hit::SettingsTab0:
            setSettingsTab(0);
            return;
        case Hit::SettingsTab1:
            setSettingsTab(1);
            return;
        case Hit::SettingsTab2:
            setSettingsTab(2);
            return;
        case Hit::SettingsTab3:
            setSettingsTab(3);
            return;
        case Hit::SettingsTab4:
            setSettingsTab(4);
            return;
        case Hit::SettingsTab5:
            setSettingsTab(5);
            return;
        case Hit::SettingsTab6:
            setSettingsTab(6);
            return;
        case Hit::SettingsTab7:
            setSettingsTab(7);
            return;
        case Hit::SettingsTab8:
            setSettingsTab(8);
            return;
        case Hit::SettingsTab9:
            setSettingsTab(9);
            return;
        case Hit::SettingsTab10:
            setSettingsTab(10);
            return;
        case Hit::SettingsSubagentSave:
            if (subagentJsonView_) {
                saveSubagentSettingsEditor();
            } else {
                saveSubagentVisualSettings();
            }
            return;
        case Hit::SettingsSubagentEnable:
            enableRecommendedSubagents();
            return;
        case Hit::SettingsSubagentReload:
            reloadSubagentSettings();
            return;
        case Hit::SettingsSubagentJsonToggle:
            toggleSubagentJsonView();
            return;
        case Hit::SettingsSubagentProfileNew:
            saveSubagentProfileDraft();
            subagentDraft_.profiles.push_back(domain::defaultSubagentConfig().profiles[0]);
            subagentDraft_.profiles.back().id =
                "custom_" + std::to_string(static_cast<int>(subagentDraft_.profiles.size()));
            subagentDraft_.profiles.back().name = "自定义 Profile";
            subagentDraft_.profiles.back().enabled = false;
            subagentProfileIndex_ =
                static_cast<int>(subagentDraft_.profiles.size()) - 1;
            refreshSubagentProfileList();
            loadSubagentProfileEditor();
            return;
        case Hit::SettingsSubagentProfileDelete:
            saveSubagentProfileDraft();
            if (subagentProfileIndex_ >= 0 &&
                subagentProfileIndex_ <
                    static_cast<int>(subagentDraft_.profiles.size())) {
                subagentDraft_.profiles.erase(subagentDraft_.profiles.begin() +
                                               subagentProfileIndex_);
                subagentProfileIndex_ = std::clamp(
                    subagentProfileIndex_, 0,
                    std::max(0, static_cast<int>(subagentDraft_.profiles.size()) - 1));
                refreshSubagentProfileList();
                loadSubagentProfileEditor();
            }
            return;
        case Hit::SettingsSubagentProfileTools:
            pickSubagentProfileTools();
            return;
        case Hit::SettingsMcpNew:
            if (mcpToolsView_) return;
            createMcpServer();
            return;
        case Hit::SettingsMcpDelete:
            if (mcpToolsView_) return;
            deleteMcpServer();
            return;
        case Hit::SettingsMcpTest:
            testMcpServer();
            return;
        case Hit::SettingsMcpReload:
            startMcpReload();
            return;
        case Hit::SettingsMcpViewConfig:
            mcpToolsView_ = false;
            updateChildVisibility();
            layoutControls();
            ::RedrawWindow(hwnd_, &settingsCard_, nullptr,
                           RDW_INVALIDATE | RDW_ALLCHILDREN);
            return;
        case Hit::SettingsMcpViewTools:
            storeMcpEditor();
            mcpToolsView_ = true;
            refreshMcpTools();
            updateChildVisibility();
            layoutControls();
            ::RedrawWindow(hwnd_, &settingsCard_, nullptr,
                           RDW_INVALIDATE | RDW_ALLCHILDREN);
            return;
        case Hit::SettingsMcpBrowseCwd: {
            std::wstring folder;
            if (platform::pickFolder(hwnd_, core::toWide(activeWorkspacePath()), folder) &&
                edMcpCwd_ != nullptr) {
                ::SetWindowTextW(edMcpCwd_, folder.c_str());
            }
            return;
        }
        case Hit::SettingsNewPersona:
            createPersonaFromMenu();
            return;
        case Hit::SettingsDeletePersona:
            deleteActivePersona();
            return;
        case Hit::SettingsResetPersona:
            resetDefaultPersona();
            return;
        case Hit::SettingsPersonaColorPick:
            pickPersonaColor();
            return;
        case Hit::SettingsPersonaPlanToolsPick:
            pickPersonaCapability(4);
            return;
        case Hit::SettingsPersonaToolsPick:
            pickPersonaCapability(1);
            return;
        case Hit::SettingsPersonaSkillsPick:
            pickPersonaCapability(2);
            return;
        case Hit::SettingsPersonaMcpPick:
            pickPersonaCapability(3);
            return;
        case Hit::SettingsNewSchedule:
            createScheduleTask();
            return;
        case Hit::SettingsScheduleDelete:
            deleteSelectedScheduleTask();
            return;
        case Hit::SettingsScheduleSave:
            saveScheduleEditor();
            return;
        case Hit::SettingsScheduleRun:
            runSelectedScheduleTask();
            return;
        case Hit::SettingsScheduleTools:
            pickScheduleTools();
            return;
        case Hit::SettingsScheduleJson:
            if (!scheduleJsonView_) storeScheduleEditor();
            scheduleJsonView_ = !scheduleJsonView_;
            if (scheduleJsonView_) {
                if (edSchedule_ != nullptr && scheduleService_ != nullptr) {
                    std::ifstream input(std::filesystem::path(scheduleService_->path()),
                                        std::ios::binary);
                    std::wstring text;
                    if (input) {
                        std::ostringstream buffer;
                        buffer << input.rdbuf();
                        text = core::toWide(buffer.str());
                    }
                    if (text.empty()) text = kScheduleTemplate;
                    ::SetWindowTextW(edSchedule_, text.c_str());
                }
            } else {
                refreshScheduleList();
            }
            layout();
            updateChildVisibility();
            layoutControls();
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        case Hit::SettingsNewSshHost:
            createSshHost();
            return;
        case Hit::SettingsDeleteSshHost:
            deleteSshHost();
            return;
        case Hit::SettingsBrowseSshKey:
            if (edSshKeyPath_ != nullptr) {
                std::wstring file;
                if (platform::pickFile(hwnd_, file)) {
                    ::SetWindowTextW(edSshKeyPath_, file.c_str());
                }
            }
            return;
        case Hit::SettingsTestSshHost:
            testSshHost();
            return;
        case Hit::SettingsTrustSshHost:
            trustSshHost();
            return;
        case Hit::SettingsForgetSshHost:
            forgetSshHost();
            return;
        case Hit::SettingsToolPreview:
            toggleToolView();
            return;
        case Hit::SettingsApprovalStrict:
            setApprovalModeDraft(domain::ApprovalMode::Strict);
            return;
        case Hit::SettingsApprovalStandard:
            setApprovalModeDraft(domain::ApprovalMode::Standard);
            return;
        case Hit::SettingsApprovalFull:
            setApprovalModeDraft(domain::ApprovalMode::FullAccess);
            return;
        case Hit::SettingsApprovalCustom:
            setApprovalModeDraft(domain::ApprovalMode::Custom);
            return;
        case Hit::SettingsToolNew:
            createPluginTool();
            return;
        case Hit::SettingsToolDelete:
            deletePluginTool();
            return;
        case Hit::SettingsToolSave:
            savePluginTool();
            return;
        case Hit::SettingsNewProvider:
            createProvider();
            return;
        case Hit::SettingsDeleteProvider:
            deleteProvider();
            return;
        case Hit::SettingsFetchModelList:
            fetchModels(true);
            return;
        case Hit::SettingsUseModel:
            if (modelEditIndex_ < 0 ||
                modelEditIndex_ >= static_cast<int>(modelCandidates_.size())) {
                showToast(L"请先选择一个模");
                return;
            }
            applyModelCandidateFields();
            modelCandidates_[static_cast<size_t>(modelEditIndex_)].checked = true;
            modelUpdating_ = true;
            ::SendMessageW(listModels_, LB_SETSEL, TRUE,
                           static_cast<WPARAM>(modelEditIndex_));
            modelUpdating_ = false;
            settings_.connection.model =
                modelCandidates_[static_cast<size_t>(modelEditIndex_)].id;
            if (edModel_ != nullptr) {
                ::SetWindowTextW(edModel_,
                                 core::toWide(settings_.connection.model).c_str());
            }
            refreshContextFieldFromModel();
            if (const int providerIndex = activeProviderIndex(); providerIndex >= 0) {
                settings_.providers[static_cast<size_t>(providerIndex)].model =
                    settings_.connection.model;
            }
            storeModelCandidatesToActiveProvider();
            controller_->saveSettings(settings_);
            applyProviderModelOverrides();
            updateContextUsage();
            showToast(L"当前模型" + core::toWide(settings_.connection.model));
            return;
        case Hit::SettingsFetchModels:
            fetchModels();
            return;
        case Hit::ApprovalAllow:
            respondApproval(app::ApprovalDecision::AllowOnce);
            return;
        case Hit::ApprovalSession:
            respondApproval(app::ApprovalDecision::AllowSession);
            return;
        case Hit::ApprovalDeny:
            respondApproval(app::ApprovalDecision::Deny);
            return;
        case Hit::ApprovalOverlay:
            return;
        case Hit::SettingsOverlay:
            return;
        case Hit::SettingsCancel:
        case Hit::SettingsClose:
            closeSettings();
            return;
        case Hit::Remember:
            closeRemember_ = !closeRemember_;
            invalidateHit(Hit::Remember);
            return;
        case Hit::CloseCancel:
        case Hit::Overlay:
            closePrompt_ = false;
            updateChildVisibility();
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        case Hit::CloseTray:
            if (closeRemember_) settings_.closeBehavior = storage::CloseBehavior::Tray;
            closePrompt_ = false;
            saveWindowState();
            controller_->saveSettings(settings_);
            minimizeToTray();
            return;
        case Hit::CloseExit:
            if (closeRemember_) settings_.closeBehavior = storage::CloseBehavior::Exit;
            closePrompt_ = false;
            saveWindowState();
            controller_->saveSettings(settings_);
            exitApp();
            return;
        case Hit::None:
        case Hit::SessionRow:
            return;
    }
}

void AppWindow::toggleMaximize() {
    ::ShowWindow(hwnd_, ::IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
    hot_ = Hit::None;
    ::InvalidateRect(hwnd_, &topbar_, FALSE);
}

void AppWindow::updateCursor(POINT point) {
    if (terminalFullscreen_) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_ARROW));
        return;
    }
    if (settingsOpen_ && settingsTab_ == 9) {
        for (const RECT& card : settingsThemeCards_) {
            if (inRect(card, point)) {
                ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
                return;
            }
        }
    }
    if (pendingImageRemoveAt(point) >= 0) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
        return;
    }
    if (!settingsOpen_ && !closePrompt_ && compactHitAt(point) != nullptr) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
        return;
    }
    if (!settingsOpen_ && !closePrompt_ && thinkingHitAt(point) != nullptr) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
        return;
    }
    if (!settingsOpen_ && !closePrompt_ && toolCallHitAt(point) != nullptr) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
        return;
    }
    if (!settingsOpen_ && !closePrompt_ && markdownHitAt(point) != nullptr) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
        return;
    }
    const Hit hit = hitTest(point);
    if (hit == Hit::WindowMin || hit == Hit::WindowMax ||
        hit == Hit::WindowClose) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_ARROW));
        return;
    }
    if (hit == Hit::SidebarSplitter || hit == Hit::InspectorSplitter) {
        ::SetCursor(::LoadCursorW(nullptr, IDC_SIZEWE));
        return;
    }
    const bool interactive = hit != Hit::None && hit != Hit::Overlay &&
                             hit != Hit::SettingsOverlay;
    ::SetCursor(::LoadCursorW(nullptr, interactive ? IDC_HAND : IDC_ARROW));
}

std::vector<AppWindow::FocusItem> AppWindow::focusItems() const {
    std::vector<FocusItem> items;
    const auto addHit = [&](Hit hit) { items.push_back(FocusItem{hit, -1, nullptr}); };
    const auto addNative = [&](HWND native) {
        if (native != nullptr && ::IsWindowVisible(native)) {
            items.push_back(FocusItem{Hit::None, -1, native});
        }
    };

    if (approvalOpen_) {
        addHit(Hit::ApprovalAllow);
        addHit(Hit::ApprovalSession);
        addHit(Hit::ApprovalDeny);
        return items;
    }
    if (closePrompt_) {
        addHit(Hit::Remember);
        addHit(Hit::CloseCancel);
        addHit(Hit::CloseTray);
        addHit(Hit::CloseExit);
        return items;
    }
    if (settingsOpen_) {
        addHit(Hit::SettingsTab0);
        addHit(Hit::SettingsTab1);
        addHit(Hit::SettingsTab2);
        addHit(Hit::SettingsTab3);
        addHit(Hit::SettingsTab4);
        addHit(Hit::SettingsTab5);
        addHit(Hit::SettingsTab6);
        addHit(Hit::SettingsTab7);
        addHit(Hit::SettingsTab8);
        addHit(Hit::SettingsTab9);
        addHit(Hit::SettingsTab10);
        if (settingsTab_ == 10) {
            addNative(edSubagentJson_);
            addNative(listSubagentProfiles_);
            addNative(chkSubagentAuto_);
            addNative(chkSubagentHttp_);
            addNative(chkSubagentSsh_);
            addNative(chkSubagentApprove_);
            addNative(chkSubagentWait_);
            addNative(chkSubagentPersist_);
            addNative(chkSubagentProfileEnabled_);
            addNative(chkSubagentProfileAuto_);
            addNative(chkSubagentProfileMenu_);
            addNative(edSubagentMaxConcurrent_);
            addNative(edSubagentQueue_);
            addNative(edSubagentTimeout_);
            addNative(edSubagentMaxSteps_);
            addNative(edSubagentMaxFanout_);
            addNative(comboSubagentContext_);
            addNative(edSubagentProfileName_);
            addNative(edSubagentProfileModel_);
            addNative(edSubagentProfileTimeout_);
            addNative(edSubagentProfileSteps_);
            addNative(edSubagentProfilePrompt_);
            addHit(Hit::SettingsSubagentSave);
            addHit(Hit::SettingsSubagentEnable);
            addHit(Hit::SettingsSubagentReload);
            addHit(Hit::SettingsSubagentJsonToggle);
            addHit(Hit::SettingsSubagentProfileNew);
            addHit(Hit::SettingsSubagentProfileDelete);
            addHit(Hit::SettingsSubagentProfileTools);
        }
        if (settingsTab_ == 4) {
            addHit(Hit::SettingsMcpViewConfig);
            addHit(Hit::SettingsMcpViewTools);
            if (!mcpToolsView_) {
                addHit(Hit::SettingsMcpNew);
                addHit(Hit::SettingsMcpDelete);
                addHit(Hit::SettingsMcpBrowseCwd);
            }
            addHit(Hit::SettingsMcpTest);
            addHit(Hit::SettingsMcpReload);
            addNative(listMcp_);
            addNative(listMcpTools_);
            addNative(edMcpToolDetail_);
            addNative(comboMcpEnabled_);
            addNative(comboMcpTransport_);
            addNative(edMcpName_);
            addNative(edMcpCommand_);
            addNative(edMcpArgs_);
            addNative(edMcpEnv_);
            addNative(edMcpHeaders_);
            addNative(edMcpCwd_);
            addNative(edMcpUrl_);
        } else if (settingsTab_ == 0) {
            addNative(comboPersona_);
            addHit(Hit::SettingsNewPersona);
            addHit(Hit::SettingsDeletePersona);
            addHit(Hit::SettingsResetPersona);
            addNative(edPersonaName_);
            addNative(edPersonaTagline_);
            addNative(edPersonaAvatar_);
            addNative(edPersonaColor_);
            addNative(edPersonaGreeting_);
            addNative(edPersonaPlanTools_);
            addNative(chkPersonaStream_);
            addNative(chkPersonaSubagents_);
            addNative(edPersonaTools_);
            addNative(edPersonaSkills_);
            addNative(edPersonaMcp_);
            addNative(edPersonaPrompt_);
            addNative(edPersonaRules_);
        } else if (settingsTab_ == 1) {
            addNative(comboProvider_);
            addNative(edProviderName_);
            addHit(Hit::SettingsNewProvider);
            addHit(Hit::SettingsDeleteProvider);
            addNative(edBase_);
            addNative(edModel_);
            addHit(Hit::SettingsFetchModelList);
            addHit(Hit::SettingsUseModel);
            addNative(comboFormat_);
            addNative(edKey_);
            addNative(comboReasoning_);
            addNative(edContext_);
            addNative(listModels_);
            addNative(edModelContext_);
            addNative(edModelMaxOutput_);
            addNative(comboModelReasoning_);
        } else if (settingsTab_ == 2) {
            addHit(Hit::SettingsApprovalStrict);
            addHit(Hit::SettingsApprovalStandard);
            addHit(Hit::SettingsApprovalFull);
            addHit(Hit::SettingsApprovalCustom);
            addNative(listTools_);
            addHit(Hit::SettingsToolNew);
            addHit(Hit::SettingsToolDelete);
            addHit(Hit::SettingsToolSave);
            addHit(Hit::SettingsToolPreview);
            if (toolJsonView_) {
                addNative(edToolPreview_);
            } else if (pluginToolIndex_ >= 0) {
                addNative(comboPluginMode_);
                addNative(edPluginName_);
                addNative(edPluginDescription_);
                addNative(edPluginTimeout_);
                addNative(edPluginWorkingDir_);
                addNative(edPluginParams_);
                const bool execMode =
                    comboPluginMode_ != nullptr &&
                    ::SendMessageW(comboPluginMode_, CB_GETCURSEL, 0, 0) == 0;
                if (execMode) {
                    addNative(edPluginExec_);
                } else {
                    addNative(edPluginCommand_);
                }
            } else {
                addNative(edToolList_);
            }
        } else if (settingsTab_ == 5) {
            addNative(edMemory_);
        } else if (settingsTab_ == 6) {
            addHit(Hit::SettingsNewSchedule);
            addHit(Hit::SettingsScheduleDelete);
            addHit(Hit::SettingsScheduleSave);
            addHit(Hit::SettingsScheduleRun);
            addHit(Hit::SettingsScheduleJson);
            if (scheduleJsonView_) {
                addNative(edSchedule_);
            } else {
                addNative(listSchedules_);
                addNative(edScheduleTitle_);
                addNative(edSchedulePrompt_);
                addNative(comboScheduleType_);
                addNative(edScheduleWhen_);
                addNative(edScheduleTools_);
                addHit(Hit::SettingsScheduleTools);
                addNative(comboScheduleApproval_);
            }
        } else if (settingsTab_ == 7) {
            addNative(comboSshHost_);
            addHit(Hit::SettingsNewSshHost);
            addHit(Hit::SettingsDeleteSshHost);
            addNative(edSshName_);
            addNative(edSshHost_);
            addNative(edSshPort_);
            addNative(edSshUser_);
                addNative(comboSSHAuth_);
                const bool sshKeyAuth =
                    comboSSHAuth_ != nullptr &&
                    static_cast<int>(::SendMessageW(comboSSHAuth_, CB_GETCURSEL, 0, 0)) == 2;
                if (sshKeyAuth) {
                    addNative(edSshKeyPath_);
                    addHit(Hit::SettingsBrowseSshKey);
                    addNative(edSshPassphrase_);
                } else {
                    addNative(edSshPassword_);
                }
                addNative(edSshJump_);
                addNative(chkSshAgent_);
                addNative(chkSshRemember_);
                addNative(comboSshStrict_);
            addHit(Hit::SettingsTestSshHost);
            addHit(Hit::SettingsTrustSshHost);
            addHit(Hit::SettingsForgetSshHost);
        } else if (settingsTab_ == 3) {
            addNative(edToolList_);
        } else if (settingsTab_ == 8) {
            addNative(edLog_);
        }
        addHit(Hit::SettingsCancel);
        addHit(Hit::SettingsClose);
        addHit(Hit::SettingsSave);
        return items;
    }

    if (sidebarCollapsed_) {
        addHit(Hit::SidebarRail);
    } else {
        addHit(Hit::NewChat);
        for (size_t i = 0; i < personaRows_.size(); ++i) {
            items.push_back(
                FocusItem{Hit::PersonaRow, static_cast<int>(i), nullptr});
        }
        for (size_t i = 0; i < sessionList_.size(); ++i) {
            if (!empty(sessionRowRect(static_cast<int>(i)))) {
                items.push_back(FocusItem{Hit::SessionRow, static_cast<int>(i), nullptr});
            }
        }
        addHit(Hit::Settings);
        addHit(Hit::SidebarToggle);
    }
    if (inspectorCollapsed_) {
        addHit(Hit::InspectorRail);
    } else {
        for (int slot = 0; slot < kInspectorTabSlots; ++slot) {
            const int i = inspectorTabForSlot(slot);
            addHit(static_cast<Hit>(static_cast<int>(Hit::Tab0) + i));
        }
        addHit(Hit::InspectorToggle);
        if (activeTab_ == Hit::Tab6) {
            if (terminalOpen_) {
                addHit(Hit::TerminalHost);
                addHit(Hit::TerminalFullscreen);
                addHit(Hit::TerminalClose);
            }
        } else if (activeTab_ == Hit::Tab7) {
            addNative(comboSftpHost_);
            addNative(edSftpPath_);
            addNative(listSftp_);
            addHit(Hit::SftpRefresh);
            addHit(Hit::SftpUp);
            addHit(Hit::SftpUpload);
            addHit(Hit::SftpDownload);
            addHit(Hit::SftpDelete);
            addHit(Hit::SftpMkdir);
            addHit(Hit::SftpRename);
        } else if (activeTab_ == Hit::Tab8) {
            addHit(Hit::TodoStart);
            addHit(Hit::TodoClear);
            addHit(Hit::TodoOpenTemp);
            for (const auto& row : todoRowHits_) {
                items.push_back(FocusItem{Hit::TodoRow, row.index, nullptr});
            }
        } else if (activeTab_ == Hit::Tab9) {
            addHit(Hit::SubagentNew);
            addHit(Hit::SubagentCancel);
            addHit(Hit::SubagentClear);
            if (!subagentRowHits_.empty()) {
                items.push_back(FocusItem{Hit::SubagentRow, -1, nullptr});
            }
        } else {
            if (activeTab_ == Hit::Tab4) addHit(Hit::MemoryEdit);
        }
    }
    if (!empty(btnCompact_) && messages_.size() >= 2 && !turnActive_ &&
        !streaming_ && !compacting_) {
        addHit(Hit::Compact);
    }
    addHit(Hit::ComposerMode);
    addHit(Hit::ComposerApproval);
    addHit(Hit::Attach);
    addNative(edComposer_);
    addHit(Hit::Send);
    return items;
}

void AppWindow::setFocusItem(const FocusItem& item) {
    invalidateFocus();
    if (item.native != nullptr) {
        focusHit_ = Hit::None;
        focusSession_ = -1;
        ::SetFocus(item.native);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    focusHit_ = item.hit;
    focusSession_ = item.session;
    ::SetFocus(hwnd_);
    invalidateFocus();
}

void AppWindow::moveFocus(bool backward, HWND from) {
    const std::vector<FocusItem> items = focusItems();
    if (items.empty()) {
        focusHit_ = Hit::None;
        focusSession_ = -1;
        ::SetFocus(hwnd_);
        return;
    }

    int current = -1;
    HWND native = from != nullptr ? from : ::GetFocus();
    for (size_t i = 0; i < items.size(); ++i) {
        if (native != nullptr && native != hwnd_ && items[i].native == native) {
            current = static_cast<int>(i);
            break;
        }
        if ((native == nullptr || native == hwnd_) && items[i].native == nullptr &&
            items[i].hit == focusHit_ && items[i].session == focusSession_) {
            current = static_cast<int>(i);
            break;
        }
    }

    int next = 0;
    if (current < 0) {
        next = backward ? static_cast<int>(items.size()) - 1 : 0;
    } else if (backward) {
        next = (current + static_cast<int>(items.size()) - 1) %
               static_cast<int>(items.size());
    } else {
        next = (current + 1) % static_cast<int>(items.size());
    }
    setFocusItem(items[static_cast<size_t>(next)]);
}

void AppWindow::activateFocused() {
    if (focusHit_ == Hit::PersonaRow && focusSession_ >= 0) {
        switchPersona(focusSession_);
        return;
    }
    if (focusSession_ >= 0) {
        openSession(focusSession_);
        return;
    }
    if (focusHit_ != Hit::None) {
        activate(focusHit_);
        return;
    }
}

void AppWindow::invalidateFocus() {
    RECT rect{};
    if (focusHit_ == Hit::PersonaRow && focusSession_ >= 0 &&
        focusSession_ < static_cast<int>(personaRows_.size())) {
        rect = personaRows_[static_cast<size_t>(focusSession_)];
    } else if (focusHit_ == Hit::SessionRow && focusSession_ >= 0) {
        rect = sessionRowRect(focusSession_);
    } else if (focusHit_ != Hit::None) {
        rect = hitRect(focusHit_);
    }
    if (empty(rect)) return;
    ::InflateRect(&rect, S(6), S(6));
    ::InvalidateRect(hwnd_, &rect, FALSE);
}

void AppWindow::paintFocusRing() {
    if (imageViewerOpen_ || terminalFullscreen_ || remoteFullscreen_ ||
        ::GetFocus() != hwnd_) {
        return;
    }
    RECT rect{};
    if (focusHit_ == Hit::PersonaRow && focusSession_ >= 0 &&
        focusSession_ < static_cast<int>(personaRows_.size())) {
        rect = personaRows_[static_cast<size_t>(focusSession_)];
    } else if (focusHit_ == Hit::SessionRow && focusSession_ >= 0) {
        rect = sessionRowRect(focusSession_);
    } else if (focusHit_ != Hit::None) {
        rect = hitRect(focusHit_);
    }
    if (empty(rect)) return;

    ::InflateRect(&rect, S(2), S(2));
    const float radius = static_cast<float>(S(9));
    renderer_.strokeRound(rectF(rect), radius, theme_.focusRing, 4.0f);
    renderer_.strokeRound(rectF(rect), radius, theme_.accent, 2.0f);
}

void AppWindow::applyTheme() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    highContrast_ =
        ::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) != FALSE &&
        (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    if (!highContrast_) {
        std::string id = settings_.themeId;
        if (settingsOpen_ && !themeDraftId_.empty()) id = themeDraftId_;
        const ThemeDefinition* definition = findTheme(id);
        if (definition == nullptr) definition = &defaultTheme();
        theme_ = definition->colors;
    } else {
        theme_ = Theme{};
        theme_.dark = true;
        const auto systemColor = [](int index) {
            const COLORREF value = ::GetSysColor(index);
            return rgb(GetRValue(value), GetGValue(value), GetBValue(value));
        };
        theme_.bg = systemColor(COLOR_WINDOW);
        theme_.surface = systemColor(COLOR_WINDOW);
        theme_.surfaceAlt = systemColor(COLOR_BTNFACE);
        theme_.input = systemColor(COLOR_WINDOW);
        theme_.border = systemColor(COLOR_BTNSHADOW);
        theme_.borderStrong = systemColor(COLOR_WINDOWTEXT);
        theme_.text = systemColor(COLOR_WINDOWTEXT);
        theme_.subtext = systemColor(COLOR_GRAYTEXT);
        theme_.faint = systemColor(COLOR_GRAYTEXT);
        theme_.accent = systemColor(COLOR_HIGHLIGHT);
        theme_.accentHover = systemColor(COLOR_HIGHLIGHT);
        theme_.accentSoft = systemColor(COLOR_BTNFACE);
        theme_.onAccent = systemColor(COLOR_HIGHLIGHTTEXT);
        theme_.hover = systemColor(COLOR_BTNFACE);
        theme_.danger = systemColor(COLOR_HIGHLIGHT);
        theme_.dangerHover = systemColor(COLOR_HIGHLIGHT);
        theme_.dangerSoft = systemColor(COLOR_BTNFACE);
        theme_.dangerBorder = systemColor(COLOR_BTNSHADOW);
        theme_.success = systemColor(COLOR_HIGHLIGHT);
        theme_.warning = systemColor(COLOR_HIGHLIGHT);
        theme_.overlay = D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f);
        theme_.toast = systemColor(COLOR_WINDOWTEXT);
        theme_.codeBg = systemColor(COLOR_WINDOW);
        theme_.codeBorder = systemColor(COLOR_BTNSHADOW);
        theme_.codeKeyword = systemColor(COLOR_HIGHLIGHT);
        theme_.codeString = systemColor(COLOR_WINDOWTEXT);
        theme_.codeComment = systemColor(COLOR_GRAYTEXT);
        theme_.codeNumber = systemColor(COLOR_WINDOWTEXT);
        theme_.link = systemColor(COLOR_HIGHLIGHT);
        theme_.linkVisited = systemColor(COLOR_HIGHLIGHT);
        theme_.focusRing = systemColor(COLOR_WINDOW);
        theme_.windowCloseHover = systemColor(COLOR_HIGHLIGHT);
        theme_.windowCloseText = systemColor(COLOR_HIGHLIGHTTEXT);
        const auto pack = [](const D2D1_COLOR_F& color) {
            const auto channel = [](float value) {
                return static_cast<uint32_t>(
                    std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
            };
            return (channel(color.r) << 16) | (channel(color.g) << 8) |
                   channel(color.b);
        };
        theme_.terminal.fg = pack(theme_.text);
        theme_.terminal.bg = pack(theme_.bg);
        theme_.terminal.cursor = pack(theme_.accent);
        theme_.terminal.ansi.fill(pack(theme_.text));
        theme_.terminal.ansi[1] = pack(theme_.danger);
        theme_.terminal.ansi[4] = pack(theme_.accent);
        theme_.terminal.ansi[9] = pack(theme_.danger);
        theme_.terminal.ansi[12] = pack(theme_.accent);
    }
    if (terminal_ != nullptr) terminal_->setPalette(theme_.terminal);
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        if (runtime->remoteConsole) runtime->remoteConsole->setPalette(theme_.terminal);
    }
    if (editBrush_ != nullptr) {
        ::DeleteObject(editBrush_);
        editBrush_ = ::CreateSolidBrush(colorRef(theme_.input));
    }
    if (listBrush_ != nullptr) {
        ::DeleteObject(listBrush_);
        listBrush_ = ::CreateSolidBrush(colorRef(theme_.surfaceAlt));
    }
    if (surfaceBrush_ != nullptr) {
        ::DeleteObject(surfaceBrush_);
        surfaceBrush_ = ::CreateSolidBrush(colorRef(theme_.surface));
    }
    codeHighlightCache_.clear();
    if (hwnd_ != nullptr) {
        platform::applyWin11Chrome(hwnd_, theme_.dark);
        ::RedrawWindow(hwnd_, nullptr, nullptr,
                       RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
    }
}

void AppWindow::applyThemeById(const std::string& id) {
    themeDraftId_ = id;
    applyTheme();
}

bool AppWindow::themeIsDark() const { return theme_.dark; }

void AppWindow::ensureSessionPulseTimer() {
    if (sessionPulseTimer_ == 0) {
        sessionPulseTimer_ =
            ::SetTimer(hwnd_, kSessionPulseTimerId, kSessionPulseMs, nullptr);
    }
}

void AppWindow::stopSessionPulseTimerIfIdle() {
    if (anyRuntimeBusy() || approvalOpen_) return;
    if (sessionPulseTimer_ != 0) {
        ::KillTimer(hwnd_, kSessionPulseTimerId);
        sessionPulseTimer_ = 0;
    }
}

void AppWindow::updateSidebarScrollbar() {
    sidebarScrollbar_ = RECT{};
    sidebarScrollbarThumb_ = RECT{};
    if (sidebarCollapsed_ || sidebarMaxScroll_ <= 0) return;
    const int top = btnNewChat_.bottom + S(6);
    const int bottom = btnSettings_.top - S(6);
    if (bottom <= top + S(20)) return;
    sidebarScrollbar_ =
        R(sidebar_.right - S(7), top, sidebar_.right - S(2), bottom);
    const int trackHeight = bottom - top;
    int thumbHeight = static_cast<int>(
        static_cast<int64_t>(trackHeight) * trackHeight /
        (trackHeight + sidebarMaxScroll_));
    thumbHeight = std::clamp(thumbHeight, S(28), trackHeight);
    const int travel = trackHeight - thumbHeight;
    const int offset = sidebarMaxScroll_ > 0
                           ? static_cast<int>(static_cast<int64_t>(travel) *
                                              sidebarScrollY_ / sidebarMaxScroll_)
                           : 0;
    sidebarScrollbarThumb_ =
        R(sidebarScrollbar_.left, top + offset, sidebarScrollbar_.right,
          top + offset + thumbHeight);
}

void AppWindow::dragSidebarScrollbar(POINT point) {
    if (sidebarMaxScroll_ <= 0 || empty(sidebarScrollbar_)) return;
    const int trackTop = sidebarScrollbar_.top;
    const int trackHeight = sidebarScrollbar_.bottom - trackTop;
    const int thumbHeight = sidebarScrollbarThumb_.bottom - sidebarScrollbarThumb_.top;
    const int travel = std::max(1, trackHeight - thumbHeight);
    const int thumbTop =
        std::clamp(static_cast<int>(point.y) - sidebarScrollbarDragOffset_, trackTop,
                   trackTop + travel);
    sidebarScrollY_ = static_cast<int>(
        static_cast<int64_t>(thumbTop - trackTop) * sidebarMaxScroll_ / travel);
    layout();
    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
}

std::string AppWindow::workspaceCollapseKey(const std::string& personaId,
                                            const std::string& workspaceId) const {
    return personaId + "|" + workspaceId;
}

void AppWindow::persistCollapsedWorkspaces() {
    settings_.collapsedWorkspaces.assign(collapsedWorkspaces_.begin(),
                                         collapsedWorkspaces_.end());
    controller_->saveSettings(settings_);
}

void AppWindow::persistCollapsedPersonas() {
    settings_.collapsedPersonas.assign(collapsedPersonas_.begin(),
                                       collapsedPersonas_.end());
    controller_->saveSettings(settings_);
}

std::wstring AppWindow::sidebarSearchText() const {
    if (edSidebarSearch_ == nullptr) return {};
    const int length = ::GetWindowTextLengthW(edSidebarSearch_);
    if (length <= 0) return {};
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edSidebarSearch_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    return trimWhitespace(text);
}

int AppWindow::personaIndexAt(POINT point) const {
    for (size_t i = 0; i < personaRows_.size(); ++i) {
        const RECT& row = personaRows_[i];
        if (row.bottom <= btnNewChat_.bottom + S(6) ||
            row.top >= btnSettings_.top - S(6)) {
            continue;
        }
        if (inRect(row, point)) return static_cast<int>(i);
    }
    return -1;
}

domain::Persona* AppWindow::activePersona() {
    return controller_ == nullptr ? nullptr : controller_->activePersona();
}

const domain::Persona* AppWindow::activePersona() const {
    return controller_ == nullptr ? nullptr : controller_->activePersona();
}

const std::vector<domain::Workspace>& AppWindow::activeWorkspaces() const {
    static const std::vector<domain::Workspace> empty;
    const domain::Persona* persona = activePersona();
    return persona == nullptr ? empty : persona->workspaces;
}

std::string AppWindow::activeWorkspacePath() const {
    return controller_ == nullptr ? std::string() : controller_->activeWorkspacePath();
}

bool AppWindow::personaBusy(const std::string& personaId) const {
    for (const auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        if (runtime->meta.personaId == personaId &&
            (runtime->service->turnActive() || runtime->waitingApproval)) {
            return true;
        }
    }
    return false;
}

void AppWindow::refreshPersonaView() {
    refreshPersonaCombo();
    layout();
    layoutControls();
    updateChildVisibility();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::switchPersona(int index) {
    if (controller_ == nullptr || index < 0 ||
        index >= static_cast<int>(controller_->personas().size())) {
        return;
    }
    const std::string id = controller_->personas()[static_cast<size_t>(index)].id;
    if (id == controller_->activePersonaId()) return;
    saveActiveViewToRuntime();
    if (!controller_->setActivePersona(id)) return;
    sidebarScrollY_ = 0;
    settings_.activePersonaId = id;
    controller_->saveSettings(settings_);
    syncWorkspaceList();
    reloadSkills();
    reloadMemory();
    loadToolPlugins();
    startNewChat();
    restoreActivePersonaSession();
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::showPersonaRowMenu(int index) {
    if (controller_ == nullptr || index < 0 ||
        index >= static_cast<int>(controller_->personas().size())) {
        return;
    }
    const domain::Persona persona = controller_->personas()[static_cast<size_t>(index)];
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    if (persona.id != controller_->activePersonaId()) {
        ::AppendMenuW(menu, MF_STRING, 1, L"切换到此人设");
        ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    ::AppendMenuW(menu, MF_STRING, 2, L"复制人设");
    ::AppendMenuW(menu, MF_STRING, 3, L"导出人设");
    ::AppendMenuW(menu, MF_STRING, 8, L"添加工作空间");
    ::AppendMenuW(menu, MF_STRING, 9, L"添加远程工作区");
    ::AppendMenuW(menu, MF_STRING, 5, L"上移");
    ::AppendMenuW(menu, MF_STRING, 6, L"下移");
    ::AppendMenuW(menu, MF_STRING, 7, L"恢复人设备份");
    if (persona.kind != domain::PersonaKind::Default) {
        ::AppendMenuW(menu, MF_STRING, 4, L"删除人设");
    }
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 1) {
        switchPersona(index);
    } else if (command == 2) {
        duplicatePersonaAt(index);
    } else if (command == 3) {
        exportPersonaAt(index);
    } else if (command == 4) {
        if (persona.id != controller_->activePersonaId()) switchPersona(index);
        deleteActivePersona();
    } else if (command == 5 || command == 6) {
        std::string error;
        if (!controller_->movePersona(persona.id, command == 5 ? -1 : 1, error)) {
            showToast(L"移动人设失败" + core::toWide(error));
        } else {
            refreshPersonaView();
        }
    } else if (command == 8) {
        if (persona.id != controller_->activePersonaId()) switchPersona(index);
        std::wstring folder;
        if (platform::pickFolder(hwnd_, core::toWide(activeWorkspacePath()), folder)) {
            addWorkspace(folder);
        }
    } else if (command == 9) {
        if (persona.id != controller_->activePersonaId()) switchPersona(index);
        addRemoteWorkspaceDialog();
    } else if (command == 7) {
        const std::wstring backup = controller_->personaPath() + L".bak";
        if (!core::fileExists(backup)) {
            showToast(L"没有可恢复的人设备份");
            return;
        }
        if (::MessageBoxW(hwnd_, L"用备份覆盖当前人设数据？",
                          L"恢复人设备份",
                          MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
            return;
        }
        std::error_code ec;
        std::filesystem::copy_file(
            std::filesystem::path(backup),
            std::filesystem::path(controller_->personaPath()),
            std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            showToast(L"恢复备份失败");
            return;
        }
        std::string error;
        if (!controller_->loadOrCreate(defaultWorkspacePath_, error)) {
            showToast(L"重载人设失败" + core::toWide(error));
            return;
        }
        settings_.activePersonaId = controller_->activePersonaId();
        controller_->saveSettings(settings_);
        syncWorkspaceList();
        reloadSkills();
        reloadMemory();
        loadToolPlugins();
        startNewChat();
        restoreActivePersonaSession();
        refreshPersonaView();
        loadPersonaEditor();
        showToast(L"已恢复人设备");
    }
}

void AppWindow::duplicatePersonaAt(int index) {
    if (controller_ == nullptr || index < 0 ||
        index >= static_cast<int>(controller_->personas().size())) {
        return;
    }
    std::string id;
    std::string error;
    if (!controller_->duplicatePersona(
            controller_->personas()[static_cast<size_t>(index)].id, id, error)) {
        showToast(L"复制人设失败" + core::toWide(error));
        return;
    }
    settings_.activePersonaId = id;
    controller_->saveSettings(settings_);
    syncWorkspaceList();
    reloadSkills();
    reloadMemory();
    loadToolPlugins();
    startNewChat();
    restoreActivePersonaSession();
    refreshPersonaView();
    loadPersonaEditor();
    showToast(L"人设已复");
}

void AppWindow::exportPersonaAt(int index) {
    if (controller_ == nullptr || index < 0 ||
        index >= static_cast<int>(controller_->personas().size())) {
        return;
    }
    const domain::Persona& persona = controller_->personas()[static_cast<size_t>(index)];
    std::wstring suggested = core::toWide(persona.name.empty() ? "persona" : persona.name);
    if (suggested.find(L'.') == std::wstring::npos) suggested += L".json";
    std::wstring path;
    if (!platform::pickSaveFile(hwnd_, suggested, path)) return;
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        showToast(L"导出失败：无法写入文");
        return;
    }
    core::Json root = core::Json::makeObject();
    root.set("schema_version", core::Json("3"));
    root.set("type", core::Json("persona"));
    root.set("persona", personaToJson(persona));
    const std::string text = root.dump(2);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out) {
        showToast(L"导出失败：无法写入文");
        return;
    }
    showToast(L"已导出：" + shortened(path, 50));
}

void AppWindow::importPersonaFromFile() {
    if (controller_ == nullptr) return;
    std::wstring path;
    if (!platform::pickFile(hwnd_, path, L"JSON (*.json)\0*.json\0All files (*.*)\0*.*\0\0")) {
        return;
    }
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) {
        showToast(L"无法读取人设文件");
        return;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    std::string parseError;
    const core::Json root = core::Json::parse(buffer.str(), &parseError);
    if (!parseError.empty() || !root.isObject()) {
        showToast(L"人设文件无效" + core::toWide(parseError));
        return;
    }
    const core::Json* version = root.find("schema_version");
    if (version == nullptr || !version->isString() || version->string() != "3") {
        showToast(L"不支持的人设文件版本");
        return;
    }
    const core::Json* payload = root.find("persona");
    if (payload == nullptr || !payload->isObject()) {
        showToast(L"人设文件缺少 persona 对象");
        return;
    }
    domain::Persona persona;
    if (!personaFromJson(*payload, persona, parseError)) {
        showToast(L"人设文件无效" + core::toWide(parseError));
        return;
    }
    std::error_code backupError;
    if (core::fileExists(controller_->personaPath())) {
        std::filesystem::copy_file(
            std::filesystem::path(controller_->personaPath()),
            std::filesystem::path(controller_->personaPath() + L".bak"),
            std::filesystem::copy_options::overwrite_existing, backupError);
    }
    std::string id;
    std::string error;
    if (!controller_->importPersona(persona, id, error)) {
        showToast(L"导入人设失败" + core::toWide(error));
        return;
    }
    settings_.activePersonaId = id;
    controller_->saveSettings(settings_);
    syncWorkspaceList();
    reloadSkills();
    reloadMemory();
    loadToolPlugins();
    startNewChat();
    restoreActivePersonaSession();
    refreshPersonaView();
    loadPersonaEditor();
    showToast(L"人设已导");
}

void AppWindow::restoreActivePersonaSession() {
    const domain::Persona* persona = activePersona();
    if (persona == nullptr || sessionList_.empty()) return;
    std::string target = persona->lastSessionId;
    if (target.empty()) {
        const domain::Workspace* workspace = controller_->activeWorkspace();
        if (workspace != nullptr) target = workspace->lastSessionId;
    }
    int index = -1;
    for (size_t i = 0; i < sessionList_.size(); ++i) {
        if (sessionList_[i].uuid == target) {
            index = static_cast<int>(i);
            break;
        }
    }
    if (index < 0) index = 0;
    openSession(index);
}

int AppWindow::workspaceIndexAt(POINT point) const {
    for (size_t i = 0; i < workspaceRows_.size(); ++i) {
        const RECT& row = workspaceRows_[i].rect;
        if (row.bottom <= btnNewChat_.bottom + S(6) ||
            row.top >= btnSettings_.top - S(6)) {
            continue;
        }
        if (inRect(row, point)) return static_cast<int>(i);
    }
    return -1;
}

int AppWindow::sessionIndexAt(POINT point) const {
    for (size_t i = 0; i < sessionList_.size(); ++i) {
        const RECT row = sessionRowRect(static_cast<int>(i));
        if (empty(row)) continue;
        if (inRect(row, point)) return static_cast<int>(i);
    }
    return -1;
}

RECT AppWindow::sessionRowRect(int index) const {
    if (index < 0 || index >= static_cast<int>(sidebarSessionRects_.size())) {
        return {};
    }
    const RECT row = sidebarSessionRects_[static_cast<size_t>(index)];
    if (row.bottom <= btnNewChat_.bottom + S(6) ||
        row.top >= btnSettings_.top - S(6)) {
        return {};
    }
    return row;
}

AppWindow::SessionRuntime* AppWindow::runtimeFor(const std::string& id) {
    return sessionRegistry_.find(id);
}

AppWindow::SessionRuntime* AppWindow::activeRuntime() {
    return sessionRegistry_.active();
}

void AppWindow::createRuntimeServices(SessionRuntime& runtime) {
    if (runtime.service) return;
    const std::string id = runtime.meta.uuid;
    runtime.service = std::make_unique<app::AgentSessionService>(
        id,
        [this, id](const app::ChatEvent& event) {
            auto* payload = new ChatEventPayload{id, event};
            if (!::PostMessageW(hwnd_, kChatEventMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        },
        [this, id](bool ok, const app::CompactResult& result,
                   const std::string& error) {
            auto* payload = new CompactPayload{id, ok, result, error};
            if (!::PostMessageW(hwnd_, kCompactMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        },
        [this, id](const app::ApprovalRequest& request) {
            auto* payload =
                new ApprovalPayload{id, request.id, request.tool, request.detail,
                                    request.scopeLabel};
            if (!::PostMessageW(hwnd_, kApprovalMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        },
        &ssh_);
}

AppWindow::SessionRuntime& AppWindow::ensureRuntime(const domain::Session& meta) {
    return sessionRegistry_.ensure(
        meta, [this](SessionRuntime& runtime) { createRuntimeServices(runtime); });
}

void AppWindow::saveActiveViewToRuntime() {
    if (sessionRegistry_.activeId().empty()) return;
    auto* runtime = runtimeFor(sessionRegistry_.activeId());
    if (runtime == nullptr) return;
    runtime->meta = session_;
    if (runtime->messages.size() != messages_.size()) {
        runtime->messages = messages_;
    }
    if (runtime->service) runtime->service->setStreaming(streaming_);
    if (runtime->service) runtime->service->setTurnActive(turnActive_);
    runtime->streamingContent = streamingContent_;
    runtime->streamingThinking = streamingThinking_;
    runtime->lastError = lastError_;
    runtime->totalTokens = totalTokens_;
    runtime->lastPromptTokens = lastPromptTokens_;
    runtime->lastCompletionTokens = lastCompletionTokens_;
    runtime->lastCachedTokens = lastCachedTokens_;
    runtime->contextTokens = contextTokens_;
    runtime->contextWindow = contextWindow_;
    runtime->contextPercent = contextPercent_;
    runtime->stickToBottom = stickToBottom_;
    runtime->scrollY = scrollY_;
    runtime->maxScroll = maxScroll_;
    runtime->draft = core::toUtf8(composerText());
    runtime->pendingImages = pendingImages_;
    runtime->pendingImageBytes = pendingImageBytes_;
    runtime->pendingImageKeys = pendingImageKeys_;
    runtime->messageTokens = messageTokens_;
}

void AppWindow::activateRuntime(SessionRuntime& runtime) {
    saveActiveViewToRuntime();
    sessionRegistry_.setActive(runtime.meta.uuid);
    session_ = runtime.meta;
    messages_ = runtime.messages;
    if (runtime.messageTokens < 0) {
        runtime.messageTokens = domain::estimateMessages(runtime.messages);
    }
    messageTokens_ = runtime.messageTokens;
    for (auto& message : messages_) ensureImageKeys(message);
    expandedToolCalls_.clear();
    toolResults_.clear();
    consumedToolResults_.clear();
    clearSelection();
    thinkingExpanded_.assign(messages_.size(), false);
    streamingThinkingExpanded_ = false;
    streamingContent_ = runtime.streamingContent;
    streamingThinking_ = runtime.streamingThinking;
    streamingMarkdown_ = {}; streamingMarkdownSource_.clear();
    messageMetrics_.clear();
    ++metricsGeneration_;
    markdownCache_.clear();
    imageBytesCache_.clear();
    imageBytesLru_.clear();
    streaming_ = runtime.service ? runtime.service->streaming() : false;
    turnActive_ = runtime.service ? runtime.service->turnActive() : false;
    compacting_ = runtime.service ? runtime.service->compacting() : false;
    lastError_ = runtime.lastError;
    totalTokens_ = runtime.totalTokens;
    lastPromptTokens_ = runtime.lastPromptTokens;
    lastCompletionTokens_ = runtime.lastCompletionTokens;
    lastCachedTokens_ = runtime.lastCachedTokens;
    contextTokens_ = runtime.contextTokens;
    contextWindow_ = runtime.contextWindow;
    contextPercent_ = runtime.contextPercent;
    stickToBottom_ = runtime.stickToBottom;
    scrollY_ = runtime.scrollY;
    maxScroll_ = runtime.maxScroll;
    pendingImages_ = runtime.pendingImages;
    pendingImageBytes_ = runtime.pendingImageBytes;
    pendingImageKeys_ = runtime.pendingImageKeys;
    ensurePendingImageKeys();
    hotImageRemove_ = -1;
    if (edComposer_ != nullptr) {
        ::SetWindowTextW(edComposer_, core::toWide(runtime.draft).c_str());
    }
    if (runtime.waitingApproval) {
        approvalOpen_ = true;
        approvalId_ = runtime.approvalId;
        approvalTool_ = core::toWide(runtime.approvalTool);
        approvalDetail_ = core::toWide(runtime.approvalDetail);
    } else {
        approvalOpen_ = false;
        approvalId_ = 0;
    }
    if (anyRuntimeBusy() || approvalOpen_) {
        ensureSessionPulseTimer();
    } else {
        stopSessionPulseTimerIfIdle();
    }
    layout();
    layoutControls();
    updateChildVisibility();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::updateRuntimeContext(SessionRuntime& runtime) {
    domain::ModelInfo info =
        domain::ModelRegistry::instance().resolve(settings_.connection.model);
    if (settings_.connection.contextWindow > 0) {
        info.contextWindow = settings_.connection.contextWindow;
    }
    if (runtime.messageTokens < 0) refreshRuntimeMessageTokens(runtime);
    domain::ContextUsage usage;
    usage.tokens = runtime.messageTokens;
    usage.window = std::max<int64_t>(1, info.contextWindow);
    const domain::Persona* persona =
        controller_ == nullptr ? nullptr
                               : controller_->findPersona(runtime.meta.personaId);
    if (runtime.basePromptTokens < 0) {
        int64_t base = 0;
        if (persona != nullptr) {
            base += domain::estimateTextTokens(
                application::PromptBuilder::personaPrompt(*persona));
        }
        const bool activeWorkspace =
            runtime.meta.workspace == activeWorkspacePath() &&
            runtime.meta.personaId == controller_->activePersonaId();
        if (activeWorkspace) {
            base += domain::estimateTextTokens(memory_.prompt());
            base += domain::estimateTextTokens(skills_.prompt());
        } else if (!runtime.meta.workspace.empty()) {
            agent::MemoryStore memory;
            memory.reload(core::toWide(runtime.meta.workspace));
            base += domain::estimateTextTokens(memory.prompt());
            agent::SkillCatalog catalog;
            catalog.discover(
                core::toWide(runtime.meta.workspace),
                persona == nullptr ? std::vector<std::string>{}
                                   : persona->toolPolicy.allowedSkills);
            base += domain::estimateTextTokens(catalog.prompt());
        }
        base += domain::estimateMessages(
            std::vector<domain::Message>{},
            agent::schemasForPolicy(persona == nullptr ? domain::PersonaToolPolicy{}
                                                       : persona->toolPolicy));
        runtime.basePromptTokens = base;
    }
    usage.tokens += runtime.basePromptTokens;
    usage.percent = static_cast<int>(
        std::min<int64_t>(100, usage.tokens * 100 / std::max<int64_t>(1, usage.window)));
    runtime.contextTokens = usage.tokens;
    runtime.contextWindow = usage.window;
    runtime.contextPercent = usage.percent;
}

void AppWindow::refreshRuntimeMessageTokens(SessionRuntime& runtime) {
    runtime.messageTokens = domain::estimateMessages(runtime.messages);
}

void AppWindow::appendActiveMessage(const domain::Message& message) {
    SessionRuntime* runtime = activeRuntime();
    if (runtime == nullptr) return;
    if (runtime->messageTokens < 0) refreshRuntimeMessageTokens(*runtime);
    if (messages_.size() + 1 == runtime->messages.size()) {
        messages_.push_back(message);
        ensureImageKeys(messages_.back());
    } else {
        messages_ = runtime->messages;
        for (auto& item : messages_) ensureImageKeys(item);
        messageMetrics_.clear();
    }
    messageTokens_ = runtime->messageTokens;
    if (messageMetrics_.size() != messages_.size()) {
        messageMetrics_.resize(messages_.size());
    }
    if (!messageMetrics_.empty()) messageMetrics_.back().valid = false;
}

void AppWindow::applyCompaction(SessionRuntime& runtime, const std::string& trigger) {
    const bool active = runtime.meta.uuid == sessionRegistry_.activeId();
    updateRuntimeContext(runtime);
    if (!active) {
        ::InvalidateRect(hwnd_, &sidebar_, FALSE);
        return;
    }
    messages_ = runtime.messages;
    refreshRuntimeMessageTokens(runtime);
    messageTokens_ = runtime.messageTokens;
    for (auto& message : messages_) ensureImageKeys(message);
    expandedToolCalls_.clear();
    toolResults_.clear();
    consumedToolResults_.clear();
    compactHits_.clear();
    compactExpanded_.clear();
    if (trigger == "manual" && !messages_.empty() && messages_.front().compact) {
        compactExpanded_.insert(0);
    }
    clearSelection();
    thinkingExpanded_.assign(messages_.size(), false);
    streamingThinkingExpanded_ = false;
    streamingContent_.clear();
    streamingThinking_.clear();
    messageMetrics_.clear();
    ++metricsGeneration_;
    markdownCache_.clear();
    streamingMarkdown_ = {}; streamingMarkdownSource_.clear();
    lastError_.clear();
    if (trigger == "manual") {
        scrollY_ = 0;
        stickToBottom_ = false;
    }
    contextTokens_ = runtime.contextTokens;
    contextWindow_ = runtime.contextWindow;
    contextPercent_ = runtime.contextPercent;
    addActivity(L"上下文已压缩",
                trigger == "manual" ? L"手动摘要" : L"自动摘要", 2);
    showToast(trigger == "manual" ? L"上下文已压缩" : L"上下文已自动压缩");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::persistRuntimeMessage(SessionRuntime& runtime,
                                      const domain::Message& message) {
    if (runtime.meta.path.empty()) return;
    domain::Session meta = runtime.meta;
    domain::Message copy = message;
    persistence_.enqueue([this, meta = std::move(meta), msg = std::move(copy)]() mutable {
        std::string error;
        if (!controller_->appendMessage(meta, msg, error)) {
            core::logWarn("session append failed: " + error);
        }
    });
}

void AppWindow::persistSessionState(const domain::Session& meta) {
    if (meta.path.empty()) return;
    domain::Session copy = meta;
    persistence_.enqueue([this, copy = std::move(copy)]() mutable {
        std::string error;
        if (!controller_->saveSessionState(copy, error)) {
            core::logWarn("session state save failed: " + error);
        }
    });
}

void AppWindow::updateRuntimeTitle(SessionRuntime& runtime,
                                   const domain::Message& message) {
    if (!runtime.meta.title.empty()) return;
    const std::wstring title = firstLine(core::toWide(message.content));
    runtime.meta.title = core::toUtf8(title);
    std::string error;
    if (!controller_->setTitle(runtime.meta, runtime.meta.title, error)) {
        core::logWarn("session title failed: " + error);
    }
    if (runtime.meta.uuid == sessionRegistry_.activeId()) {
        session_.title = runtime.meta.title;
    }
    bool updated = false;
    for (auto& item : sessionList_) {
        if (item.uuid == runtime.meta.uuid) {
            item.title = runtime.meta.title;
            updated = true;
            break;
        }
    }
    if (!updated) reloadSessions(activeSession_);
    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
}

bool AppWindow::anyRuntimeBusy() const {
    for (const auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        if (runtime->service->turnActive() || runtime->waitingApproval) return true;
    }
    return false;
}

void AppWindow::reloadSessions(int activeIndex) {
    sessionList_ = controller_ == nullptr ? std::vector<domain::Session>{}
                                           : controller_->listSessions();
    const auto pinned = [&](const domain::Session& meta) {
        return controller_ != nullptr && controller_->isSessionPinned(meta.uuid);
    };
    std::stable_sort(sessionList_.begin(), sessionList_.end(),
                     [&](const domain::Session& a,
                         const domain::Session& b) {
                         return pinned(a) && !pinned(b);
                     });
    activeSession_ = -1;
    if (!session_.uuid.empty()) {
        for (size_t i = 0; i < sessionList_.size(); ++i) {
            if (sessionList_[i].uuid == session_.uuid) {
                activeSession_ = static_cast<int>(i);
                return;
            }
        }
    }
    if (activeIndex >= 0 && activeIndex < static_cast<int>(sessionList_.size())) {
        activeSession_ = activeIndex;
    }
}

void AppWindow::startNewChat() {
    if (remoteWorkspaceOpen_) closeRemoteWorkspace();
    saveActiveViewToRuntime();
    sessionRegistry_.clearActive();
    session_ = {};
    session_.mode = settings_.chatMode;
    messages_.clear();
    messageTokens_ = 0;
    expandedToolCalls_.clear();
    clearSelection();
    expandedToolCalls_.clear();
    thinkingExpanded_.clear();
    streamingContent_.clear();
    streamingThinking_.clear();
            streamingThinkingExpanded_ = false;
    lastError_.clear();
    scrollY_ = 0;
    stickToBottom_ = true;
    messageMetrics_.clear();
    ++metricsGeneration_;
    markdownCache_.clear();
    streamingMarkdown_ = {}; streamingMarkdownSource_.clear();
    imageBytesCache_.clear();
    imageBytesLru_.clear();
    totalTokens_ = 0;
    lastPromptTokens_ = 0;
    lastCompletionTokens_ = 0;
    lastCachedTokens_ = 0;
    turnActive_ = false;
    streaming_ = false;
    compacting_ = false;
    approvalOpen_ = false;
    approvalId_ = 0;
    pendingImages_.clear();
    pendingImageBytes_.clear();
    pendingImageKeys_.clear();
    hotImageRemove_ = -1;
    if (edComposer_ != nullptr) ::SetWindowTextW(edComposer_, L"");
    updateContextUsage();

    reloadSessions(-1);
    if (anyRuntimeBusy()) {
        ensureSessionPulseTimer();
    } else {
        stopSessionPulseTimerIfIdle();
    }
    refreshUndoAvailability();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

std::wstring AppWindow::workspaceDisplayName(const std::string& path) const {
    if (path.empty()) return L"未选择";
    for (const auto& workspace : activeWorkspaces()) {
        if (workspace.path == path && !workspace.name.empty()) {
            return shortened(core::toWide(workspace.name), 18);
        }
    }
    const std::wstring full = core::toWide(path);
    const size_t slash = full.find_last_of(L"\\/");
    const std::wstring name = slash == std::wstring::npos ? full : full.substr(slash + 1);
    return shortened(name.empty() ? full : name, 18);
}

std::string AppWindow::activeWorkspaceId() const {
    if (controller_ == nullptr) return {};
    const domain::Workspace* workspace = controller_->activeWorkspace();
    return workspace == nullptr ? std::string() : workspace->id;
}

void AppWindow::syncWorkspaceList() {
    if (controller_ == nullptr) return;
    if (!settings_.activePersonaId.empty()) {
        controller_->setActivePersona(settings_.activePersonaId);
    }
    settings_.activePersonaId = controller_->activePersonaId();
    domain::Persona* persona = activePersona();
    if (persona == nullptr) return;
    if (persona->workspaces.empty()) {
        std::string error;
        controller_->addWorkspace("我的空间", defaultWorkspacePath_, error);
    }
}

void AppWindow::switchWorkspace(const std::string& path) {
    if (path.empty() || path == activeWorkspacePath()) return;
    domain::Persona* persona = activePersona();
    if (persona == nullptr) return;
    for (const auto& workspace : persona->workspaces) {
        if (workspace.path != path) continue;
        if (!controller_->setActiveWorkspace(workspace.id)) return;
        sidebarScrollY_ = 0;
        std::string error;
        controller_->save(error);
        collapsedWorkspaces_.erase(
            workspaceCollapseKey(controller_->activePersonaId(), workspace.id));
        persistCollapsedWorkspaces();
        startNewChat();
        reloadSkills();
        reloadMemory();
        loadToolPlugins();
        addActivity(L"切换工作", workspaceDisplayName(path), 0);
        showToast(L"工作区：" + workspaceDisplayName(path));
        return;
    }
}

void AppWindow::addWorkspace(const std::wstring& folder) {
    if (folder.empty()) return;
    std::error_code ec;
    if (!std::filesystem::is_directory(std::filesystem::path(folder), ec)) {
        showToast(L"工作区目录不存在");
        return;
    }
    const std::string path =
        core::toUtf8(std::filesystem::path(folder).lexically_normal().wstring());
    const std::wstring full = core::toWide(path);
    const size_t slash = full.find_last_of(L"\\/");
    const std::string name = core::toUtf8(
        slash == std::wstring::npos ? full : full.substr(slash + 1));
    std::string error;
    if (!controller_->addWorkspace(name, path, error)) {
        showToast(L"添加工作区失败：" + core::toWide(error));
        return;
    }
    if (activeWorkspacePath() == path) {
        const domain::Workspace* workspace = controller_->activeWorkspace();
        collapsedWorkspaces_.erase(workspaceCollapseKey(
            controller_->activePersonaId(),
            workspace == nullptr ? std::string() : workspace->id));
        persistCollapsedWorkspaces();
        reloadSkills();
        reloadMemory();
        loadToolPlugins();
        startNewChat();
        layout();
        layoutControls();
        ::InvalidateRect(hwnd_, &sidebar_, FALSE);
    } else {
        switchWorkspace(path);
    }
}

void AppWindow::addRemoteWorkspaceDialog() {
    if (settings_.sshHosts.empty()) {
        showToast(L"请先在设置中配置 SSH 主机");
        return;
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
        const auto& host = settings_.sshHosts[i];
        const std::wstring label =
            core::toWide(host.name.empty() ? host.host : host.name) + L"  " +
            core::toWide(host.user + "@" + host.host + ":" +
                         std::to_string(host.port));
        ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(i + 1), label.c_str());
    }
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 0 || command > settings_.sshHosts.size()) return;
    const domain::SshHost host = settings_.sshHosts[command - 1];
    const std::wstring hostLabel = core::toWide(host.name.empty() ? host.host
                                                                  : host.name);
    HCURSOR previous = ::SetCursor(::LoadCursorW(nullptr, IDC_WAIT));
    std::string homeError;
    std::wstring remotePath = remoteHomePath(ssh_, host.id, homeError);
    ::SetCursor(previous);
    if (remotePath.empty()) {
        const std::string lowerError = core::lowerAscii(homeError);
        if (lowerError.find("cancel") != std::string::npos ||
            lowerError.find("authent") != std::string::npos ||
            lowerError.find("connect") != std::string::npos) {
            if (!homeError.empty()) {
                showToast(L"无法连接 SSH 主机：" + core::toWide(homeError));
            }
            return;
        }
        remotePath = L"/";
        showToast(L"无法获取家目录，使用 /");
    }
    bool showHidden = settings_.sftpShowHidden;
    const bool picked = pickRemoteDirectory(hwnd_, ssh_, host.id, hostLabel,
                                            remotePath, showHidden, remotePath);
    if (showHidden != settings_.sftpShowHidden) {
        settings_.sftpShowHidden = showHidden;
        if (controller_ != nullptr) controller_->saveSettings(settings_);
    }
    if (!picked) return;
    std::wstring baseName = remotePath;
    while (baseName.size() > 1 && baseName.back() == L'/') baseName.pop_back();
    const size_t slash = baseName.find_last_of(L'/');
    if (slash != std::wstring::npos) baseName = baseName.substr(slash + 1);
    if (baseName == L"/") baseName.clear();
    std::wstring name = hostLabel;
    if (!baseName.empty()) name += L" " + baseName;
    if (name.empty()) name = L"远程工作区";
    if (!platform::promptText(hwnd_, L"添加远程工作区", L"工作区名称", name, name)) {
        return;
    }
    std::string error;
    if (!controller_->addRemoteWorkspace(core::toUtf8(name), host.id,
                                         core::toUtf8(remotePath), error)) {
        showToast(L"添加远程工作区失败：" + core::toWide(error));
        return;
    }
    const domain::Workspace* workspace = controller_->activeWorkspace();
    collapsedWorkspaces_.erase(workspaceCollapseKey(
        controller_->activePersonaId(),
        workspace == nullptr ? std::string() : workspace->id));
    persistCollapsedWorkspaces();
    reloadSkills();
    reloadMemory();
    loadToolPlugins();
    startNewChat();
    syncWorkspaceList();
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"已添加远程工作区");
}

void AppWindow::showModelMenu() {
    if (turnActive_) {
        showToast(L"请先停止当前生成，再切换模型");
        return;
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    struct ModelAction {
        int provider = -1;
        std::string model;
    };
    std::vector<ModelAction> actions;
    for (size_t i = 0; i < settings_.providers.size(); ++i) {
        const auto& provider = settings_.providers[i];
        HMENU submenu = ::CreatePopupMenu();
        if (submenu == nullptr) continue;
        const bool active = provider.id == settings_.activeProvider;
        const std::wstring providerLabel =
            shortened(core::toWide(provider.name.empty() ? provider.id : provider.name),
                      20);
        actions.push_back(ModelAction{static_cast<int>(i), {}});
        ::AppendMenuW(submenu, MF_STRING | (active ? MF_CHECKED : 0),
                      static_cast<UINT_PTR>(actions.size()), L"仅切换供应商");
        if (!provider.models.empty()) {
            ::AppendMenuW(submenu, MF_SEPARATOR, 0, nullptr);
        }
        for (const auto& model : provider.models) {
            const std::wstring modelLabel =
                core::toWide(model.name.empty() ? model.id : model.name);
            const bool current = active && model.id == settings_.connection.model;
            actions.push_back(ModelAction{static_cast<int>(i), model.id});
            ::AppendMenuW(submenu, MF_STRING | (current ? MF_CHECKED : 0),
                          static_cast<UINT_PTR>(actions.size()), modelLabel.c_str());
        }
        if (provider.models.empty()) {
            ::AppendMenuW(submenu, MF_STRING | MF_GRAYED, 0, L"未保存模");
        }
        ::AppendMenuW(menu, MF_POPUP | (active ? MF_CHECKED : 0),
                      reinterpret_cast<UINT_PTR>(submenu), providerLabel.c_str());
    }
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 9000, L"连接设置");
    ::AppendMenuW(menu, MF_STRING, 9001, L"管理模型");

    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);

    if (command >= 1 && command <= actions.size()) {
        const ModelAction& action = actions[command - 1];
        activateModel(action.provider, action.model);
        return;
    }
    if (command == 9000) {
        openSettings();
        setSettingsTab(1);
    } else if (command == 9001) {
        openSettings();
        setSettingsTab(1);
    }
}

void AppWindow::activateModel(int providerIndex, const std::string& modelId) {
    if (turnActive_) {
        showToast(L"请先停止当前生成，再切换模型");
        return;
    }
    if (providerIndex < 0 ||
        providerIndex >= static_cast<int>(settings_.providers.size())) {
        return;
    }
    const std::string previousProvider = settings_.activeProvider;
    if (settings_.providers[static_cast<size_t>(providerIndex)].id !=
        settings_.activeProvider) {
        switchProvider(providerIndex);
        if (settings_.activeProvider == previousProvider) return;
    }
    auto& provider = settings_.providers[static_cast<size_t>(providerIndex)];
    if (!modelId.empty()) {
        settings_.connection.model = modelId;
        provider.model = modelId;
        if (edModel_ != nullptr) {
            ::SetWindowTextW(edModel_, core::toWide(modelId).c_str());
        }
        refreshContextFieldFromModel();
        controller_->saveSettings(settings_);
        applyProviderModelOverrides();
        updateContextUsage();
        showToast(L"当前模型" + core::toWide(modelId));
    } else {
        showToast(L"已切换供应商" + core::toWide(provider.name));
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::showWorkspaceRowMenu(int index) {
    const auto& workspaces = activeWorkspaces();
    if (index < 0 || index >= static_cast<int>(workspaces.size())) return;
    const domain::Workspace workspace = workspaces[static_cast<size_t>(index)];
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    ::AppendMenuW(menu, MF_STRING, 6, L"新建会话");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 1, L"重命");
    if (workspaces.size() > 1) {
        ::AppendMenuW(menu, MF_STRING, 2, L"移除工作空间并删除会");
    }
    ::AppendMenuW(menu, MF_STRING, 3, L"打开目录");
    ::AppendMenuW(menu, MF_STRING, 4, L"上移");
    ::AppendMenuW(menu, MF_STRING, 5, L"下移");
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 6) {
        if (workspace.path == activeWorkspacePath()) {
            collapsedWorkspaces_.erase(workspaceCollapseKey(
                controller_->activePersonaId(), workspace.id));
            persistCollapsedWorkspaces();
            startNewChat();
        } else {
            switchWorkspace(workspace.path);
        }
        return;
    }
    if (command == 1) {
        std::wstring name = core::toWide(workspace.name);
        if (platform::promptText(hwnd_, L"重命名工作空", L"名称", name, name) &&
            !name.empty()) {
            std::string error;
            if (!controller_->renameWorkspace(workspace.id, core::toUtf8(name), error)) {
                showToast(L"重命名失败：" + core::toWide(error));
            }
            layout();
            ::InvalidateRect(hwnd_, &sidebar_, FALSE);
        }
    } else if (command == 2) {
        removeWorkspaceAt(index);
    } else if (command == 3) {
        if (workspace.isRemote()) {
            int hostIndex = -1;
            for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
                if (settings_.sshHosts[i].id == workspace.hostId) {
                    hostIndex = static_cast<int>(i);
                    break;
                }
            }
            if (hostIndex < 0) {
                showToast(L"远程工作区对应的 SSH 主机已不存在");
                return;
            }
            sshComboUpdating_ = true;
            if (comboSftpHost_ != nullptr) {
                ::SendMessageW(comboSftpHost_, CB_SETCURSEL,
                               static_cast<WPARAM>(hostIndex), 0);
            }
            sshComboUpdating_ = false;
            if (edSftpPath_ != nullptr) {
                ::SetWindowTextW(edSftpPath_,
                                 core::toWide(workspace.remoteRoot).c_str());
            }
            openRemoteWorkspace(RemoteTab::Files);
            loadSftpList(false);
        } else {
            ::ShellExecuteW(hwnd_, L"open", core::toWide(workspace.path).c_str(),
                            nullptr, nullptr, SW_SHOWNORMAL);
        }
    } else if (command == 4 || command == 5) {
        std::string error;
        if (!controller_->moveWorkspace(workspace.id, command == 4 ? -1 : 1,
                                        error)) {
            showToast(L"移动工作空间失败" + core::toWide(error));
        } else {
            layout();
            layoutControls();
            ::InvalidateRect(hwnd_, &sidebar_, FALSE);
        }
    }
}

void AppWindow::removeWorkspaceAt(int index) {
    const auto& workspaces = activeWorkspaces();
    if (index < 0 || index >= static_cast<int>(workspaces.size())) return;
    if (workspaces.size() <= 1) {
        showToast(L"至少保留一个工作空");
        return;
    }
    const domain::Workspace workspace = workspaces[static_cast<size_t>(index)];
    if (::MessageBoxW(hwnd_, L"移除该工作空间并删除其全部会话？", L"移除工作空间",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    const bool wasActive = workspace.path == activeWorkspacePath();
    const std::string personaId = controller_->activePersonaId();
    std::vector<std::string> scratchIds;
    for (const auto& session : controller_->listAllSessions()) {
        if (session.personaId == personaId && session.workspaceId == workspace.id &&
            !session.uuid.empty()) {
            scratchIds.push_back(session.uuid);
        }
    }
    collapsedWorkspaces_.erase(workspaceCollapseKey(personaId, workspace.id));
    persistCollapsedWorkspaces();
    for (const auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        if (runtime->meta.personaId == personaId &&
            runtime->meta.workspaceId == workspace.id && runtime->service->turnActive()) {
            showToast(L"请先停止该工作空间的运行中会");
            return;
        }
    }
    for (auto it = sessionRegistry_.all().begin(); it != sessionRegistry_.all().end();) {
        if (it->second->meta.personaId == personaId &&
            it->second->meta.workspaceId == workspace.id &&
            !it->second->service->turnActive()) {
            if (subagents_) subagents_->cancelSession(it->first);
            if (sessionRegistry_.activeId() == it->first) {
                sessionRegistry_.clearActive();
                session_ = {};
                messages_.clear();
                messageTokens_ = 0;
            }
            it = sessionRegistry_.all().erase(it);
        } else {
            ++it;
        }
    }
    std::string error;
    if (!controller_->removeWorkspace(workspace.id, error)) {
        showToast(L"�Ƴ�������ʧ�ܣ�" + core::toWide(error));
        return;
    }
    app::ScratchStore().removeSessions(scratchIds);
    removeSchedulesForWorkspace(personaId, workspace.id);
    if (wasActive) {
        startNewChat();
        reloadSkills();
        reloadMemory();
        loadToolPlugins();
    }
    controller_->saveSettings(settings_);
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
}

void AppWindow::openSession(int index) {
    if (index < 0 || index >= static_cast<int>(sessionList_.size())) return;
    saveActiveViewToRuntime();
    const domain::Session meta = sessionList_[index];
    if (!meta.workspace.empty() && meta.workspace != activeWorkspacePath()) {
        for (const auto& workspace : activeWorkspaces()) {
            if (workspace.path != meta.workspace) continue;
            if (controller_->setActiveWorkspace(workspace.id)) {
                std::string workspaceError;
                controller_->save(workspaceError);
                collapsedWorkspaces_.erase(
                    workspaceCollapseKey(meta.personaId, meta.workspaceId));
                persistCollapsedWorkspaces();
                layout();
                layoutControls();
                reloadSkills();
                reloadMemory();
                loadToolPlugins();
            }
            break;
        }
    }
    if (!meta.personaId.empty() && meta.personaId == controller_->activePersonaId()) {
        controller_->touchSession(meta.workspaceId, meta.uuid);
        std::string saveError;
        controller_->save(saveError);
    }
    SessionRuntime* runtime = runtimeFor(meta.uuid);
    if (runtime == nullptr) {
        std::vector<domain::Message> loaded;
        std::string error;
        if (!controller_->loadSession(meta, loaded, error)) {
            showToast(L"无法加载会话" + core::toWide(error));
            return;
        }
        auto& created = ensureRuntime(meta);
        created.messages = std::move(loaded);
        for (auto& message : created.messages) ensureImageKeys(message);
        refreshRuntimeMessageTokens(created);
        updateRuntimeContext(created);
        runtime = &created;
    } else {
        runtime->meta = meta;
    }
    runtime->unread = false;
    runtime->failed = false;
    activateRuntime(*runtime);
    updateContextUsage();
    runtime->contextTokens = contextTokens_;
    runtime->contextWindow = contextWindow_;
    runtime->contextPercent = contextPercent_;
    syncRemoteWorkspaceToSession();
    reloadSessions(index);
    refreshUndoAvailability();
        layout();
        layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::compactSessionAt(int index) {
    if (index < 0 || index >= static_cast<int>(sessionList_.size())) return;
    const domain::Session meta = sessionList_[static_cast<size_t>(index)];
    const bool active = meta.uuid == sessionRegistry_.activeId();
    if (active) saveActiveViewToRuntime();

    SessionRuntime* runtime = runtimeFor(meta.uuid);
    if (active && (turnActive_ || streaming_)) {
        showToast(L"当前对话进行中，暂时不能压缩");
        return;
    }
    if (runtime == nullptr) {
        runtime = &ensureRuntime(meta);
        std::vector<domain::Message> loaded;
        std::string error;
        if (!controller_->loadSession(meta, loaded, error)) {
            showToast(L"读取会话失败" + core::toWide(error));
            return;
        }
        runtime->messages = std::move(loaded);
        for (auto& message : runtime->messages) ensureImageKeys(message);
        refreshRuntimeMessageTokens(*runtime);
    }
    if (runtime->service->turnActive() || runtime->service->streaming() || runtime->service->compacting()) {
        showToast(L"该会话当前忙碌，暂时不能压缩");
        return;
    }
    if (runtime->messages.size() < 2) {
        showToast(L"会话内容太少，无需压缩");
        return;
    }
    if (runtime->service == nullptr) return;



    std::string error;
    if (!runtime->service->startCompact(currentConnection(), runtime->messages, 5,
                                        "manual", error)) {


        showToast(L"压缩失败" + core::toWide(error));
        return;
    }
    if (active) {
        compacting_ = true;
        layout();
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
    showToast(L"正在压缩会话");
}

void AppWindow::refreshUndoAvailability() {
    undoAvailable_ = false;
    if (controller_ == nullptr || session_.uuid.empty()) return;
    const domain::Workspace* workspace = controller_->activeWorkspace();
    if (workspace == nullptr) return;
    const bool remote = workspace->isRemote();
    const std::string key =
        remote ? agent::EditCheckpointStore::remoteWorkspaceKey(workspace->hostId,
                                                                workspace->remoteRoot)
               : agent::EditCheckpointStore::localWorkspaceKey(workspace->path);
    agent::EditCheckpointStore checkpoints(
        session_.uuid, key, remote ? &ssh_ : nullptr,
        agent::SshAccessOrigin::Manual);
    undoAvailable_ = checkpoints.hasUndo();
}

void AppWindow::undoLastEdit() {
    if (turnActive_ || streaming_) return;
    refreshUndoAvailability();
    if (!undoAvailable_) {
        showToast(L"没有可撤销的 Agent 编辑");
        return;
    }
    const domain::Workspace* workspace = controller_->activeWorkspace();
    if (workspace == nullptr || session_.uuid.empty()) return;
    if (::MessageBoxW(hwnd_, L"将恢复上一次 Agent 修改前的文件内容，当前内容会被覆盖。是否继续？",
                      L"撤销编辑", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    const bool remote = workspace->isRemote();
    const std::string key =
        remote ? agent::EditCheckpointStore::remoteWorkspaceKey(workspace->hostId,
                                                                workspace->remoteRoot)
               : agent::EditCheckpointStore::localWorkspaceKey(workspace->path);
    agent::EditCheckpointStore checkpoints(
        session_.uuid, key, remote ? &ssh_ : nullptr,
        agent::SshAccessOrigin::Manual);
    std::string summary;
    std::string error;
    HCURSOR previous = ::SetCursor(::LoadCursorW(nullptr, IDC_WAIT));
    bool ok = false;
    if (remote) {
        agent::RemoteWorkspace remoteWorkspace(ssh_, workspace->hostId,
                                               workspace->remoteRoot);
        ok = checkpoints.undoLatestRemote(remoteWorkspace, summary, error);
    } else {
        agent::Workspace localWorkspace(core::toWide(workspace->path));
        ok = checkpoints.undoLatestLocal(localWorkspace, summary, error);
    }
    ::SetCursor(previous);
    if (!ok) {
        showToast(L"撤销失败：" + core::toWide(error));
        refreshUndoAvailability();
        return;
    }
    addActivity(L"撤销编辑", core::toWide(summary), 0);
    showToast(L"已撤销上一次 Agent 编辑");
    refreshUndoAvailability();
    layout();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::showSessionMenu(int index) {
    if (index < 0 || index >= static_cast<int>(sessionList_.size())) return;
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const domain::Session meta = sessionList_[static_cast<size_t>(index)];
    const bool pinned = controller_->isSessionPinned(meta.uuid);
    ::AppendMenuW(menu, MF_STRING, 5, L"压缩会话");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 1, L"导出 Markdown");
    ::AppendMenuW(menu, MF_STRING, 2, L"导出 JSON");
    ::AppendMenuW(menu, MF_STRING, 4, pinned ? L"取消置顶" : L"置顶");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 3, L"删除会话");
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    int currentIndex = -1;
    for (size_t i = 0; i < sessionList_.size(); ++i) {
        if (sessionList_[i].uuid == meta.uuid) {
            currentIndex = static_cast<int>(i);
            break;
        }
    }
    if (command == 5) {
        if (currentIndex >= 0) compactSessionAt(currentIndex);
    } else if (command == 1) {
        if (currentIndex >= 0) exportSession(currentIndex, true);
    } else if (command == 2) {
        if (currentIndex >= 0) exportSession(currentIndex, false);
    } else if (command == 3) {
        if (currentIndex < 0) return;
        const bool active = meta.uuid == sessionRegistry_.activeId();
        const domain::Session removed = meta;
        if (subagents_) subagents_->cancelSession(removed.uuid);
        persistence_.flush();
        if (SessionRuntime* runtime = runtimeFor(removed.uuid); runtime != nullptr) {
            if (runtime->service) runtime->service->shutdown();
            sessionRegistry_.erase(removed.uuid);
            if (sessionRegistry_.activeId() == removed.uuid) sessionRegistry_.clearActive();
        }
        controller_->removeSession(removed);
        removeSessionScratch(removed.uuid);
        if (active) startNewChat();
        reloadSessions(-1);
        layout();
        layoutControls();
        showToast(L"会话已删");
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (command == 4) {
        bool nowPinned = pinned;
        std::string pinError;
        if (!controller_->toggleSessionPin(meta.uuid, nowPinned, pinError)) {
            showToast(L"更新置顶失败" + core::toWide(pinError));
            return;
        }
        reloadSessions(currentIndex);
        layout();
        layoutControls();
        ::InvalidateRect(hwnd_, &sidebar_, FALSE);
    }
}

void AppWindow::exportSession(int index, bool markdown) {
    if (index < 0 || index >= static_cast<int>(sessionList_.size())) return;
    const domain::Session meta = sessionList_[index];
    std::vector<domain::Message> messages;
    std::string error;
    if (!controller_->loadSession(meta, messages, error)) {
        showToast(L"导出失败" + core::toWide(error));
        return;
    }
    wchar_t profile[32768];
    const DWORD profileLength = ::GetEnvironmentVariableW(
        L"USERPROFILE", profile, static_cast<DWORD>(std::size(profile)));
    std::wstring base = profileLength > 0 && profileLength < std::size(profile)
                            ? std::wstring(profile, profileLength)
                            : core::appDataDir();
    std::wstring directory = core::joinPath(base, L"Documents\\BenbenAgent");
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(directory), ec);
    std::wstring name = core::toWide(meta.title.empty() ? "session" : meta.title);
    for (wchar_t& c : name) {
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' ||
            c == L'"' || c == L'<' || c == L'>' || c == L'|') {
            c = L'_';
        }
    }
    name = shortened(name, 40) + L"-" + core::toWide(meta.uuid) +
           (markdown ? L".md" : L".json");
    const std::wstring path = core::joinPath(directory, name);
    std::string output;
    if (markdown) {
        output = "# " + meta.title + "\n\n";
        output += "- model: " + meta.model + "\n";
        output += "- created: " + meta.created + "\n";
        output += "- workspace: " + meta.workspace + "\n\n";
        for (const auto& message : messages) {
            if (message.role == "user") {
                output += "## User\n\n" + message.content + "\n\n";
            } else if (message.role == "assistant") {
                output += "## Assistant\n\n" + message.content + "\n\n";
                for (const auto& call : message.toolCalls) {
                    output += "### Tool call: " + call.name + "\n\n```json\n" +
                              call.arguments + "\n```\n\n";
                }
            } else if (message.role == "tool") {
                output += "### Tool result: " + message.toolName + "\n\n```\n" +
                          message.content + "\n```\n\n";
            }
        }
    } else {
        core::Json root = core::Json::makeObject();
        root.set("title", core::Json(meta.title));
        root.set("model", core::Json(meta.model));
        root.set("created", core::Json(meta.created));
        root.set("workspace", core::Json(meta.workspace));
        core::Json list = core::Json::makeArray();
        for (const auto& message : messages) {
            core::Json item = core::Json::makeObject();
            item.set("role", core::Json(message.role));
            item.set("content", core::Json(message.content));
            item.set("reasoning", core::Json(message.reasoning));
            if (!message.toolCalls.empty()) {
                core::Json calls = core::Json::makeArray();
                for (const auto& call : message.toolCalls) {
                    core::Json entry = core::Json::makeObject();
                    entry.set("id", core::Json(call.id));
                    entry.set("name", core::Json(call.name));
                    entry.set("arguments", core::Json(call.arguments));
                    calls.push(std::move(entry));
                }
                item.set("tool_calls", std::move(calls));
            }
            if (!message.toolCallId.empty()) {
                item.set("tool_call_id", core::Json(message.toolCallId));
            }
            list.push(std::move(item));
        }
        root.set("messages", std::move(list));
        output = root.dump(2);
    }
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!out || !out.write(output.data(), static_cast<std::streamsize>(output.size()))) {
        showToast(L"导出失败：无法写入文");
        return;
    }
    showToast(L"已导出：" + shortened(path, 50));
}

std::wstring AppWindow::composerText() const {
    if (edComposer_ == nullptr) return {};
    const int length = ::GetWindowTextLengthW(edComposer_);
    if (length <= 0) return {};
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edComposer_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    return text;
}

void AppWindow::sendCurrent() {
    if (turnActive_) return;
    if (SessionRuntime* runtime = activeRuntime();
        runtime != nullptr && runtime->service->compacting()) {
        showToast(L"压缩进行中，请稍后再发送");
        return;
    }
    std::wstring text = trimWhitespace(composerText());
    if (text.empty() && pendingImages_.empty()) return;
    if (settings_.connection.baseUrl.empty() || settings_.connection.model.empty()) {
        openSettings();
        showToast(L"请先配置 Base URL 和模");
        return;
    }

    bool createdSession = false;
    if (session_.path.empty()) {
        std::string error;
        if (!controller_->createSession(settings_.connection.model,
                                        activeWorkspaceId(), activeWorkspacePath(),
                                        session_, error)) {
            showToast(L"无法创建会话" + core::toWide(error));
            return;
        }
        session_.mode = settings_.chatMode;
        session_.todos = {};
        createdSession = true;
        reloadSessions(-1);
    }

    auto& runtime = ensureRuntime(session_);
    sessionRegistry_.setActive(runtime.meta.uuid);
    runtime.meta = session_;
    if (runtime.messages.size() != messages_.size()) runtime.messages = messages_;
    runtime.messageTokens = messageTokens_;

    ensurePendingImageKeys();
    domain::Message user;
    user.role = "user";
    user.content = core::toUtf8(text);
    user.images = pendingImages_;
    user.imageKeys = pendingImageKeys_;
    pendingImages_.clear();
    pendingImageBytes_.clear();
    pendingImageKeys_.clear();
    hotImageRemove_ = -1;
    layout();
    layoutControls();

    const int64_t userTokens = domain::estimateMessageTokens(user);
    runtime.messages.push_back(user);
    runtime.messageTokens += userTokens;
    messages_.push_back(user);
    messageTokens_ = runtime.messageTokens;
    persistRuntimeMessage(runtime, user);
    updateRuntimeTitle(runtime, user);

    ::SetWindowTextW(edComposer_, L"");
    ::InvalidateRect(edComposer_, nullptr, TRUE);
    ::InvalidateRect(hwnd_, &btnSend_, FALSE);

    runtime.service->setStreaming(false);
    runtime.streamingContent.clear();
    runtime.streamingThinking.clear();
    runtime.lastError.clear();
    runtime.service->setTurnActive(true);
    runtime.stickToBottom = true;
    runtime.scrollY = 0;
    runtime.maxScroll = 0;
    runtime.pendingImages.clear();
    runtime.pendingImageBytes.clear();
    runtime.pendingImageKeys.clear();
    runtime.lastPromptTokens = 0;
    runtime.lastCompletionTokens = 0;
    runtime.lastCachedTokens = 0;
    updateRuntimeContext(runtime);

    streamingContent_.clear();
    streamingThinking_.clear();
    streamingThinkingExpanded_ = false;
    streamingMarkdown_ = {}; streamingMarkdownSource_.clear();
    lastError_.clear();
    turnActive_ = true;
    ensureSessionPulseTimer();
    streaming_ = false;
    stickToBottom_ = true;
    scrollY_ = 0;
    maxScroll_ = 0;
    contextTokens_ = runtime.contextTokens;
    contextWindow_ = runtime.contextWindow;
    contextPercent_ = runtime.contextPercent;

    const domain::Persona* persona = activePersona();
    const std::string systemPrompt =
        persona == nullptr ? std::string()
                           : application::PromptBuilder::personaPrompt(*persona);
    const domain::PersonaToolPolicy toolPolicy =
        persona == nullptr ? domain::PersonaToolPolicy{} : persona->toolPolicy;
    if (createdSession) {
        std::string stateError;
        if (!controller_->saveSessionState(session_, stateError)) {
            core::logWarn("session state save failed: " + stateError);
        }
    }
    std::string error;
    const bool streamOutput = persona == nullptr || persona->streamOutput;
    const domain::Workspace* activeWorkspace = controller_->activeWorkspace();
    const bool remoteWorkspace = activeWorkspace != nullptr &&
                                 activeWorkspace->isRemote();
    const std::string localWorkspacePath =
        remoteWorkspace ? defaultWorkspacePath_ : activeWorkspacePath();
    if (!runtime.service->startTurn(currentConnection(), runtime.messages,
                                    streamOutput, localWorkspacePath, 25,
                                    systemPrompt, toolPolicy,
                                    settings_.approvalMode, session_.mode,
                                    session_.todos,
                                    sessionScratchDir(session_.uuid),
                                    subagents_.get(), error,
                                    remoteWorkspace ? activeWorkspace->hostId
                                                    : std::string(),
                                    remoteWorkspace ? activeWorkspace->remoteRoot
                                                    : std::string())) {
        runtime.service->setTurnActive(false);
        turnActive_ = false;
        streaming_ = false;
        stopSessionPulseTimerIfIdle();
        showToast(L"无法开始请求：" + core::toWide(error));
    }
    saveActiveViewToRuntime();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::stopCurrent() {
    if (!turnActive_) return;
    if (auto* runtime = activeRuntime(); runtime != nullptr) {
        if (subagents_) subagents_->cancelSession(runtime->meta.uuid);
        if (runtime->service) runtime->service->cancelTurn();
    }
    showToast(L"正在停止");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::onCompactDone(LPARAM lParam) {
    std::unique_ptr<CompactPayload> payload(
        reinterpret_cast<CompactPayload*>(lParam));
    if (!payload) return;
    SessionRuntime* runtime = runtimeFor(payload->sessionId);
    if (runtime == nullptr) return;
    const bool stale = runtime->service->compactStale(runtime->messages.size());
    runtime->service->finishCompact();

    const bool active = runtime->meta.uuid == sessionRegistry_.activeId();
    if (active) compacting_ = false;
    if (!payload->ok) {
        if (active) showToast(L"压缩失败" + core::toWide(payload->error));
        return;
    }
    if (stale) {
        if (active) showToast(L"压缩结果已过期，已保留当前会话");
        return;
    }

    domain::CompactInfo info;
    if (!payload->result.messages.empty() &&
        payload->result.messages.front().compact) {
        info = payload->result.messages.front().compactInfo;
    }
    if (info.trigger.empty()) info.trigger = "manual";

    persistence_.flush();
    if (!runtime->meta.path.empty() && !payload->result.messages.empty()) {
        std::vector<domain::Message> tail(payload->result.messages.begin() + 1,
                                          payload->result.messages.end());
        std::string persistError;
        if (!controller_->appendCompact(runtime->meta, payload->result.summary, tail,
                                        info, persistError)) {
            core::logWarn("compact append failed: " + persistError);
        }
    }

    runtime->messages = std::move(payload->result.messages);
    applyCompaction(*runtime, info.trigger);
}

void AppWindow::onScheduleDue(LPARAM lParam) {
    std::unique_ptr<ScheduleDuePayload> payload(
        reinterpret_cast<ScheduleDuePayload*>(lParam));
    if (!payload || scheduleService_ == nullptr || scheduleService_ == nullptr) return;
    storage::ScheduleTask task;
    bool found = false;
    for (const auto& item : scheduleService_->tasks()) {
        if (item.id == payload->taskId) {
            task = item;
            found = true;
            break;
        }
    }
    if (!found) return;
    const domain::Persona* taskPersona = controller_->findPersona(task.personaId);
    if (taskPersona == nullptr) taskPersona = activePersona();
    if (taskPersona == nullptr) {
        scheduleService_->setResult(task.id, "failed: persona not found", {});
        core::logWarn("scheduled run skipped: persona not found");
        return;
    }
    std::string workspaceId = task.workspaceId;
    std::string workspacePath = task.workspace;
    if (workspacePath.empty()) {
        for (const auto& workspace : taskPersona->workspaces) {
            if ((!workspaceId.empty() && workspace.id == workspaceId) ||
                (workspaceId.empty() && workspace.id == taskPersona->lastWorkspaceId)) {
                workspacePath = workspace.path;
                if (workspaceId.empty()) workspaceId = workspace.id;
                break;
            }
        }
    }
    if (workspacePath.empty() && !taskPersona->workspaces.empty()) {
        workspacePath = taskPersona->workspaces.front().path;
        workspaceId = taskPersona->workspaces.front().id;
    }
    const std::string systemPrompt =
        application::PromptBuilder::personaPrompt(*taskPersona);
    const domain::PersonaToolPolicy taskPolicy =
        application::composeTaskToolPolicy(taskPersona->toolPolicy,
                                           task.allowedTools);
    const domain::ApprovalMode taskApproval =
        domain::resolveTaskApprovalMode(task.approvalMode, settings_.approvalMode);
    std::string error;
    if (!scheduleService_->startRun(task.id, task.title, task.prompt,
                                 currentConnection(), workspacePath, false,
                                 systemPrompt, taskPolicy, taskApproval,
                                 taskPersona->id, workspaceId, error)) {
        scheduleService_->setResult(task.id, "failed: " + error, {});
        core::logWarn("scheduled run failed: " + error);
    }
}

void AppWindow::onScheduleDone(LPARAM lParam) {
    std::unique_ptr<ScheduleDonePayload> payload(
        reinterpret_cast<ScheduleDonePayload*>(lParam));
    if (!payload) return;
    const app::ScheduledResult& result = payload->result;
    if (scheduleService_ != nullptr) {
        scheduleService_->setResult(result.taskId, result.ok ? result.summary : result.error,
                              result.usedTools);
    }
    addActivity(result.ok ? L"定时任务完成" : L"定时任务失败",
                shortened(core::toWide(result.title), 32), result.ok ? 2 : 1);
    showToast((result.ok ? L"定时任务完成" : L"定时任务失败") +
              shortened(core::toWide(result.title), 28));
    reloadSessions(-1);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::onChatEvent(LPARAM lParam) {
    std::unique_ptr<ChatEventPayload> payload(
        reinterpret_cast<ChatEventPayload*>(lParam));
    if (!payload) return;
    SessionRuntime* runtime = runtimeFor(payload->sessionId);
    if (runtime == nullptr) return;
    const app::ChatEvent& event = payload->event;
    const bool active = runtime->meta.uuid == sessionRegistry_.activeId();

    auto syncActive = [&] {
        if (!active) return;
        session_ = runtime->meta;
        streamingContent_ = runtime->streamingContent;
        streamingThinking_ = runtime->streamingThinking;
        streaming_ = runtime->service->streaming();
        turnActive_ = runtime->service->turnActive();
        lastError_ = runtime->lastError;
        totalTokens_ = runtime->totalTokens;
        lastPromptTokens_ = runtime->lastPromptTokens;
        lastCompletionTokens_ = runtime->lastCompletionTokens;
        lastCachedTokens_ = runtime->lastCachedTokens;
        contextTokens_ = runtime->contextTokens;
        contextWindow_ = runtime->contextWindow;
        contextPercent_ = runtime->contextPercent;
        stickToBottom_ = runtime->stickToBottom;
        if (runtime->waitingApproval) {
            approvalOpen_ = true;
            approvalId_ = runtime->approvalId;
            approvalTool_ = core::toWide(runtime->approvalTool);
            approvalDetail_ = core::toWide(runtime->approvalDetail);
        } else {
            approvalOpen_ = false;
            approvalId_ = 0;
        }
        if (runtime->service->turnActive() || runtime->waitingApproval) {
            ensureSessionPulseTimer();
        } else {
            stopSessionPulseTimerIfIdle();
        }
    };

    switch (event.type) {
        case app::ChatEvent::Type::ToolStarted: {
            if (active && !settingsOpen_ && !closePrompt_ && !approvalOpen_ &&
                !imageViewerOpen_) {
                if (!remoteWorkspaceOpen_ || remoteTab_ != RemoteTab::Execution) {
                    openRemoteWorkspace(RemoteTab::Execution);
                }
                ensureRemoteConsole();
            }
            appendRemoteToolStarted(*runtime, event);
            return;
        }
        case app::ChatEvent::Type::ToolOutput: {
            appendRemoteToolOutput(*runtime, event);
            return;
        }
        case app::ChatEvent::Type::ToolProgress: {
            appendRemoteToolProgress(*runtime, event);
            return;
        }
        case app::ChatEvent::Type::Delta: {
            if (!runtime->service->turnActive()) return;
            if (!runtime->service->streaming()) {
                runtime->service->setStreaming(true);
                runtime->streamingContent.clear();
                runtime->streamingThinking.clear();
            }
            if (!event.content.empty()) runtime->streamingContent += event.content;
            if (!event.thinking.empty()) runtime->streamingThinking += event.thinking;
            runtime->stickToBottom = true;
            if (!active) return;
            streaming_ = true;
            stickToBottom_ = true;
            if (streamTimer_ == 0) {
                streamTimer_ = ::SetTimer(hwnd_, kStreamTimerId, kStreamFlushMs, nullptr);
            }
            return;
        }
        case app::ChatEvent::Type::AssistantMessage: {
            runtime->service->setStreaming(false);
            const domain::Message& message = event.message;
            const bool storedMessage = !message.content.empty() ||
                                       !message.reasoning.empty() ||
                                       !message.toolCalls.empty();
            if (storedMessage) {
                runtime->messages.push_back(message);
                ensureImageKeys(runtime->messages.back());
                if (runtime->messageTokens < 0) {
                    refreshRuntimeMessageTokens(*runtime);
                } else {
                    runtime->messageTokens += domain::estimateMessageTokens(message);
                }
                persistRuntimeMessage(*runtime, message);
                updateRuntimeContext(*runtime);
                if (!active && !message.toolCalls.empty()) {
                    std::wstring names;
                    for (const auto& call : message.toolCalls) {
                        if (!names.empty()) names += L", ";
                        names += core::toWide(call.name);
                    }
                    addActivity(L"工具调用 · " + std::to_wstring(message.toolCalls.size()),
                                names, 0);
                }
            }
            runtime->streamingContent.clear();
            runtime->streamingThinking.clear();
            runtime->stickToBottom = true;
            if (active) {
                if (streamTimer_ != 0) {
                    ::KillTimer(hwnd_, kStreamTimerId);
                    streamTimer_ = 0;
                }
                streaming_ = false;
                streamingContent_.clear();
                streamingThinking_.clear();
                streamingMarkdown_ = {};
                streamingMarkdownSource_.clear();
                if (storedMessage) {
                    appendActiveMessage(message);
                    thinkingExpanded_.resize(messages_.size(), false);
                    thinkingExpanded_.back() = streamingThinkingExpanded_;
                }
                streamingThinkingExpanded_ = false;
                updateContextUsage();
                if (!message.toolCalls.empty()) {
                    std::wstring names;
                    for (const auto& call : message.toolCalls) {
                        if (!names.empty()) names += L", ";
                        names += core::toWide(call.name);
                    }
                    addActivity(L"工具调用 · " + std::to_wstring(message.toolCalls.size()),
                                names, 0);
                }
                ::InvalidateRect(hwnd_, nullptr, FALSE);
            } else {
                ::InvalidateRect(hwnd_, &sidebar_, FALSE);
            }
            return;
        }
        case app::ChatEvent::Type::ToolResult: {
            appendRemoteToolResult(*runtime, event);
            runtime->messages.push_back(event.message);
            ensureImageKeys(runtime->messages.back());
            if (runtime->messageTokens < 0) {
                refreshRuntimeMessageTokens(*runtime);
            } else {
                runtime->messageTokens +=
                    domain::estimateMessageTokens(event.message);
            }
            persistRuntimeMessage(*runtime, event.message);
            updateRuntimeContext(*runtime);
            runtime->stickToBottom = true;
            if (!active) {
                ::InvalidateRect(hwnd_, &sidebar_, FALSE);
                return;
            }
            appendActiveMessage(event.message);
            thinkingExpanded_.resize(messages_.size(), false);
            if (event.message.toolName == "save_memory") reloadMemory();
            updateContextUsage();
            addActivity(L"工具结果 · " + core::toWide(event.message.toolName),
                        firstLine(core::toWide(event.message.content)), 0);
            const std::string& toolName = event.message.toolName;
            if (toolName == "write_file" || toolName == "edit_file" ||
                toolName == "apply_patch" || toolName == "delete_path" ||
                toolName == "move_path" || toolName == "copy_path" ||
                toolName == "archive_extract" || toolName == "undo_edit") {
                refreshUndoAvailability();
            }
            if (jobsTimer_ == 0 &&
                agent::JobManager::instance().runningCount() > 0) {
                jobsTimer_ = ::SetTimer(hwnd_, kJobsTimerId, 700, nullptr);
            }
            stickToBottom_ = true;
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        case app::ChatEvent::Type::Todo: {
            runtime->meta.todos = event.todos;
            persistSessionState(runtime->meta);
            if (active) {
                session_.todos = event.todos;
                if (!settingsOpen_ && !approvalOpen_) {
                    ::InvalidateRect(hwnd_, &inspector_, FALSE);
                }
                addActivity(L"待办更新",
                            std::to_wstring(event.todos.items.size()) + L" 项", 0);
            } else {
                ::InvalidateRect(hwnd_, &sidebar_, FALSE);
            }
            return;
        }
        case app::ChatEvent::Type::Usage:
            runtime->lastPromptTokens = event.usage.promptTokens;
            runtime->lastCompletionTokens = event.usage.completionTokens;
            runtime->lastCachedTokens = event.usage.cachedTokens;
            if (active) {
                lastPromptTokens_ = runtime->lastPromptTokens;
                lastCompletionTokens_ = runtime->lastCompletionTokens;
                lastCachedTokens_ = runtime->lastCachedTokens;
                ::InvalidateRect(hwnd_, &transcript_, FALSE);
            }
            return;
        case app::ChatEvent::Type::Compact: {
            if (event.compactedMessages.empty()) return;
            domain::CompactInfo info;
            if (event.compactedMessages.front().compact) {
                info = event.compactedMessages.front().compactInfo;
            }
            if (info.trigger.empty()) info.trigger = "auto";
            persistence_.flush();
            if (!runtime->meta.path.empty()) {
                std::vector<domain::Message> tail(event.compactedMessages.begin() + 1,
                                                  event.compactedMessages.end());
                std::string persistError;
                if (!controller_->appendCompact(runtime->meta, event.compactSummary, tail,
                                                info, persistError)) {
                    core::logWarn("auto compact append failed: " + persistError);
                }
            }
            runtime->messages = event.compactedMessages;
            applyCompaction(*runtime, info.trigger);
            return;
        }
        case app::ChatEvent::Type::Done:
            runtime->service->setTurnActive(false);
            runtime->service->setStreaming(false);
            runtime->waitingApproval = false;
            runtime->approvalId = 0;
            runtime->approvalTool.clear();
            runtime->approvalDetail.clear();
            runtime->failed = false;
            runtime->unread = !active;
            runtime->streamingContent.clear();
            runtime->streamingThinking.clear();
            runtime->lastError.clear();
            runtime->totalTokens = event.usage.totalTokens;
            runtime->lastPromptTokens = event.usage.promptTokens;
            runtime->lastCompletionTokens = event.usage.completionTokens;
            runtime->lastCachedTokens = event.usage.cachedTokens;
            updateRuntimeContext(*runtime);
            syncActive();
            if (active) refreshUndoAvailability();
            if (active) {
                if (streamTimer_ != 0) {
                    ::KillTimer(hwnd_, kStreamTimerId);
                    streamTimer_ = 0;
                }
                streamingContent_.clear();
                streamingThinking_.clear();
                streamingMarkdown_ = {}; streamingMarkdownSource_.clear();
                lastError_.clear();
                updateContextUsage();
                addActivity(L"对话完成",
                            L"tokens " + std::to_wstring(event.usage.totalTokens), 2);
                stickToBottom_ = true;
                ::InvalidateRect(hwnd_, nullptr, FALSE);
            } else {
                ::InvalidateRect(hwnd_, &sidebar_, FALSE);
            }
            stopSessionPulseTimerIfIdle();
            return;
        case app::ChatEvent::Type::Warning: {
            if (active) {
                addActivity(L"提示", core::toWide(event.error), 1);
                if (!event.error.empty()) showToast(core::toWide(event.error));
            }
            return;
        }
        case app::ChatEvent::Type::Error:
        case app::ChatEvent::Type::Cancelled: {
            runtime->service->setTurnActive(false);
            runtime->service->setStreaming(false);
            runtime->waitingApproval = false;
            runtime->approvalId = 0;
            runtime->approvalTool.clear();
            runtime->approvalDetail.clear();
            runtime->failed = event.type == app::ChatEvent::Type::Error;
            runtime->unread = !active;
            if (!runtime->streamingContent.empty() ||
                !runtime->streamingThinking.empty()) {
                domain::Message partial;
                partial.role = "assistant";
                partial.content = runtime->streamingContent;
                partial.reasoning = runtime->streamingThinking;
                runtime->messages.push_back(partial);
                if (runtime->messageTokens < 0) {
                    refreshRuntimeMessageTokens(*runtime);
                } else {
                    runtime->messageTokens += domain::estimateMessageTokens(partial);
                }
                persistRuntimeMessage(*runtime, partial);
                updateRuntimeContext(*runtime);
                if (active) appendActiveMessage(partial);
            }
            runtime->lastError = event.type == app::ChatEvent::Type::Error
                                     ? event.error
                                     : "已停";
            syncActive();
            if (active) {
                if (streamTimer_ != 0) {
                    ::KillTimer(hwnd_, kStreamTimerId);
                    streamTimer_ = 0;
                }
                thinkingExpanded_.resize(messages_.size(), false);
                if (!thinkingExpanded_.empty()) {
                    thinkingExpanded_.back() = streamingThinkingExpanded_;
                }
                streamingThinkingExpanded_ = false;
                lastError_ = runtime->lastError;
                addActivity(event.type == app::ChatEvent::Type::Error ? L"请求失败"
                                                                      : L"已停",
                            core::toWide(lastError_), 1);
                streamingContent_.clear();
                streamingThinking_.clear();
                streamingMarkdown_ = {}; streamingMarkdownSource_.clear();
                stickToBottom_ = true;
                ::InvalidateRect(hwnd_, nullptr, FALSE);
            } else {
                ::InvalidateRect(hwnd_, &sidebar_, FALSE);
            }
            stopSessionPulseTimerIfIdle();
            return;
        }
    }
}

void AppWindow::onApprovalRequest(LPARAM lParam) {
    std::unique_ptr<ApprovalPayload> payload(
        reinterpret_cast<ApprovalPayload*>(lParam));
    if (!payload) return;
    SessionRuntime* runtime = runtimeFor(payload->sessionId);
    if (runtime == nullptr) return;
    runtime->waitingApproval = true;
    runtime->approvalId = payload->id;
    runtime->approvalTool = payload->tool;
    runtime->approvalDetail = payload->detail;
    ensureSessionPulseTimer();
    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
    if (payload->sessionId != sessionRegistry_.activeId()) return;
    approvalOpen_ = true;
    approvalId_ = payload->id;
    core::logInfo("approval requested: " + payload->tool);
    approvalTool_ = core::toWide(payload->tool);
    approvalDetail_ = core::toWide(payload->detail);
    approvalScopeLabel_ = core::toWide(payload->scopeLabel);
    settingsOpen_ = false;
    closePrompt_ = false;
    updateChildVisibility();
    setFocusItem(FocusItem{Hit::ApprovalAllow, -1, nullptr});
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::respondApproval(app::ApprovalDecision decision) {
    if (!approvalOpen_) return;
    SessionRuntime* runtime = activeRuntime();
    if (runtime == nullptr || !runtime->service) return;
    core::logInfo("approval response: " + std::to_string(static_cast<int>(decision)));
    runtime->service->respondApproval(runtime->approvalId, decision);
    runtime->waitingApproval = false;
    runtime->approvalId = 0;
    approvalOpen_ = false;
    approvalId_ = 0;
    stopSessionPulseTimerIfIdle();
    updateChildVisibility();
    setFocusItem(FocusItem{Hit::None, -1, edComposer_});
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::paintApproval() {
    renderer_.fill(rectF(client_), theme_.overlay);
    renderer_.fillRound(rectF(approvalCard_), static_cast<float>(S(14)), theme_.surface);
    renderer_.strokeRound(rectF(approvalCard_), static_cast<float>(S(14)),
                          theme_.border, 1.0f);
    const int pad = S(28);
    drawTextIn(L"工具调用需要确", 17, false,
               R(approvalCard_.left + pad, approvalCard_.top + S(22),
                 approvalCard_.right - pad, approvalCard_.top + S(48)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);
    drawTextIn(L"工具" + approvalTool_, 12, false,
               R(approvalCard_.left + pad, approvalCard_.top + S(54),
                 approvalCard_.right - pad, approvalCard_.top + S(82)),
               theme_.subtext, HAlign::Left, VAlign::Middle, false, 500);
    renderer_.fillRound(rectF(approvalDetailBox_), static_cast<float>(S(8)),
                        theme_.surfaceAlt);
    renderer_.strokeRound(rectF(approvalDetailBox_), static_cast<float>(S(8)),
                          theme_.border, 1.0f);
    renderer_.pushClip(rectF(inset(approvalDetailBox_, S(8))));
    drawTextIn(approvalDetail_, 11, true, inset(approvalDetailBox_, S(10)),
               theme_.text, HAlign::Left, VAlign::Top, true);
    renderer_.popClip();
    const std::wstring scopeHint =
        approvalScopeLabel_.empty()
            ? L"允许一次仅本次；本会话允许会记住该工具"
            : L"允许一次仅本次；本会话允许仅记住" + approvalScopeLabel_;
    drawTextIn(scopeHint, 10, false,
               R(approvalDetailBox_.left, approvalDetailBox_.bottom + S(8),
                 approvalDetailBox_.right, approvalDetailBox_.bottom + S(26)),
               theme_.faint, HAlign::Left, VAlign::Middle);
    drawButton(approvalDeny_, L"拒绝", 3, true, hot_ == Hit::ApprovalDeny);
    drawButton(approvalSession_, L"本会话允", 1, true,
               hot_ == Hit::ApprovalSession);
    drawButton(approvalAllow_, L"允许一", 0, true, hot_ == Hit::ApprovalAllow);
}

void AppWindow::openSettings() {
    if (approvalOpen_) return;
    if (settingsOpen_) return;
    settingsOpen_ = true;
    closePrompt_ = false;
    settingsTab_ = 0;
    themeDraftId_ = settings_.themeId;
    approvalModeDraft_ = settings_.approvalMode;
    scheduleJsonView_ = false;
    scheduleSelectedId_.clear();
    toolJsonView_ = false;
    settingsFormatDraft_ = api::normalizeApiFormat(settings_.connection.apiFormat);
    settingsReasoningDraft_ = settings_.connection.reasoningLevel;
    const auto selectCombo = [](HWND combo, const char* const* values, int count,
                                const std::string& current) {
        if (combo == nullptr) return;
        int index = 0;
        for (int i = 0; i < count; ++i) {
            if (current == values[i]) {
                index = i;
                break;
            }
        }
        ::SendMessageW(combo, CB_SETCURSEL, index, 0);
    };
    selectCombo(comboFormat_, kFormatValues, 3, settingsFormatDraft_);
    selectCombo(comboReasoning_, kReasoningValues, 5, settingsReasoningDraft_);
    if (edBase_ != nullptr) {
        ::SetWindowTextW(edBase_, core::toWide(settings_.connection.baseUrl).c_str());
    }
    if (edProviderName_ != nullptr) {
        ::SetWindowTextW(edProviderName_,
                        core::toWide(settings_.connection.name).c_str());
    }
    if (edModel_ != nullptr) {
        ::SetWindowTextW(edModel_, core::toWide(settings_.connection.model).c_str());
    }
    if (edContext_ != nullptr) {
        const int64_t effective =
            settings_.connection.contextWindow > 0
                ? settings_.connection.contextWindow
                : defaultModelContext(settings_.connection.model);
        const std::wstring value =
            effective > 0 ? std::to_wstring(effective) : std::wstring();
        ::SetWindowTextW(edContext_, value.c_str());
    }
    if (edKey_ != nullptr) {
        ::SetWindowTextW(edKey_, core::toWide(apiKey_).c_str());
    }
    if (edTools_ != nullptr) {
        std::wstring toolsText;
        std::ifstream input(std::filesystem::path(toolsConfigPath()), std::ios::binary);
        if (input) {
            std::ostringstream buffer;
            buffer << input.rdbuf();
            toolsText = core::toWide(buffer.str());
        }
        if (toolsText.empty()) toolsText = kToolsTemplate;
        ::SetWindowTextW(edTools_, toolsText.c_str());
    }
    reloadMemory();
    if (edMemory_ != nullptr) {
        ::SendMessageW(edMemory_, EM_SETLIMITTEXT, 1024 * 1024, 0);
        ::SetWindowTextW(edMemory_, core::toWide(memory_.memory()).c_str());
    }
    if (edSchedule_ != nullptr) {
        std::wstring scheduleText;
        if (scheduleService_ != nullptr) {
            std::ifstream input(std::filesystem::path(scheduleService_->path()), std::ios::binary);
            if (input) {
                std::ostringstream buffer;
                buffer << input.rdbuf();
                scheduleText = core::toWide(buffer.str());
            }
        }
        if (scheduleText.empty()) scheduleText = kScheduleTemplate;
        ::SetWindowTextW(edSchedule_, scheduleText.c_str());
    }
    refreshLogView();
    refreshPersonaCombo();
    loadPersonaEditor();
    refreshProviderCombo();
    reloadModelCandidates();
    refreshSshHostCombo();
    loadSshHost();
    updateChildVisibility();
    layout();
    layoutControls();
    modelListTopIndex_ = -1;
    modelCellEditRow_ = -1;
    modelListScrollAt_ = 0;
    if (modelListTimer_ == 0) {
        modelListTimer_ =
            ::SetTimer(hwnd_, kModelListTimerId, kModelListTimerMs, nullptr);
    }
    if (edBase_ != nullptr) {
        ::SetFocus(edBase_);
        ::SendMessageW(edBase_, EM_SETSEL, 0, -1);
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::closeSettings() {
    if (!settingsOpen_) return;
    personaDirty_ = false;
    settingsOpen_ = false;
    themeDraftId_ = settings_.themeId;
    approvalModeDraft_ = settings_.approvalMode;
    applyToolSettings();
    applyTheme();
    modelCellEditRow_ = -1;
    modelListScrollAt_ = 0;
    if (modelListTimer_ != 0) {
        ::KillTimer(hwnd_, kModelListTimerId);
        modelListTimer_ = 0;
    }
    updateChildVisibility();
    setFocusItem(FocusItem{Hit::Settings, -1, nullptr});
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::saveSettingsFromDialog() {
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };

    const std::wstring baseUrl = trimWhitespace(readEdit(edBase_));
    const std::wstring providerName = trimWhitespace(readEdit(edProviderName_));
    const std::wstring model = trimWhitespace(readEdit(edModel_));
    const std::wstring key = trimWhitespace(readEdit(edKey_));
    const std::wstring contextText = trimWhitespace(readEdit(edContext_));

    if (baseUrl.rfind(L"http://", 0) != 0 && baseUrl.rfind(L"https://", 0) != 0) {
        showToast(L"Base URL 必须以 http:// 或 https:// 开头");
        return;
    }
    if (model.empty()) {
        showToast(L"模型名称不能为空");
        return;
    }
    int64_t contextWindow = 0;
    if (!contextText.empty()) {
        wchar_t* end = nullptr;
        const long long value = std::wcstoll(contextText.c_str(), &end, 10);
        if (end == contextText.c_str() || *end != L'\0' || value < 1000 ||
            value > 10000000) {
            showToast(L"上下文窗口需在 1000-10000000 之间的整数");
            return;
        }
        contextWindow = static_cast<int64_t>(value);
    }
    const std::string modelId = core::toUtf8(model);
    if (contextWindow > 0 && contextWindow == defaultModelContext(modelId)) {
        contextWindow = 0;
    }

    settings_.connection.baseUrl = core::toUtf8(baseUrl);
    settings_.connection.model = core::toUtf8(model);
    settings_.connection.apiFormat = api::normalizeApiFormat(settingsFormatDraft_);
    settings_.connection.reasoningLevel = settingsReasoningDraft_;
    settings_.connection.contextWindow = contextWindow;
    const int providerIndex = activeProviderIndex();
    std::string secretName = "default";
    if (providerIndex >= 0) {
        auto& provider = settings_.providers[static_cast<size_t>(providerIndex)];
        provider.baseUrl = settings_.connection.baseUrl;
        provider.model = settings_.connection.model;
        provider.apiFormat = settings_.connection.apiFormat;
        provider.reasoningLevel = settings_.connection.reasoningLevel;
        provider.contextWindow = settings_.connection.contextWindow;
        if (!providerName.empty()) {
            provider.name = core::toUtf8(providerName);
        }
        if (provider.name.empty() || provider.name.rfind("供应?", 0) == 0) {
            provider.name = deriveProviderName(provider.baseUrl);
        }
        settings_.connection.name = provider.name;
        settings_.activeProvider = provider.id;
        secretName = providerSecretName(provider.id);
    }
    const std::string keyUtf8 = core::toUtf8(key);
    std::string error;
    if (!secrets_.save(secretName, keyUtf8, error)) {
        showToast(L"保存密钥失败" + core::toWide(error));
        return;
    }
    apiKey_ = keyUtf8;
    syncWorkspaceList();
    storeModelCandidatesToActiveProvider();
    if (!controller_->saveSettings(settings_)) {
        showToast(L"保存配置失败");
        return;
    }
    loadToolPlugins();
    reloadSkills();
    reloadMemory();
    applyProviderModelOverrides();
    updateContextUsage();
    showToast(L"连接已保");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

std::wstring AppWindow::toolsConfigPath() const {
    return core::joinPath(core::appDataDir(), L"tools.json");
}

void AppWindow::saveCurrentSettingsTab() {
    if (!themeDraftId_.empty() && themeDraftId_ != settings_.themeId) {
        settings_.themeId = themeDraftId_;
    }
    switch (settingsTab_) {
        case 0:
            savePersonaFromDialog();
            break;
        case 1:
            saveSettingsFromDialog();
            break;
        case 2: {
            const bool approvalModeChanged =
                settings_.approvalMode != approvalModeDraft_;
            settings_.approvalMode = approvalModeDraft_;
            if (approvalModeChanged) {
                for (auto& [id, runtime] : sessionRegistry_.all()) {
                    (void)id;
                    if (runtime->service) runtime->service->clearSessionApprovals();
                }
            }
            if (controller_ != nullptr) controller_->saveSettings(settings_);
            applyToolSettings();
            const bool hasPlugin = pluginToolIndex_ >= 0;
            savePluginTool();
            if (!hasPlugin) {
                refreshToolList();
                showToast(L"审批等级已保存");
            }
            break;
        }
        case 3:
            reloadSkills();
            refreshSkillDetail();
            showToast(L"技能已重新扫描");
            break;
        case 4:
            saveMcpSettingsFromDialog();
            break;
        case 5:
            saveMemorySettingsFromDialog();
            break;
        case 6:
            if (scheduleJsonView_) saveScheduleSettingsFromDialog();
            else saveScheduleEditor();
            break;
        case 7:
            saveSshSettingsFromDialog();
            break;
        case 8:
            refreshLogView();
            break;
        case 9:
            settings_.themeId = themeDraftId_.empty() ? settings_.themeId
                                                      : themeDraftId_;
            applyTheme();
            if (controller_ != nullptr) controller_->saveSettings(settings_);
            showToast(L"主题已应用");
            break;
        case 10:
            if (subagentJsonView_) {
                saveSubagentSettingsEditor();
            } else {
                saveSubagentVisualSettings();
            }
            break;
        default:
            break;
    }
    personaDirty_ = false;
}

void AppWindow::loadSubagentSettingsEditor() {
    if (edSubagentJson_ == nullptr || !subagents_) return;
    ::SetWindowTextW(edSubagentJson_, core::toWide(subagents_->configJson()).c_str());
    ::SendMessageW(edSubagentJson_, EM_SETSEL, 0, 0);
}

bool AppWindow::saveSubagentSettingsEditor() {
    if (edSubagentJson_ == nullptr || !subagents_) return false;
    const int length = ::GetWindowTextLengthW(edSubagentJson_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edSubagentJson_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    std::string error;
    if (!subagents_->applyConfigJson(core::toUtf8(text), error)) {
        showToast(L"保存子代理配置失败：" + core::toWide(error));
        return false;
    }
    loadSubagentSettingsEditor();
    showToast(subagents_->available() ? L"子代理配置已保存并启用"
                                      : L"子代理配置已保存，当前未启用");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void AppWindow::refreshSubagentProfileList() {
    if (listSubagentProfiles_ == nullptr) return;
    ::SendMessageW(listSubagentProfiles_, LB_RESETCONTENT, 0, 0);
    for (const auto& profile : subagentDraft_.profiles) {
        const std::wstring label =
            (profile.enabled ? L"[x] " : L"[ ] ") + core::toWide(profile.name) +
            L"  (" + core::toWide(profile.id) + L")";
        ::SendMessageW(listSubagentProfiles_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
    }
    if (subagentProfileIndex_ >= 0 &&
        subagentProfileIndex_ < static_cast<int>(subagentDraft_.profiles.size())) {
        ::SendMessageW(listSubagentProfiles_, LB_SETCURSEL,
                       static_cast<WPARAM>(subagentProfileIndex_), 0);
    }
}

void AppWindow::selectSubagentProfile(int index) {
    if (index < 0 || index >= static_cast<int>(subagentDraft_.profiles.size())) return;
    if (index == subagentProfileIndex_) return;
    saveSubagentProfileDraft();
    subagentProfileIndex_ = index;
    loadSubagentProfileEditor();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::loadSubagentVisualSettings() {
    if (!subagents_) return;
    subagentDraft_ = subagents_->config();
    if (subagentDraft_.profiles.empty()) {
        subagentDraft_ = domain::defaultSubagentConfig();
    }
    subagentProfileIndex_ = std::clamp(
        subagentProfileIndex_, 0,
        std::max(0, static_cast<int>(subagentDraft_.profiles.size()) - 1));
    const auto setCheck = [](HWND control, bool value) {
        if (control != nullptr) {
            ::SendMessageW(control, BM_SETCHECK,
                           value ? BST_CHECKED : BST_UNCHECKED, 0);
        }
    };
    const auto setEdit = [](HWND control, const std::wstring& value) {
        if (control != nullptr) ::SetWindowTextW(control, value.c_str());
    };
    const auto& s = subagentDraft_.settings;
    setCheck(chkSubagentAuto_, s.autoDelegate);
    setCheck(chkSubagentHttp_, s.allowHttp);
    setCheck(chkSubagentSsh_, s.allowSshRead);
    setCheck(chkSubagentApprove_, s.autoApproveReadonly);
    setCheck(chkSubagentWait_, s.requireWaitBeforeFinal);
    setCheck(chkSubagentPersist_, s.persistReports);
    setEdit(edSubagentMaxConcurrent_, std::to_wstring(s.maxConcurrent));
    setEdit(edSubagentQueue_, std::to_wstring(s.queueLimit));
    setEdit(edSubagentTimeout_, std::to_wstring(s.timeoutSeconds));
    setEdit(edSubagentMaxSteps_, std::to_wstring(s.maxSteps));
    setEdit(edSubagentMaxFanout_, std::to_wstring(s.maxFanoutPerTurn));
    int contextIndex = 0;
    if (s.contextMode == "task_plus_summary") contextIndex = 1;
    else if (s.contextMode == "task_plus_selected") contextIndex = 2;
    if (comboSubagentContext_ != nullptr) {
        ::SendMessageW(comboSubagentContext_, CB_SETCURSEL,
                       static_cast<WPARAM>(contextIndex), 0);
    }
    refreshSubagentProfileList();
    loadSubagentProfileEditor();
    if (subagentJsonView_) loadSubagentSettingsEditor();
}

void AppWindow::loadSubagentProfileEditor() {
    if (subagentProfileIndex_ < 0 ||
        subagentProfileIndex_ >= static_cast<int>(subagentDraft_.profiles.size())) {
        return;
    }
    const auto& profile = subagentDraft_.profiles[static_cast<size_t>(subagentProfileIndex_)];
    const auto setCheck = [](HWND control, bool value) {
        if (control != nullptr) {
            ::SendMessageW(control, BM_SETCHECK,
                           value ? BST_CHECKED : BST_UNCHECKED, 0);
        }
    };
    const auto setEdit = [](HWND control, const std::wstring& value) {
        if (control != nullptr) ::SetWindowTextW(control, value.c_str());
    };
    setCheck(chkSubagentProfileEnabled_, profile.enabled);
    setCheck(chkSubagentProfileAuto_, profile.autoDelegate);
    setCheck(chkSubagentProfileMenu_, profile.showInMenu);
    setEdit(edSubagentProfileName_, core::toWide(profile.name));
    setEdit(edSubagentProfileModel_, core::toWide(profile.model));
    setEdit(edSubagentProfileTimeout_, std::to_wstring(profile.timeoutSeconds));
    setEdit(edSubagentProfileSteps_, std::to_wstring(profile.maxSteps));
    setEdit(edSubagentProfilePrompt_, core::toWide(profile.systemPrompt));
}

void AppWindow::saveSubagentProfileDraft() {
    if (subagentProfileIndex_ < 0 ||
        subagentProfileIndex_ >= static_cast<int>(subagentDraft_.profiles.size())) {
        return;
    }
    auto& profile = subagentDraft_.profiles[static_cast<size_t>(subagentProfileIndex_)];
    const auto readEdit = [](HWND control) -> std::wstring {
        if (control == nullptr) return {};
        const int length = ::GetWindowTextLengthW(control);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(control, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    const auto checked = [](HWND control) {
        return control != nullptr &&
               ::SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    };
    profile.enabled = checked(chkSubagentProfileEnabled_);
    profile.autoDelegate = checked(chkSubagentProfileAuto_);
    profile.showInMenu = checked(chkSubagentProfileMenu_);
    const std::string name = core::trimAscii(core::toUtf8(trimWhitespace(
        readEdit(edSubagentProfileName_))));
    if (!name.empty()) profile.name = name;
    profile.model = core::trimAscii(core::toUtf8(trimWhitespace(
        readEdit(edSubagentProfileModel_))));
    profile.timeoutSeconds = std::max(
        30, std::min(std::atoi(core::toUtf8(readEdit(edSubagentProfileTimeout_)).c_str()),
                     3600));
    profile.maxSteps = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentProfileSteps_)).c_str()),
                    50));
    profile.systemPrompt = core::toUtf8(readEdit(edSubagentProfilePrompt_));
}

bool AppWindow::saveSubagentVisualSettings() {
    if (!subagents_) return false;
    saveSubagentProfileDraft();
    const auto checked = [](HWND control) {
        return control != nullptr &&
               ::SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    };
    const auto readEdit = [](HWND control) -> std::wstring {
        if (control == nullptr) return {};
        const int length = ::GetWindowTextLengthW(control);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(control, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    auto& s = subagentDraft_.settings;
    s.autoDelegate = checked(chkSubagentAuto_);
    s.allowHttp = checked(chkSubagentHttp_);
    s.allowSshRead = checked(chkSubagentSsh_);
    s.autoApproveReadonly = checked(chkSubagentApprove_);
    s.requireWaitBeforeFinal = checked(chkSubagentWait_);
    s.persistReports = checked(chkSubagentPersist_);
    s.maxConcurrent = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentMaxConcurrent_)).c_str()), 8));
    s.queueLimit = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentQueue_)).c_str()), 64));
    s.timeoutSeconds = std::max(
        30, std::min(std::atoi(core::toUtf8(readEdit(edSubagentTimeout_)).c_str()), 3600));
    s.maxSteps = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentMaxSteps_)).c_str()), 50));
    s.maxFanoutPerTurn = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentMaxFanout_)).c_str()), 8));
    const int contextIndex = comboSubagentContext_ == nullptr
                                 ? 0
                                 : static_cast<int>(::SendMessageW(
                                       comboSubagentContext_, CB_GETCURSEL, 0, 0));
    s.contextMode = contextIndex == 1
                        ? "task_plus_summary"
                        : (contextIndex == 2 ? "task_plus_selected" : "task_only");
    std::string error;
    if (!subagents_->setConfig(subagentDraft_, error)) {
        showToast(L"保存子代理配置失败：" + core::toWide(error));
        return false;
    }
    loadSubagentVisualSettings();
    showToast(subagents_->available() ? L"子代理配置已保存并启用"
                                      : L"子代理配置已保存，当前未启用");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void AppWindow::toggleSubagentJsonView() {
    if (!subagentJsonView_) {
        if (!saveSubagentVisualSettings()) return;
        subagentJsonView_ = true;
        loadSubagentSettingsEditor();
    } else {
        if (!saveSubagentSettingsEditor()) return;
        subagentJsonView_ = false;
        loadSubagentVisualSettings();
    }
    updateChildVisibility();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::pickSubagentProfileTools() {
    saveSubagentProfileDraft();
    if (subagentProfileIndex_ < 0 ||
        subagentProfileIndex_ >= static_cast<int>(subagentDraft_.profiles.size())) {
        return;
    }
    auto& profile = subagentDraft_.profiles[static_cast<size_t>(subagentProfileIndex_)];
    const auto tools = domain::defaultSubagentTools();
    std::vector<std::wstring> items;
    std::vector<bool> checked;
    for (const auto& tool : tools) {
        items.push_back(core::toWide(tool));
        checked.push_back(std::find(profile.allowedTools.begin(),
                                    profile.allowedTools.end(),
                                    tool) != profile.allowedTools.end());
    }
    if (!platform::pickCheckList(hwnd_, L"选择子代理只读工具", items, checked)) return;
    profile.allowedTools.clear();
    for (size_t i = 0; i < tools.size() && i < checked.size(); ++i) {
        if (checked[i]) profile.allowedTools.push_back(tools[i]);
    }
    loadSubagentProfileEditor();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::enableRecommendedSubagents() {
    if (!subagents_) return;
    std::string error;
    if (!subagents_->enableRecommended(error)) {
        showToast(L"启用子代理失败：" + core::toWide(error));
        return;
    }
    if (subagentJsonView_) loadSubagentSettingsEditor();
    else loadSubagentVisualSettings();
    showToast(L"已启用 explore / review Profile，请在 人设 中允许子代理");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::reloadSubagentSettings() {
    if (!subagents_) return;
    std::string error;
    if (!subagents_->reload(error)) {
        showToast(L"重新加载失败：" + core::toWide(error));
        return;
    }
    if (subagentJsonView_) loadSubagentSettingsEditor();
    else loadSubagentVisualSettings();
    showToast(L"子代理配置已重新加载");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::setSettingsTab(int tab) {
    if (tab < 0 || tab > 10) return;
    settingsTab_ = tab;
    layout();
    updateChildVisibility();
    layoutControls();
    if (tab == 1) {
        modelListTopIndex_ = -1;
        modelCellEditRow_ = -1;
        modelListScrollAt_ = 0;
        if (modelListTimer_ == 0) {
            modelListTimer_ =
                ::SetTimer(hwnd_, kModelListTimerId, kModelListTimerMs, nullptr);
        }
    } else if (modelListTimer_ != 0) {
        ::KillTimer(hwnd_, kModelListTimerId);
        modelListTimer_ = 0;
    }
    if (tab == 2) refreshToolList();
    if (tab == 4 && mcpToolsView_) refreshMcpTools();
    if (tab == 6 && !scheduleJsonView_) refreshScheduleList();
    if (tab == 3) {
        reloadSkills();
        refreshSkillDetail();
    }
    if (tab == 0) {
        refreshPersonaCombo();
        loadPersonaEditor();
    }
    if (tab == 4) {
        loadMcpServers();
        refreshMcpList();
        loadMcpEditor();
    }
    if (tab == 10) {
        if (subagentJsonView_) loadSubagentSettingsEditor();
        else loadSubagentVisualSettings();
    }
    const int focusIndex = static_cast<int>(focusHit_);
    if (focusIndex >= static_cast<int>(Hit::SettingsTab0) &&
        focusIndex <= static_cast<int>(Hit::SettingsTab10)) {
        setFocusItem(FocusItem{static_cast<Hit>(static_cast<int>(Hit::SettingsTab0) + tab),
                               -1, nullptr});
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::refreshPersonaCombo() {
    if (comboPersona_ == nullptr || controller_ == nullptr) return;
    personaComboUpdating_ = true;
    ::SendMessageW(comboPersona_, CB_RESETCONTENT, 0, 0);
    int selection = 0;
    const auto& list = controller_->personas();
    for (size_t i = 0; i < list.size(); ++i) {
        const std::wstring label = core::toWide(
            list[i].name.empty() ? list[i].id : list[i].name);
        ::SendMessageW(comboPersona_, CB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
        if (list[i].id == controller_->activePersonaId()) {
            selection = static_cast<int>(i);
        }
    }
    ::SendMessageW(comboPersona_, CB_SETCURSEL, static_cast<WPARAM>(selection), 0);
    personaComboUpdating_ = false;
}

void AppWindow::loadPersonaEditor() {
    const domain::Persona* persona = activePersona();
    if (persona == nullptr) return;
    const auto setText = [](HWND edit, const std::string& value) {
        if (edit != nullptr) {
            ::SetWindowTextW(edit, multilineForEdit(value).c_str());
        }
    };
    setText(edPersonaName_, persona->name);
    setText(edPersonaTagline_, persona->tagline);
    setText(edPersonaAvatar_, persona->avatar);
    setText(edPersonaColor_, persona->color);
    setText(edPersonaGreeting_, persona->greeting);
    setText(edPersonaPlanTools_,
            core::toUtf8(joinPolicyList(
                persona->toolPolicy.planModeTools.empty()
                    ? domain::defaultPlanModeTools()
                    : persona->toolPolicy.planModeTools)));
    if (chkPersonaStream_ != nullptr) {
        ::SendMessageW(chkPersonaStream_, BM_SETCHECK,
                       persona->streamOutput ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    if (chkPersonaSubagents_ != nullptr) {
        ::SendMessageW(chkPersonaSubagents_, BM_SETCHECK,
                       persona->toolPolicy.subagentsEnabled ? BST_CHECKED : BST_UNCHECKED,
                       0);
    }
    personaToolDraft_ = persona->toolPolicy;
    int selectedCount = 0;
    for (const auto& tool : agent::ToolRegistry::instance().tools()) {
        if (tool.source == "mcp" || tool.source == "subagent") continue;
        if (agent::toolEnabledByPolicy(tool, personaToolDraft_)) ++selectedCount;
    }
    std::wstring toolSummary = L"已选 " + std::to_wstring(selectedCount) + L" 个工具";
    setText(edPersonaTools_, core::toUtf8(toolSummary));
    setText(edPersonaSkills_, core::toUtf8(joinPolicyList(persona->toolPolicy.allowedSkills)));
    setText(edPersonaMcp_,
            core::toUtf8(joinPolicyList(persona->toolPolicy.allowedMcpServers)));
    setText(edPersonaPrompt_, persona->systemPrompt);
    setText(edPersonaRules_, persona->behaviorRules);
    personaDirty_ = false;
}

void AppWindow::selectPersonaFromCombo(int index) {
    if (controller_ == nullptr || personaComboUpdating_) return;
    if (index < 0 || index >= static_cast<int>(controller_->personas().size())) return;
    const std::string id = controller_->personas()[static_cast<size_t>(index)].id;
    if (id != controller_->activePersonaId()) {
        switchPersona(index);
    }
    settings_.activePersonaId = controller_->activePersonaId();
    controller_->saveSettings(settings_);
    refreshPersonaCombo();
    loadPersonaEditor();
}

void AppWindow::savePersonaFromDialog() {
    if (controller_ == nullptr || activePersona() == nullptr) return;
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    domain::Persona updated = *activePersona();
    updated.name = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaName_))));
    if (updated.name.empty()) {
        showToast(L"人设名称不能为空");
        return;
    }
    updated.tagline =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaTagline_))));
    updated.avatar =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaAvatar_))));
    updated.color =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaColor_))));
    if (updated.color.empty() || updated.color.front() != '#' ||
        updated.color.size() != 7) {
        showToast(L"颜色格式应为 #RRGGBB");
        return;
    }
    updated.greeting =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaGreeting_))));
    updated.toolPolicy = personaToolDraft_;
    updated.streamOutput =
        chkPersonaStream_ == nullptr ||
        ::SendMessageW(chkPersonaStream_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    updated.toolPolicy.planModeTools = splitPolicyList(readEdit(edPersonaPlanTools_));
    updated.toolPolicy.subagentsEnabled =
        chkPersonaSubagents_ != nullptr &&
        ::SendMessageW(chkPersonaSubagents_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    updated.toolPolicy.allowedSkills = splitPolicyList(readEdit(edPersonaSkills_));
    updated.toolPolicy.allowedMcpServers = splitPolicyList(readEdit(edPersonaMcp_));
    const auto validate = [&](const std::vector<std::string>& selected,
                              const std::vector<std::string>& available,
                              const wchar_t* label) {
        std::wstring invalid;
        for (const auto& name : selected) {
            if (std::find(available.begin(), available.end(), name) !=
                available.end()) {
                continue;
            }
            if (!invalid.empty()) invalid += L", ";
            invalid += core::toWide(name);
        }
        if (invalid.empty()) return true;
        showToast(std::wstring(label) + L"不存在：" + shortened(invalid, 40));
        return false;
    };
    std::vector<std::string> availableTools;
    for (const auto& tool : agent::ToolRegistry::instance().tools()) {
        if (tool.source != "mcp") availableTools.push_back(tool.name);
    }
    std::vector<std::string> availablePlanTools = availableTools;
    for (const char* name : {"delegate", "subagent_wait", "subagent_status",
                             "subagent_cancel"}) {
        if (std::find(availablePlanTools.begin(), availablePlanTools.end(), name) ==
            availablePlanTools.end()) {
            availablePlanTools.push_back(name);
        }
    }
    std::vector<std::string> availableSkills;
    for (const auto& skill : skills_.all()) availableSkills.push_back(skill.name);
    std::vector<std::string> availableMcp;
    for (const auto& status : agent::McpManager::instance().statuses()) {
        availableMcp.push_back(status.name);
    }
    if (!validate(updated.toolPolicy.planModeTools, availablePlanTools, L"计划模式工具") ||
        !validate(updated.toolPolicy.allowedTools, availableTools, L"工具") ||
        !validate(updated.toolPolicy.allowedSkills, availableSkills, L"技") ||
        !validate(updated.toolPolicy.allowedMcpServers, availableMcp, L"MCP 服务")) {
        return;
    }
    updated.systemPrompt = multilineFromEdit(readEdit(edPersonaPrompt_));
    updated.behaviorRules = multilineFromEdit(readEdit(edPersonaRules_));
    std::string error;
    if (!controller_->updateActivePersona(updated, error)) {
        showToast(L"保存人设失败" + core::toWide(error));
        return;
    }
    settings_.activePersonaId = controller_->activePersonaId();
    controller_->saveSettings(settings_);
    reloadSkills();
    loadToolPlugins();
    refreshPersonaCombo();
    personaDirty_ = false;
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"人设已保");
}

void AppWindow::createPersonaFromMenu() {
    if (controller_ == nullptr) return;
    const auto presets = application::builtinPersonaPresets();
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    ::AppendMenuW(menu, MF_STRING, 1, L"空白人设");
    ::AppendMenuW(menu, MF_STRING, 2, L"从文件导入");
    if (!presets.empty()) ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < presets.size(); ++i) {
        ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(100 + i),
                      core::toWide(presets[i].name).c_str());
    }
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 0) return;
    if (command == 2) {
        importPersonaFromFile();
        return;
    }
    const std::string workspace =
        activeWorkspacePath().empty() ? defaultWorkspacePath_ : activeWorkspacePath();
    std::string id;
    std::string error;
    bool created = false;
    if (command == 1) {
        created = controller_->createCustom("新人", workspace, id, error);
    } else if (command >= 100 && command < 100 + presets.size()) {
        created = controller_->createFromPreset(presets[command - 100], workspace, id,
                                              error);
    }
    if (!created) {
        showToast(L"创建人设失败" + core::toWide(error));
        return;
    }
    settings_.activePersonaId = id;
    controller_->saveSettings(settings_);
    syncWorkspaceList();
    reloadSkills();
    reloadMemory();
    loadToolPlugins();
    startNewChat();
    restoreActivePersonaSession();
    refreshPersonaView();
    loadPersonaEditor();
    showToast(L"人设已创");
}

void AppWindow::deleteActivePersona() {
    domain::Persona* persona = activePersona();
    if (persona == nullptr || controller_ == nullptr) return;
    if (persona->kind == domain::PersonaKind::Default) {
        showToast(L"默认人设不能删除");
        return;
    }
    if (::MessageBoxW(hwnd_, L"删除该人设及其全部工作空间和会话", L"删除人设",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    const std::string id = persona->id;
    std::vector<std::string> scratchIds;
    for (const auto& session : controller_->listAllSessions()) {
        if (session.personaId == id && !session.uuid.empty()) {
            scratchIds.push_back(session.uuid);
        }
    }
    for (auto it = sessionRegistry_.all().begin(); it != sessionRegistry_.all().end();) {
        if (it->second->meta.personaId == id) {
            if (subagents_) subagents_->cancelSession(it->first);
            if (it->second->service) it->second->service->shutdown();
            it = sessionRegistry_.all().erase(it);
        } else {
            ++it;
        }
    }
    std::string error;
    if (!controller_->deletePersona(id, error)) {
        showToast(L"ɾ������ʧ��" + core::toWide(error));
        return;
    }
    app::ScratchStore().removeSessions(scratchIds);
    removeSchedulesForPersona(id);
    sessionRegistry_.clearActive();
    settings_.activePersonaId = controller_->activePersonaId();
    controller_->saveSettings(settings_);
    syncWorkspaceList();
    reloadSkills();
    reloadMemory();
    loadToolPlugins();
    startNewChat();
    restoreActivePersonaSession();
    refreshPersonaView();
    loadPersonaEditor();
    showToast(L"人设已删");
}

void AppWindow::resetDefaultPersona() {
    domain::Persona* persona = activePersona();
    if (persona == nullptr || controller_ == nullptr ||
        persona->kind != domain::PersonaKind::Default) {
        return;
    }
    if (::MessageBoxW(hwnd_, L"恢复内置默认人设的描述、提示词和行为规则？", L"恢复默认",
                      MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    std::string error;
    if (!controller_->resetDefaultPersona(defaultWorkspacePath_, error)) {
        showToast(L"恢复默认失败" + core::toWide(error));
        return;
    }
    refreshPersonaCombo();
    loadPersonaEditor();
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"已恢复默认人");
}

void AppWindow::pickPersonaColor() {
    if (edPersonaColor_ == nullptr) return;
    wchar_t text[32]{};
    ::GetWindowTextW(edPersonaColor_, text, static_cast<int>(std::size(text)));
    const D2D1_COLOR_F current = colorFromHex(core::toUtf8(text), theme_.accent);
    static COLORREF customColors[16]{};
    CHOOSECOLORW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd_;
    dialog.rgbResult = colorRef(current);
    dialog.lpCustColors = customColors;
    dialog.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (!::ChooseColorW(&dialog)) return;
    char buffer[16]{};
    std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X",
                  GetRValue(dialog.rgbResult), GetGValue(dialog.rgbResult),
                  GetBValue(dialog.rgbResult));
    ::SetWindowTextW(edPersonaColor_, core::toWide(buffer).c_str());
}

void AppWindow::pickPersonaCapability(int kind) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) return;
    if (kind == 1) {
        struct Group {
            std::string key;
            std::wstring label;
        };
        const std::vector<Group> groups = {
            {"core", L"核心工具"}, {"coding", L"编程包"}, {"ops", L"运维包"},
            {"life", L"生活办公包"}, {"plugin", L"插件"}, {"other", L"其他"}};
        std::vector<platform::GroupedCheckItem> entries;
        std::vector<bool> checked;
        std::vector<int> groupRows;
        const auto allTools = agent::ToolRegistry::instance().tools();
        for (const auto& group : groups) {
            groupRows.push_back(static_cast<int>(entries.size()));
            entries.push_back(platform::GroupedCheckItem{group.label, {}, -1});
            checked.push_back(false);
            std::vector<const agent::Tool*> members;
            for (const auto& tool : allTools) {
                if (tool.source == "mcp" || tool.source == "subagent") continue;
                std::string key = tool.source == "plugin"
                                      ? "plugin"
                                      : agent::toolpacks::normalize(tool.pack);
                if (key != "core" && key != "coding" && key != "ops" &&
                    key != "life") {
                    key = "other";
                }
                if (key != group.key) continue;
                members.push_back(&tool);
            }
            std::sort(members.begin(), members.end(),
                      [](const agent::Tool* a, const agent::Tool* b) {
                          return a->name < b->name;
                      });
            for (const auto* tool : members) {
                entries.push_back(platform::GroupedCheckItem{
                    core::toWide(tool->name) + L"  [" +
                        core::toWide(tool->category) + L"]",
                    tool->name, groupRows.back()});
                checked.push_back(
                    agent::toolEnabledByPolicy(*tool, personaToolDraft_));
            }
        }
        if (!platform::pickGroupedCheckList(hwnd_, L"选择人设工具", entries,
                                            checked)) {
            return;
        }
        std::vector<std::string> selected;
        for (size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].parent >= 0 && checked[i]) {
                selected.push_back(entries[i].value);
            }
        }
        personaToolDraft_.enabledToolPacks = {"core", "coding", "ops", "life"};
        personaToolDraft_.allowedTools = selected;
        personaToolDraft_.blockedTools.clear();
        if (selected.empty()) {
            personaToolDraft_.allowedTools.clear();
            for (const auto& tool : agent::ToolRegistry::instance().tools()) {
                if (tool.source != "mcp" && tool.source != "subagent") {
                    personaToolDraft_.blockedTools.push_back(tool.name);
                }
            }
        }
        if (edPersonaTools_ != nullptr) {
            const std::wstring summary =
                L"已选 " + std::to_wstring(selected.size()) + L" 个工具";
            ::SetWindowTextW(edPersonaTools_, summary.c_str());
        }
        ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
        return;
    }
    std::vector<std::wstring> items;
    std::vector<std::string> values;
    std::vector<std::string> current;
    std::vector<std::string> blocked;
    if (kind == 4) {
        for (const auto& tool : agent::ToolRegistry::instance().tools()) {
            if (tool.source == "mcp") continue;
            values.push_back(tool.name);
            items.push_back(core::toWide(tool.name) + L"  [" +
                            core::toWide(tool.category) + L"]");
        }
        current = persona->toolPolicy.planModeTools.empty()
                      ? domain::defaultPlanModeTools()
                      : persona->toolPolicy.planModeTools;
    } else if (kind == 1) {
        for (const auto& pack : agent::toolpacks::professional()) {
            values.push_back("[pack]" + pack);
            items.push_back(L"工具包 · " + core::toWide(agent::toolpacks::label(pack)) +
                            L"（" + core::toWide(pack) + L"）");
        }
        for (const auto& tool : agent::ToolRegistry::instance().tools()) {
            if (tool.source == "mcp") continue;
            values.push_back(tool.name);
            items.push_back(core::toWide(tool.name) + L"  [" +
                            core::toWide(tool.category) + L" · " +
                            core::toWide(agent::toolpacks::label(tool.pack)) + L"]");
        }
        current = persona->toolPolicy.allowedTools;
        blocked = persona->toolPolicy.blockedTools;
    } else if (kind == 2) {
        for (const auto& skill : skills_.all()) {
            values.push_back(skill.name);
            items.push_back(core::toWide(skill.name) + L"  [" +
                            core::toWide(skill.source) + L"]");
        }
        current = persona->toolPolicy.allowedSkills;
    } else {
        for (const auto& status : agent::McpManager::instance().statuses()) {
            values.push_back(status.name);
            items.push_back(core::toWide(status.name) + L"  [" +
                            std::to_wstring(status.toolCount) + L" tools]");
        }
        current = persona->toolPolicy.allowedMcpServers;
    }
    if (items.empty()) {
        showToast(L"没有可选项");
        return;
    }
    std::vector<bool> checked(values.size(), false);
    const std::string packPrefix = "[pack]";
    const auto packEnabled = [&](const std::string& pack) {
        if (pack == agent::toolpacks::kCore) return true;
        return std::find(persona->toolPolicy.enabledToolPacks.begin(),
                         persona->toolPolicy.enabledToolPacks.end(),
                         pack) != persona->toolPolicy.enabledToolPacks.end();
    };
    for (size_t i = 0; i < values.size(); ++i) {
        if (kind == 1 && values[i].rfind(packPrefix, 0) == 0) {
            checked[i] = packEnabled(values[i].substr(packPrefix.size()));
            continue;
        }
        if (kind == 1) {
            const std::string pack = agent::toolpacks::toolPackName(values[i]);
            checked[i] = current.empty() ? packEnabled(pack)
                                         : std::find(current.begin(), current.end(),
                                                     values[i]) != current.end();
            if (std::find(blocked.begin(), blocked.end(), values[i]) !=
                blocked.end()) {
                checked[i] = false;
            }
            continue;
        }
        checked[i] = current.empty() ||
                     std::find(current.begin(), current.end(), values[i]) !=
                         current.end();
    }
    const wchar_t* title = kind == 4 ? L"选择计划模式工具"
                            : kind == 1 ? L"选择工具包与工具"
                            : kind == 2 ? L"选择技能"
                                        : L"选择 MCP 服务";
    if (!platform::pickCheckList(hwnd_, title, items, checked)) return;
    std::vector<std::string> selected;
    for (size_t i = 0; i < values.size(); ++i) {
        if (checked[i]) selected.push_back(values[i]);
    }
    if (kind == 1) {
        const auto hasValue = [&](const std::string& value) {
            return std::find(selected.begin(), selected.end(), value) !=
                   selected.end();
        };
        std::vector<std::string> filtered;
        for (const auto& value : selected) {
            if (value.rfind(packPrefix, 0) == 0) {
                filtered.push_back(value);
                continue;
            }
            const std::string pack = agent::toolpacks::toolPackName(value);
            if (pack == agent::toolpacks::kCore || hasValue(packPrefix + pack)) {
                filtered.push_back(value);
            }
        }
        selected = std::move(filtered);
    }
    const std::wstring text = joinPolicyList(selected);
    HWND target = kind == 4 ? edPersonaPlanTools_
                  : kind == 1 ? edPersonaTools_
                  : kind == 2 ? edPersonaSkills_
                              : edPersonaMcp_;
    if (target != nullptr) ::SetWindowTextW(target, text.c_str());
}

void AppWindow::reloadSkills() {
    const domain::Persona* persona = activePersona();
    skills_.discover(core::toWide(activeWorkspacePath()),
                     persona == nullptr ? std::vector<std::string>{}
                                       : persona->toolPolicy.allowedSkills);
    if (settingsOpen_ && settingsTab_ == 3) refreshSkillDetail();
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        runtime->basePromptTokens = -1;
    }
}

void AppWindow::reloadMemory() {
    memory_.reload(core::toWide(activeWorkspacePath()));
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        runtime->basePromptTokens = -1;
    }
}

void AppWindow::loadMcpServers() {
    storage::McpStore store;
    std::string error;
    if (!store.load(mcpServers_, error)) {
        showToast(L"MCP 配置读取失败" + core::toWide(error));
    }
    mcpIndex_ = mcpServers_.empty() ? -1 : 0;
}

void AppWindow::refreshMcpList() {
    if (listMcp_ == nullptr) return;
    ::SendMessageW(listMcp_, LB_RESETCONTENT, 0, 0);
    for (const auto& server : mcpServers_) {
        ::SendMessageW(listMcp_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(core::toWide(server.name).c_str()));
    }
    if (mcpIndex_ >= 0 && mcpIndex_ < static_cast<int>(mcpServers_.size())) {
        ::SendMessageW(listMcp_, LB_SETCURSEL, static_cast<WPARAM>(mcpIndex_), 0);
    }
    ::InvalidateRect(listMcp_, nullptr, TRUE);
}

void AppWindow::loadMcpEditor() {
    const bool valid =
        mcpIndex_ >= 0 && mcpIndex_ < static_cast<int>(mcpServers_.size());
    const storage::McpServerConfig* server =
        valid ? &mcpServers_[static_cast<size_t>(mcpIndex_)] : nullptr;
    const auto setText = [](HWND edit, const std::string& value, bool multiline) {
        if (edit == nullptr) return;
        const std::wstring text =
            multiline ? multilineForEdit(value) : core::toWide(value);
        ::SetWindowTextW(edit, text.c_str());
    };
    mcpComboUpdating_ = true;
    if (comboMcpEnabled_ != nullptr) {
        ::SendMessageW(comboMcpEnabled_, CB_SETCURSEL,
                       server != nullptr && !server->enabled ? 1 : 0, 0);
    }
    mcpComboUpdating_ = false;
    if (comboMcpTransport_ != nullptr) {
        int transportIndex = 0;
        if (server != nullptr && server->transport == "http") transportIndex = 1;
        if (server != nullptr && server->transport == "sse") transportIndex = 2;
        ::SendMessageW(comboMcpTransport_, CB_SETCURSEL,
                       static_cast<WPARAM>(transportIndex), 0);
    }
    if (server == nullptr) {
        setText(edMcpName_, {}, false);
        setText(edMcpCommand_, {}, false);
        setText(edMcpArgs_, {}, true);
        setText(edMcpEnv_, {}, true);
        setText(edMcpCwd_, {}, false);
        setText(edMcpUrl_, {}, false);
        setText(edMcpHeaders_, {}, true);
        return;
    }
    setText(edMcpName_, server->name, false);
    setText(edMcpCommand_, server->command, false);
    std::string args;
    for (const auto& arg : server->args) {
        if (!args.empty()) args += "\n";
        args += arg;
    }
    setText(edMcpArgs_, args, true);
    std::string env;
    for (const auto& [key, value] : server->env) {
        if (!env.empty()) env += "\n";
        env += key + "=" + value;
    }
    setText(edMcpEnv_, env, true);
    setText(edMcpCwd_, server->cwd, false);
    setText(edMcpUrl_, server->url, false);
    std::string headers;
    for (const auto& [key, value] : server->headers) {
        if (!headers.empty()) headers += "\n";
        headers += key + ": " + value;
    }
    setText(edMcpHeaders_, headers, true);
}

void AppWindow::storeMcpEditor() {
    if (mcpIndex_ < 0 || mcpIndex_ >= static_cast<int>(mcpServers_.size())) return;
    auto& server = mcpServers_[static_cast<size_t>(mcpIndex_)];
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    server.name = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edMcpName_))));
    if (server.name.empty()) server.name = "mcp-server";
    server.command = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edMcpCommand_))));
    server.cwd = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edMcpCwd_))));
    server.url = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edMcpUrl_))));
    if (comboMcpTransport_ != nullptr) {
        const int transport = static_cast<int>(
            ::SendMessageW(comboMcpTransport_, CB_GETCURSEL, 0, 0));
        server.transport = transport == 1 ? "http" : transport == 2 ? "sse" : "stdio";
    }
    server.enabled = comboMcpEnabled_ == nullptr ||
                     ::SendMessageW(comboMcpEnabled_, CB_GETCURSEL, 0, 0) == 0;
    server.args.clear();
    std::wstring argsText = readEdit(edMcpArgs_);
    std::wstring line;
    for (size_t i = 0; i <= argsText.size(); ++i) {
        if (i < argsText.size() && argsText[i] != L'\n') {
            if (argsText[i] != L'\r') line.push_back(argsText[i]);
            continue;
        }
        const std::string arg = core::trimAscii(core::toUtf8(line));
        if (!arg.empty()) server.args.push_back(arg);
        line.clear();
    }
    server.env.clear();
    std::wstring envText = readEdit(edMcpEnv_);
    line.clear();
    for (size_t i = 0; i <= envText.size(); ++i) {
        if (i < envText.size() && envText[i] != L'\n') {
            if (envText[i] != L'\r') line.push_back(envText[i]);
            continue;
        }
        const std::string entry = core::trimAscii(core::toUtf8(line));
        line.clear();
        const size_t equals = entry.find('=');
        if (equals == std::string::npos) continue;
        const std::string key = core::trimAscii(entry.substr(0, equals));
        const std::string value = core::trimAscii(entry.substr(equals + 1));
        if (!key.empty()) server.env.emplace_back(key, value);
    }
    server.headers.clear();
    std::wstring headersText = readEdit(edMcpHeaders_);
    line.clear();
    for (size_t i = 0; i <= headersText.size(); ++i) {
        if (i < headersText.size() && headersText[i] != L'\n') {
            if (headersText[i] != L'\r') line.push_back(headersText[i]);
            continue;
        }
        const std::string entry = core::trimAscii(core::toUtf8(line));
        line.clear();
        const size_t colon = entry.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = core::trimAscii(entry.substr(0, colon));
        const std::string value = core::trimAscii(entry.substr(colon + 1));
        if (!key.empty()) server.headers.emplace_back(key, value);
    }
}

void AppWindow::refreshMcpTools() {
    if (listMcpTools_ == nullptr || edMcpToolDetail_ == nullptr) return;
    mcpVisibleTools_.clear();
    mcpToolsSourceLabel_.clear();
    ::SendMessageW(listMcpTools_, LB_RESETCONTENT, 0, 0);
    if (mcpIndex_ < 0 || mcpIndex_ >= static_cast<int>(mcpServers_.size())) {
        mcpToolIndex_ = 0;
        ::SetWindowTextW(edMcpToolDetail_, L"请选择左侧 MCP 服务");
        return;
    }
    const auto& config = mcpServers_[static_cast<size_t>(mcpIndex_)];
    for (const auto& status : agent::McpManager::instance().statuses()) {
        if (status.name != config.name || !status.connected) continue;
        if (!status.toolInfos.empty()) {
            mcpVisibleTools_ = status.toolInfos;
        } else {
            for (const auto& name : status.tools) {
                agent::McpToolInfo info;
                info.name = name;
                mcpVisibleTools_.push_back(std::move(info));
            }
        }
        mcpToolsSourceLabel_ = L"已连接";
        break;
    }
    if (mcpVisibleTools_.empty()) {
        const auto tested = mcpTestTools_.find(config.name);
        if (tested != mcpTestTools_.end()) {
            mcpVisibleTools_ = tested->second;
            mcpToolsSourceLabel_ = L"测试结果";
        }
    }
    if (mcpVisibleTools_.empty()) {
        mcpToolIndex_ = 0;
        ::SetWindowTextW(edMcpToolDetail_,
                         L"该服务尚未连接，请先点「测试」或「重载」");
        return;
    }
    for (const auto& tool : mcpVisibleTools_) {
        std::wstring label = core::toWide(tool.name);
        if (!tool.description.empty()) {
            label += L"  —  " + shortened(core::toWide(tool.description), 60);
        }
        ::SendMessageW(listMcpTools_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
    }
    mcpToolIndex_ = std::clamp(mcpToolIndex_, 0,
                               static_cast<int>(mcpVisibleTools_.size()) - 1);
    ::SendMessageW(listMcpTools_, LB_SETCURSEL,
                   static_cast<WPARAM>(mcpToolIndex_), 0);
    refreshMcpToolDetail();
}

void AppWindow::refreshMcpToolDetail() {
    if (edMcpToolDetail_ == nullptr) return;
    if (mcpToolIndex_ < 0 ||
        mcpToolIndex_ >= static_cast<int>(mcpVisibleTools_.size())) {
        ::SetWindowTextW(edMcpToolDetail_, L"选择左侧工具查看详情");
        return;
    }
    const auto& tool = mcpVisibleTools_[static_cast<size_t>(mcpToolIndex_)];
    const std::string server =
        mcpIndex_ >= 0 && mcpIndex_ < static_cast<int>(mcpServers_.size())
            ? mcpServers_[static_cast<size_t>(mcpIndex_)].name
            : std::string();
    std::wstring text;
    text += L"名称  " + core::toWide(tool.name) + L"\r\n";
    text += L"服务  " + core::toWide(server) + L"\r\n";
    text += L"来源  " +
            (mcpToolsSourceLabel_.empty() ? L"未知" : mcpToolsSourceLabel_) +
            L"\r\n";
    text += L"审批  需要确认，可在「设置 - 工具」中调整\r\n\r\n";
    text += L"说明\r\n" +
            (tool.description.empty() ? L"(无说明)"
                                      : core::toWide(tool.description)) +
            L"\r\n\r\n";
    text += L"参数 Schema\r\n";
    if (!tool.inputSchema.isNull()) {
        const std::wstring schema = core::toWide(tool.inputSchema.dump(2));
        std::wstring formatted;
        formatted.reserve(schema.size() + schema.size() / 8);
        for (size_t i = 0; i < schema.size(); ++i) {
            if (schema[i] == L'\n' && (i == 0 || schema[i - 1] != L'\r')) {
                formatted.push_back(L'\r');
            }
            formatted.push_back(schema[i]);
        }
        text += formatted;
    } else {
        text += L"(无)";
    }
    ::SetWindowTextW(edMcpToolDetail_, text.c_str());
    ::SendMessageW(edMcpToolDetail_, EM_SETSEL, 0, 0);
    ::SendMessageW(edMcpToolDetail_, EM_SCROLLCARET, 0, 0);
}

void AppWindow::selectMcpServer(int index) {
    if (index < 0 || index >= static_cast<int>(mcpServers_.size())) return;
    storeMcpEditor();
    mcpIndex_ = index;
    loadMcpEditor();
    if (mcpToolsView_) refreshMcpTools();
}

void AppWindow::createMcpServer() {
    storeMcpEditor();
    storage::McpServerConfig server;
    server.name = "新服务";
    int suffix = 2;
    while (std::any_of(mcpServers_.begin(), mcpServers_.end(),
                       [&](const storage::McpServerConfig& item) {
                           return item.name == server.name;
                       })) {
        server.name = "新服务" + std::to_string(suffix++);
    }
    server.command = "npx";
    server.args = {"-y", "@modelcontextprotocol/server-filesystem", "."};
    mcpServers_.push_back(std::move(server));
    mcpIndex_ = static_cast<int>(mcpServers_.size()) - 1;
    refreshMcpList();
    loadMcpEditor();
}

void AppWindow::deleteMcpServer() {
    if (mcpIndex_ < 0 || mcpIndex_ >= static_cast<int>(mcpServers_.size())) return;
    if (::MessageBoxW(hwnd_, L"删除该 MCP 服务？", L"删除 MCP 服务",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    mcpServers_.erase(mcpServers_.begin() + mcpIndex_);
    if (mcpServers_.empty()) {
        mcpIndex_ = -1;
    } else if (mcpIndex_ >= static_cast<int>(mcpServers_.size())) {
        mcpIndex_ = static_cast<int>(mcpServers_.size()) - 1;
    }
    refreshMcpList();
    loadMcpEditor();
}

void AppWindow::saveMcpSettingsFromDialog() {
    storeMcpEditor();
    storage::McpStore store;
    std::string error;
    if (!store.save(mcpServers_, error)) {
        showToast(L"保存 MCP 配置失败" + core::toWide(error));
        return;
    }
    showToast(L"MCP 配置已保存，正在重载");
    startMcpReload();
}

void AppWindow::loadPluginTools() {
    storage::ToolPluginStore store;
    std::string error;
    if (!store.load(pluginTools_, error)) {
        showToast(L"工具插件读取失败" + core::toWide(error));
    }
}

void AppWindow::refreshPluginEditor() {
    pluginToolIndex_ = -1;
    if (listTools_ == nullptr) return;
    const int selected = toolIndexForListRow(static_cast<int>(
        ::SendMessageW(listTools_, LB_GETCURSEL, 0, 0)));
    if (selected < 0 || selected >= static_cast<int>(toolList_.size())) return;
    const agent::Tool& tool = toolList_[static_cast<size_t>(selected)];
    if (tool.source != "plugin") return;
    for (size_t i = 0; i < pluginTools_.size(); ++i) {
        if (pluginTools_[i].name != tool.name) continue;
        pluginToolIndex_ = static_cast<int>(i);
        const auto& config = pluginTools_[i];
        const auto setText = [](HWND edit, const std::string& value, bool multiline) {
            if (edit == nullptr) return;
            ::SetWindowTextW(edit, multiline ? multilineForEdit(value).c_str()
                                             : core::toWide(value).c_str());
        };
        setText(edPluginName_, config.name, false);
        setText(edPluginDescription_, config.description, false);
        setText(edPluginWorkingDir_, config.workingDirectory, false);
        setText(edPluginTimeout_, std::to_string(config.timeoutSeconds), false);
        if (comboPluginMode_ != nullptr) {
            pluginToolUpdating_ = true;
            ::SendMessageW(comboPluginMode_, CB_SETCURSEL,
                           config.useExec ? 0 : 1, 0);
            pluginToolUpdating_ = false;
        }
        std::string exec;
        for (const auto& arg : config.execArgs) {
            if (!exec.empty()) exec += "\n";
            exec += arg;
        }
        setText(edPluginExec_, exec, true);
        setText(edPluginCommand_, config.command, true);
        setText(edPluginParams_,
                config.parameters.isObject() ? config.parameters.dump(2) : "{}", true);
        return;
    }
}

void AppWindow::savePluginTool() {
    if (pluginToolIndex_ < 0 ||
        pluginToolIndex_ >= static_cast<int>(pluginTools_.size())) {
        showToast(L"请选择一个插件工");
        return;
    }
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    auto& config = pluginTools_[static_cast<size_t>(pluginToolIndex_)];
    const std::string name =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPluginName_))));
    if (name.empty() || name.size() > 64 ||
        !std::all_of(name.begin(), name.end(), [](unsigned char c) {
            return std::isalnum(c) || c == '_' || c == '-';
        })) {
        showToast(L"工具名称只能包含字母、数字、_ 和 -");
        return;
    }
    for (size_t i = 0; i < pluginTools_.size(); ++i) {
        if (i != static_cast<size_t>(pluginToolIndex_) &&
            pluginTools_[i].name == name) {
            showToast(L"工具名称已存");
            return;
        }
    }
    const std::string paramsText =
        core::toUtf8(readEdit(edPluginParams_));
    std::string parseError;
    const core::Json params = core::Json::parse(paramsText, &parseError);
    if (!parseError.empty() || !params.isObject()) {
        showToast(L"参数 JSON 无效" + core::toWide(parseError));
        return;
    }
    config.name = name;
    config.description =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPluginDescription_))));
    config.workingDirectory = core::trimAscii(
        core::toUtf8(trimWhitespace(readEdit(edPluginWorkingDir_))));
    if (config.workingDirectory.empty()) config.workingDirectory = ".";
    const std::string timeoutText = core::toUtf8(
        trimWhitespace(readEdit(edPluginTimeout_)));
    config.timeoutSeconds =
        std::max(1, std::min(std::atoi(timeoutText.c_str()), 600));
    config.parameters = params;
    config.useExec = comboPluginMode_ == nullptr ||
                     ::SendMessageW(comboPluginMode_, CB_GETCURSEL, 0, 0) == 0;
    config.execArgs.clear();
    if (config.useExec) {
        std::wstring text = readEdit(edPluginExec_);
        std::wstring line;
        for (size_t i = 0; i <= text.size(); ++i) {
            if (i < text.size() && text[i] != L'\n') {
                if (text[i] != L'\r') line.push_back(text[i]);
                continue;
            }
            const std::string arg = core::trimAscii(core::toUtf8(line));
            line.clear();
            if (!arg.empty()) config.execArgs.push_back(arg);
        }
        if (config.execArgs.empty()) {
            showToast(L"exec 至少需要一个参");
            return;
        }
        config.command.clear();
    } else {
        config.command = core::toUtf8(readEdit(edPluginCommand_));
        if (core::trimAscii(config.command).empty()) {
            showToast(L"command 不能为空");
            return;
        }
        config.execArgs.clear();
    }
    storage::ToolPluginStore store;
    std::string error;
    if (!store.save(pluginTools_, error)) {
        showToast(L"保存工具插件失败" + core::toWide(error));
        return;
    }
    loadToolPlugins();
    refreshToolList();
    showToast(L"工具已保");
}

void AppWindow::createPluginTool() {
    loadPluginTools();
    storage::PluginToolConfig config;
    std::string name = "my_tool";
    int suffix = 2;
    while (std::any_of(pluginTools_.begin(), pluginTools_.end(),
                       [&](const storage::PluginToolConfig& item) {
                           return item.name == name;
                       })) {
        name = "my_tool_" + std::to_string(suffix++);
    }
    config.name = name;
    config.description = "自定义工";
    config.useExec = true;
    config.execArgs = {"cmd", "/c", "echo", "{text}"};
    config.parameters = core::Json::makeObject();
    config.parameters.set("type", core::Json("object"));
    core::Json properties = core::Json::makeObject();
    core::Json text = core::Json::makeObject();
    text.set("type", core::Json("string"));
    properties.set("text", std::move(text));
    config.parameters.set("properties", std::move(properties));
    pluginTools_.push_back(std::move(config));
    storage::ToolPluginStore store;
    std::string error;
    if (!store.save(pluginTools_, error)) {
        showToast(L"创建工具失败" + core::toWide(error));
        return;
    }
    loadToolPlugins();
    refreshToolList();
    if (listTools_ != nullptr) {
        for (size_t i = 0; i < toolList_.size(); ++i) {
            if (toolList_[i].name == name) {
                const int row = listRowForToolIndex(static_cast<int>(i));
                if (row >= 0) {
                    ::SendMessageW(listTools_, LB_SETCURSEL,
                                   static_cast<WPARAM>(row), 0);
                }
                break;
            }
        }
    }
    refreshToolDetail();
}

void AppWindow::deletePluginTool() {
    if (pluginToolIndex_ < 0 ||
        pluginToolIndex_ >= static_cast<int>(pluginTools_.size())) {
        showToast(L"请选择一个插件工");
        return;
    }
    if (::MessageBoxW(hwnd_, L"删除该自定义工具", L"删除工具",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    pluginTools_.erase(pluginTools_.begin() + pluginToolIndex_);
    pluginToolIndex_ = -1;
    storage::ToolPluginStore store;
    std::string error;
    if (!store.save(pluginTools_, error)) {
        showToast(L"删除工具失败" + core::toWide(error));
        return;
    }
    loadToolPlugins();
    refreshToolList();
    showToast(L"工具已删");
}

void AppWindow::previewPluginJson() {
    storage::ToolPluginStore store;
    if (edToolPreview_ != nullptr) {
        ::SetWindowTextW(
            edToolPreview_,
            core::toWide(store.toJson(pluginTools_).dump(2)).c_str());
    }
}

agent::PluginLoadReport AppWindow::loadToolPlugins() {
    std::vector<std::wstring> paths;
    paths.push_back(toolsConfigPath());
    if (!activeWorkspacePath().empty()) {
        paths.push_back(core::joinPath(core::toWide(activeWorkspacePath()),
                                    L".benben\\tools.json"));
    }
    agent::PluginLoadReport report = agent::ToolRegistry::instance().loadPlugins(paths);
    for (const auto& error : report.errors) {
        core::logWarn("tool plugin: " + error);
    }
    core::logInfo("tool plugins loaded: " + std::to_string(report.loaded));
    applyToolSettings();
    return report;
}

void AppWindow::saveToolSettingsFromDialog() {
    if (edTools_ == nullptr) return;
    const int length = ::GetWindowTextLengthW(edTools_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edTools_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));

    const std::string utf8 = core::toUtf8(text);
    std::string parseError;
    const core::Json root = core::Json::parse(utf8, &parseError);
    if (!parseError.empty() || !root.isObject()) {
        showToast(L"JSON 无效" + core::toWide(parseError));
        return;
    }
    const core::Json* tools = root.find("tools");
    if (tools == nullptr || !tools->isArray()) {
        showToast(L"JSON 必须包含 tools 数组");
        return;
    }

    core::ensureDir(core::appDataDir());
    const std::wstring path = toolsConfigPath();
    const std::wstring temp = path + L".tmp";
    {
        std::ofstream output(std::filesystem::path(temp),
                             std::ios::binary | std::ios::trunc);
        if (!output) {
            showToast(L"无法写入工具配置");
            return;
        }
        output.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
        output.flush();
        if (!output) {
            showToast(L"无法写入工具配置");
            return;
        }
    }
    if (!::MoveFileExW(temp.c_str(), path.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(temp.c_str());
        showToast(L"无法保存工具配置");
        return;
    }

    const agent::PluginLoadReport report = loadToolPlugins();
    if (!report.errors.empty()) {
        core::logWarn("tool config: " + report.errors.front());
        showToast(L"已保存；" + std::to_wstring(report.errors.size()) +
                  L" 个工具配置有误，详情见日");
        return;
    }
    showToast(L"工具已保存并重载" + std::to_wstring(report.loaded));
}

void AppWindow::saveMemorySettingsFromDialog() {
    if (edMemory_ == nullptr) return;
    const int length = ::GetWindowTextLengthW(edMemory_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edMemory_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    std::string error;
    if (!memory_.saveAll(core::toUtf8(text), error)) {
        showToast(L"保存记忆失败" + core::toWide(error));
        return;
    }
    reloadMemory();
    showToast(L"记忆已保");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::fetchModels(bool forModelList) {
    if (settingsOpen_) storeActiveProviderDraft();
    auto connection = currentConnection();
    if (connection.baseUrl.empty()) {
        showToast(L"请先填写 Base URL");
        return;
    }
    const std::string providerId = settings_.activeProvider;
    HWND target = hwnd_;
    std::thread([connection = std::move(connection), target, forModelList,
                 providerId]() mutable {
        platform::WinHttpTransport transport;
        auto client = api::makeChatClient(transport, std::move(connection));
        client->setMaxRetries(1);
        client->setTimeoutSeconds(30);
        std::vector<std::string> models;
        std::string error;
        client->listModels(models, error);
        auto* payload = new ModelsPayload{std::move(models), std::move(error),
                                          forModelList, providerId};
        if (!::PostMessageW(target, kModelsFetchedMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
    showToast(L"正在拉取模型");
}

void AppWindow::onModelsFetched(LPARAM lParam) {
    std::unique_ptr<ModelsPayload> payload(reinterpret_cast<ModelsPayload*>(lParam));
    if (!payload) return;
    if (!payload->error.empty()) {
        showToast(L"拉取模型失败" + core::toWide(payload->error));
        return;
    }
    if (payload->models.empty()) {
        showToast(L"模型列表为空");
        return;
    }
    const auto modelLess = [](const std::string& a, const std::string& b) {
        const size_t count = std::min(a.size(), b.size());
        for (size_t i = 0; i < count; ++i) {
            const unsigned char ca = static_cast<unsigned char>(a[i]);
            const unsigned char cb = static_cast<unsigned char>(b[i]);
            const unsigned char la = ca >= 'A' && ca <= 'Z' ? ca + 32 : ca;
            const unsigned char lb = cb >= 'A' && cb <= 'Z' ? cb + 32 : cb;
            if (la != lb) return la < lb;
        }
        return a.size() < b.size();
    };
    std::sort(payload->models.begin(), payload->models.end(), modelLess);
    if (payload->forModelList) {
        if (payload->providerId != settings_.activeProvider) {
            showToast(L"供应商已切换，已忽略旧模型列");
            return;
        }
        if (!modelCandidatesLoaded_ ||
            modelCandidatesProvider_ != settings_.activeProvider) {
            reloadModelCandidates();
        }
        applyModelCandidateFields();
        for (const auto& id : payload->models) {
            const auto found =
                std::find_if(modelCandidates_.begin(), modelCandidates_.end(),
                             [&](const ModelCandidate& candidate) {
                                 return candidate.id == id;
                             });
            if (found == modelCandidates_.end()) {
                ModelCandidate candidate;
                candidate.id = id;
                candidate.name = id;
                candidate.checked = false;
                modelCandidates_.push_back(std::move(candidate));
            }
        }
        const std::string selectedId =
            modelEditIndex_ >= 0 &&
                    modelEditIndex_ < static_cast<int>(modelCandidates_.size())
                ? modelCandidates_[static_cast<size_t>(modelEditIndex_)].id
                : settings_.connection.model;
        std::stable_sort(modelCandidates_.begin(), modelCandidates_.end(),
                         [&](const ModelCandidate& a, const ModelCandidate& b) {
                             return modelLess(a.id, b.id);
                         });
        int selectedIndex = -1;
        for (size_t i = 0; i < modelCandidates_.size(); ++i) {
            if (modelCandidates_[i].id == selectedId) {
                selectedIndex = static_cast<int>(i);
                break;
            }
        }
        modelEditIndex_ = selectedIndex;
        refreshModelList();
        if (selectedIndex < 0) {
            loadModelCandidate(0);
        } else {
            loadModelCandidate(selectedIndex);
        }
        showToast(L"已获取 " + std::to_wstring(payload->models.size()) +
                  L" 个模型，勾选后保存");
        return;
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const size_t count = std::min<size_t>(payload->models.size(), 80);
    for (size_t i = 0; i < count; ++i) {
        ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(i + 1),
                      core::toWide(payload->models[i]).c_str());
    }
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command >= 1 && command <= count && edModel_ != nullptr) {
        ::SetWindowTextW(edModel_,
                         core::toWide(payload->models[command - 1]).c_str());
        refreshContextFieldFromModel();
    }
}

void AppWindow::startMcpReload() {
    if (mcpLoading_) {
        showToast(L"MCP 正在连接，请稍候");
        return;
    }
    if (mcpTestPending_) {
        showToast(L"MCP 正在测试，请稍候");
        return;
    }
    mcpLoading_ = true;
    const HWND target = hwnd_;
    const std::wstring path = core::joinPath(core::appDataDir(), L"mcp.json");
    if (listMcp_ != nullptr) ::InvalidateRect(listMcp_, nullptr, TRUE);
    std::thread([target, path]() {
        auto errors = agent::McpManager::instance().load(path);
        auto* payload = new McpPayload{std::move(errors)};
        if (!::PostMessageW(target, kMcpLoadedMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void AppWindow::testMcpServer() {
    if (mcpLoading_ || mcpTestPending_) {
        showToast(mcpLoading_ ? L"MCP 正在连接，请稍候" : L"MCP 正在测试，请稍候");
        return;
    }
    if (mcpIndex_ < 0 || mcpIndex_ >= static_cast<int>(mcpServers_.size())) {
        showToast(L"请先选择一个 MCP 服务");
        return;
    }
    storeMcpEditor();
    storage::McpServerConfig config = mcpServers_[static_cast<size_t>(mcpIndex_)];
    mcpTestPending_ = true;
    if (listMcp_ != nullptr) ::InvalidateRect(listMcp_, nullptr, TRUE);
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    const HWND target = hwnd_;
    std::thread([target, config = std::move(config)]() {
        agent::McpClient client;
        std::string error;
        bool ok = false;
        if (config.transport == "stdio") {
            if (config.command.empty()) {
                error = "command is empty";
            } else {
                ok = client.start(config.command, config.args, error, config.env,
                                  config.cwd);
            }
        } else if (config.url.empty()) {
            error = "URL is empty";
        } else {
            ok = client.startHttp(config.url, config.headers,
                                  config.transport == "sse", error);
        }
        auto* payload = new McpTestPayload();
        payload->name = config.name.empty()
                            ? (config.command.empty() ? config.url : config.command)
                            : config.name;
        payload->transport = config.transport;
        if (ok) {
            std::vector<core::Json> tools;
            ok = client.listTools(tools, error);
            if (ok) {
                for (const auto& tool : tools) {
                    agent::McpToolInfo info;
                    if (const core::Json* name = tool.find("name");
                        name != nullptr && name->isString()) {
                        info.name = name->string();
                    }
                    if (info.name.empty()) continue;
                    if (const core::Json* description = tool.find("description");
                        description != nullptr && description->isString()) {
                        info.description = description->string();
                    }
                    if (const core::Json* schema = tool.find("inputSchema");
                        schema != nullptr && schema->isObject()) {
                        info.inputSchema = *schema;
                    }
                    payload->tools.push_back(std::move(info));
                }
                payload->toolCount = static_cast<int>(payload->tools.size());
            }
        }
        payload->ok = ok;
        payload->error = error;
        if (!::PostMessageW(target, kMcpTestDoneMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void AppWindow::onMcpTestDone(LPARAM lParam) {
    std::unique_ptr<McpTestPayload> payload(
        reinterpret_cast<McpTestPayload*>(lParam));
    if (!payload) return;
    mcpTestPending_ = false;
    const std::wstring name = core::toWide(payload->name);
    if (payload->ok) {
        core::logInfo("mcp test ok: " + payload->name + " [" + payload->transport +
                      "] tools=" + std::to_string(payload->toolCount));
        mcpTestTools_[payload->name] = payload->tools;
        std::wstring detail =
            std::to_wstring(payload->toolCount) + L" 个工具";
        if (!payload->tools.empty()) {
            detail += L" · ";
            const size_t limit = std::min<size_t>(payload->tools.size(), 5);
            for (size_t i = 0; i < limit; ++i) {
                if (i != 0) detail += L", ";
                detail += core::toWide(payload->tools[i].name);
            }
        }
        showToast(L"MCP 测试通过 · " + name + L" · " +
                  std::to_wstring(payload->toolCount) + L" 个工具");
        addActivity(L"MCP 测试通过", detail, 2);
    } else {
        core::logWarn("mcp test failed: " + payload->name + " [" +
                      payload->transport + "]: " + payload->error);
        const std::wstring error =
            core::toWide(payload->error.empty() ? "unknown error" : payload->error);
        showToast(L"MCP 测试失败 · " + name + L" · " + error);
        addActivity(L"MCP 测试失败", name + L" · " + error, 1);
    }
    if (listMcp_ != nullptr) ::InvalidateRect(listMcp_, nullptr, TRUE);
    if (mcpToolsView_) refreshMcpTools();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::onMcpLoaded(LPARAM lParam) {
    std::unique_ptr<McpPayload> payload(reinterpret_cast<McpPayload*>(lParam));
    if (!payload) return;
    mcpLoading_ = false;
    const size_t connected = agent::McpManager::instance().connectedCount();
    const size_t tools = agent::McpManager::instance().toolCount();
    if (!payload->errors.empty()) {
        for (const auto& error : payload->errors) {
            core::logWarn("mcp: " + error);
        }
        showToast(L"MCP 部分服务失败：" + core::toWide(payload->errors.front()));
        addActivity(L"MCP 连接失败", core::toWide(payload->errors.front()), 1);
    } else {
        addActivity(L"MCP 已连接",
                    std::to_wstring(connected) + L" 个服务器 · " +
                        std::to_wstring(tools) + L" 个工具",
                    2);
    }
    if (listMcp_ != nullptr) ::InvalidateRect(listMcp_, nullptr, TRUE);
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    applyToolSettings();
    if (settingsOpen_ && settingsTab_ == 2) refreshToolList();
    if (settingsOpen_ && settingsTab_ == 4 && mcpToolsView_) refreshMcpTools();
}

void AppWindow::onSubagentUpdate(LPARAM lParam) {
    std::unique_ptr<SubagentPayload> payload(
        reinterpret_cast<SubagentPayload*>(lParam));
    if (!payload) return;
    if (payload->snapshot.sessionId == session_.uuid) {
        if (activeTab_ == Hit::Tab9) {
            ::InvalidateRect(hwnd_, &inspector_, FALSE);
        }
        const std::wstring status =
            core::toWide(domain::subagentStatusName(payload->snapshot.status));
        if (payload->snapshot.status == domain::SubagentStatus::Completed) {
            addActivity(L"子代理完成 · " + core::toWide(payload->snapshot.name),
                        status, 2);
        } else if (payload->snapshot.status == domain::SubagentStatus::Failed) {
            addActivity(L"子代理失败 · " + core::toWide(payload->snapshot.name),
                        status, 3);
        }
    }
    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
}

void AppWindow::onJobDone(LPARAM lParam) {
    std::unique_ptr<JobDonePayload> payload(reinterpret_cast<JobDonePayload*>(lParam));
    if (!payload) return;
    const agent::JobSnapshot& job = payload->job;
    const std::wstring title =
        job.status == "completed"
            ? L"后台任务完成"
            : (job.status == "killed" ? L"后台任务已停" : L"后台任务失败");
    const std::wstring detail =
        shortened(core::toWide(job.command), 48) + L" · " +
        jobStatusLabel(job.status);
    addActivity(title, detail, job.status == "completed" ? 2 : 1);
    showToast(title + L"" + shortened(core::toWide(job.command), 28));
    if (trayHidden_ || ::GetForegroundWindow() != hwnd_) {
        tray_.notify(title.c_str(), detail.c_str());
    }
    const int runningJobs = agent::JobManager::instance().runningCount();
    if (runningJobs > 0) {
        tray_.updateTip((L"Benben Agent · 后台 " + std::to_wstring(runningJobs) +
                         L" 个任")
                            .c_str());
    } else {
        tray_.updateTip(L"Benben Agent");
    }
    if (activeTab_ == Hit::Tab2) {
        ::InvalidateRect(hwnd_, &inspector_, FALSE);
    }
}

void AppWindow::refreshLogView() {
    if (edLog_ == nullptr) return;
    std::string text;
    const std::wstring path = core::joinPath(controller_->settingsDirectory(), L"logs\\app.log");
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (input) {
        std::ostringstream buffer;
        buffer << input.rdbuf();
        text = buffer.str();
        if (text.size() > 1024 * 1024) text = text.substr(text.size() - 1024 * 1024);
    } else {
        text = "(app.log is empty or missing)";
    }
    ::SetWindowTextW(edLog_, core::toWide(text).c_str());
    ::SendMessageW(edLog_, EM_SETSEL, static_cast<WPARAM>(text.size()),
                   static_cast<LPARAM>(text.size()));
}

domain::ApprovalMode AppWindow::activeApprovalMode() const {
    return settingsOpen_ ? approvalModeDraft_ : settings_.approvalMode;
}

bool AppWindow::effectiveToolApproval(bool toolNeedsApproval) const {
    return domain::approvalRequired(activeApprovalMode(), toolNeedsApproval);
}

void AppWindow::setApprovalModeDraft(domain::ApprovalMode mode) {
    if (mode == approvalModeDraft_) return;
    approvalModeDraft_ = mode;
    refreshToolList();
    refreshToolDetail();
    if (listTools_ != nullptr) ::InvalidateRect(listTools_, nullptr, TRUE);
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::commitApprovalMode(domain::ApprovalMode mode) {
    if (turnActive_) {
        showToast(L"生成中不能切换审批等");
        return;
    }
    if (mode == settings_.approvalMode) return;
    settings_.approvalMode = mode;
    approvalModeDraft_ = mode;
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        if (runtime->service) runtime->service->clearSessionApprovals();
    }
    applyToolSettings();
    if (controller_ != nullptr) controller_->saveSettings(settings_);
    showToast(L"审批等级" + approvalModeLabel(mode));
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::showApprovalMenu() {
    if (turnActive_) {
        showToast(L"生成中不能切换审批等");
        return;
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const domain::ApprovalMode mode = settings_.approvalMode;
    const auto addMode = [&](int command, const wchar_t* label,
                             domain::ApprovalMode value) {
        ::AppendMenuW(menu, MF_STRING | (mode == value ? MF_CHECKED : 0),
                      static_cast<UINT_PTR>(command), label);
    };
    addMode(1, L"严格", domain::ApprovalMode::Strict);
    addMode(2, L"标准", domain::ApprovalMode::Standard);
    addMode(3, L"全权限（免审批）", domain::ApprovalMode::FullAccess);
    addMode(4, L"自定义（按工具）", domain::ApprovalMode::Custom);
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 5, L"审批设置");
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 1) commitApprovalMode(domain::ApprovalMode::Strict);
    else if (command == 2) commitApprovalMode(domain::ApprovalMode::Standard);
    else if (command == 3) commitApprovalMode(domain::ApprovalMode::FullAccess);
    else if (command == 4) commitApprovalMode(domain::ApprovalMode::Custom);
    else if (command == 5) {
        openSettings();
        setSettingsTab(2);
    }
}

void AppWindow::showChatModeMenu() {
    if (turnActive_) {
        showToast(L"生成中不能切换模式");
        return;
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const domain::ChatMode mode = session_.mode;
    ::AppendMenuW(menu, MF_STRING | (mode == domain::ChatMode::Plan ? MF_CHECKED : 0),
                  1, L"计划模式：调研与规划");
    ::AppendMenuW(menu, MF_STRING | (mode == domain::ChatMode::Execute ? MF_CHECKED : 0),
                  2, L"执行模式：正常修改与验证");
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 1) setChatMode(domain::ChatMode::Plan);
    else if (command == 2) setChatMode(domain::ChatMode::Execute);
}

void AppWindow::setChatMode(domain::ChatMode mode) {
    if (turnActive_) {
        showToast(L"生成中不能切换模式");
        return;
    }
    session_.mode = mode;
    settings_.chatMode = mode;
    if (auto* runtime = activeRuntime(); runtime != nullptr) {
        runtime->meta.mode = mode;
        if (!runtime->meta.path.empty()) {
            std::string error;
            if (!controller_->saveSessionState(runtime->meta, error)) {
                core::logWarn("session mode save failed: " + error);
            }
        }
    } else if (!session_.path.empty()) {
        std::string error;
        if (!controller_->saveSessionState(session_, error)) {
            core::logWarn("session mode save failed: " + error);
        }
    }
    if (controller_ != nullptr) controller_->saveSettings(settings_);
    if (mode == domain::ChatMode::Plan) {
        if (inspectorCollapsed_) {
            inspectorCollapsed_ = false;
            savePanelState();
        }
        activeTab_ = Hit::Tab8;
        updateChildVisibility();
        layoutControls();
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(mode == domain::ChatMode::Plan ? L"已切换到计划模式"
                                             : L"已切换到执行模式");
}

void AppWindow::startPlanExecution() {
    if (turnActive_ || session_.mode != domain::ChatMode::Plan) return;
    if (session_.todos.items.empty()) {
        if (edComposer_ != nullptr) {
            ::SetWindowTextW(
                edComposer_,
                L"计划已确认。请根据当前对话调用 todo_write 生成待办清单，保持 pending，不要执行。");
        }
        sendCurrent();
        return;
    }
    if (session_.todos.items.empty()) return;
    setChatMode(domain::ChatMode::Execute);
    if (edComposer_ != nullptr) {
        ::SetWindowTextW(edComposer_, L"按当前计划开始执行，并逐步更新待办。");
        ::SetFocus(edComposer_);
        const int length = ::GetWindowTextLengthW(edComposer_);
        ::SendMessageW(edComposer_, EM_SETSEL, static_cast<WPARAM>(length),
                       static_cast<LPARAM>(length));
    }
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::clearTodos() {
    if (turnActive_ || session_.todos.items.empty()) return;
    if (::MessageBoxW(hwnd_, L"清空当前待办列表？", L"清空待办",
                      MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    session_.todos = {};
    if (auto* runtime = activeRuntime(); runtime != nullptr) {
        runtime->meta.todos = {};
        if (!runtime->meta.path.empty()) {
            std::string error;
            if (!controller_->saveSessionState(runtime->meta, error)) {
                core::logWarn("todo clear save failed: " + error);
            }
        }
    } else if (!session_.path.empty()) {
        std::string error;
        if (!controller_->saveSessionState(session_, error)) {
            core::logWarn("todo clear save failed: " + error);
        }
    }
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::openScratchDirectory() {
    const std::string path = sessionScratchDir(session_.uuid);
    if (path.empty()) {
        showToast(L"无法定位临时目录");
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(core::toWide(path)), ec);
    if (ec) {
        showToast(L"无法创建临时目录");
        return;
    }
    const HINSTANCE result = ::ShellExecuteW(
        nullptr, L"open", core::toWide(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        showToast(L"无法打开临时目录");
    }
}

void AppWindow::toggleTodoItem(int index) {
    if (turnActive_ || index < 0 ||
        index >= static_cast<int>(session_.todos.items.size())) {
        return;
    }
    auto& todo = session_.todos.items[static_cast<size_t>(index)];
    if (todo.status == "completed") {
        todo.status = "pending";
        todo.evidence.clear();
    } else {
        todo.status = "completed";
        todo.evidence = "用户手动标记完成";
    }
    if (auto* runtime = activeRuntime(); runtime != nullptr) {
        runtime->meta.todos = session_.todos;
        if (!runtime->meta.path.empty()) {
            std::string error;
            if (!controller_->saveSessionState(runtime->meta, error)) {
                core::logWarn("todo update save failed: " + error);
            }
        }
    } else if (!session_.path.empty()) {
        std::string error;
        if (!controller_->saveSessionState(session_, error)) {
            core::logWarn("todo update save failed: " + error);
        }
    }
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::createSubagentResearch() {
    if (!subagents_ || !subagents_->available()) {
        showToast(L"子代理未启用");
        return;
    }
    const domain::Persona* persona = activePersona();
    if (!personaAllowsSubagent(persona)) {
        showToast(L"当前人设未允许子代理工具");
        return;
    }
    if (session_.uuid.empty()) {
        showToast(L"请先创建会话");
        return;
    }
    std::wstring task;
    if (!platform::promptText(hwnd_, L"新建调研代理", L"调研任务", L"", task)) return;
    if (trimWhitespace(task).empty()) return;
    domain::SubagentParentContext parent;
    parent.sessionId = session_.uuid;
    parent.workspacePath = activeWorkspacePath();
    parent.connection = currentConnection();
    parent.toolPolicy = persona == nullptr ? domain::PersonaToolPolicy{}
                                           : persona->toolPolicy;
    parent.mode = session_.mode;
    parent.personaPrompt =
        persona == nullptr ? std::string()
                           : application::PromptBuilder::personaPrompt(*persona);
    domain::SubagentRequest request;
    request.kind = domain::SubagentKind::Explore;
    request.task = core::toUtf8(trimWhitespace(task));
    request.name = core::toUtf8(shortened(core::toWide(request.task), 30));
    std::string error;
    const std::string id = subagents_->delegate(request, parent, error);
    if (id.empty()) {
        showToast(L"派发子代理失败：" + core::toWide(error));
        return;
    }
    subagentSelectedId_ = id;
    activeTab_ = Hit::Tab9;
    if (inspectorCollapsed_) {
        inspectorCollapsed_ = false;
        savePanelState();
    }
    updateChildVisibility();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"子代理已加入队列");
}

void AppWindow::cancelSelectedSubagent() {
    if (!subagents_ || subagentSelectedId_.empty()) return;
    std::string error;
    if (!subagents_->cancel(subagentSelectedId_, error)) {
        showToast(L"取消失败：" + core::toWide(error));
        return;
    }
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::clearSubagents() {
    if (!subagents_) return;
    subagents_->clearCompleted(session_.uuid);
    subagentSelectedId_.clear();
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::selectSubagent(const std::string& id) {
    subagentSelectedId_ = id;
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::applyToolSettings() {
    auto& registry = agent::ToolRegistry::instance();
    const domain::ApprovalMode mode = activeApprovalMode();
    registry.resetSettingsToDefaults();
    for (const auto& [name, setting] : settings_.toolSettings) {
        registry.setEnabled(name, setting.enabled);
        if (mode == domain::ApprovalMode::Custom) {
            registry.setNeedsApproval(name, setting.needsApproval);
        }
    }
}

void AppWindow::toggleToolEnabled(int index) {
    if (index < 0 || index >= static_cast<int>(toolList_.size())) return;
    auto& tool = toolList_[static_cast<size_t>(index)];
    const bool enabled = !tool.enabled;
    agent::ToolRegistry::instance().setEnabled(tool.name, enabled);
    auto& setting = settings_.toolSettings[tool.name];
    setting.enabled = enabled;
    setting.needsApproval = tool.needsApproval;
    tool.enabled = enabled;
    controller_->saveSettings(settings_);
    if (listTools_ != nullptr) ::InvalidateRect(listTools_, nullptr, TRUE);
    refreshToolDetail();
}

void AppWindow::toggleToolPackEnabled(const std::string& pack) {
    const auto groupKey = [](const agent::Tool& tool) {
        if (tool.source == "plugin") return std::string("plugin");
        if (tool.source == "mcp") return std::string("mcp");
        return agent::toolpacks::normalize(tool.pack);
    };
    bool allEnabled = true;
    bool any = false;
    for (const auto& tool : toolList_) {
        if (groupKey(tool) != pack) continue;
        any = true;
        if (!tool.enabled) {
            allEnabled = false;
            break;
        }
    }
    if (!any) return;
    const bool enabled = !allEnabled;
    for (auto& tool : toolList_) {
        if (groupKey(tool) != pack) continue;
        agent::ToolRegistry::instance().setEnabled(tool.name, enabled);
        auto& setting = settings_.toolSettings[tool.name];
        setting.enabled = enabled;
        setting.needsApproval = tool.needsApproval;
        tool.enabled = enabled;
    }
    controller_->saveSettings(settings_);
    refreshToolGroupStates();
}

void AppWindow::refreshToolGroupStates() {
    if (listTools_ == nullptr) return;
    const auto groupKey = [](const agent::Tool& tool) {
        if (tool.source == "plugin") return std::string("plugin");
        if (tool.source == "mcp") return std::string("mcp");
        return agent::toolpacks::normalize(tool.pack);
    };
    const auto groupLabel = [](const std::string& key) -> std::wstring {
        if (key == "core") return L"核心工具";
        if (key == "plugin") return L"插件";
        if (key == "mcp") return L"MCP";
        if (key == "other") return L"其他";
        return core::toWide(agent::toolpacks::label(key)) + L"包";
    };
    for (size_t row = 0; row < toolRowGroupPacks_.size(); ++row) {
        const std::string& pack = toolRowGroupPacks_[row];
        if (pack.empty()) continue;
        int enabledCount = 0;
        int totalCount = 0;
        for (const auto& tool : toolList_) {
            if (groupKey(tool) != pack) continue;
            ++totalCount;
            if (tool.enabled) ++enabledCount;
        }
        std::wstring label = groupLabel(pack) + L"  " +
                             std::to_wstring(enabledCount) + L"/" +
                             std::to_wstring(totalCount);
        toolRowLabels_[row] = label;
        toolRowGroupStates_[row] =
            enabledCount == 0 ? 0 : (enabledCount == totalCount ? 1 : 2);
        RECT rect{};
        if (::SendMessageW(listTools_, LB_GETITEMRECT, static_cast<WPARAM>(row),
                           reinterpret_cast<LPARAM>(&rect)) != LB_ERR) {
            ::InvalidateRect(listTools_, &rect, FALSE);
        }
    }
    ::InvalidateRect(listTools_, nullptr, FALSE);
}

void AppWindow::setToolPackApproval(const std::string& pack, bool needsApproval) {
    const domain::ApprovalMode mode = activeApprovalMode();
    if (mode == domain::ApprovalMode::Strict ||
        mode == domain::ApprovalMode::FullAccess) {
        showToast(L"当前审批等级下不能按工具设置审批");
        return;
    }
    const auto groupKey = [](const agent::Tool& tool) {
        if (tool.source == "plugin") return std::string("plugin");
        if (tool.source == "mcp") return std::string("mcp");
        return agent::toolpacks::normalize(tool.pack);
    };
    bool any = false;
    for (auto& tool : toolList_) {
        if (groupKey(tool) != pack) continue;
        any = true;
        agent::ToolRegistry::instance().setNeedsApproval(tool.name, needsApproval);
        auto& setting = settings_.toolSettings[tool.name];
        setting.enabled = tool.enabled;
        setting.needsApproval = needsApproval;
        tool.needsApproval = needsApproval;
    }
    if (!any) return;
    controller_->saveSettings(settings_);
    if (listTools_ != nullptr) ::InvalidateRect(listTools_, nullptr, FALSE);
}

void AppWindow::toggleToolApproval(int index) {
    if (index < 0 || index >= static_cast<int>(toolList_.size())) return;
    const domain::ApprovalMode mode = activeApprovalMode();
    if (mode == domain::ApprovalMode::Strict || mode == domain::ApprovalMode::FullAccess) {
        showToast(L"当前审批等级已锁定单个工具；请切换到标准或自定义");
        return;
    }
    auto& tool = toolList_[static_cast<size_t>(index)];
    const bool needsApproval = !tool.needsApproval;
    auto& setting = settings_.toolSettings[tool.name];
    setting.enabled = tool.enabled;
    setting.needsApproval = needsApproval;
    tool.needsApproval = needsApproval;
    if (mode == domain::ApprovalMode::Standard) approvalModeDraft_ = domain::ApprovalMode::Custom;
    applyToolSettings();
    for (auto& item : toolList_) {
        const auto updated = agent::ToolRegistry::instance().find(item.name);
        if (updated) {
            item.enabled = updated->enabled;
            item.needsApproval = updated->needsApproval;
        }
    }
    controller_->saveSettings(settings_);
    if (listTools_ != nullptr) ::InvalidateRect(listTools_, nullptr, TRUE);
    refreshToolDetail();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::refreshToolList() {
    if (listTools_ == nullptr || edToolList_ == nullptr) return;
    loadPluginTools();
    toolList_ = agent::ToolRegistry::instance().tools();
    toolList_.erase(std::remove_if(toolList_.begin(), toolList_.end(),
                                   [](const agent::Tool& tool) {
                                       return tool.source == "subagent";
                                   }),
                    toolList_.end());
    const auto groupKey = [](const agent::Tool& tool) {
        if (tool.source == "plugin") return std::string("plugin");
        if (tool.source == "mcp") return std::string("mcp");
        return agent::toolpacks::normalize(tool.pack);
    };
    const std::vector<std::string> groupOrder = {"core", "coding", "ops", "life",
                                                 "plugin", "mcp", "other"};
    const auto groupPriority = [&](const std::string& key) {
        const auto found = std::find(groupOrder.begin(), groupOrder.end(), key);
        return found == groupOrder.end()
                   ? static_cast<int>(groupOrder.size())
                   : static_cast<int>(found - groupOrder.begin());
    };
    std::sort(toolList_.begin(), toolList_.end(),
              [&](const agent::Tool& a, const agent::Tool& b) {
                  const std::string left = groupKey(a);
                  const std::string right = groupKey(b);
                  if (groupPriority(left) != groupPriority(right)) {
                      return groupPriority(left) < groupPriority(right);
                  }
                  return a.name < b.name;
              });
    const auto groupLabel = [](const std::string& key) -> std::wstring {
        if (key == "core") return L"核心工具";
        if (key == "plugin") return L"插件";
        if (key == "mcp") return L"MCP";
        if (key == "other") return L"其他";
        return core::toWide(agent::toolpacks::label(key)) + L"包";
    };
    toolRowToolIndex_.clear();
    toolRowLabels_.clear();
    toolRowGroupPacks_.clear();
    toolRowGroupStates_.clear();
    ::SendMessageW(listTools_, LB_RESETCONTENT, 0, 0);
    std::string currentGroup;
    for (size_t i = 0; i < toolList_.size(); ++i) {
        const auto& tool = toolList_[i];
        const std::string group = groupKey(tool);
        if (group != currentGroup) {
            currentGroup = group;
            int enabledCount = 0;
            int totalCount = 0;
            for (const auto& member : toolList_) {
                if (groupKey(member) != group) continue;
                ++totalCount;
                if (member.enabled) ++enabledCount;
            }
            std::wstring header = groupLabel(group);
            header += L"  " + std::to_wstring(enabledCount) + L"/" +
                      std::to_wstring(totalCount);
            ::SendMessageW(listTools_, LB_ADDSTRING, 0,
                           reinterpret_cast<LPARAM>(header.c_str()));
            toolRowToolIndex_.push_back(-1);
            toolRowLabels_.push_back(header);
            toolRowGroupPacks_.push_back(group);
            toolRowGroupStates_.push_back(enabledCount == 0 ? 0
                                           : enabledCount == totalCount ? 1
                                                                        : 2);
        }
        ::SendMessageW(listTools_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(core::toWide(tool.name).c_str()));
        toolRowToolIndex_.push_back(static_cast<int>(i));
        toolRowLabels_.push_back({});
        toolRowGroupPacks_.push_back({});
        toolRowGroupStates_.push_back(-1);
    }
    for (size_t row = 0; row < toolRowToolIndex_.size(); ++row) {
        if (toolRowToolIndex_[row] >= 0) {
            ::SendMessageW(listTools_, LB_SETCURSEL, static_cast<WPARAM>(row), 0);
            break;
        }
    }
    refreshToolDetail();
}

int AppWindow::toolIndexForListRow(int row) const {
    if (row < 0 || row >= static_cast<int>(toolRowToolIndex_.size())) return -1;
    return toolRowToolIndex_[static_cast<size_t>(row)];
}

int AppWindow::listRowForToolIndex(int index) const {
    for (size_t row = 0; row < toolRowToolIndex_.size(); ++row) {
        if (toolRowToolIndex_[row] == index) return static_cast<int>(row);
    }
    return -1;
}

void AppWindow::refreshSkillDetail() {
    if (edToolList_ == nullptr) return;
    const auto& allSkills = skills_.all();
    if (allSkills.empty()) {
        settingsSkillIndex_ = 0;
        ::SetWindowTextW(edToolList_, L"选择左侧技能查看详情");
        return;
    }
    settingsSkillIndex_ = std::clamp(settingsSkillIndex_, 0,
                                     static_cast<int>(allSkills.size()) - 1);
    const auto& skill = allSkills[static_cast<size_t>(settingsSkillIndex_)];
    std::wstring text;
    text += L"名称  " + core::toWide(skill.name) + L"\r\n";
    text += L"来源  " + core::toWide(skill.source) + L"\r\n";
    text += L"路径  " + core::toWide(skill.path) + L"\r\n";
    text += L"脚本  " + std::wstring(skill.hasScripts ? L"" : L"") + L"\r\n\r\n";
    text += L"说明\r\n" + core::toWide(skill.description) + L"\r\n\r\n";
    text += L"内容\r\n";
    const std::wstring content = core::toWide(skill.content);
    std::wstring formatted;
    formatted.reserve(content.size() + content.size() / 8);
    for (size_t i = 0; i < content.size(); ++i) {
        if (content[i] == L'\n' && (i == 0 || content[i - 1] != L'\r')) {
            formatted.push_back(L'\r');
        }
        formatted.push_back(content[i]);
    }
    text += formatted;
    ::SetWindowTextW(edToolList_, text.c_str());
    ::SendMessageW(edToolList_, EM_SETSEL, 0, 0);
    ::SendMessageW(edToolList_, EM_SCROLLCARET, 0, 0);
}

void AppWindow::refreshToolDetail() {
    if (edToolList_ == nullptr) return;
    const int topIndex = listTools_ != nullptr
                             ? static_cast<int>(::SendMessageW(
                                   listTools_, LB_GETTOPINDEX, 0, 0))
                             : -1;
    const int row = listTools_ != nullptr
                        ? static_cast<int>(::SendMessageW(listTools_, LB_GETCURSEL, 0, 0))
                        : -1;
    const int index = toolIndexForListRow(row);
    if (index < 0 || index >= static_cast<int>(toolList_.size())) {
        ::SetWindowTextW(edToolList_, L"选择左侧工具查看详情");
        return;
    }
    const agent::Tool& tool = toolList_[static_cast<size_t>(index)];
    std::wstring source = L"其他";
    if (tool.source == "builtin") source = L"内置";
    else if (tool.source == "plugin") source = L"插件";
    else if (tool.source == "mcp") source = L"MCP";
    std::wstring text;
    text += L"名称  " + core::toWide(tool.name) + L"\r\n";
    text += L"来源  " + source + L"\r\n";
    text += L"分类  " + core::toWide(tool.category) + L"\r\n";
    if (tool.source == "builtin") {
        text += L"工具包  " + core::toWide(agent::toolpacks::label(tool.pack)) +
                L" (" + core::toWide(tool.pack) + L")\r\n";
    }
    text += L"\u72B6\u6001  " + std::wstring(tool.enabled ? L"\u5DF2\u542F\u7528" : L"\u5DF2\u7981\u7528") + L"\r\n";
    const bool needsApproval = effectiveToolApproval(tool.needsApproval);
    text += L"审批  " +
            std::wstring(needsApproval ? L"需要审批" : L"无需审批");
    switch (activeApprovalMode()) {
        case domain::ApprovalMode::Strict: text += L"（全局：严格）"; break;
        case domain::ApprovalMode::FullAccess: text += L"（全局：全权限）"; break;
        case domain::ApprovalMode::Custom: text += L"（自定义）"; break;
        default: text += L"（标准）"; break;
    }
    text += L"\r\n\r\n";
    text += L"说明\r\n" + core::toWide(tool.description) + L"\r\n\r\n";
    text += L"参数 Schema\r\n";
    if (!tool.parameters.isNull()) {
        const std::wstring schema = core::toWide(tool.parameters.dump(2));
        std::wstring formatted;
        formatted.reserve(schema.size() + schema.size() / 8);
        for (size_t i = 0; i < schema.size(); ++i) {
            if (schema[i] == L'\n' && (i == 0 || schema[i - 1] != L'\r')) {
                formatted.push_back(L'\r');
            }
            formatted.push_back(schema[i]);
        }
        text += formatted;
    } else {
        text += L"";
    }
    ::SetWindowTextW(edToolList_, text.c_str());
    ::SendMessageW(edToolList_, EM_SETSEL, 0, 0);
    ::SendMessageW(edToolList_, EM_SCROLLCARET, 0, 0);
    refreshPluginEditor();
    updateChildVisibility();
    layoutControls();
    if (listTools_ != nullptr && topIndex >= 0) {
        ::SendMessageW(listTools_, LB_SETTOPINDEX, static_cast<WPARAM>(topIndex), 0);
    }
}

void AppWindow::toggleToolView() {
    toolJsonView_ = !toolJsonView_;
    if (toolJsonView_) {
        previewPluginJson();
    } else {
        refreshToolList();
    }
    updateChildVisibility();
    layoutControls();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

bool AppWindow::saveScheduleTasks(const std::vector<storage::ScheduleTask>& tasks,
                                  std::string& error) {
    return scheduleService_ == nullptr || scheduleService_->save(tasks, error);
}

void AppWindow::refreshScheduleList() {
    if (scheduleService_ == nullptr || listSchedules_ == nullptr) return;
    const std::string previous = scheduleSelectedId_;
    scheduleTasks_ = scheduleService_->tasks();
    scheduleRowTaskIds_.clear();
    ::SendMessageW(listSchedules_, LB_RESETCONTENT, 0, 0);
    const std::string personaId = controller_->activePersonaId();
    for (const auto& task : scheduleTasks_) {
        if (!task.personaId.empty() && task.personaId != personaId) continue;
        std::wstring label = task.enabled ? L"● " : L"○ ";
        label += shortened(core::toWide(task.title.empty() ? task.id : task.title), 24);
        label += L" · ";
        label += scheduleWhenText(task);
        if (!task.allowedTools.empty()) {
            label += L" · 工具 " + std::to_wstring(task.allowedTools.size());
        }
        ::SendMessageW(listSchedules_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
        scheduleRowTaskIds_.push_back(task.id);
    }
    scheduleSelectedId_.clear();
    int selected = -1;
    for (size_t i = 0; i < scheduleRowTaskIds_.size(); ++i) {
        if (scheduleRowTaskIds_[i] == previous) {
            selected = static_cast<int>(i);
            break;
        }
    }
    if (selected < 0 && !scheduleRowTaskIds_.empty()) selected = 0;
    if (selected >= 0) {
        ::SendMessageW(listSchedules_, LB_SETCURSEL,
                       static_cast<WPARAM>(selected), 0);
        scheduleSelectedId_ = scheduleRowTaskIds_[static_cast<size_t>(selected)];
    }
    refreshScheduleEditor();
}

void AppWindow::refreshScheduleEditor() {
    if (edScheduleTitle_ == nullptr) return;
    const storage::ScheduleTask* selected = nullptr;
    for (const auto& task : scheduleTasks_) {
        if (task.id == scheduleSelectedId_) {
            selected = &task;
            break;
        }
    }
    if (selected == nullptr) {
        ::SetWindowTextW(edScheduleTitle_, L"");
        ::SetWindowTextW(edSchedulePrompt_, L"");
        ::SetWindowTextW(edScheduleWhen_, L"");
        ::SetWindowTextW(edScheduleTools_, L"继承人设工具");
        ::SendMessageW(comboScheduleType_, CB_SETCURSEL, 0, 0);
        ::SendMessageW(comboScheduleApproval_, CB_SETCURSEL, 0, 0);
        return;
    }
    const auto setText = [](HWND edit, const std::string& text) {
        if (edit != nullptr) ::SetWindowTextW(edit, core::toWide(text).c_str());
    };
    setText(edScheduleTitle_, selected->title);
    setText(edSchedulePrompt_, selected->prompt);
    int typeIndex = 1;
    if (selected->type == "every") typeIndex = 0;
    else if (selected->type == "once") typeIndex = 2;
    ::SendMessageW(comboScheduleType_, CB_SETCURSEL,
                   static_cast<WPARAM>(typeIndex), 0);
    if (selected->type == "every") {
        ::SetWindowTextW(edScheduleWhen_,
                         std::to_wstring(selected->intervalMinutes).c_str());
    } else if (selected->type == "once") {
        ::SetWindowTextW(edScheduleWhen_, core::toWide(selected->at).c_str());
    } else {
        ::SetWindowTextW(edScheduleWhen_, core::toWide(selected->time).c_str());
    }
    std::wstring tools;
    for (size_t i = 0; i < selected->allowedTools.size(); ++i) {
        if (i != 0) tools += L"";
        tools += core::toWide(selected->allowedTools[i]);
    }
    if (tools.empty()) tools = L"继承人设工具";
    ::SetWindowTextW(edScheduleTools_, tools.c_str());
    int approvalIndex = 0;
    switch (selected->approvalMode) {
        case domain::TaskApprovalMode::Strict: approvalIndex = 1; break;
        case domain::TaskApprovalMode::Standard: approvalIndex = 2; break;
        case domain::TaskApprovalMode::FullAccess: approvalIndex = 3; break;
        default: break;
    }
    ::SendMessageW(comboScheduleApproval_, CB_SETCURSEL,
                   static_cast<WPARAM>(approvalIndex), 0);
    ::InvalidateRect(hwnd_, &settingsScheduleDetail_, FALSE);
}

void AppWindow::storeScheduleEditor() {
    if (scheduleSelectedId_.empty() || edScheduleTitle_ == nullptr) return;
    const auto readEdit = [](HWND edit) -> std::string {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return core::trimAscii(core::toUtf8(text));
    };
    for (auto& task : scheduleTasks_) {
        if (task.id != scheduleSelectedId_) continue;
        task.title = readEdit(edScheduleTitle_);
        const int length = ::GetWindowTextLengthW(edSchedulePrompt_);
        std::wstring prompt(static_cast<size_t>(length) + 1, L'\0');
        if (length > 0) ::GetWindowTextW(edSchedulePrompt_, prompt.data(), length + 1);
        prompt.resize(static_cast<size_t>(length));
        task.prompt = core::toUtf8(prompt);
        const int typeIndex = static_cast<int>(
            ::SendMessageW(comboScheduleType_, CB_GETCURSEL, 0, 0));
        const std::string when = readEdit(edScheduleWhen_);
        if (typeIndex == 0) {
            task.type = "every";
            std::string number = when;
            const size_t space = number.find(' ');
            if (space != std::string::npos) number = number.substr(0, space);
            task.intervalMinutes = std::max(1, std::atoi(number.c_str()));
        } else if (typeIndex == 2) {
            task.type = "once";
            task.at = when;
        } else {
            task.type = "daily";
            task.time = when;
        }
        const int approvalIndex = static_cast<int>(
            ::SendMessageW(comboScheduleApproval_, CB_GETCURSEL, 0, 0));
        if (approvalIndex == 1) task.approvalMode = domain::TaskApprovalMode::Strict;
        else if (approvalIndex == 2) task.approvalMode = domain::TaskApprovalMode::Standard;
        else if (approvalIndex == 3) task.approvalMode = domain::TaskApprovalMode::FullAccess;
        else task.approvalMode = domain::TaskApprovalMode::Inherit;
        return;
    }
}

bool AppWindow::saveScheduleEditor() {
    if (scheduleSelectedId_.empty()) return false;
    storeScheduleEditor();
    const storage::ScheduleTask* selected = nullptr;
    for (const auto& task : scheduleTasks_) {
        if (task.id == scheduleSelectedId_) {
            selected = &task;
            break;
        }
    }
    if (selected == nullptr) return false;
    if (selected->title.empty()) {
        showToast(L"任务标题不能为空");
        return false;
    }
    if (selected->prompt.empty()) {
        showToast(L"任务 Prompt 不能为空");
        return false;
    }
    if (selected->type == "daily" && selected->time.empty()) {
        showToast(L"每天任务需使用 HH:MM 格式");
        return false;
    }
    if (selected->type == "once" && selected->at.empty()) {
        showToast(L"一次性任务需使用 YYYY-MM-DDTHH:MM 格式");
        return false;
    }
    std::string error;
    if (!saveScheduleTasks(scheduleTasks_, error)) {
        showToast(L"保存定时任务失败" + core::toWide(error));
        return false;
    }
    showToast(L"定时任务已保");
    refreshScheduleList();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void AppWindow::deleteSelectedScheduleTask() {
    if (scheduleSelectedId_.empty()) return;
    if (::MessageBoxW(hwnd_, L"删除该定时任务？", L"删除定时任务",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    scheduleTasks_.erase(
        std::remove_if(scheduleTasks_.begin(), scheduleTasks_.end(),
                       [&](const storage::ScheduleTask& task) {
                           return task.id == scheduleSelectedId_;
                       }),
        scheduleTasks_.end());
    std::string error;
    if (!saveScheduleTasks(scheduleTasks_, error)) {
        showToast(L"删除定时任务失败" + core::toWide(error));
        return;
    }
    scheduleSelectedId_.clear();
    refreshScheduleList();
    showToast(L"定时任务已删");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::runSelectedScheduleTask() {
    if (scheduleSelectedId_.empty()) return;
    if (!saveScheduleEditor()) return;
    auto* payload = new ScheduleDuePayload{scheduleSelectedId_};
    if (!::PostMessageW(hwnd_, kScheduleDueMessage, 0,
                        reinterpret_cast<LPARAM>(payload))) {
        delete payload;
    }
    showToast(L"定时任务已提交运");
}

void AppWindow::pickScheduleTools() {
    if (scheduleSelectedId_.empty()) return;
    storage::ScheduleTask* selected = nullptr;
    for (auto& task : scheduleTasks_) {
        if (task.id == scheduleSelectedId_) {
            selected = &task;
            break;
        }
    }
    if (selected == nullptr) return;
    const domain::Persona* persona = controller_->findPersona(selected->personaId);
    if (persona == nullptr) persona = activePersona();
    if (persona == nullptr) return;
    std::vector<std::wstring> names;
    std::vector<std::string> ids;
    for (const auto& tool : agent::toolsForPolicy(persona->toolPolicy)) {
        if (tool.source == "subagent") continue;
        ids.push_back(tool.name);
        names.push_back(core::toWide(tool.category + " / " + tool.name));
    }
    std::vector<bool> checked;
    checked.reserve(ids.size());
    for (const auto& id : ids) {
        checked.push_back(std::find(selected->allowedTools.begin(),
                                    selected->allowedTools.end(),
                                    id) != selected->allowedTools.end());
    }
    if (!platform::pickCheckList(hwnd_, L"选择任务可用工具（全不选 = 继承人设）",
                                 names, checked)) {
        return;
    }
    selected->allowedTools.clear();
    for (size_t i = 0; i < ids.size() && i < checked.size(); ++i) {
        if (checked[i]) selected->allowedTools.push_back(ids[i]);
    }
    refreshScheduleEditor();
    ::InvalidateRect(hwnd_, &settingsScheduleDetail_, FALSE);
}

void AppWindow::selectScheduleTask(const std::string& id) {
    if (settingsOpen_ && !scheduleJsonView_) storeScheduleEditor();
    if (!settingsOpen_) openSettings();
    scheduleJsonView_ = false;
    scheduleSelectedId_ = id;
    setSettingsTab(6);
    if (!id.empty()) {
        for (size_t i = 0; i < scheduleRowTaskIds_.size(); ++i) {
            if (scheduleRowTaskIds_[i] == id) {
                ::SendMessageW(listSchedules_, LB_SETCURSEL,
                               static_cast<WPARAM>(i), 0);
                break;
            }
        }
        refreshScheduleEditor();
    }
    updateChildVisibility();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::editScheduleTask(const std::string& id) {
    selectScheduleTask(id);
}

void AppWindow::toggleScheduleTask(const std::string& id) {
    if (scheduleService_ == nullptr) return;
    auto tasks = scheduleService_->tasks();
    for (auto& task : tasks) {
        if (task.id != id) continue;
        task.enabled = !task.enabled;
        std::string error;
        if (!saveScheduleTasks(tasks, error)) {
            showToast(L"更新定时任务失败" + core::toWide(error));
        } else {
            showToast(task.enabled ? L"定时任务已启" : L"定时任务已停");
        }
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
}

void AppWindow::deleteScheduleTask(const std::string& id) {
    if (scheduleService_ == nullptr) return;
    if (::MessageBoxW(hwnd_, L"删除该定时任务？", L"删除定时任务",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    auto tasks = scheduleService_->tasks();
    tasks.erase(std::remove_if(tasks.begin(), tasks.end(),
                               [&](const storage::ScheduleTask& task) {
                                   return task.id == id;
                               }),
                tasks.end());
    std::string error;
    if (!saveScheduleTasks(tasks, error)) {
        showToast(L"删除定时任务失败" + core::toWide(error));
        return;
    }
    showToast(L"定时任务已删");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::removeSchedulesForPersona(const std::string& personaId) {
    if (scheduleService_ == nullptr || personaId.empty()) return;
    auto tasks = scheduleService_->tasks();
    storage::removeTasksFor(tasks, personaId, {});
    std::string error;
    if (!saveScheduleTasks(tasks, error)) {
        core::logWarn("schedule cascade failed: " + error);
    }
}

void AppWindow::removeSchedulesForWorkspace(const std::string& personaId,
                                            const std::string& workspaceId) {
    if (scheduleService_ == nullptr || personaId.empty()) return;
    auto tasks = scheduleService_->tasks();
    storage::removeTasksFor(tasks, personaId, workspaceId);
    std::string error;
    if (!saveScheduleTasks(tasks, error)) {
        core::logWarn("schedule cascade failed: " + error);
    }
}

void AppWindow::createScheduleTask() {
    if (scheduleService_ == nullptr) return;
    if (!settingsOpen_) openSettings();
    if (!scheduleJsonView_) storeScheduleEditor();
    scheduleJsonView_ = false;
    setSettingsTab(6);
    const int64_t stamp =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    storage::ScheduleTask task;
    task.id = "task-" + std::to_string(stamp);
    task.title = "新任";
    task.prompt = "请填写定时任务要执行?Prompt";
    task.personaId = controller_->activePersonaId();
    task.workspaceId = activeWorkspaceId();
    task.workspace = activeWorkspacePath();
    task.type = "daily";
    task.time = "09:00";
    task.enabled = true;
    task.approvalMode = domain::TaskApprovalMode::Inherit;
    auto tasks = scheduleService_->tasks();
    tasks.push_back(task);
    std::string error;
    if (!saveScheduleTasks(tasks, error)) {
        showToast(L"新建定时任务失败" + core::toWide(error));
        return;
    }
    scheduleSelectedId_ = task.id;
    refreshScheduleList();
    if (edScheduleTitle_ != nullptr && ::IsWindowVisible(edScheduleTitle_)) {
        ::SetFocus(edScheduleTitle_);
        ::SendMessageW(edScheduleTitle_, EM_SETSEL, 0, -1);
    }
    showToast(L"定时任务已创");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::saveScheduleSettingsFromDialog() {
    if (edSchedule_ == nullptr) return;
    const int length = ::GetWindowTextLengthW(edSchedule_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edSchedule_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    const std::string utf8 = core::toUtf8(text);
    std::string parseError;
    const core::Json root = core::Json::parse(utf8, &parseError);
    if (!parseError.empty() || !root.isObject()) {
        showToast(L"定时 JSON 无效" + core::toWide(parseError));
        return;
    }
    const core::Json* tasks = root.find("tasks");
    if (tasks == nullptr || !tasks->isArray()) {
        showToast(L"定时 JSON 必须包含 tasks 数组");
        return;
    }
    std::string error;
    if (scheduleService_ == nullptr ||
        !scheduleService_->saveText(utf8, error)) {
        showToast(L"保存定时任务失败" + core::toWide(error));
        return;
    }
    showToast(L"定时任务已保存并重载");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::showToast(const std::wstring& text) {
    toast_ = text;
    if (toastTimer_ != 0) ::KillTimer(hwnd_, kToastTimerId);
    toastTimer_ = ::SetTimer(hwnd_, kToastTimerId, kToastDurationMs, nullptr);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::requestClose() {
    if (approvalOpen_) respondApproval(app::ApprovalDecision::Deny);
    switch (settings_.closeBehavior) {
        case storage::CloseBehavior::Tray:
            saveWindowState();
            controller_->saveSettings(settings_);
            minimizeToTray();
            return;
        case storage::CloseBehavior::Exit:
            saveWindowState();
            controller_->saveSettings(settings_);
            exitApp();
            return;
        default:
            if (settingsOpen_) closeSettings();
            closePrompt_ = true;
            closeRemember_ = false;
            hot_ = Hit::None;
            down_ = Hit::None;
            updateChildVisibility();
            setFocusItem(FocusItem{Hit::CloseCancel, -1, nullptr});
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return;
    }
}

void AppWindow::minimizeToTray() {
    saveWindowState();
    ::ShowWindow(hwnd_, SW_HIDE);
    trayHidden_ = true;
    tray_.updateTip(L"Benben Agent · 正在后台运行");
}

void AppWindow::restoreFromTray() {
    if (::IsIconic(hwnd_)) {
        ::ShowWindow(hwnd_, SW_RESTORE);
    } else {
        ::ShowWindow(hwnd_, SW_SHOW);
    }
    ::SetForegroundWindow(hwnd_);
    trayHidden_ = false;
    tray_.updateTip(L"Benben Agent");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::exitApp() {
    if (hwnd_ != nullptr) {
        ::DestroyWindow(hwnd_);
    }
}

void AppWindow::saveWindowState() {
    if (hwnd_ == nullptr) return;
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (!::GetWindowPlacement(hwnd_, &placement)) return;
    if (placement.showCmd != SW_HIDE) {
        settings_.window.maximized = placement.showCmd == SW_SHOWMAXIMIZED;
    }
    const RECT& normal = placement.rcNormalPosition;
    if (normal.right > normal.left && normal.bottom > normal.top) {
        settings_.window.x = normal.left;
        settings_.window.y = normal.top;
        settings_.window.width = normal.right - normal.left;
        settings_.window.height = normal.bottom - normal.top;
    }
    settings_.window.sidebarWidth = std::clamp(sidebarWidthDip_, 200, 420);
    settings_.window.sidebarCollapsed = sidebarCollapsed_;
    settings_.window.inspectorWidth = std::clamp(inspectorWidthDip_, 280, 600);
    settings_.window.inspectorCollapsed = inspectorCollapsed_;
}

LRESULT CALLBACK AppWindow::EditSubclassProc(HWND hwnd, UINT message, WPARAM wParam,
                                             LPARAM lParam, UINT_PTR id, DWORD_PTR ref) {
    (void)id;
    auto* self = reinterpret_cast<AppWindow*>(ref);
    if (hwnd == self->listModels_ &&
        (message == WM_VSCROLL || message == WM_MOUSEWHEEL)) {
        self->noteModelListScroll();
        return ::DefSubclassProc(hwnd, message, wParam, lParam);
    }
    if (hwnd == self->listModels_ && message == WM_PAINT) {
        const LRESULT painted = ::DefSubclassProc(hwnd, message, wParam, lParam);
        self->positionModelCellEditors();
        return painted;
    }
    if (message == WM_MOUSEWHEEL && self->settingsOpen_ && self->settingsTab_ == 1 &&
        self->listModels_ != nullptr && hwnd != self->listModels_) {
        const POINT screen{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        RECT listRect{};
        if (::GetWindowRect(self->listModels_, &listRect) &&
            ::PtInRect(&listRect, screen)) {
            self->noteModelListScroll();
            ::SendMessageW(self->listModels_, WM_MOUSEWHEEL, wParam, lParam);
            return 0;
        }
    }
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) {
        const LRESULT focusResult = ::DefSubclassProc(hwnd, message, wParam, lParam);
        if (hwnd == self->edComposer_ || self->editCues_.count(hwnd) != 0) {
            ::InvalidateRect(hwnd, nullptr, TRUE);
        }
        return focusResult;
    }
    if (message == WM_PAINT) {
        const LRESULT painted = ::DefSubclassProc(hwnd, message, wParam, lParam);
        if (::GetWindowTextLengthW(hwnd) == 0 && ::GetFocus() != hwnd) {
            const std::wstring cue =
                hwnd == self->edComposer_
                    ? L"向 Agent 下达任务，Enter 发送，Shift+Enter 换行"
                    : ([&] {
                          const auto found = self->editCues_.find(hwnd);
                          return found != self->editCues_.end() ? found->second
                                                                : std::wstring();
                      }());
            if (!cue.empty()) {
                HDC dc = ::GetDC(hwnd);
                if (dc != nullptr) {
                    RECT rc{};
                    ::GetClientRect(hwnd, &rc);
                    RECT format{};
                    ::SendMessageW(hwnd, EM_GETRECT, 0,
                                   reinterpret_cast<LPARAM>(&format));
                    rc.left = format.left;
                    rc.right = format.right;
                    HFONT font =
                        reinterpret_cast<HFONT>(::SendMessageW(hwnd, WM_GETFONT, 0, 0));
                    HGDIOBJ previous =
                        font != nullptr ? ::SelectObject(dc, font) : nullptr;
                    ::SetBkMode(dc, TRANSPARENT);
                    ::SetTextColor(dc, self->highContrast_
                                           ? ::GetSysColor(COLOR_GRAYTEXT)
                                           : colorRef(self->theme_.subtext));
                    if (hwnd == self->edComposer_) {
                        rc.top += self->S(1);
                        ::DrawTextW(dc, cue.c_str(), -1, &rc,
                                    DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
                    } else {
                        ::DrawTextW(dc, cue.c_str(), -1, &rc,
                                    DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                                        DT_NOPREFIX);
                    }
                    if (previous != nullptr) ::SelectObject(dc, previous);
                    ::ReleaseDC(hwnd, dc);
                }
            }
        }
        return painted;
    }
    if (hwnd == self->edPersonaTools_ && message == WM_LBUTTONDOWN) {
        self->pickPersonaCapability(1);
        return 0;
    }
    if (hwnd == self->listTools_ && message == WM_RBUTTONDOWN) {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const LRESULT item = ::SendMessageW(
            hwnd, LB_ITEMFROMPOINT, 0,
            MAKELPARAM(static_cast<WORD>(point.x), static_cast<WORD>(point.y)));
        if (HIWORD(item) == 0) {
            const int rowIndex = static_cast<int>(LOWORD(item));
            if (rowIndex >= 0 &&
                rowIndex < static_cast<int>(self->toolRowGroupPacks_.size()) &&
                !self->toolRowGroupPacks_[static_cast<size_t>(rowIndex)].empty()) {
                const std::string pack =
                    self->toolRowGroupPacks_[static_cast<size_t>(rowIndex)];
                HMENU menu = ::CreatePopupMenu();
                if (menu != nullptr) {
                    ::AppendMenuW(menu, MF_STRING, 1, L"启用全部");
                    ::AppendMenuW(menu, MF_STRING, 2, L"禁用全部");
                    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    ::AppendMenuW(menu, MF_STRING, 3, L"全部需要审批");
                    ::AppendMenuW(menu, MF_STRING, 4, L"全部免审批");
                    POINT screen{};
                    ::GetCursorPos(&screen);
                    const UINT command = ::TrackPopupMenu(
                        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                        screen.x, screen.y, 0, self->hwnd_, nullptr);
                    ::DestroyMenu(menu);
                    const int groupState =
                        rowIndex < static_cast<int>(self->toolRowGroupStates_.size())
                            ? self->toolRowGroupStates_[static_cast<size_t>(rowIndex)]
                            : 0;
                    if (command == 1 && groupState != 1) {
                        self->toggleToolPackEnabled(pack);
                    } else if (command == 2 && groupState != 0) {
                        self->toggleToolPackEnabled(pack);
                    } else if (command == 3) {
                        self->setToolPackApproval(pack, true);
                    } else if (command == 4) {
                        self->setToolPackApproval(pack, false);
                    }
                }
                return 0;
            }
        }
    }
    if (hwnd == self->listTools_ && message == WM_LBUTTONDOWN) {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const LRESULT item = ::SendMessageW(
            hwnd, LB_ITEMFROMPOINT, 0,
            MAKELPARAM(static_cast<WORD>(point.x), static_cast<WORD>(point.y)));
        if (HIWORD(item) == 0) {
            const int rowIndex = static_cast<int>(LOWORD(item));
            if (rowIndex >= 0 &&
                rowIndex < static_cast<int>(self->toolRowGroupPacks_.size()) &&
                !self->toolRowGroupPacks_[static_cast<size_t>(rowIndex)].empty()) {
                self->toggleToolPackEnabled(
                    self->toolRowGroupPacks_[static_cast<size_t>(rowIndex)]);
                return 0;
            }
            const int index = self->toolIndexForListRow(rowIndex);
            if (index >= 0 && index < static_cast<int>(self->toolList_.size())) {
                RECT row{};
                ::SendMessageW(hwnd, LB_GETITEMRECT, static_cast<WPARAM>(rowIndex),
                               reinterpret_cast<LPARAM>(&row));
                const int boxSize = self->S(14);
                const int boxTop = (row.top + row.bottom) / 2 - boxSize / 2;
                const RECT enabledBox =
                    self->R(row.left + self->S(8), boxTop,
                            row.left + self->S(8) + boxSize, boxTop + boxSize);
                const RECT approvalBox =
                    self->R(row.right - self->S(24), boxTop,
                            row.right - self->S(24) + boxSize, boxTop + boxSize);
                if (inRect(enabledBox, point) || inRect(approvalBox, point)) {
                    ::SetFocus(hwnd);
                    ::SendMessageW(hwnd, LB_SETCURSEL,
                                   static_cast<WPARAM>(rowIndex), 0);
                    ::SendMessageW(hwnd, LB_SETCARETINDEX,
                                   static_cast<WPARAM>(rowIndex), FALSE);
                    if (inRect(enabledBox, point)) {
                        self->toggleToolEnabled(index);
                    } else {
                        self->toggleToolApproval(index);
                    }
                    return 0;
                }
            } else {
                return 0;
            }
        }
        return ::DefSubclassProc(hwnd, message, wParam, lParam);
    }
    if (hwnd == self->listModels_ && message == WM_LBUTTONDOWN) {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const LRESULT item = ::SendMessageW(
            hwnd, LB_ITEMFROMPOINT, 0,
            MAKELPARAM(static_cast<WORD>(point.x), static_cast<WORD>(point.y)));
        if (HIWORD(item) == 0) {
            const int index = static_cast<int>(LOWORD(item));
            if (index >= 0 && index < static_cast<int>(self->modelCandidates_.size())) {
                RECT row{};
                ::SendMessageW(hwnd, LB_GETITEMRECT, static_cast<WPARAM>(index),
                               reinterpret_cast<LPARAM>(&row));
                RECT check{};
                RECT name{};
                RECT context{};
                RECT max{};
                RECT reasoning{};
                self->modelColumnRects(row, check, name, context, max, reasoning);
                if (point.x >= check.left && point.x < check.right) {
                    ::SetFocus(hwnd);
                    self->selectModelCandidate(
                        index,
                        !self->modelCandidates_[static_cast<size_t>(index)].checked);
                    return 0;
                }
                if (point.x >= reasoning.left && point.x < reasoning.right) {
                    ::SetFocus(hwnd);
                    POINT screen = point;
                    ::ClientToScreen(hwnd, &screen);
                    self->showModelReasoningMenu(index, screen);
                    return 0;
                }
            }
        }
        return ::DefSubclassProc(hwnd, message, wParam, lParam);
    }
    if (message == WM_KEYDOWN) {
        const bool control = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (hwnd == self->edSftpPath_) {
            if (wParam == VK_RETURN) {
                self->loadSftpList();
                return 0;
            }
        }
        if (hwnd == self->edSshCommand_) {
            if (wParam == VK_RETURN) {
                ::PostMessageW(self->hwnd_, kSshRunMessage, 0, 0);
                return 0;
            }
            if (wParam == VK_UP) {
                self->sshHistory(true);
                return 0;
            }
            if (wParam == VK_DOWN) {
                self->sshHistory(false);
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                self->stopSshCommand();
                return 0;
            }
        }
        if (hwnd == self->listModels_ &&
            (wParam == VK_UP || wParam == VK_DOWN || wParam == VK_PRIOR ||
             wParam == VK_NEXT || wParam == VK_HOME || wParam == VK_END)) {
            const LRESULT result = ::DefSubclassProc(hwnd, message, wParam, lParam);
            self->positionModelCellEditors();
            return result;
        }
        if (hwnd == self->listModels_ && wParam == VK_SPACE) {
            const int index = static_cast<int>(
                ::SendMessageW(hwnd, LB_GETCARETINDEX, 0, 0));
            if (index >= 0 && index < static_cast<int>(self->modelCandidates_.size())) {
                self->selectModelCandidate(
                    index,
                    !self->modelCandidates_[static_cast<size_t>(index)].checked);
            }
            return 0;
        }
        if (control && wParam == 'N') {
            self->startNewChat();
            return 0;
        }
        if (control && wParam == VK_OEM_COMMA) {
            self->openSettings();
            return 0;
        }
        if (wParam == VK_RETURN) {
            if (hwnd == self->edComposer_) {
                if ((::GetKeyState(VK_SHIFT) & 0x8000) == 0) {
                    ::PostMessageW(self->hwnd_, kComposerSendMessage, 0, 0);
                    return 0;
                }
            } else if (self->settingsOpen_) {
                ::PostMessageW(self->hwnd_, kSettingsActionMessage, 1, 0);
                return 0;
            }
        } else if (wParam == VK_TAB) {
            self->moveFocus((::GetKeyState(VK_SHIFT) & 0x8000) != 0, hwnd);
            return 0;
        } else if (wParam == VK_ESCAPE) {
            if (hwnd == self->edComposer_) {
                ::PostMessageW(self->hwnd_, kComposerEscapeMessage, 0, 0);
                return 0;
            }
            if (self->settingsOpen_) {
                ::PostMessageW(self->hwnd_, kSettingsActionMessage, 2, 0);
                return 0;
            }
        }
    }
    return ::DefSubclassProc(hwnd, message, wParam, lParam);
}

}  // namespace ui

