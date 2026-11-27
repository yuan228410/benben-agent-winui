#pragma once

#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "agent/mcp.hpp"
#include "agent/memory.hpp"
#include "agent/skills.hpp"
#include "agent/ssh.hpp"
#include "agent/tools.hpp"
#include "app/agent_service.hpp"
#include "app/agent_session_service.hpp"
#include "ui/session_registry.hpp"
#include "app/persistence_worker.hpp"
#include "application/app_controller.hpp"
#include "application/persona_service.hpp"
#include "application/prompt_builder.hpp"
#include "app/schedule_service.hpp"
#include "app/schedule_service.hpp"
#include "app/scheduled_runner.hpp"
#include "app/scheduler.hpp"
#include "app/subagent_manager.hpp"
#include "app/compact_service.hpp"
#include "domain/chat.hpp"
#include "domain/session.hpp"
#include "platform/win/system.hpp"
#include "platform/win/tray.hpp"
#include "platform/win/winhttp_transport.hpp"
#include "storage/config_store.hpp"
#include "storage/mcp_store.hpp"
#include "storage/secret_store.hpp"
#include "agent/computer_gateway.hpp"
#include "storage/tool_plugin_store.hpp"
#include "ui/markdown.hpp"
#include "ui/renderer.hpp"
#include "ui/theme.hpp"
#include "ui/terminal.hpp"

namespace ui {

inline constexpr wchar_t kWindowClass[] = L"BenbenAgent.WinUI.MainWindow";
inline constexpr UINT kTrayMessage = WM_APP + 1;
inline constexpr UINT kChatEventMessage = WM_APP + 2;
inline constexpr UINT kComposerSendMessage = WM_APP + 3;
inline constexpr UINT kComposerEscapeMessage = WM_APP + 4;
inline constexpr UINT kSettingsActionMessage = WM_APP + 5;
inline constexpr UINT kApprovalMessage = WM_APP + 6;
inline constexpr UINT kCompactMessage = WM_APP + 7;
inline constexpr UINT kScheduleDueMessage = WM_APP + 8;
inline constexpr UINT kScheduleDoneMessage = WM_APP + 9;
inline constexpr UINT kModelsFetchedMessage = WM_APP + 10;
inline constexpr UINT kMcpLoadedMessage = WM_APP + 11;
inline constexpr UINT kJobDoneMessage = WM_APP + 12;
inline constexpr UINT kSshOutputMessage = WM_APP + 13;
inline constexpr UINT kSshDoneMessage = WM_APP + 14;
inline constexpr UINT kSshTestMessage = WM_APP + 15;
inline constexpr UINT kSshRunMessage = WM_APP + 16;
inline constexpr UINT kSftpListMessage = WM_APP + 17;
inline constexpr UINT kSftpActionMessage = WM_APP + 18;
inline constexpr UINT kSftpProgressMessage = WM_APP + 19;
inline constexpr UINT kSshShellStartedMessage = WM_APP + 20;
inline constexpr UINT kSshCwdMessage = WM_APP + 21;
inline constexpr UINT kMarkdownImageMessage = WM_APP + 22;
inline constexpr UINT kSshConnectionsMessage = WM_APP + 23;
inline constexpr UINT kPortForwardMessage = WM_APP + 26;
inline constexpr UINT kMcpTestDoneMessage = WM_APP + 24;
inline constexpr UINT kSubagentMessage = WM_APP + 25;
inline constexpr UINT kToggleMaximizeMessage = WM_APP + 27;

class AppWindow {
public:
    using SessionRuntime = ui::SessionRuntime;

    explicit AppWindow(std::unique_ptr<application::AppController> controller = nullptr,
                       agent::ComputerGateway* computer = nullptr);
    ~AppWindow();
    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool create(HINSTANCE instance, int showCommand);
    int run();

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

private:
    struct MarkdownHit {
        RECT rect{};
        bool copyCode = false;
        std::wstring value;
    };

    struct ToolHit {
        RECT rect{};
        std::wstring key;
    };

    struct CompactHit {
        RECT rect{};
        size_t index = 0;
        bool copy = false;
    };

    struct SelectableBlock {
        std::wstring text;
        RECT rect{};
        int sizePx = 14;
        bool mono = false;
        int weight = 400;
    };

    struct SelectionPos {
        int block = -1;
        int offset = 0;
    };

    struct ThinkingHit {
        RECT rect{};
        size_t index = 0;
        bool streaming = false;
    };

    struct ImageHit {
        RECT rect{};
        std::string dataUrl;
        uint64_t key = 0;
    };


    struct ActivityItem {
        std::wstring time;
        std::wstring title;
        std::wstring detail;
        int kind = 0;
    };

    struct SshConnectionHit {
        RECT terminal{};
        RECT files{};
        RECT close{};
        std::string hostId;
    };

    struct ScheduleActionHit {
        RECT rect{};
        std::string taskId;
        int action = 0;
    };

    struct WorkspaceRowInfo {
        RECT rect{};
        std::string personaId;
        std::string workspaceId;
        std::string name;
        std::string path;
        bool activePersona = false;
    };

    enum class RemoteTab { Terminal, Files, Execution };

