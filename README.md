# Benben Agent（Win32 原生桌面版）

原生 Windows 桌面 AI Agent：C++17 + Win32 + Direct2D/DirectWrite，SSH 依赖静态链接。
仅面向 Windows 10 / Windows 11，无命令行、无 Web UI。

**当前版本：0.1.0**。M0–M7 基础能力已完成；近期重构了人设/工作空间体系、自定义标题栏、压缩展示和工具集。
数据 schema 为 4，不兼容旧版数据。

---

## 功能现状

- **界面**：三栏布局（侧栏 / 对话区 / 检查器）；左右侧栏可拖动调宽，双击分隔条或人设/工作空间可折叠展开。
- **窗口**：无原生标题栏，使用 38px 自定义标题栏；支持拖动、双击最大化/还原、四边缩放、最小化/最大化/关闭按钮，最大化按钮支持 Win11 Snap Layouts。
- **标题栏**：只保留 Logo、应用名和窗口按钮；模型选择、工作空间切换等已统一放入侧栏或设置页。
- **状态栏**：已移除；输入框上方显示上下文进度条、已用/剩余 token、本轮输入/输出和缓存命中，压缩入口位于同一工具条。
- **主题**：内置 8 套主题（云雾、暖沙、薄荷、樱白、深空、石墨、午夜蓝、松林），设置 → 外观可预览和保存；主题 catalog 可继续扩展。
- **人设**：默认人设 Benben，内置 6 个预设：工作助理、编程搭子、远程开发、Linux 运维、生活伙伴、写作助手；按预设自动启用对应工具包，支持新增、复制、删除、导入/导出和排序。
- **层级**：`Persona → Workspace → Session`。每个人设拥有独立工作空间、会话、工具包与工具策略、Skills 和 MCP 允许列表。
- **默认工具策略**：默认人设只启用核心工具包并禁用全部 SSH/SFTP 工具；`编程搭子` 启用编程包，`远程开发` 启用编程/运维/远程包，`Linux 运维` 启用运维/远程包，工作/生活/写作预设启用生活办公包。
- **远程开发**：工作空间可绑定 SSH 主机和远程根目录；代码、搜索、Git、写入、构建和日志默认直接在远端完成，不需要反复上传下载。远程写入审批显示 diff，后台构建可通过远程任务读取增量日志；支持远程端口转发和服务预览、递归上传/下载和显式同步；SSH 会话带 keepalive，断线后下一次操作自动重连；远程路径使用 realpath 校验，拒绝符号链接越界。
- **远程工作区选择**：添加远程工作区时先选择 SSH 主机，再打开独立远程目录选择弹框；默认远端用户家目录，支持目录列表、双击进入、上一级、刷新和手动输入路径。目录选择复用现有 SSH 认证缓存，不修改右侧 SFTP 面板状态。默认不显示隐藏文件，可在弹框内勾选“显示隐藏文件”。SFTP 面板右键菜单和“更多”菜单也提供“显示隐藏文件”，设置会持久化。
- **连接**：多供应商 Profile（名称、Base URL、协议、模型、上下文窗口、独立 API Key），支持新增/删除/切换；API Key 使用 Windows DPAPI 按供应商分别加密。
- **协议**：OpenAI Chat Completions / OpenAI Responses / Anthropic Messages，支持任意兼容端点。
- **对话**：流式输出、停止、错误内联显示、用量统计（prompt / completion / total）。
- **思考**：思考块可点击折叠/展开；流式时显示“思考中…”。
- **Markdown**：标题、列表、引用、分割线、粗体/斜体、行内代码、链接、代码块、表格；代码块带语言标签和一键复制；表格支持动态列宽、单元格换行和内联格式。
- **会话**：JSONL 持久化，按人设和工作空间隔离；自动加载最近会话、侧栏切换、首条消息生成标题、置顶、导出 Markdown/JSON、删除。
- **压缩**：上下文达到 80% 自动摘要；输入框上方“压缩”按钮和会话右键菜单可手动压缩。
  - 摘要使用结构化交接提示词，保留目标、文件、命令、错误、当前状态和下一步。
  - 手动压缩默认展开摘要卡片并滚动到卡片；自动压缩默认折叠。
  - 摘要卡片显示手动/自动、消息数和 token 估算，并持久化到会话。
