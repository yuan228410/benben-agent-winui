#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace agent {

struct ScreenRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct MonitorInfo {
    int index = 0;
    std::string device;
    bool primary = false;
    ScreenRect bounds;
    ScreenRect work;
    int dpi = 96;
};

struct WindowInfo {
    uint64_t id = 0;
    std::string title;
    std::string className;
    std::string processName;
    uint32_t processId = 0;
    ScreenRect bounds;
    bool visible = false;
    bool minimized = false;
    bool maximized = false;
    bool foreground = false;
};

struct CaptureRequest {
    std::string target = "all";
    int monitor = 0;
    uint64_t windowId = 0;
    ScreenRect region;
    int maxWidth = 1280;
    bool includeCursor = false;
};

struct CaptureResult {
    ScreenRect screen;
    int imageWidth = 0;
    int imageHeight = 0;
    double scale = 1.0;
    std::filesystem::path path;
};

struct UiNode {
    std::string name;
    std::string automationId;
    std::string controlType;
    ScreenRect bounds;
    bool enabled = false;
    bool offscreen = false;
    std::vector<UiNode> children;
};

class ComputerGateway {
public:
    virtual ~ComputerGateway() = default;

    virtual bool secureDesktopActive(std::string& error) = 0;
    virtual bool listMonitors(std::vector<MonitorInfo>& monitors,
                              std::string& error) = 0;
    virtual bool listWindows(std::vector<WindowInfo>& windows,
                             bool includeUntitled, bool includeOwnProcess,
                             std::string& error) = 0;
    virtual bool windowInfo(uint64_t id, WindowInfo& info, std::string& error) = 0;

    virtual bool focusWindow(uint64_t id, std::string& error) = 0;
    virtual bool moveWindow(uint64_t id, const ScreenRect& rect,
                            std::string& error) = 0;
    virtual bool setWindowState(uint64_t id, const std::string& state,
                                std::string& error) = 0;
    virtual bool closeWindow(uint64_t id, std::string& error) = 0;
    virtual bool launchApp(const std::string& path, const std::string& arguments,
                           const std::string& workingDirectory,
                           uint64_t& processId, std::string& error) = 0;

    virtual bool cursorPosition(int& x, int& y, std::string& error) = 0;
    virtual bool moveMouse(int x, int y, std::string& error) = 0;
    virtual bool clickMouse(int x, int y, const std::string& button, int count,
                            std::string& error) = 0;
    virtual bool scrollMouse(int x, int y, int amount, bool horizontal,
                             std::string& error) = 0;
    virtual bool dragMouse(int startX, int startY, int endX, int endY,
                           const std::string& button, int durationMs,
                           std::atomic<bool>* cancelled,
                           std::string& error) = 0;
    virtual bool holdMouse(const std::string& button, std::string& error) = 0;
    virtual bool releaseMouse(const std::string& button, std::string& error) = 0;

    virtual bool typeText(const std::string& text,
                          std::atomic<bool>* cancelled,
                          std::string& error) = 0;
    virtual bool pressKey(const std::string& key, std::string& error) = 0;
    virtual bool holdKey(const std::string& key, std::string& error) = 0;
    virtual bool releaseKey(const std::string& key, std::string& error) = 0;
    virtual void releaseAllInputs() = 0;

    virtual bool captureScreen(const CaptureRequest& request,
                               const std::filesystem::path& path,
                               CaptureResult& result, std::string& error) = 0;

    virtual bool uiElementTree(uint64_t windowId, int maxDepth, int maxNodes,
                               std::vector<UiNode>& roots,
                               std::string& error) = 0;
    virtual bool uiElementAction(uint64_t windowId, const std::string& name,
                                 const std::string& automationId,
                                 const std::string& controlType,
                                 const std::string& action,
                                 const std::string& value, std::string& result,
                                 std::string& error) = 0;
};

}  // namespace agent