    enum class Hit {
        None,
        SidebarSplitter,
        SidebarRail,
        SidebarScrollbar,
        SidebarToggle,
        InspectorSplitter,
        InspectorRail,
        InspectorToggle,
        NewChat,
        Settings,
        Send,
        Attach,
        ComposerMode,
        ComposerApproval,
        WorkspaceAdd,
        WindowMin,
        WindowMax,
        WindowClose,
        Connect,
        Tab0,
        Tab1,
        Tab2,
        Tab3,
        Tab4,
        Tab5,
        Tab6,
        Tab7,
        Tab8,
        Tab9,
        TodoStart,
        TodoClear,
        TodoOpenTemp,
        TodoRow,
        SubagentNew,
        SubagentCancel,
        SubagentClear,
        SubagentRow,
        PersonaRow,
        WorkspaceRow,
        SessionRow,
        SettingsSave,
        SettingsCancel,
        SettingsClose,
        SettingsTab0,
        SettingsTab1,
        SettingsTab2,
        SettingsTab3,
        SettingsTab4,
        SettingsTab5,
        SettingsTab6,
        SettingsTab7,
        SettingsTab8,
        SettingsTab9,
        SettingsTab10,
        SettingsTab11,
        SettingsComputerEnable,
        SettingsComputerAuto,
        SettingsComputerVisionAuto,
        SettingsComputerVisionMain,
        SettingsComputerVisionSubagent,
        SettingsComputerWidth960,
        SettingsComputerWidth1280,
        SettingsComputerWidth1600,
        SettingsComputerWidth1920,
        SettingsComputerSteps25,
        SettingsComputerSteps50,
        SettingsComputerSteps100,
        SettingsComputerUi,
        SettingsComputerSelf,
        SettingsSubagentSave,
        SettingsSubagentEnable,
        SettingsSubagentReload,
        SettingsSubagentJsonToggle,
        SettingsSubagentProfileNew,
        SettingsSubagentProfileDelete,
        SettingsSubagentProfileTools,
        SettingsNewPersona,
        SettingsDeletePersona,
        SettingsResetPersona,
        SettingsPersonaColorPick,
        SettingsMcpNew,
        SettingsMcpDelete,
        SettingsMcpTest,
        SettingsMcpReload,
        SettingsMcpBrowseCwd,
        SettingsMcpViewConfig,
        SettingsMcpViewTools,
        SettingsApprovalStrict,
        SettingsApprovalStandard,
        SettingsApprovalFull,
        SettingsApprovalCustom,
        SettingsToolNew,
        SettingsToolDelete,
        SettingsToolSave,
        SettingsToolPreview,
        SettingsPersonaPlanToolsPick,
        SettingsPersonaToolsPick,
        SettingsPersonaSkillsPick,
        SettingsPersonaMcpPick,
        SettingsNewSchedule,
        SettingsScheduleDelete,
        SettingsScheduleSave,
        SettingsScheduleRun,
        SettingsScheduleTools,
        SettingsScheduleJson,
        SettingsNewSshHost,
        SettingsDeleteSshHost,
        SettingsBrowseSshKey,
        SettingsTestSshHost,
        SettingsTrustSshHost,
        SettingsForgetSshHost,
        SettingsFetchModels,
        SettingsFetchModelList,
        SettingsUseModel,
        SettingsVisionAuto,
        SettingsVisionOff,
        SettingsVisionOn,
        SettingsNewProvider,
        SettingsDeleteProvider,
        Compact,
        UndoEdit,
        SshMode,
        SshTerminal,
        SshRun,
        SshStop,
        SshClear,
        SftpRefresh,
        SftpUp,
        SftpFollow,
        SftpUpload,
        SftpDownload,
        SftpDelete,
        SftpMkdir,
        SftpRename,
        RemoteTabTerminal,
        RemoteTabFiles,
        RemoteTabExecution,
        RemoteConsoleClear,
        RemoteConsoleFollow,
        RemoteConsoleScrollbar,
        RemoteBack,
        RemoteForward,
        RemoteFullscreen,
        RemoteClose,
        RemoteDetails,
        RemoteMore,
        TerminalHost,
        TerminalFullscreen,
        TerminalClose,
        MemoryEdit,
        SettingsOverlay,
        ApprovalAllow,
        ApprovalSession,
        ApprovalDeny,
        ApprovalOverlay,
        CloseCancel,
        CloseTray,
        CloseExit,
        Remember,
        Overlay,
    };

    struct ModelCandidate {
        std::string id;
        std::string name;
        int64_t contextWindow = 0;
        int64_t maxOutputTokens = 0;
        int supportsReasoning = -1;
        int supportsVision = -1;
        bool checked = false;
    };

    struct FocusItem {
        Hit hit = Hit::None;
        int session = -1;
        HWND native = nullptr;
    };


    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
    void onCreate();
    void onDestroy();
    void onPaint();
    void onSize(int width, int height);
    void onDpiChanged(WPARAM wParam, LPARAM lParam);
    void onMouseMove(POINT point);
    void onLeftDown(POINT point);
    void onLeftUp(POINT point);
    void onTrayEvent(WPARAM wParam, LPARAM lParam);
    void onChatEvent(LPARAM lParam);
    void onCompactDone(LPARAM lParam);
    void onScheduleDue(LPARAM lParam);
    void onScheduleDone(LPARAM lParam);
    void onModelsFetched(LPARAM lParam);
    void onMcpLoaded(LPARAM lParam);
    void onMcpTestDone(LPARAM lParam);
    void onSubagentUpdate(LPARAM lParam);
    void onJobDone(LPARAM lParam);
    void startMcpReload();
    void testMcpServer();
    void loadSubagentSettingsEditor();
    bool saveSubagentSettingsEditor();
    void enableRecommendedSubagents();
    void reloadSubagentSettings();
    void loadSubagentVisualSettings();
    void refreshSubagentProfileList();
    void selectSubagentProfile(int index);
    void loadSubagentProfileEditor();
    void saveSubagentProfileDraft();
    bool saveSubagentVisualSettings();
    void toggleSubagentJsonView();
    void pickSubagentProfileTools();
    void onApprovalRequest(LPARAM lParam);
    void respondApproval(app::ApprovalDecision decision);
    void paintApproval();
    void paintImageViewer();

    void createControls();
    void destroyControls();
    void releaseAppIcons();
    void recreateFonts();
    void applyEditFonts();
    void layoutControls();
    void updateChildVisibility();

    void layout();
    void paint(const RECT& dirty);
    void paintTopbar();
    void paintSidebar();
    void paintCenter();
    void paintCenterBackground();
    void paintComposer();
    void paintTranscript();
    void paintInspector();
    void paintJobsPanel(int contentTop, int contentLeft, int contentRight);
    void paintMemoryPanel(int contentTop, int contentLeft, int contentRight);
    void paintSchedulePanel(int contentTop, int contentLeft, int contentRight);
    void paintTodoPanel(int contentTop, int contentLeft, int contentRight);
    void paintSubagentPanel(int contentTop, int contentLeft, int contentRight);
    void paintActivityPanel(int contentTop, int contentLeft, int contentRight);
    void addActivity(const std::wstring& title, const std::wstring& detail, int kind);
    void activateSshConnection(const std::string& hostId, int action);
    void disconnectSshConnection(const std::string& hostId);
    static uint64_t imageKey(const std::string& dataUrl);
    static void ensureImageKeys(domain::Message& message);
    void ensurePendingImageKeys();
    const std::vector<uint8_t>& imageBytes(uint64_t key, const std::string& dataUrl);
    void paintClosePrompt();
    void paintSettings();
    void paintToast();
    int paintMessage(const domain::Message& message, int top, int width, bool streaming,                     int messageIndex = -1);
    int paintCompactCard(const domain::Message& message, int top, int width, int messageIndex);
    int measureMarkdownHeight(const std::wstring& text, int width);
    int paintMarkdown(const std::wstring& text, int top, int left, int width, bool streaming);
    void ensureMarkdownImage(const std::string& url);
    void onMarkdownImage(LPARAM lParam);
    struct MarkdownTableLayout {
        std::vector<int> widths;
        std::vector<int> heights;
        int height = 0;
    };
    struct MarkdownEntry;
    MarkdownTableLayout layoutMarkdownTable(const markdown::Block& block, int width);
    int measureMarkdownBlock(const markdown::Block& block, int width);
    void refreshMarkdownEntry(MarkdownEntry& entry, int width);
    int paintToolCard(const std::vector<domain::ToolCall>& calls, const std::wstring& key,
                      int top, int left, int width);
    const MarkdownHit* markdownHitAt(POINT point) const;
    void executeMarkdownHit(const MarkdownHit& hit);
    void copyTextToClipboard(const std::wstring& text);
    void openExternalLink(const std::wstring& url);
    const ThinkingHit* thinkingHitAt(POINT point) const;
    void toggleThinking(size_t index, bool streaming);
    const ToolHit* toolCallHitAt(POINT point) const;
    void toggleToolCall(const std::wstring& key);
    const CompactHit* compactHitAt(POINT point) const;
    void executeCompactHit(const CompactHit& hit);
    void addSelectable(const std::wstring& text, const RECT& rect, int sizePx, bool mono,
                       int weight);
    bool blockAtPoint(POINT point, int& block, int& offset);
    void startSelection(POINT point);
    void updateSelection(POINT point);
    void clearSelection();
    bool hasSelection() const;
    std::wstring selectedText() const;
    void paintSelection();
    void copySelection();