- **输入框**：多行编辑，Enter 发送、Shift+Enter 换行；高度随内容自动扩展，超过上限显示滚动条；底部同一行放置审批胶囊、“压缩”和“撤销”按钮，审批可快速切换严格/标准/全权限/自定义。
- **编辑检查点**：Agent 通过 `write_file` / `edit_file` / `apply_patch` / `delete_path` / `move_path` / `copy_path` / `archive_extract` 修改前自动保存原文件；输入框“撤销”恢复上一次修改，`undo_edit` 可按步骤撤销。本地和远程工作区都支持；检查点保存在本机，远程备份通过 SFTP 下载/回传。编辑和 patch 兼容 LF/CRLF，并在匹配失败时返回文件行尾和附近上下文。`apply_patch` 写盘阶段失败时会自动回滚已写入的文件，避免多文件编辑只生效一半。
- **编程效率**：搜索支持 Git 文件枚举和上下文行；`read_files` 可一次读取多个文件并共享总行数预算；`file_outline` 直接给出文件声明骨架和行号；只读工具可并行执行；仓库地图按工作区缓存并注入提示词；`verify` 自动检测构建/测试/lint/typecheck 命令并提取失败摘要；`diagnostics` 提取编译器/linter 的 `file:line` 诊断；远程读取带内容缓存和分段读取。
- **读取预算**：单次读取上限 2000 行 / 256KB，`read_file` 默认 600 行，`read_files` 默认共享 3000 行（上限 6000）并按文件数均分；超限会明确提示被截断，不会静默截断。
- **图片**：本地文件转 data URL，输入框和消息气泡显示缩略图，单击全屏放大；启用视觉子代理后，截图和本地图片可通过 `inspect_image` 只返回文字报告，不把图片放进主上下文。
- **选择复制**：对话正文、思考、工具参数/结果支持鼠标拖选，Ctrl+C 复制。
- **设置**：全屏设置界面，纵向标签：人设、连接与模型、工具、技能、MCP、记忆、定时、SSH、日志、外观；定时任务支持可视化编辑、JSON 高级编辑、允许工具选择和立即运行；每个人设可单独选择计划模式工具集。
- **计划/执行模式**：会话级切换。计划模式默认只读、使用 tmp 草稿并通过提示词限制写操作；执行模式正常修改，并在复杂任务中自动生成待办。计划成功后确认生成待办，再切换执行。
- **待办**：会话级持久化，支持自动生成、实时状态、手动勾选、验证证据、临时目录清理和进度显示。
- **子代理**：可选的后台并行只读调研代理。默认完全关闭；启用后复杂调研可自动派发，也可手动新建。子代理只读、不写 todo/记忆、不递归；父代理负责收取报告、交叉验证和最终结论。另提供同步 `vision` Profile 和 `inspect_image` 工具，用于截图/本地图片分析，图片不进入主上下文。
- **SSH**：SSH 标签默认内嵌交互终端，可切换全屏；支持多主机连接，切换人工终端不会断开其他主机；关闭远程面板只收起界面，不主动断开连接；SFTP 为独立面板，默认不选主机；设置页管理主机、密码/私钥/ssh-agent/2FA、跳板机链和 known_hosts 指纹；默认认证顺序为密码 → 私钥 → ssh-agent → keyboard-interactive/2FA；私钥路径为空时自动尝试 `~/.ssh/id_ed25519`、`id_ecdsa`、`id_rsa`；支持多跳跳板机；2FA/交互认证响应可保存并自动复用；活动面板显示当前 SSH 连接、来源、最近访问和执行状态，可打开终端/文件或单独关闭连接。
- **后台任务**：`run_command` 支持 `run_in_background`；`list_jobs` / `job_output` / `kill_job`；检查器后台面板同时显示本地和远程任务，可读取输出并停止；远程任务日志保存在 `/tmp/benben-agent/`。
- **Memory**：读取工作区 `AGENTS.md` / `CLAUDE.md`，注入 `MEMORY.md`；支持 `save_memory` / `search_memory`，设置页可编辑。
- **定时任务**：`schedules/tasks.json`，支持 every / daily / once，应用/托盘运行时执行；可配置任务允许工具、独立审批等级，检查器展示状态、最近结果和实际使用工具。
- **Skills**：扫描工作区和用户目录的 `SKILL.md`（`.agents` / `.claude` / `.codex`），模型按需调用 `load_skill`。
- **MCP**：支持 stdio、Streamable HTTP 和 legacy HTTP+SSE；支持 `mcpServers` / `servers` 两种配置、`env` / `cwd` / `headers`；工具默认需审批；设置页可对当前选中条目直接测试，并可在配置/工具双视图中查看工具描述与参数 Schema；仓库自带三种传输的 Python 测试服务。
- **检查器**：活动、后台任务、记忆、定时、SSH、SFTP 六个面板；活动面板包含 SSH 连接管理块。
- **无障碍**：Tab / Shift+Tab 在自绘控件和原生输入框间循环，方向键切换会话/标签，Enter / Space 激活，高对比度主题跟随系统。

## 人设与工作空间

- 侧栏按人设分组，人设下展示工作空间，工作空间下展示会话。
- 单击人设切换；双击人设折叠/展开；双击工作空间折叠/展开。
- 单击非当前工作空间会切换过去并自动展开；双击当前工作空间只切换折叠状态，不误触切换。
- 添加工作空间通过人设右键菜单完成；工作空间右键菜单支持新建会话、重命名、打开目录、上移/下移、移除并删除会话。
- 同路径工作空间可以存在于不同人设下，会话和配置互不影响。

## 工具系统

内置工具（前台调用带超时/取消；后台任务可随时停止）：

