#include "app/agent_prompt.hpp"

#include <algorithm>
#include <utility>

#include "agent/memory.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/repo_map.hpp"
#include "agent/shell.hpp"
#include "agent/skills.hpp"
#include "agent/subagent_gateway.hpp"
#include "agent/tool_packs.hpp"
#include "agent/tools.hpp"
#include "core/utf8.hpp"

namespace app {
namespace {

std::string todoPrompt(const domain::TodoList& todos) {
    if (todos.items.empty()) return {};
    std::string text = "当前待办";
    if (!todos.summary.empty()) text += ": " + todos.summary;
    text += "\n";
    for (const auto& item : todos.items) {
        text += "- [" + item.status + "] " + item.content;
        if (!item.evidence.empty()) text += " | evidence: " + item.evidence;
        text += "\n";
    }
    return text;
}

const char* kPlanModePrompt =
    "[计划模式]\n"
    "当前为调研与规划阶段。除临时目录外，不要修改任何文件。\n"
    "工作区默认只读。不要写业务文件、改配置、删除或移动工作区内容。\n"
    "临时脚本、日志、截图、分析输出统一使用 scratch_file 写入临时目录；"
    "临时文件用完立即删除。\n"
    "优先使用只读工具。若使用命令，只运行调研所需的只读命令。\n"
    "不要安装依赖、构建、测试、格式化、提交、部署或重启服务。\n"
    "需要实际修改或执行写操作时，说明原因并建议切换到执行模式。\n"
    "只报告实际观察到的内容，禁止编造命令输出或文件内容。\n"
    "调研完成后输出：结论、依据、实施步骤、风险、验证方式。\n"
    "只有用户明确确认最终计划后，才调用 todo_write 生成待办；"
    "中间讨论和修改不要反复生成待办。计划阶段待办保持 pending。";

const char* kExecuteModePrompt =
    "[执行模式]\n"
    "工作区可用于正式修改。调试脚本、临时日志、截图和下载草稿写入临时目录，"
    "不要污染工作区。\n"
    "简单任务不要创建待办。复杂任务（多步骤、多文件、多次工具调用、"
    "跨轮完成）先调用 todo_write 创建 3-8 项待办，再开始执行。\n"
    "新任务替换旧待办；继续同一任务时更新现有状态。\n"
    "开始一项设为 in_progress，完成一项立即设为 completed，不要批量到最后。\n"
    "completed 必须填写 evidence，记录命令、退出码、测试结果、文件路径或实际观察。\n"
    "复杂任务必须包含“自查与验证”待办，并在最终回答前完成。\n"
    "没有证据时不得声称完成；无法验证时明确说明未验证及原因。\n"
    "最终回答必须包含：结果、验证依据、未覆盖/风险。";

}  // namespace

AgentPromptResult assembleAgentPrompt(const AgentPromptInput& input) {
    AgentPromptResult result;
    std::string systemPrompt = input.systemPrompt;
    input.skills.discover(input.workspace.root(), input.toolPolicy.allowedSkills);
    input.memory.reload(input.workspace.root());

    result.effectivePolicy = agent::policyForChatMode(input.toolPolicy, input.mode);
    if (input.subagents == nullptr) {
        for (const auto& tool : agent::ToolRegistry::instance().tools()) {
            if (tool.source == "subagent" &&
                std::find(result.effectivePolicy.blockedTools.begin(),
                          result.effectivePolicy.blockedTools.end(),
                          tool.name) == result.effectivePolicy.blockedTools.end()) {
                result.effectivePolicy.blockedTools.push_back(tool.name);
            }
        }
    }
    result.tools = agent::schemasForPolicy(result.effectivePolicy);
    if (input.skills.empty()) {
        result.tools.erase(
            std::remove_if(result.tools.begin(), result.tools.end(),
                           [](const domain::ToolSpec& tool) {
                               return tool.name == "load_skill";
                           }),
            result.tools.end());
    }
    const bool hasDelegateTool =
        std::any_of(result.tools.begin(), result.tools.end(),
                    [](const domain::ToolSpec& tool) {
                        return tool.name == "delegate";
                    });
    const bool hasVisionTool =
        std::any_of(result.tools.begin(), result.tools.end(),
                    [](const domain::ToolSpec& tool) {
                        return tool.name == "inspect_image";
                    });
    const bool hasComputerTool =
        std::any_of(result.tools.begin(), result.tools.end(),
                    [](const domain::ToolSpec& tool) {
                        return tool.name == "computer";
                    });
    result.subagentToolsAvailable =
        input.subagents != nullptr && input.subagents->available() &&
        (hasDelegateTool || hasVisionTool || hasComputerTool);

    const auto appendPrompt = [&](const std::string& section) {
        if (section.empty()) return;
        if (!systemPrompt.empty()) systemPrompt += "\n\n";
        systemPrompt += section;
    };
    const std::string workspacePath = input.workspace.rootUtf8();
    if (input.remoteMode) {
        appendPrompt("当前远程工作区: " + input.remoteHostId + ":" +
                     input.remoteRoot +
                     "\n文件工具的路径默认相对于远程根目录。"
                     "\n代码、构建、测试和日志都以远端为准；不要为了普通修改反复上传下载文件。");
        if (input.remoteWorkspace != nullptr) {
            for (const char* name : {"AGENTS.md", "CLAUDE.md"}) {
                std::string readError;
                std::string instructions = input.remoteWorkspace->readRaw(name, readError);
                if (!instructions.empty()) {
                    constexpr size_t kMaxInstructionBytes = 48u * 1024u;
                    if (instructions.size() > kMaxInstructionBytes) {
                        instructions.resize(kMaxInstructionBytes);
                        instructions += "\n...[truncated]";
                    }
                    appendPrompt(std::string("远程项目说明（") + name + "）：\n" +
                                 instructions);
                }
            }
        }
    } else if (!workspacePath.empty()) {
        appendPrompt("当前工作空间: " + workspacePath +
                     "\n文件工具的路径默认相对于该目录。");
    }

    const bool codingContext =
        input.toolPolicy.enabledToolPacks.empty() ||
        std::find(input.toolPolicy.enabledToolPacks.begin(),
                  input.toolPolicy.enabledToolPacks.end(),
                  "coding") != input.toolPolicy.enabledToolPacks.end() ||
        std::find(input.toolPolicy.enabledToolPacks.begin(),
                  input.toolPolicy.enabledToolPacks.end(),
                  "remote") != input.toolPolicy.enabledToolPacks.end();
    if (codingContext) {
        const std::string map =
            input.remoteMode
                ? agent::buildRemoteRepoMap(*input.ssh, input.remoteHostId,
                                            input.remoteRoot, 80, &input.cancelled)
                : agent::buildLocalRepoMap(input.workspace, 80);
        appendPrompt("仓库概览（只用于定位，不要臆测未列出的文件）：\n" + map);
    }

    if (result.subagentToolsAvailable) {
        result.subagentParent.sessionId = input.sessionId;
        result.subagentParent.workspacePath = workspacePath;
        result.subagentParent.remoteHostId = input.remoteHostId;
        result.subagentParent.remoteRoot = input.remoteRoot;
        result.subagentParent.personaPrompt = input.parentPersonaPrompt;
        result.subagentParent.connection = input.parentConnection;
        result.subagentParent.toolPolicy = input.toolPolicy;
        result.subagentParent.mode = input.mode;
        if (hasDelegateTool) {
            appendPrompt(
                "[子代理]\n"
                "子代理是可选加速器，不是默认流程。优先自己完成任务。"
                "只有在多个独立调研分支、搜索空间大、需要独立验证或信息冲突时，"
                "才使用 delegate；简单问题、单文件读取、强顺序任务不要派发。"
                "单轮最多派发 3 个，优先 1-2 个。"
                "子代理只读，不修改工作区。最终回答前必须 subagent_wait 收集结果，"
                "关键结论必须自行交叉验证。子代理之间不能直接通信，"
                "需要传递结论时由父代理筛选后作为 delegate.context。");
        }
        if (hasVisionTool) {
            appendPrompt(
                "[视觉子代理]\n"
                "截图或本地图片先用 inspect_image 查看，只把文字报告带回主对话。"
                "不要用 read_file 读取图片，也不要把图片二进制或 data URL 放入消息。"
                "inspect_image 只支持本地工作区和会话 scratch 中的图片；"
                "远程工作区图片暂不支持。");
        }
    }
    if (hasComputerTool && input.computerUse.enabled) {
        appendPrompt(
            "[Computer Use]\n"
            "你可以直接控制 Windows 桌面。必须先用 computer 的 screenshot 或 "
            "observe 获取最新画面；优先使用 computer_ui 操作标准控件，"
            "坐标操作只用于没有 UI Automation 的界面。\n"
            "每次点击、输入、拖拽或窗口切换后都要重新截图确认结果；"
            "不要连续盲点，不要假设窗口已经打开或已经聚焦。\n"
            "截图返回的 image 尺寸可能小于真实屏幕，使用 coordinate_space=image "
            "时必须带上 screenshot 结果里的 screen_x/screen_y/screen_width/"
            "screen_height 和 image_width/image_height。\n"
            "优先使用窗口 id 聚焦，再操作控件；操作前确认目标窗口标题和控件文本。"
            "遇到 UAC、锁屏、登录界面或安全桌面立即停止并说明原因。\n"
            "全自动模式下不需要逐步请求审批，但仍必须每步验证并保留可停止路径；"
            "不要输入密码或操作提权窗口，除非用户明确要求并自行承担风险。\n"
            "任何一次操作失败或被取消后，先释放按键和鼠标，再重新截图。");
    }

    std::string shellKinds;
    for (const auto& kind : agent::ShellService::availableShells()) {
        if (!shellKinds.empty()) shellKinds += ", ";
        shellKinds += kind;
    }
    if (!shellKinds.empty()) {
        appendPrompt("可用 shell: " + shellKinds +
                     "。默认 shell: " + input.shell.kind() +
                     "。调用 run_command 时可用 shell 参数选择；省略则使用默认 shell。");
    }
    appendPrompt(input.memory.prompt());
    if (!input.skills.empty()) appendPrompt(input.skills.prompt());
    appendPrompt(input.mode == domain::ChatMode::Plan ? kPlanModePrompt
                                                      : kExecuteModePrompt);
    appendPrompt(todoPrompt(input.todos));
    if (!input.scratchDir.empty()) {
        appendPrompt("临时目录: " + input.scratchDir +
                     "\n临时脚本、日志、截图和分析输出使用 scratch_file 写入该目录。"
                     "\n执行模式下的临时调试命令可使用 run_command workdir=scratch。");
    }

    result.systemPrompt = std::move(systemPrompt);
    return result;
}

}  // namespace app