    void drawTextIn(const std::wstring& text, int sizePx, bool mono, const RECT& box,
                    D2D1_COLOR_F color, HAlign align = HAlign::Left,
                    VAlign valign = VAlign::Top, bool wrap = false, int weight = 400);
    void drawButton(const RECT& box, const std::wstring& label, int kind, bool enabled,
                    bool hot);

    int S(int value) const;
    RECT R(int left, int top, int right, int bottom) const;
    static RECT inset(const RECT& r, int delta);
    static bool inRect(const RECT& r, POINT p);
    static RECT unite(const RECT& a, const RECT& b);
    static bool empty(const RECT& r);

    Hit hitTest(POINT point) const;
    RECT hitRect(Hit hit) const;
    void invalidateHit(Hit hit);
    void activate(Hit hit);
    void toggleMaximize();
    void updateCursor(POINT point);

    std::vector<FocusItem> focusItems() const;
    void setFocusItem(const FocusItem& item);
    void moveFocus(bool backward, HWND from = nullptr);
    void activateFocused();
    void invalidateFocus();
    void paintFocusRing();
    void applyTheme();
    void applyThemeById(const std::string& id);
    bool themeIsDark() const;

    int sessionIndexAt(POINT point) const;
    int workspaceIndexAt(POINT point) const;
    int personaIndexAt(POINT point) const;
    std::wstring sidebarSearchText() const;
    std::string workspaceCollapseKey(const std::string& personaId,
                                     const std::string& workspaceId) const;
    void persistCollapsedWorkspaces();
    void persistCollapsedPersonas();
    void updateSidebarScrollbar();
    void dragSidebarScrollbar(POINT point);
    domain::Persona* activePersona();
    const domain::Persona* activePersona() const;
    const std::vector<domain::Workspace>& activeWorkspaces() const;
    std::string activeWorkspacePath() const;
    void switchPersona(int index);
    void showPersonaRowMenu(int index);
    void duplicatePersonaAt(int index);
    void exportPersonaAt(int index);
    void importPersonaFromFile();
    void restoreActivePersonaSession();
    bool personaBusy(const std::string& personaId) const;
    void refreshPersonaCombo();
    void loadPersonaEditor();
    void selectPersonaFromCombo(int index);
    void savePersonaFromDialog();
    void createPersonaFromMenu();
    void deleteActivePersona();
    void resetDefaultPersona();
    void pickPersonaCapability(int kind);
    void pickPersonaColor();
    void loadMcpServers();
    void refreshMcpList();
    void loadMcpEditor();
    void storeMcpEditor();
    void selectMcpServer(int index);
    void createMcpServer();
    void deleteMcpServer();
    void saveMcpSettingsFromDialog();
    void refreshMcpTools();
    void refreshMcpToolDetail();
    void loadPluginTools();
    void refreshPluginEditor();
    void savePluginTool();
    void createPluginTool();
    void deletePluginTool();
    void previewPluginJson();
    void refreshPersonaView();
    void showWorkspaceRowMenu(int index);
    void removeWorkspaceAt(int index);
    void ensureSessionPulseTimer();
    void stopSessionPulseTimerIfIdle();
    RECT pendingImageRect(size_t index) const;
    RECT pendingImageCloseRect(size_t index) const;
    int pendingImageRemoveAt(POINT point) const;
    SessionRuntime* runtimeFor(const std::string& id);
    SessionRuntime* activeRuntime();
    SessionRuntime& ensureRuntime(const domain::Session& meta);
    void createRuntimeServices(SessionRuntime& runtime);
    void saveActiveViewToRuntime();
    void activateRuntime(SessionRuntime& runtime);
    void updateRuntimeContext(SessionRuntime& runtime);
    void appendActiveMessage(const domain::Message& message);
    void refreshRuntimeMessageTokens(SessionRuntime& runtime);
    void applyCompaction(SessionRuntime& runtime, const std::string& trigger);
    void persistRuntimeMessage(SessionRuntime& runtime, const domain::Message& message);
    void persistSessionState(const domain::Session& meta);
    void updateRuntimeTitle(SessionRuntime& runtime, const domain::Message& message);
    bool anyRuntimeBusy() const;
    RECT sessionRowRect(int index) const;
    void reloadSessions(int activeIndex = -1);
    void startNewChat();
    void showModelMenu();
    void activateModel(int providerIndex, const std::string& modelId);
    void switchWorkspace(const std::string& path);
    void addWorkspace(const std::wstring& path);
    void addRemoteWorkspaceDialog();
    int activeProviderIndex() const;
    void refreshProviderCombo();
    void populateProviderFields();
    void reloadModelCandidates();
    void refreshModelList();
    void selectModelCandidate(int index, bool checked);
    void loadModelCandidate(int index);
    void noteModelListScroll();
    void applyModelCandidateFields();
    int64_t defaultModelContext(const std::string& modelId) const;
    int64_t defaultModelMaxOutput(const std::string& modelId) const;
    int defaultModelReasoning(const std::string& modelId) const;
    int defaultModelVision(const std::string& modelId) const;
    void refreshContextFieldFromModel();
    void modelColumnRects(const RECT& row, RECT& check, RECT& name, RECT& context,
                          RECT& max, RECT& reasoning, RECT& vision) const;
    void positionModelCellEditors();
    void showModelReasoningMenu(int index, POINT screen);
    void showModelVisionMenu(int index, POINT screen);
    void storeModelCandidatesToActiveProvider();
    void saveModelSettingsFromDialog();
    void applyProviderModelOverrides();
    bool focusFormFieldAt(POINT point);
    void loadSshManager();
    void syncSshKeyboardCaches();
    int activeSshHostIndex() const;
    void refreshSshHostCombo();
    void loadSshHost();
    void storeSshHostDraft();
    void createSshHost();
    void deleteSshHost();
    void saveSshSettingsFromDialog();
    void testSshHost();
    void trustSshHost();
    void forgetSshHost();
    std::string sshSecretName(const std::string& id, const char* kind) const;
    agent::SshHostConfig sshConfigAt(int index) const;
    agent::SshHostConfig sshConfigFromForm() const;
    std::vector<std::string> sshJumpHostIdsFromText(const std::string& text) const;
    void applySshAuthSelection(domain::SshHost& host) const;
    int ensureSshHostFromForm();
    void loadSftpList(bool notify = true);
void toggleSftpHidden();
    void followTerminalDirectory();
    void onSshCwd(LPARAM lParam);
    void uploadSftpFile();
    void downloadSftpFile();
    void uploadSftpDirectory();
    void downloadSftpDirectory();
    void syncSftpUpload();
    void syncSftpDownload();
    void startSftpRecursive(bool upload, bool skipUnchanged,
                            const std::string& localFolder,
                            const std::string& remoteFolder,
                            const std::string& action);
    void deleteSftpEntry();
    void newSftpFolder();
    void renameSftpEntry();
    void openSftpEntry(int index);
    void onSftpList(LPARAM lParam);
    void onSftpAction(LPARAM lParam);
    std::string sftpCurrentPath() const;
    std::string sftpSelectedName() const;
    std::vector<std::string> sftpSelectedNames() const;
    void runSshCommand();
    void sendSshShellInput();
    void toggleSshMode();
    D2D1_SIZE_F terminalCellSize();
    D2D1_SIZE_F terminalCellCache_;
    int terminalCellDpi_ = 0;
    bool terminalCellValid_ = false;
    bool terminalVisible() const;
    bool terminalInputActive() const;
    void activateSshTab();
    void openRemoteWorkspace(RemoteTab tab);
    void closeRemoteWorkspace();
    void collapseRemoteWorkspace();
    void setRemoteTab(RemoteTab tab);
    void syncRemoteWorkspaceToSession();
    void toggleRemoteFullscreen();
    void showPortForwardMenu();
    void createPortForward();
    void openPortForward(int localPort);
    void layoutRemoteWorkspace();
    void paintRemoteWorkspace();
    void paintRemoteHeader();
    void paintRemoteFiles();
    void paintRemoteConsole();
    void paintRemoteDetails();
    void paintRemoteTransferBar();
    void ensureRemoteConsole();
    void feedRemoteConsole(SessionRuntime& runtime, const std::string& bytes);
    void updateRemoteConsoleScroll(POINT point);
    void appendRemoteToolStarted(SessionRuntime& runtime, const app::ChatEvent& event);
    void appendRemoteToolOutput(SessionRuntime& runtime, const app::ChatEvent& event);
    void appendRemoteToolProgress(SessionRuntime& runtime, const app::ChatEvent& event);
    void appendRemoteToolResult(SessionRuntime& runtime, const app::ChatEvent& event);
    int sftpRowAt(POINT point) const;
    RECT sftpRowRect(int index) const;
    void selectSftpRow(int index, bool toggle, bool range);
    void openSftpRow(int index);
    void ensureSftpSelectionVisible();
    void showSftpContextMenu(POINT point);
    void showSftpMoreMenu(POINT point);
    std::vector<agent::SftpEntry> sftpSelectedEntries() const;
    void openTerminal(const std::string& hostId = {});
    void closeTerminal();
    void toggleTerminalFullscreen();
    void showTerminalHostMenu();
    void updateTerminalHostMenuLayout();
    int terminalHostMenuIndexAt(POINT point) const;
    void closeTerminalHostMenu();
    void switchTerminalHost(const std::string& hostId);
    void focusTerminal();
    void blurTerminal();
    void paintTerminal(bool chrome = true);
    void resizeTerminal(int width, int height);
    void sendTerminalInput(const std::string& bytes);
    void terminalCellAt(POINT point, int& column, int& row) const;
    void updateTerminalSelection(POINT point, bool start);
    std::wstring terminalSelectedText() const;
    void copyTerminalSelection();
    void scrollTerminal(int lines);
    void stopSshCommand();
    void clearSshOutput();
    void appendSshOutput(const std::wstring& text);
    void appendShellChunk(const std::string& chunk);
    void appendShellText(const std::string& bytes);
    void onSshOutput(LPARAM lParam);
    void onSshDone(LPARAM lParam);
    void onSshTest(LPARAM lParam);
    void onPortForwardStarted(LPARAM lParam);
    void sshHistory(bool backward);
    void storeActiveProviderDraft();
    void switchProvider(int index);
    void createProvider();
    void deleteProvider();
    std::string providerSecretName(const std::string& id) const;
    std::string deriveProviderName(const std::string& baseUrl) const;
    std::wstring providerDisplayName() const;
    void syncWorkspaceList();
    std::wstring workspaceDisplayName(const std::string& path) const;
    std::string activeWorkspaceId() const;
    void openSession(int index);
    void showSessionMenu(int index);
    void compactSessionAt(int index);
    void refreshUndoAvailability();
    void undoLastEdit();
    void exportSession(int index, bool markdown);
    void sendCurrent();
    void stopCurrent();
    std::wstring composerText() const;