| 工具 | 说明 | 审批 |
| --- | --- | --- |
| `list_dir` / `read_file` / `read_files` / `search` / `glob` | 浏览、读取、批量读取和搜索文件 | 自动 |
| `file_outline` | 列出文件的声明骨架（类/函数/方法）与行号，不读正文 | 自动 |
| `file_info` | 查看文件/目录信息 | 自动 |
| `write_file` / `edit_file` | 写入或精确替换 | 默认确认 |
| `apply_patch` | 对多个文件按顺序执行精确文本替换 | 默认确认 |
| `undo_edit` | 撤销最近一次 Agent 文件修改，可指定步骤 | 默认确认 |
| `delete_path` / `move_path` / `copy_path` | 删除、移动、复制文件或目录 | 默认确认 |
| `archive_extract` | 解压 ZIP 到工作区 | 默认确认 |
| `git_status` / `git_diff` | 查看 Git 状态和差异 | 自动 |
| `git_log` / `git_show` / `git_blame` | 查看提交历史、提交/文件差异和逐行来源 | 自动 |
| `project_info` | 识别项目清单、生态和建议构建/测试命令 | 自动 |
| `verify` | 自动执行 build/test/lint/typecheck 并提取失败摘要 | 默认确认 |
| `diagnostics` | 执行编译器/linter/typecheck 并提取 `file:line` 诊断 | 默认确认 |
| `current_datetime` | 获取本地时间、UTC、ISO8601、Unix 时间和星期 | 自动 |
| `http_fetch` | GET/HEAD 请求；限制大小/超时，阻止私网地址，不自动跟随重定向 | 默认确认 |
| `run_command` | 执行 shell 命令；支持 `run_in_background`、`shell` 和 `workdir=workspace/scratch` | 默认确认 |
| `list_shells` | 查看默认 shell 和可用 shell | 自动 |
| `list_jobs` / `job_output` / `kill_job` | 查看后台任务、读取输出、停止任务 | 自动 |
| `ssh_list_hosts` | 列出已配置 SSH 主机 | 自动 |
| `ssh_port_forward` | 启动/查看/停止本地到远端的 TCP 端口转发 | 默认确认 |
| `ssh_inspect` | 只读巡检：概览、服务、日志、进程、磁盘、网络、端口、容器 | 默认确认 |
| `ssh_service_action` | 对 systemd 服务执行 start/stop/restart/reload/enable/disable | 默认确认 |
| `ssh_exec` | 在远程主机执行非交互命令；支持 workdir 和 login shell | 默认确认 |
| `sftp_list` / `sftp_stat` / `sftp_read` | 远程目录、文件信息、读取 | 自动 |
| `sftp_write` / `sftp_edit` | 远程写入与精确替换 | 默认确认 |
| `sftp_mkdir` / `sftp_remove` / `sftp_rename` | 远程目录/文件变更 | 默认确认 |
| `sftp_upload` / `sftp_download` | 工作区文件上传/远程文件下载 | 默认确认 |
| `clipboard_read` / `clipboard_write` | 读取/写入 Windows 剪贴板文本 | 默认确认 |
| `screenshot` | 截取主屏并保存 PNG 到工作区 | 默认确认 |
| `inspect_image` | 用视觉子代理分析本地截图/图片，只返回文字报告 | 自动 |
| `open_path` | 用默认程序打开工作区路径或 http/https 链接 | 默认确认 |
| `csv_query` | 按列、关键字、偏移和行数查询 CSV | 自动 |
| `ics_agenda` | 读取 .ics 日历事件并按日期过滤 | 自动 |
| `todo_write` | 写入/更新会话待办；completed 必须带 evidence | 自动 |
| `scratch_file` | 在会话 tmp 目录内读写、移动、删除、清理临时文件 | 自动 |
| `delegate` / `subagent_wait` / `subagent_status` / `subagent_cancel` | 可选子代理调研工具；仅在配置启用时注册 | 自动 |
| `save_memory` / `search_memory` | 追加长期记忆、搜索记忆 | 自动 |
| `load_skill` | 加载技能完整说明 | 自动 |

- 工具包：`core`（核心）、`coding`（编程）、`ops`（运维）、`remote`（远程开发）、`life`（生活办公）。专业包默认只在启用人设中注入，减少 schema 和上下文占用。
- 远程工作区下，`list_dir/read_file/read_files/search/glob/write_file/edit_file/apply_patch/undo_edit/verify/diagnostics/git_*` 等工具自动路由到远端；路径限制在远程根目录内。`sftp_*` 保留为显式主机文件操作。
- 工具分类：文件与归档、命令与任务、编程、运维、网络、版本控制、生活办公、系统、记忆与技能、计划与待办、插件、MCP。
- 人设工具选择使用「工具包 → 工具」分组树：勾选包自动勾选全部子工具，子工具可部分选择，父级显示半选状态。
- 工具页同样按工具包分组：父级三态控制启用；右键工具包可批量启用/禁用和批量设置审批。
- 计划模式工具集按人设保存，默认只读工具 + `scratch_file` + `todo_write`；用户可在人设设置中勾选额外工具。

### 子代理

- 子代理是否启用由每个人设决定；人设设置中勾选「允许子代理」后，该人设才暴露 `delegate` 等工具。
- 设置 → **子代理** 提供全局 Profile 与运行参数的可视化配置：并发/队列/超时、只读开关、Profile 列表与提示词、只读工具选择；这里没有全局启用开关，需到「人设」中勾选允许子代理。高级用户可切到 JSON 直接编辑 `subagents.json`。
- 没有启用的 Profile 时不注册代理工具；人设未允许时不暴露代理工具，运行面板会提示原因。
- 默认 3 并发、队列 12；子代理只读，硬限制为只读工具白名单，不提供 shell、写文件、todo、记忆或递归派发。
- 父代理通过 `delegate` 派发，必须 `subagent_wait` 收取报告；还有未读取的子代理结果时，AgentService 会拒绝直接结束并要求先等待。
- 子代理之间不直接通信；父代理筛选结论后通过 `delegate.context` 转交。
- 定时任务永远不使用子代理，即使人设已允许。
- 代理面板显示队列、运行状态、当前工具和报告预览，可手动新建、取消、清理。

