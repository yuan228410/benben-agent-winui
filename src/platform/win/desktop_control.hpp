#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "agent/computer_gateway.hpp"

namespace platform {

using ScreenRect = agent::ScreenRect;
using MonitorInfo = agent::MonitorInfo;
using WindowInfo = agent::WindowInfo;
using CaptureRequest = agent::CaptureRequest;
using CaptureResult = agent::CaptureResult;
using UiNode = agent::UiNode;

bool secureDesktopActive(std::string& error);
bool listMonitors(std::vector<MonitorInfo>& monitors, std::string& error);
bool listWindows(std::vector<WindowInfo>& windows, bool includeUntitled,
                 bool includeOwnProcess, std::string& error);
bool windowInfo(uint64_t id, WindowInfo& info, std::string& error);

bool focusWindow(uint64_t id, std::string& error);
bool moveWindow(uint64_t id, const ScreenRect& rect, std::string& error);
bool setWindowState(uint64_t id, const std::string& state, std::string& error);
bool closeWindow(uint64_t id, std::string& error);
bool launchApp(const std::string& path, const std::string& arguments,
               const std::string& workingDirectory, uint64_t& processId,
               std::string& error);

bool cursorPosition(int& x, int& y, std::string& error);
bool moveMouse(int x, int y, std::string& error);
bool clickMouse(int x, int y, const std::string& button, int count,
                std::string& error);
bool scrollMouse(int x, int y, int amount, bool horizontal,
                 std::string& error);
bool dragMouse(int startX, int startY, int endX, int endY,
               const std::string& button, int durationMs,
               std::atomic<bool>* cancelled, std::string& error);
bool holdMouse(const std::string& button, std::string& error);
bool releaseMouse(const std::string& button, std::string& error);

bool typeText(const std::string& text, std::atomic<bool>* cancelled,
              std::string& error);
bool pressKey(const std::string& key, std::string& error);
bool holdKey(const std::string& key, std::string& error);
bool releaseKey(const std::string& key, std::string& error);
void releaseAllInputs();

bool captureScreen(const CaptureRequest& request, const std::filesystem::path& path,
                   CaptureResult& result, std::string& error);

bool uiElementTree(uint64_t windowId, int maxDepth, int maxNodes,
                   std::vector<UiNode>& roots, std::string& error);
bool uiElementAction(uint64_t windowId, const std::string& name,
                     const std::string& automationId,
                     const std::string& controlType, const std::string& action,
                     const std::string& value, std::string& result,
                     std::string& error);

class WinComputerGateway final : public agent::ComputerGateway {
public:
    bool secureDesktopActive(std::string& error) override;
    bool listMonitors(std::vector<MonitorInfo>& monitors,
                      std::string& error) override;
    bool listWindows(std::vector<WindowInfo>& windows, bool includeUntitled,
                     bool includeOwnProcess, std::string& error) override;
    bool windowInfo(uint64_t id, WindowInfo& info, std::string& error) override;
    bool focusWindow(uint64_t id, std::string& error) override;
    bool moveWindow(uint64_t id, const ScreenRect& rect,
                    std::string& error) override;
    bool setWindowState(uint64_t id, const std::string& state,
                        std::string& error) override;
    bool closeWindow(uint64_t id, std::string& error) override;
    bool launchApp(const std::string& path, const std::string& arguments,
                   const std::string& workingDirectory, uint64_t& processId,
                   std::string& error) override;
    bool cursorPosition(int& x, int& y, std::string& error) override;
    bool moveMouse(int x, int y, std::string& error) override;
    bool clickMouse(int x, int y, const std::string& button, int count,
                    std::string& error) override;
    bool scrollMouse(int x, int y, int amount, bool horizontal,
                     std::string& error) override;
    bool dragMouse(int startX, int startY, int endX, int endY,
                   const std::string& button, int durationMs,
                   std::atomic<bool>* cancelled, std::string& error) override;
    bool holdMouse(const std::string& button, std::string& error) override;
    bool releaseMouse(const std::string& button, std::string& error) override;
    bool typeText(const std::string& text, std::atomic<bool>* cancelled,
                  std::string& error) override;
    bool pressKey(const std::string& key, std::string& error) override;
    bool holdKey(const std::string& key, std::string& error) override;
    bool releaseKey(const std::string& key, std::string& error) override;
    void releaseAllInputs() override;
    bool captureScreen(const CaptureRequest& request,
                       const std::filesystem::path& path, CaptureResult& result,
                       std::string& error) override;
    bool uiElementTree(uint64_t windowId, int maxDepth, int maxNodes,
                       std::vector<UiNode>& roots, std::string& error) override;
    bool uiElementAction(uint64_t windowId, const std::string& name,
                         const std::string& automationId,
                         const std::string& controlType,
                         const std::string& action, const std::string& value,
                         std::string& result, std::string& error) override;
};

}  // namespace platform