    void openSettings();
    void closeSettings();
    void saveSettingsFromDialog();
    void saveCurrentSettingsTab();
    void saveToolSettingsFromDialog();
    void saveMemorySettingsFromDialog();
    void saveScheduleSettingsFromDialog();
    void createScheduleTask();
    void refreshScheduleList();
    void refreshScheduleEditor();
    void storeScheduleEditor();
    bool saveScheduleEditor();
    void deleteSelectedScheduleTask();
    void runSelectedScheduleTask();
    void pickScheduleTools();
    void selectScheduleTask(const std::string& id);
    bool saveScheduleTasks(const std::vector<storage::ScheduleTask>& tasks,
                           std::string& error);
    void editScheduleTask(const std::string& id);
    void toggleScheduleTask(const std::string& id);
    void deleteScheduleTask(const std::string& id);
    void removeSchedulesForPersona(const std::string& personaId);
    void removeSchedulesForWorkspace(const std::string& personaId,
                                     const std::string& workspaceId);
    void fetchModels(bool forModelList = false);
    void refreshLogView();
    void refreshToolList();
    int toolIndexForListRow(int row) const;
    int listRowForToolIndex(int index) const;
    void refreshSkillDetail();
    void refreshToolDetail();
    void applyToolSettings();
    domain::ApprovalMode activeApprovalMode() const;
    bool effectiveToolApproval(bool toolNeedsApproval) const;
    void setApprovalModeDraft(domain::ApprovalMode mode);
    void commitApprovalMode(domain::ApprovalMode mode);
    void showApprovalMenu();
    void showChatModeMenu();
    void setChatMode(domain::ChatMode mode);
    void startPlanExecution();
    void clearTodos();
    void openScratchDirectory();
    void toggleTodoItem(int index);
    void createSubagentResearch();
    void cancelSelectedSubagent();
    void clearSubagents();
    void selectSubagent(const std::string& id);
    void toggleToolEnabled(int index);
    void toggleToolApproval(int index);
    void toggleToolPackEnabled(const std::string& pack);
    void setToolPackApproval(const std::string& pack, bool needsApproval);
    void refreshToolGroupStates();
    void toggleToolView();
    void setSettingsTab(int tab);
    agent::PluginLoadReport loadToolPlugins();
    void reloadSkills();
    std::wstring toolsConfigPath() const;
    void loadConnectionState();
    domain::Connection currentConnection() const;
    std::wstring modelDisplayName() const;
    void updateContextUsage();
    void reloadMemory();

    void showToast(const std::wstring& text);
    void toggleSidebar();
    void toggleInspector();
    void beginPanelResize(int panel, POINT point);
    void updatePanelResize(POINT point);
    void endPanelResize();
    void savePanelState();
    void requestClose();
    void minimizeToTray();
    void restoreFromTray();
    void exitApp();
    void saveWindowState();