### 视觉子代理

- `vision` 是一个独立 Profile，默认关闭；在设置 → 子代理中启用后，人设允许子代理时会注册 `inspect_image`。
- `inspect_image(paths, question)` 是同步调用，不进入后台队列；支持最多 4 张本地图片，单张不超过 10MB。
- 图片路径限定在当前工作区或会话 scratch 目录；远程工作区图片暂不支持。
- 默认继承父连接和模型，可在 `vision` Profile 的 `model` 字段填同端点的视觉模型；主模型不支持图片时需配置该字段。
- 视觉模型只返回文字报告，主代理不要把图片二进制或 data URL 放进主消息；需要追问时再次调用同一路径。

### 计划模式与待办

- 计划模式默认只读，临时文件统一写入 `%TEMP%\BenbenAgent\<session-id>\`。
- `scratch_file` 在 tmp 内不限制动作；工作区不保存调试临时文件。
- 计划模式提示词要求先调研、再输出结论/步骤/风险/验证方式；中间修改不反复生成待办。
- 点击「确认计划」后发送生成待办指令；待办生成后可手动勾选或点「开始执行」。
- 执行模式复杂任务自动调用 `todo_write`，开始/完成时即时更新状态。
- 待办标记 `completed` 时必须填写 `evidence`，最终回答必须包含结果、验证依据、未覆盖/风险。
- 临时文件用完立即删除；计划面板提供清理临时文件和打开 tmp 目录。
- 启动时清理孤儿会话 scratch 和现有会话的空 scratch；删除会话、工作区、人设时立即清理对应会话目录；定时任务 scratch 保留 7 天后自动清理。
- 审批等级：设置 → 工具页和输入框底部胶囊都可切换“严格 / 标准 / 全权限 / 自定义”。
  - 严格：所有工具调用都需要确认。
  - 标准（默认）：只读自动；写入、命令、SSH/SFTP、网络、插件和 MCP 需要确认。
  - 全权限：跳过审批弹窗，但仍遵守工作区沙箱、工具启用状态、人设工具禁用、超时和 SSH/host 校验。
  - 自定义：按设置页逐工具审批开关执行；切换其他等级时逐工具开关置灰。
- 确认弹窗：允许一次 / 本会话允许 / 拒绝；命令行与 diff 预览。「本会话允许」按作用域记忆：`run_command` 只记住当前命令程序（如 `git`），SSH/SFTP 只记住当前主机，不会因为点一次就把本会话内所有同类操作全部放行。
- 超时：文件类工具 300s；`run_command` / SSH / SFTP 600s；`run_command` 前台最多等待 `timeout_seconds`（默认 60s，上限 600s），超时后自动转后台。
- 进程用 Job Object 管理，超时/停止时终止进程树；输出上限 20k 字符。
- Shell 自动检测：`pwsh` → Windows PowerShell → Git Bash → `cmd`；PowerShell 使用 `-EncodedCommand`，Git Bash 使用 `-c`，cmd 直传。
- 当前工作空间、默认 shell 和可用 shell 会注入系统提示词。

### 插件工具（JSON）

设置 → **工具** 页编辑 JSON，保存后立即重载。全局文件 `%LOCALAPPDATA%\BenbenAgent\tools.json`；工作区文件 `<workspace>\.benben\tools.json`（同名覆盖全局）。

```json
{
  "version": 1,
  "tools": [
    {
      "name": "git_status",
      "description": "Show git status",
      "parameters": {"type": "object", "properties": {}},
      "exec": ["git", "status", "--short"],
      "timeout_seconds": 30,
      "needs_approval": true
    },
    {
      "name": "echo_text",
      "description": "Echo text through the shell",
      "parameters": {"type": "object", "properties": {"text": {"type": "string"}}, "required": ["text"]},
      "command": "echo {{text}}",
      "needs_approval": false
    }
  ]
}
```

- `exec`：参数数组，直接启动程序，不经过 shell。
- `command`：交给当前 shell，`{{arg}}` 用参数替换并按 shell 规则转义。
- `working_directory`：相对工作区；`needs_approval` 默认 `true`。
- 插件不能覆盖内置工具；加载错误会写入日志并在保存时提示。

## MCP Server

设置 → **MCP** 页管理配置；文件为 `%LOCALAPPDATA%\BenbenAgent\mcp.json`，支持 Claude Desktop 风格对象与数组写法：

```json
{
  "mcpServers": {
    "filesystem": {
      "command": "npx",
      "args": ["-y", "@modelcontextprotocol/server-filesystem", "D:\\work"],
      "env": {"NODE_OPTIONS": "--max-old-space-size=512"},
      "cwd": "D:\\work",
      "enabled": true
    },
    "remote": {
      "transport": "http",
      "url": "https://example.com/mcp",
      "headers": {"Authorization": "Bearer <token>"},
      "enabled": true
    }
  }
}
```

- `transport` 可取 `stdio`、`http`、`sse`；缺省时根据是否有 `url` 自动判断。
- `env` 合并进继承环境变量；`cwd` 为 Server 工作目录。
- stdio、HTTP、SSE 初始化和工具发现都在后台线程执行，不阻塞界面。
- Server 断开会从工具列表移除；MCP 工具默认需要审批。
- 人设的 `allowedMcpServers` 只过滤 MCP Server，不影响普通工具。
- 设置页「测试」按钮只测试当前选中条目，使用当前表单内容，不写入 `mcp.json`，也不替换已经注册的连接；成功会提示工具数，失败会显示错误并写入 `logs\app.log`。
- MCP 页支持「配置 / 工具」双视图；工具视图显示当前服务的工具名称、描述、参数 Schema 和来源（已连接 / 测试结果），详情只读，启用和审批统一在「设置 → 工具」管理。

### 内置 MCP 测试服务

`tools/` 下提供三种传输的无第三方依赖 Python 测试服务：

| 传输 | 启动方式 | 设置页 URL / 命令 |
| --- | --- | --- |
| stdio | 由应用自动启动 | 命令：`<python.exe>`；参数：`<repo>\tools\mcp_test_stdio.py` |
| HTTP | `python tools\mcp_test_http.py --port 8765` | `http://127.0.0.1:8765/mcp` |
| SSE | `python tools\mcp_test_sse.py --port 8766` | `http://127.0.0.1:8766/sse` |