    static LRESULT CALLBACK EditSubclassProc(HWND hwnd, UINT message, WPARAM wParam,
                                             LPARAM lParam, UINT_PTR id, DWORD_PTR ref);

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON appIcon_ = nullptr;
    HICON appIconSmall_ = nullptr;
    bool appIconOwned_ = false;
    bool appIconSmallOwned_ = false;
    ui::Renderer renderer_;
    ui::Theme theme_;
    platform::TrayIcon tray_;
    platform::WinHttpTransportFactory transportFactory_;
    agent::SshManager ssh_;
    std::unique_ptr<app::ScheduleService> scheduleService_;
    std::unique_ptr<app::SubagentManager> subagents_;
    domain::SubagentConfig subagentDraft_;
    domain::PersonaToolPolicy personaToolDraft_;
    int subagentProfileIndex_ = 0;
    bool subagentJsonView_ = false;
    agent::SkillCatalog skills_;
    agent::MemoryStore memory_;
    storage::SecretStore secrets_;
    std::unique_ptr<application::AppController> controller_;
    agent::ComputerGateway* computer_ = nullptr;
    app::PersistenceWorker persistence_;
    storage::AppSettings settings_;
    std::string defaultWorkspacePath_;
    domain::Session session_;
    ui::SessionRegistry sessionRegistry_;
    std::vector<domain::Session> sessionList_;
    std::string apiKey_;
    std::vector<domain::Message> messages_;
    int64_t messageTokens_ = 0;
    std::vector<std::string> pendingImages_;
    std::vector<std::vector<uint8_t>> pendingImageBytes_;
    std::vector<uint64_t> pendingImageKeys_;
    int hotImageRemove_ = -1;
    int settingsSkillIndex_ = 0;
    std::unordered_map<size_t, std::vector<uint8_t>> imageBytesCache_;
    std::deque<size_t> imageBytesLru_;
    std::vector<MarkdownHit> markdownHits_;
    std::vector<ThinkingHit> thinkingHits_;
    std::vector<ToolHit> toolHits_;
    std::vector<CompactHit> compactHits_;
    std::unordered_set<size_t> compactExpanded_;
    std::vector<SelectableBlock> selectableBlocks_;
    SelectionPos selectionAnchor_;
    SelectionPos selectionFocus_;
    bool selecting_ = false;
    std::unordered_set<std::wstring> expandedToolCalls_;
    std::unordered_map<std::string, const domain::Message*> toolResults_;
    std::unordered_set<std::string> consumedToolResults_;
    std::vector<bool> thinkingExpanded_;
    struct MarkdownEntry {
        int width = 0;
        int dpi = 0;
        std::vector<markdown::Block> blocks;
        std::vector<int> heights;
        std::vector<size_t> signatures;
        std::vector<MarkdownTableLayout> tables;
    };
    struct MarkdownImage {
        int state = 0;
        std::string dataUrl;
        std::vector<uint8_t> bytes;
        uint64_t key = 0;
        int width = 0;
        int height = 0;
        std::string error;
    };
    std::unordered_map<std::string, MarkdownImage> markdownImages_;
    std::deque<std::string> markdownImageLru_;
    std::unordered_set<std::string> markdownImagePending_;
    std::unordered_map<size_t, MarkdownEntry> markdownCache_;
    std::unordered_map<size_t, std::vector<RichRun>> codeHighlightCache_;
    MarkdownEntry streamingMarkdown_;
    std::wstring streamingMarkdownSource_;
    struct MessageMetric {
        size_t key = 0;
        int height = 0;
        bool valid = false;
    };
    std::vector<MessageMetric> messageMetrics_;
    int metricsGeneration_ = 0;

    HWND edBase_ = nullptr;
    HWND edModel_ = nullptr;
    HWND listModels_ = nullptr;
    HWND edModelContext_ = nullptr;
    HWND edModelMaxOutput_ = nullptr;
    HWND comboProvider_ = nullptr;
    HWND edProviderName_ = nullptr;
    HWND comboFormat_ = nullptr;
    HWND comboReasoning_ = nullptr;
    HWND comboModelReasoning_ = nullptr;
    HWND edContext_ = nullptr;
    HWND edKey_ = nullptr;
    HWND edTools_ = nullptr;
    HWND edToolList_ = nullptr;
    HWND edSubagentJson_ = nullptr;
    HWND listSubagentProfiles_ = nullptr;
    HWND chkSubagentEnabled_ = nullptr;
    HWND chkSubagentTool_ = nullptr;
    HWND chkSubagentAuto_ = nullptr;
    HWND chkSubagentHttp_ = nullptr;
    HWND chkSubagentSsh_ = nullptr;
    HWND chkSubagentApprove_ = nullptr;
    HWND chkSubagentWait_ = nullptr;
    HWND chkSubagentPersist_ = nullptr;
    HWND chkSubagentProfileEnabled_ = nullptr;
    HWND chkSubagentProfileAuto_ = nullptr;
    HWND chkSubagentProfileMenu_ = nullptr;
    HWND edSubagentMaxConcurrent_ = nullptr;
    HWND edSubagentQueue_ = nullptr;
    HWND edSubagentTimeout_ = nullptr;
    HWND edSubagentMaxSteps_ = nullptr;
    HWND edSubagentMaxFanout_ = nullptr;
    HWND comboSubagentContext_ = nullptr;
    HWND edSubagentProfileName_ = nullptr;
    HWND edSubagentProfileModel_ = nullptr;
    HWND edSubagentProfileTimeout_ = nullptr;
    HWND edSubagentProfileSteps_ = nullptr;
    HWND edSubagentProfilePrompt_ = nullptr;
    HWND listTools_ = nullptr;
    HWND comboPersona_ = nullptr;
    HWND edPersonaName_ = nullptr;
    HWND edPersonaTagline_ = nullptr;
    HWND edPersonaAvatar_ = nullptr;
    HWND edPersonaColor_ = nullptr;
    HWND edPersonaGreeting_ = nullptr;
    HWND edPersonaPlanTools_ = nullptr;
    HWND chkPersonaStream_ = nullptr;
    HWND chkPersonaSubagents_ = nullptr;
    HWND edPersonaTools_ = nullptr;
    HWND edPersonaSkills_ = nullptr;
    HWND edPersonaMcp_ = nullptr;
    HWND edPersonaPrompt_ = nullptr;
    HWND edPersonaRules_ = nullptr;
    HWND edMemory_ = nullptr;
    HWND edSchedule_ = nullptr;
    HWND listSchedules_ = nullptr;
    HWND edScheduleTitle_ = nullptr;
    HWND edSchedulePrompt_ = nullptr;
    HWND comboScheduleType_ = nullptr;
    HWND edScheduleWhen_ = nullptr;
    HWND edScheduleTools_ = nullptr;
    HWND comboScheduleApproval_ = nullptr;
    HWND edLog_ = nullptr;
    HWND comboSshHost_ = nullptr;
    HWND edSshName_ = nullptr;
    HWND edSshHost_ = nullptr;
    HWND edSshPort_ = nullptr;
    HWND edSshUser_ = nullptr;
    HWND comboSSHAuth_ = nullptr;
    HWND edSshPassword_ = nullptr;
    HWND edSshKeyPath_ = nullptr;
    HWND edSshPassphrase_ = nullptr;
    HWND edSshJump_ = nullptr;
    HWND chkSshAgent_ = nullptr;
    HWND chkSshRemember_ = nullptr;
    HWND comboSshStrict_ = nullptr;
    HWND comboSshPanelHost_ = nullptr;
    HWND edSshOutput_ = nullptr;
    HWND comboSftpHost_ = nullptr;
    HWND edSftpPath_ = nullptr;
    HWND listSftp_ = nullptr;
    HWND edSshCommand_ = nullptr;
    HWND edComposer_ = nullptr;
    HWND edSidebarSearch_ = nullptr;
    HWND listMcp_ = nullptr;
    HWND comboMcpEnabled_ = nullptr;
    HWND edMcpName_ = nullptr;
    HWND edMcpCommand_ = nullptr;
    HWND edMcpArgs_ = nullptr;
    HWND edMcpEnv_ = nullptr;
    HWND edMcpCwd_ = nullptr;
    HWND comboMcpTransport_ = nullptr;
    HWND edMcpUrl_ = nullptr;
    HWND edMcpHeaders_ = nullptr;
    HWND listMcpTools_ = nullptr;
    HWND edMcpToolDetail_ = nullptr;
    HWND comboPluginMode_ = nullptr;
    HWND edPluginName_ = nullptr;
    HWND edPluginDescription_ = nullptr;
    HWND edPluginExec_ = nullptr;
    HWND edPluginCommand_ = nullptr;
    HWND edPluginTimeout_ = nullptr;
    HWND edPluginWorkingDir_ = nullptr;
    HWND edPluginParams_ = nullptr;
    HWND edToolPreview_ = nullptr;
    HFONT editFont_ = nullptr;
    HFONT monoFont_ = nullptr;
    HBRUSH editBrush_ = nullptr;
    HBRUSH surfaceBrush_ = nullptr;
    HBRUSH listBrush_ = nullptr;