stdio 建议配置：

```json
{
  "transport": "stdio",
  "command": "<python.exe>",
  "args": ["<repo>\\tools\\mcp_test_stdio.py"],
  "env": {"BENBEN_MCP_TEST": "ok"},
  "cwd": "<repo>",
  "enabled": true
}
```

测试工具：

- `benben_test_echo`：字符串回显
- `benben_test_add`：数字加法
- `benben_test_info`：传输、PID、cwd、Python 版本、时间和测试环境变量
- `benben_test_env`：读取指定环境变量
- `benben_test_fail`：返回 `isError`，用于错误路径测试

三种服务都支持自检：

```powershell
python tools\mcp_test_core.py --self-test
python tools\mcp_test_stdio.py --self-test
python tools\mcp_test_http.py --self-test
python tools\mcp_test_sse.py --self-test
```

网络测试服务默认只监听 `127.0.0.1`，提供 HTTP/SSE 连接测试，不执行任意命令或写入文件。

## 快捷键

| 按键 | 动作 |
| --- | --- |
| `Enter` | 发送 |
| `Shift+Enter` | 换行 |
| `Ctrl+N` | 新建对话 |
| `Ctrl+,` | 打开设置 |
| `Ctrl+C` | 复制选中的对话文本 |
| `Tab` / `Shift+Tab` | 在按钮、会话、标签与输入框之间移动焦点 |
| `↑` / `↓` | 在会话列表中移动焦点 |
| `←` / `→` | 切换检查器标签 / 设置标签 |
| `Enter` / `Space` | 激活当前焦点控件；会话上打开对话 |
| `Shift+F10` / `Menu` | 打开当前会话菜单 |
| `Esc` | 停止生成 / 关闭设置或关闭弹窗 |
| 点击代码块“复制” | 复制代码 |
| 点击思考头部 | 折叠 / 展开思考 |

## 构建与运行

要求：Windows 10/11、MSYS2 UCRT64 工具链（g++ / CMake / Ninja）。

依赖包（UCRT64 环境内安装一次即可）：

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-libssh2 \
  mingw-w64-ucrt-x86_64-openssl mingw-w64-ucrt-x86_64-zlib
```

```bat
build.bat          :: Debug
build-release.bat  :: Release + 全静态链接
test.bat           :: ctest
```

产物：

- `build\benben-agent.exe`
- `build-release\benben-agent.exe`（日常使用）

> 脚本中固定了 `C:\Users\Administrator\scoop\apps\msys2\current\ucrt64\bin`，换机器时修改 `build*.bat` 的 `PATH`。

**链接方式**：libssh2 / OpenSSL / zlib 以静态库链接，仅残留 Windows 系统 DLL（D2D1/DWrite/WinHTTP/Shell32/COMCTL32/CRYPT32/BCRYPT/WS2_32 等）与 Windows 自带的 UCRT api-set，不依赖 `libstdc++` / `libgcc` / `winpthread`。

> OpenSSL 3.x 升级到 4.x 后，其 Windows 随机数实现改用 CNG 的 `BCryptGenRandom`，因此链接需额外带上 `bcrypt`（Windows 系统 DLL，无需随包分发）。

## 目录结构

```text
src/
  core/               通用：Json、UTF-8、路径、日志
  platform/win/       Win32 实现：WinHTTP、DPAPI、托盘、DPI、进程/路径
  api/                HTTP / SSE / ChatClient（OpenAI Chat、Responses、Anthropic Messages）
  agent/              工作区、远程工作区、Shell、JobManager、SSH（libssh2）、工具注册表、Skills、Memory、MCP
  domain/             Message、Connection、Usage、模型注册表、Persona/Workspace/Session
  application/        AppController、PersonaService、PromptBuilder、端口接口
  infrastructure/     PersonaStore 等基础设施实现
  storage/            配置、DPAPI 密钥、会话 JSONL、插件、MCP、定时任务
  app/                AgentService / CompactService / Approval（后台线程 + 事件回调）
  ui/                 窗口、布局、主题、渲染器、Markdown、终端、视图与绘制
tests/                json / openai / protocols / models / compact / storage / markdown /
                      terminal / agent_tools / mcp / mcp_http / ssh / skills / memory /
                      schedule / persona / app_launch
tools/                MCP stdio / HTTP / SSE 测试服务（Python 标准库）
assets/               app.manifest
```

`ui` 仍会直接使用部分 `agent` / `api` 设施（SSH、后台任务、工具注册表、ChatClient），其余业务通过 `application` 层组织。

## 数据文件

根目录：`%LOCALAPPDATA%\BenbenAgent\`

| 文件 | 说明 |
| --- | --- |
| `config.json` | 窗口状态、关闭行为、主题、审批等级、聊天模式、多供应商/多模型能力、工具开关、折叠状态、SFTP 隐藏文件开关、SSH 主机（不含密码） |
| `personas.json` | 人设、本地/远程工作空间、提示词、工具包/计划模式工具与工具策略、Skills/MCP 允许列表、置顶会话；schema 4 |
| `subagents.json` | 子代理全局运行参数和 Profile（含 `vision` 视觉 Profile）；是否启用由人设 `subagent_enabled` 决定 |
| `models.json` | 可选模型能力覆盖（窗口 / 最大输出 / reasoning） |
| `tools.json` | 全局工具插件 |
| `mcp.json` | MCP Server 配置 |
| `memory\MEMORY.md` | 长期记忆 |
| `checkpoints\session-<hash>\<id>\` | 编辑检查点元数据与本地/远程文件备份，按会话隔离 |
| `schedules\tasks.json` | 定时任务：计划、Prompt、允许工具、任务审批等级、最近运行和实际使用工具 |
| `secrets\*.bin` | 每个供应商 API Key、SSH 密码/passphrase，DPAPI（CurrentUser）加密 |
| `known_hosts` | SSH 主机公钥指纹（OpenSSH 格式） |
| `sessions\<persona>\<workspace>\NNN-YYYYMMDD-uuid.jsonl` | 按人设/工作空间隔离的会话记录：`meta` / `message` / `title` / `compact` |
| `logs\app.log` | 运行日志，超过 2MB 轮转为 `app.old.log` |

无遥测、无网络上报；会话与密钥只保存在本机。

## 设计与性能

- **线程**：UI 线程只绘制；每轮对话在 `AgentService` 工作线程执行（模型调用与工具串行）；WinHTTP 阻塞读取 + SSE 增量解析。
- **事件**：工作线程通过回调 → `PostMessage` 回 UI；流式增量按 32ms 合并重绘。
- **窗口**：无边框 + `WM_NCCALCSIZE` / `WM_NCHITTEST`；最大化尺寸限制在工作区，避免覆盖任务栏和黑边。
- **消息级缓存**：记录每条消息高度，不可见消息跳过绘制。
- **Markdown 缓存**：按内容哈希缓存解析结果；块级高度缓存 + 视口裁剪。
- **流式 Markdown**：复用稳定块的解析/高度，只重算新增或变化块。
- **渲染器缓存**：字体格式、画刷、文本布局按需缓存；渲染目标 resize 失败时自动重建。
- **彩色字体**：`D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT`。

Release 实测（125% DPI，真实网关，历史数据）：

- 16.9KB Markdown 流式输出：CPU ≈ 8.6% 单核，UI 最大延迟 8ms。
- 100 条长消息会话：启动 267ms，空闲 CPU 0%，窗口响应 7ms。
- 私有内存约 62MB；工作集约 270MB（D2D/DWrite 共享映射页，非托管堆）。

## 兼容性

- Windows 10 1703+：Per-Monitor V2（失败回退系统 DPI）。
- Windows 11：DWM 圆角、暗色标题栏、Snap Layouts。
- 字体：Segoe UI / Consolas / Segoe UI Emoji（覆盖 Win10 自带字体）。
- 不使用 Win11 专属字体（如 Segoe UI Variable），保证 Win10 一致。

## DLP 透明加密注意事项（本机环境）

本机 DLP 对 **Python 写入 × `.h`/`.c`/`.doc`** 会透明加密；gcc 读取时会自动解密，所以编译正常，但 `PowerShell Get-Content` / `od` 看到乱码。

- 本项目源码统一定用 **`.hpp` / `.cpp`**，不要新增 `.h` / `.c`
- 用脚本生成源码后自检：`head -c 4 文件 | od -An -tx1`（应为 `23 70 72 61` / `2f 2f` / `ef bb bf`）
- 查看内容用 `cat`（受信任读取），恢复用 `cat 文件 > 新文件 && cp 新文件 文件`
- 详细规则见同级 `../README-DLP.md`

## 测试

```bat
test.bat
```

当前 CTest 共 19 项：

- `json`：解析 / 转义 / 往返
- `openai`：本地 mock HTTP，流式、非流式、重试、降级、错误、模型列表、缓存 token
- `protocols`：Anthropic Messages 与 OpenAI Responses 的非流式/流式、工具调用、token 映射与缓存 token
- `models`：模型能力查询、供应商模型覆盖、UTF-8 token 估算与上下文占用
- `compact`：摘要压缩、结构化提示词、保留尾部轮次、会话 compact 记录载入
- `storage`：DPAPI 往返、密钥、会话读写与标题、正文搜索、工作区/多供应商/多模型配置、审批等级、压缩元数据
- `scratch`：会话/定时任务临时目录孤儿清理、空目录清理、7 天保留策略和路径安全
- `markdown`：块解析、行内样式、代码围栏、表格网格、转义
- `terminal`：终端缓冲、ANSI/颜色、光标与备用屏幕
- `theme`：内置主题数量、深/浅色分类、ID 唯一性与默认回退
- `agent_tools`：工作区沙箱、搜索上下文、批量读取、Git 文件枚举、仓库地图、编辑检查点/撤销、CRLF 编辑、多文件 patch、verify、路径越界、插件加载/执行与审批默认值、审批等级策略、超时、shell 选择、文件工具、ZIP、Git、HTTP 防护、后台任务、记忆工具、图片输入与 `inspect_image` 工具
- `mcp`：真实 stdio MCP Server 子进程、`mcpServers` / `servers` 两种配置、env 注入、工具发现与调用
- `mcp_http`：Streamable HTTP / legacy SSE MCP
- `ssh`：libssh2 静态链接、主机配置、未知主机拒绝、SSH 工具注册；真实服务器另用 `test_live_ssh`
- `skills`：SKILL.md frontmatter 解析、目录发现、去重与 prompt 生成
- `memory`：AGENTS.md / CLAUDE.md 读取、MEMORY.md 追加/保存与搜索
- `schedule`：tasks.json 读写、允许工具/审批等级/最近使用工具与旧字段迁移
- `persona`：默认人设、预设、工具策略、任务工具交集、工作空间和持久化
- `app_launch`：应用启动冒烟测试

MCP 测试服务自检（不注册到 CTest，需要本机 Python）：

```powershell
python tools\mcp_test_stdio.py --self-test
python tools\mcp_test_http.py --self-test
python tools\mcp_test_sse.py --self-test
```

开发用真实网关探针（不注册到 CTest）：

```bat
set BENBEN_LIVE_CONFIG=C:\Users\<你>\.benben-agent\config.json
build\test_live_openai.exe