    int dpi_ = 96;
    bool suppressSizeLayout_ = false;
    Hit hot_ = Hit::None;
    POINT mousePoint_{};
    Hit down_ = Hit::None;
    Hit activeTab_ = Hit::Tab0;
    Hit focusHit_ = Hit::None;
    int focusSession_ = -1;
    bool highContrast_ = false;
    bool squareButtons_ = false;
    bool closePrompt_ = false;
    bool closeRemember_ = false;
    bool trayHidden_ = false;
    bool trackingMouse_ = false;
    bool trackingNonClient_ = false;
    bool settingsOpen_ = false;
    bool streaming_ = false;
    bool turnActive_ = false;
    bool mcpLoading_ = false;
    bool mcpTestPending_ = false;
    bool mcpToolsView_ = false;
    int mcpToolIndex_ = 0;
    std::wstring mcpToolsSourceLabel_;
    std::vector<agent::McpToolInfo> mcpVisibleTools_;
    std::unordered_map<std::string, std::vector<agent::McpToolInfo>> mcpTestTools_;
    bool providerUpdating_ = false;
    bool sshTestPending_ = false;
    bool personaComboUpdating_ = false;
    bool personaDirty_ = false;
    bool mcpComboUpdating_ = false;
    int mcpIndex_ = -1;
    bool pluginToolUpdating_ = false;
    int pluginToolIndex_ = -1;
    bool sshShellMode_ = false;
    bool sshShellActive_ = false;
    bool terminalOpen_ = false;
    bool terminalFullscreen_ = false;
    bool terminalFocused_ = false;
    bool terminalHostMenuOpen_ = false;
    int terminalHostMenuHot_ = -1;
    Hit terminalPreviousTab_ = Hit::Tab0;
    bool terminalSelecting_ = false;
    bool terminalHasSelection_ = false;
    int terminalSelStartCol_ = 0;
    int terminalSelStartRow_ = 0;
    int terminalSelEndCol_ = 0;
    int terminalSelEndRow_ = 0;
    std::unique_ptr<TerminalBuffer> terminal_;
    std::vector<agent::Tool> toolList_;
    std::vector<int> toolRowToolIndex_;
    std::vector<std::wstring> toolRowLabels_;
    std::vector<std::string> toolRowGroupPacks_;
    std::vector<int> toolRowGroupStates_;
    std::vector<storage::McpServerConfig> mcpServers_;
    std::vector<storage::PluginToolConfig> pluginTools_;
    std::vector<storage::ScheduleTask> scheduleTasks_;
    std::vector<std::string> scheduleRowTaskIds_;
    std::string scheduleSelectedId_;
    bool scheduleJsonView_ = false;
    bool toolJsonView_ = false;
    bool sftpBusy_ = false;
    int sftpProgress_ = -1;
    std::string sftpAction_;
    std::vector<agent::SftpEntry> sftpEntries_;
    bool remoteWorkspaceOpen_ = false;
    bool remoteFullscreen_ = false;
    RemoteTab remoteTab_ = RemoteTab::Terminal;
    Hit remotePreviousTab_ = Hit::Tab0;
    std::unordered_set<int> sftpSelection_;
    int sftpAnchorRow_ = -1;
    int sftpHoverRow_ = -1;
    int sftpScrollY_ = 0;
    bool sftpDetailsVisible_ = true;
    int sidebarWidthDip_ = 272;
    int inspectorWidthDip_ = 320;
    bool sidebarCollapsed_ = false;
    bool inspectorCollapsed_ = false;
    int draggingPanel_ = 0;
    int dragStartX_ = 0;
    int dragStartWidthPx_ = 0;
    bool sftpResizeSnapshot_ = false;
    int sftpResizeTopIndex_ = 0;
    std::string sftpPath_ = std::string();
    bool sshComboUpdating_ = false;
    std::string sshPanelHostId_;
    std::string sshTestFingerprint_;
    std::string sshTestHostId_;
    bool modelCandidatesLoaded_ = false;
    bool modelUpdating_ = false;
    int modelEditIndex_ = -1;
    std::string modelCandidatesProvider_;
    std::vector<ModelCandidate> modelCandidates_;
    std::wstring sshOutputText_;
    std::string sshShellUtf8_;
    int sshShellAnsiState_ = 0;
    std::unordered_map<HWND, std::wstring> editCues_;
    std::unordered_map<std::string, std::vector<std::wstring>> sshHistory_;
    size_t sshHistoryPos_ = 0;
    std::thread sshWorker_;
    std::thread sftpWorker_;
    std::thread terminalWorker_;
    std::thread cwdWorker_;
    std::atomic<bool> cwdProbeRunning_{false};
    std::atomic<bool> cwdProbeCancel_{false};
    std::atomic<bool> sshCancel_{false};
    std::atomic<bool> sshRunning_{false};
    bool compacting_ = false;
    bool stickToBottom_ = true;
    std::string streamingContent_;
    std::string streamingThinking_;
    bool streamingThinkingExpanded_ = false;
    std::string lastError_;
    int64_t totalTokens_ = 0;
    int64_t lastPromptTokens_ = 0;
    int64_t lastCompletionTokens_ = 0;
    int64_t lastCachedTokens_ = 0;
    int64_t contextTokens_ = 0;
    int64_t contextWindow_ = 0;
    int contextPercent_ = 0;
    int scrollY_ = 0;
    int maxScroll_ = 0;
    std::vector<RECT> personaRows_;
    std::vector<WorkspaceRowInfo> workspaceRows_;
    std::vector<RECT> sidebarSessionRects_;
    std::unordered_set<std::string> collapsedWorkspaces_;
    std::unordered_set<std::string> collapsedPersonas_;
    RECT btnAddWorkspace_{};
    int sidebarScrollY_ = 0;
    int sidebarMaxScroll_ = 0;
    bool sidebarScrollbarDragging_ = false;
    int sidebarScrollbarDragOffset_ = 0;
    RECT sidebarScrollbar_{};
    RECT sidebarScrollbarThumb_{};
    bool personaDragging_ = false;
    bool workspaceDragging_ = false;
    int personaDragStartY_ = 0;
    int workspaceDragStartY_ = 0;
    std::string recentWorkspaceActivation_;
    ULONGLONG recentWorkspaceActivationAt_ = 0;
    int hoverPersona_ = -1;
    int downPersona_ = -1;
    int downWorkspace_ = -1;
    int hoverSession_ = -1;
    int downSession_ = -1;
    int activeSession_ = -1;
    std::wstring toast_;
    UINT_PTR toastTimer_ = 0;
    UINT_PTR streamTimer_ = 0;
    UINT_PTR jobsTimer_ = 0;
    UINT_PTR sessionPulseTimer_ = 0;
    UINT_PTR modelListTimer_ = 0;
    UINT_PTR composerLayoutTimer_ = 0;
    int modelListTopIndex_ = -1;
    int modelCellEditRow_ = -1;
    ULONGLONG modelListScrollAt_ = 0;
    int sessionPulsePhase_ = 0;
    std::vector<std::pair<RECT, std::string>> jobStopRects_;
    std::vector<std::pair<RECT, std::string>> remoteJobStopRects_;
    std::vector<std::pair<RECT, std::string>> scheduleCardRects_;
    std::vector<ScheduleActionHit> scheduleActions_;
    std::vector<ActivityItem> activity_;
    std::vector<SshConnectionHit> sshConnectionHits_;
    std::vector<ImageHit> imageHits_;
    bool imageViewerOpen_ = false;
    std::string viewerImage_;
    uint64_t viewerImageKey_ = 0;