:: 三协议联调
set BENBEN_LIVE_KEY=<key>
set BENBEN_LIVE_BASE=https://aicoding.gwm.cn
set BENBEN_LIVE_MODEL=Deepseek-V4.1-Flash-N
build\test_live_protocols.exe

:: SSH 联调（密码只放环境变量，不写入文件）
set BENBEN_SSH_HOST=<host>
set BENBEN_SSH_USER=<user>
set BENBEN_SSH_PASSWORD=<password>
build\test_live_ssh.exe

:: 远程开发联调（私钥认证；可选多跳目标）
cmake --build build --target test_live_remote_dev
set BENBEN_SSH_HOST=<host>
set BENBEN_SSH_USER=<user>
set BENBEN_SSH_PRIVATE_KEY=%USERPROFILE%\.ssh\id_ed25519
set BENBEN_SSH_JUMP_TARGET=127.0.0.1
build\test_live_remote_dev.exe
```

## 已知限制 / 待办

- 无障碍当前覆盖键盘导航、焦点提示与高对比度；Windows UI Automation / 屏幕阅读器语义仍待补。
- i18n 已明确不做；界面固定中文。
- 崩溃转储与安装包暂缓。
- 模型能力默认来自内置注册表与 `models.json`；供应商模型页可按模型覆盖，但暂不支持自定义 reasoning provider 列表。
- 内置测试服务覆盖 stdio / HTTP / SSE；第三方 MCP Server 仍需逐项验证。
- SSH 终端鼠标上报和复杂 xterm 扩展仍待补。
- SFTP 面板支持递归上传/下载和显式同步；删除非空目录仍需先清空。
- 远程工作区暂不支持定时任务和远端 Skills 扫描；远程任务状态在应用运行期内维护。
- 编辑检查点覆盖 Agent 文件工具；`run_command` 和显式 `sftp_*` 操作不自动建立检查点。
- 本地搜索在有 Git 仓库时用 `git ls-files` 过滤，否则回退目录遍历；仍不是 ripgrep 级全文索引。
- `verify`/`diagnostics` 使用项目检测命令或显式命令，尚未接入 LSP/语言服务器；诊断来自编译、测试和 lint 输出。
- 本地 `read_file` 仍会读取完整文件后截取行范围；远程读取已支持分段命令和内容缓存。
- `inspect_image` 第一版只支持本地工作区/会话 scratch、最多 4 张 10MB 图片；同端点视觉模型需在 `vision` Profile 中配置。用户上传附件仍直接进入主消息，暂不自动转视觉摘要。

## 路线图

| 阶段 | 内容 |
| --- | --- |
| ~~M4~~ | ~~文件/搜索/glob 工具、命令执行、确认弹窗、工作区文件面板~~ |
| ~~M5~~ | ~~Anthropic / Responses 协议、模型注册表、reasoning、上下文估算、compact~~ |
| ~~M6~~ | ~~Skills、后台任务、Memory、Scheduler、检查器联动~~ |
| ~~M7~~ | ~~会话导出、日志查看、图片输入、MCP、多工作区、键盘无障碍~~ |
| M8 | 性能与稳定性、安装包、崩溃转储（暂缓） |

**非目标**：CLI 模式、内置 Web UI。跨平台（macOS/Linux）预留 `platform/` 分层，后续按需扩展。

## 开发约定

- 平台相关代码只放 `src/platform/win/`。
- 不新增运行时依赖；SSH 使用 libssh2 / OpenSSL / zlib 静态链接。
- 文件扩展名只用 `.hpp` / `.cpp`（规避 DLP）。
- 改完代码跑 `build.bat` + `test.bat`；发布前跑 `build-release.bat`。
- README 随功能和界面调整同步更新，已移除的功能不再保留在“功能现状”中。

## 更新记录

| 日期 | 内容 |
| --- | --- |
| 2026-11-23 | 完善临时目录清理机制：新增 `ScratchStore`，启动时清理孤儿/空会话 scratch，删除会话、工作区、人设时立即清理对应目录；定时任务 scratch 按 7 天保留并清理失效任务；删除失败重试并记录日志 |
| 2026-11-23 | 修复子代理设置可视模式点击保存时误解析隐藏的空 JSON 编辑器，导致“无效的 JSON 设置”；现在按 JSON/可视模式分别保存 |
| 2026-11-22 | 新增视觉子代理：`vision` Profile 与同步 `inspect_image` 工具，截图/本地图片只返回文字报告，不进入主上下文；新增共享图片输入校验（工作区/scratch、4 张、10MB），支持同端点视觉模型覆盖；旧 `subagents.json` 自动补 vision Profile |
| 2026-11-22 | 修复添加远程工作区后侧栏不刷新、需切换人设才显示的问题；添加成功后立即刷新工作区列表并进入新工作区 |
| 2026-11-21 | 远程工作区添加改为独立目录选择弹框：默认远端家目录，支持浏览、上一级、刷新和手动路径；复用 SSH 认证缓存，不影响 SFTP 面板状态。新增“显示隐藏文件”选项，默认关闭，目录选择器和 SFTP 面板共用并持久化 |
| 2026-11-21 | 编程效率优化：编辑/patch 兼容 CRLF、本地原子写入和失败上下文；搜索增加上下文，新增批量 `read_files`、只读工具并行、远程分段读取/缓存、仓库地图、`verify` 构建测试诊断和 `diagnostics` 诊断提取；远程端口/检查点回归保持 |
| 2026-11-21 | 新增编辑检查点：文件写入前自动备份，输入框“撤销”和 `undo_edit` 可恢复最近修改；新增多文件 `apply_patch` 和审批 diff；本地/远程工作区均支持。搜索增加 Git 文件枚举、跳过生成目录、去除重复复制，远程 glob 支持目录 pattern |
| 2026-11-21 | 新增远程开发能力：`remote` 工具包与“远程开发”人设；远程工作区绑定 SSH 主机与项目根目录，文件/Git/搜索/命令默认在远端执行；SSH 支持密码、私钥、ssh-agent、2FA、多跳跳板机和 2FA 缓存；新增远程后台任务与增量日志、远程 diff 审批、远程 AGENTS/CLAUDE.md 注入；schema 升至 4。补充端口转发/服务预览、递归上传下载与显式同步、远程任务面板、keepalive 和断线后自动重连 |
| 2026-11-20 | 新增可选后台只读调研子代理：`subagents.json` 全局 Profile、人设级 `subagent_enabled` 开关、可视化配置、3 并发队列、独立 AgentService/transport、只读工具硬限制、delegate/wait/status/cancel、代理面板、父代理中转、未消费结果强制等待、定时任务禁用 |
| 2026-11-20 | 新增计划/执行会话模式与待办：计划模式只读提示词、人设计划工具集、tmp 草稿 `scratch_file`、`todo_write`、待办证据校验、执行模式复杂任务自动待办、计划面板/手动勾选/开始执行/清理临时目录；会话 sidecar 持久化 mode 与 todos |
| 2026-11-20 | 新增专业工具包：编程（Git 历史/差异/逐行来源、项目识别）、运维（`ssh_inspect` 只读巡检、`ssh_service_action`）、生活办公（剪贴板、截图、打开路径、CSV、ICS）；人设新增 `enabled_tool_packs`，内置预设按专业自动启用；工具列表、详情、token 估算和定时任务工具选择统一按有效工具集过滤 |
| 2026-11-20 | 多主机 SSH 连接管理与活动面板连接列表；按会话隔离的模型执行控制台；Markdown 常用扩展、图片与表格布局优化；终端主题、空白格和滚动区修复；人设白名单改为分行布局；设置页 Tab 调整为功能优先顺序并统一键盘切换顺序；MCP 设置页新增「测试」按钮、配置/工具双视图与工具描述/Schema 详情，仓库加入 stdio / HTTP / SSE 三种 Python 测试服务 |
| 2026-11-18 | 人设/工作空间/会话层级、5 个预设、默认人设 SSH/SFTP 禁用；压缩提示词与摘要卡片；新增文件/网络/Git/时间工具；严格/标准/全权限/自定义审批等级与输入框快捷切换；定时任务可视化编辑器、任务工具/审批/最近使用工具；上下文进度条、本轮输入/输出和缓存命中；无边框自定义标题栏与 Snap Layouts；8 套可扩展主题；移除状态栏、侧栏搜索和顶部模型下拉框 |
| 2026-11-16 | M4–M7：工具框架、多协议、Skills、后台任务、Memory、Scheduler、MCP、SSH/SFTP、终端、图片、多供应商、多工作区 |
| 2026-11-14 | M3：Markdown/代码块/复制/链接、彩色 emoji、思考折叠、输入框与渲染性能 |
| 2026-11-13 | M0–M2：工程骨架、WinHTTP/SSE、DPAPI、会话 JSONL、托盘与关闭流程 |

---

版本：`0.1.0`