    RECT client_{};
    RECT topbar_{};
    RECT sidebar_{};
    RECT center_{};
    RECT inspector_{};
    RECT sidebarSplitter_{};
    RECT inspectorSplitter_{};
    RECT sidebarToggle_{};
    RECT inspectorToggle_{};

    RECT centerCard_{};
    RECT transcript_{};
    RECT composerField_{};
    RECT btnNewChat_{};
    RECT sidebarSearch_{};
    RECT btnSettings_{};
    RECT btnWindowMin_{};
    RECT btnWindowMax_{};
    RECT btnWindowClose_{};
    RECT connectCard_{};
    RECT btnImage_{};
    RECT imageStrip_{};
    RECT btnSend_{};
    RECT btnComposerMode_{};
    RECT btnComposerApproval_{};
    RECT btnCompact_{};
    RECT btnUndo_{};
    bool undoAvailable_ = false;
    RECT contextInfo_{};
    RECT contextBar_{};
    RECT btnMemoryEdit_{};
    RECT todoList_{};
    RECT todoStart_{};
    RECT todoClear_{};
    RECT todoOpenTemp_{};
    struct TodoRowHit {
        RECT rect{};
        int index = -1;
    };
    std::vector<TodoRowHit> todoRowHits_;
    RECT subagentList_{};
    RECT subagentNew_{};
    RECT subagentCancel_{};
    RECT subagentClear_{};
    struct SubagentRowHit {
        RECT rect{};
        std::string id;
    };
    std::vector<SubagentRowHit> subagentRowHits_;
    std::string subagentSelectedId_;
    RECT tabs_[10]{};
    RECT settingsCard_{};
    RECT settingsProvider_{};
    RECT settingsProviderName_{};
    RECT settingsNewProvider_{};
    RECT settingsDeleteProvider_{};
    RECT settingsBase_{};
    RECT settingsModel_{};
    RECT settingsFetchModels_{};
    RECT settingsFormat_{};
    RECT settingsReasoning_{};
    RECT settingsContext_{};
    RECT settingsKey_{};
    RECT settingsTabConnection_{};
    RECT settingsTabTools_{};
    RECT settingsTabMemory_{};
    RECT settingsTabSchedule_{};
    RECT settingsTabLog_{};
    RECT settingsTabSsh_{};
    RECT settingsTabSkills_{};
    RECT settingsTabPersona_{};
    RECT settingsTabAppearance_{};
    RECT settingsTabSubagent_{};
    RECT settingsTabComputer_{};
    RECT settingsComputerEnable_{};
    RECT settingsComputerAuto_{};
    RECT settingsComputerVisionAuto_{};
    RECT settingsComputerVisionMain_{};
    RECT settingsComputerVisionSubagent_{};
    RECT settingsComputerWidth960_{};
    RECT settingsComputerWidth1280_{};
    RECT settingsComputerWidth1600_{};
    RECT settingsComputerWidth1920_{};
    RECT settingsComputerSteps25_{};
    RECT settingsComputerSteps50_{};
    RECT settingsComputerSteps100_{};
    RECT settingsComputerUi_{};
    RECT settingsComputerSelf_{};
    RECT settingsComputerHint_{};
    RECT settingsTabMcp_{};
    RECT settingsSubagentEditor_{};
    RECT settingsSubagentHint_{};
    RECT settingsSubagentSave_{};
    RECT settingsSubagentEnable_{};
    RECT settingsSubagentReload_{};
    RECT settingsSubagentProfiles_{};
    RECT settingsSubagentProfileName_{};
    RECT settingsSubagentProfileModel_{};
    RECT settingsSubagentProfileTimeout_{};
    RECT settingsSubagentProfileSteps_{};
    RECT settingsSubagentProfilePrompt_{};
    RECT settingsSubagentMaxConcurrent_{};
    RECT settingsSubagentQueue_{};
    RECT settingsSubagentTimeout_{};
    RECT settingsSubagentMaxSteps_{};
    RECT settingsSubagentMaxFanout_{};
    RECT settingsSubagentContext_{};
    RECT settingsSubagentProfileNew_{};
    RECT settingsSubagentProfileDelete_{};
    RECT settingsSubagentProfileTools_{};
    RECT settingsSubagentJsonToggle_{};
    RECT settingsSubagentCheckEnabled_{};
    RECT settingsSubagentCheckTool_{};
    RECT settingsSubagentCheckAuto_{};
    RECT settingsSubagentCheckHttp_{};
    RECT settingsSubagentCheckSsh_{};
    RECT settingsSubagentCheckApprove_{};
    RECT settingsSubagentCheckWait_{};
    RECT settingsSubagentCheckPersist_{};
    RECT settingsSubagentProfileCheckEnabled_{};
    RECT settingsSubagentProfileCheckAuto_{};
    RECT settingsSubagentProfileCheckMenu_{};
    std::vector<RECT> settingsThemeCards_;
    RECT settingsMcpList_{};
    RECT settingsMcpHint_{};
    RECT settingsMcpName_{};
    RECT settingsMcpCommand_{};
    RECT settingsMcpArgs_{};
    RECT settingsMcpEnv_{};
    RECT settingsMcpCwd_{};
    RECT settingsMcpCwdBrowse_{};
    RECT settingsMcpTransport_{};
    RECT settingsMcpUrl_{};
    RECT settingsMcpHeaders_{};
    RECT settingsToolNew_{};
    RECT settingsToolDelete_{};
    RECT settingsToolSave_{};
    RECT settingsPluginName_{};
    RECT settingsPluginDescription_{};
    RECT settingsPluginMode_{};
    RECT settingsPluginTimeout_{};
    RECT settingsPluginExec_{};
    RECT settingsPluginCommand_{};
    RECT settingsPluginWorkingDir_{};
    RECT settingsPluginParams_{};
    RECT settingsToolPreview_{};
    RECT settingsMcpEnabled_{};
    RECT settingsMcpNew_{};
    RECT settingsMcpDelete_{};
    RECT settingsMcpTest_{};
    RECT settingsMcpReload_{};
    RECT settingsMcpViewConfig_{};
    RECT settingsMcpViewTools_{};
    RECT settingsMcpToolList_{};
    RECT settingsMcpToolDetail_{};
    RECT settingsPersonaCombo_{};
    RECT settingsPersonaNew_{};
    RECT settingsPersonaDelete_{};
    RECT settingsPersonaReset_{};
    RECT settingsPersonaName_{};
    RECT settingsPersonaTagline_{};
    RECT settingsPersonaAvatar_{};
    RECT settingsPersonaColor_{};
    RECT settingsPersonaGreeting_{};
    RECT settingsPersonaBasicCard_{};
    RECT settingsPersonaCapabilityCard_{};
    RECT settingsPersonaPromptCard_{};
    RECT settingsPersonaPlanTools_{};
    RECT settingsPersonaStream_{};
    RECT settingsPersonaSubagents_{};
    RECT settingsPersonaTools_{};
    RECT settingsPersonaSkills_{};
    RECT settingsPersonaMcp_{};
    RECT settingsPersonaPlanToolsPick_{};
    RECT settingsPersonaToolsPick_{};
    RECT settingsPersonaSkillsPick_{};
    RECT settingsPersonaColorPick_{};
    RECT settingsPersonaMcpPick_{};
    RECT settingsPersonaPrompt_{};
    RECT settingsPersonaRules_{};
    RECT settingsSkillList_{};
    RECT settingsSkillDetail_{};
    RECT settingsSshHost_{};
    RECT settingsSshNew_{};
    RECT settingsSshDelete_{};
    RECT settingsSshName_{};
    RECT settingsSshHostField_{};
    RECT settingsSshPort_{};
    RECT settingsSshUser_{};
    RECT settingsSshAuth_{};
    RECT settingsSshPassword_{};
    RECT settingsSshKey_{};
    RECT settingsSshKeyBrowse_{};
    RECT settingsSshPassphrase_{};
    RECT settingsSshJump_{};
    RECT settingsSshAgent_{};
    RECT settingsSshRemember_{};
    RECT settingsSshStrict_{};
    RECT settingsSshTest_{};
    RECT settingsSshTrust_{};
    RECT settingsSshForget_{};
    RECT sshHost_{};
    RECT sshOutput_{};
    RECT sshCommand_{};
    RECT btnSshMode_{};
    RECT btnSshTerminal_{};
    RECT terminalPanel_{};
    RECT terminalHeader_{};
    RECT terminalHost_{};
    RECT terminalHostMenu_{};
    std::vector<std::pair<RECT, std::string>> terminalHostMenuItems_;
    RECT terminalFullscreenButton_{};
    RECT terminalScreen_{};
    RECT terminalClose_{};
    RECT remoteWorkspace_{};
    RECT remoteHeader_{};
    RECT remoteTerminalTab_{};
    RECT remoteFilesTab_{};
    RECT remoteExecutionTab_{};
    RECT remoteConsole_{};
    RECT remoteConsoleClear_{};
    RECT remoteConsoleFollow_{};
    RECT remoteConsoleScrollbar_{};
    RECT remoteConsoleThumb_{};
    bool remoteConsoleScrollDragging_ = false;
    int remoteConsoleScrollDragOffset_ = 0;
    RECT remoteBackButton_{};
    RECT remoteForwardButton_{};
    RECT remoteFullscreenButton_{};
    RECT remoteClose_{};
    RECT remoteDetails_{};
    RECT remoteTable_{};
    RECT remoteTableHeader_{};
    RECT remoteTransferBar_{};
    RECT sftpHost_{};
    RECT sftpPathField_{};
    RECT btnSftpRefresh_{};
    RECT btnSftpUp_{};
    RECT btnSftpFollow_{};
    RECT btnSftpUpload_{};
    RECT btnSftpDownload_{};
    RECT btnSftpDelete_{};
    RECT btnSftpMkdir_{};
    RECT btnSftpRename_{};
    RECT btnSftpMore_{};
    RECT sftpList_{};
    RECT sftpStatus_{};
    RECT btnSshRun_{};
    RECT btnSshStop_{};
    RECT btnSshClear_{};
    RECT settingsModelFetch_{};
    RECT settingsUseModel_{};
    int visionDraft_ = -1;
    RECT settingsModelList_{};
    RECT settingsModelListBody_{};
    RECT settingsModelContext_{};
    RECT settingsModelMaxOutput_{};
    RECT settingsModelReasoning_{};
    RECT settingsVisionLabel_{};
    RECT settingsVisionAuto_{};
    RECT settingsVisionOff_{};
    RECT settingsVisionOn_{};
    RECT settingsToolApprovalLabel_{};
    RECT settingsToolModeStrict_{};
    RECT settingsToolModeStandard_{};
    RECT settingsToolModeFull_{};
    RECT settingsToolModeCustom_{};
    RECT settingsTools_{};
    RECT settingsToolList_{};
    RECT settingsToolListBody_{};
    RECT settingsToolDetail_{};
    RECT settingsToolDetailBody_{};
    RECT settingsScheduleList_{};
    RECT settingsScheduleDetail_{};
    RECT settingsScheduleTitle_{};
    RECT settingsSchedulePrompt_{};
    RECT settingsScheduleType_{};
    RECT settingsScheduleWhen_{};
    RECT settingsScheduleTools_{};
    RECT settingsScheduleToolsPick_{};
    RECT settingsScheduleApproval_{};
    RECT settingsScheduleInfo_{};
    RECT settingsScheduleNew_{};
    RECT settingsScheduleDelete_{};
    RECT settingsScheduleSave_{};
    RECT settingsScheduleRun_{};
    RECT settingsScheduleJson_{};
    RECT settingsSample_{};
    RECT approvalCard_{};
    RECT approvalDetailBox_{};
    RECT approvalAllow_{};
    RECT approvalSession_{};
    RECT approvalDeny_{};
    bool approvalOpen_ = false;
    uint64_t approvalId_ = 0;
    std::wstring approvalTool_;
    std::wstring approvalDetail_;
    std::wstring approvalScopeLabel_;
    int settingsTab_ = 0;
    std::string settingsFormatDraft_;
    std::string settingsReasoningDraft_;
    std::string themeDraftId_;
    domain::ApprovalMode approvalModeDraft_ = domain::ApprovalMode::Standard;
    domain::ComputerUseSettings computerUseDraft_;
    RECT settingsSave_{};
    RECT settingsCancel_{};
    RECT settingsClose_{};
    RECT closeCard_{};
    RECT closeCancel_{};
    RECT closeTray_{};
    RECT closeExit_{};
    RECT closeCheck_{};
};

}  // namespace ui
