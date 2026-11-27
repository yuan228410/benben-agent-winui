#include "agent/computer_tools.hpp"
#include "agent/computer_gateway.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "agent/image_input.hpp"
#include "agent/subagent_gateway.hpp"
#include "agent/tools.hpp"
#include "core/json.hpp"
#include "core/utf8.hpp"
#include "domain/subagent.hpp"

namespace agent {
namespace {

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

std::string lower(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

std::string truncate(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    std::string out = text.substr(0, limit);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) {
        out.pop_back();
    }
    out += "\n... (truncated)";
    return out;
}

uint64_t idArg(const core::Json& args, const char* key, uint64_t fallback = 0) {
    const core::Json* value = args.find(key);
    if (value == nullptr) return fallback;
    if (value->isNumber()) {
        return static_cast<uint64_t>(value->integer(static_cast<int64_t>(fallback)));
    }
    if (value->isString()) {
        const std::string text = value->string();
        if (text.empty()) return fallback;
        char* end = nullptr;
        const unsigned long long parsed = std::strtoull(text.c_str(), &end, 0);
        if (end != text.c_str() && *end == '\0') return static_cast<uint64_t>(parsed);
    }
    return fallback;
}

bool computerEnabled(const ToolContext& context, std::string& error) {
    if (!context.computerUse.enabled) {
        error = "Computer Use is disabled in settings";
        return false;
    }
    if (context.computer == nullptr) {
        error = "Computer Use is unavailable";
        return false;
    }
    if (context.computer->secureDesktopActive(error)) return false;
    return true;
}

std::filesystem::path screenshotPath(const ToolContext& context) {
    std::filesystem::path root = context.scratchRoot;
    if (root.empty()) {
        root = std::filesystem::path(context.workspace.root()) / L".benben-screenshots";
    }
    root /= L"computer";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    char stamp[32]{};
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
    const uint64_t tick = ::GetTickCount64();
    return root / (std::wstring(L"screenshot-") + core::toWide(stamp) + L"-" +
                   std::to_wstring(tick) + L".png");
}

std::string screenshotText(const CaptureResult& capture,
                           const std::string& path, bool attached,
                           const std::string& observation) {
    std::string text = "screenshot saved: " + path + "\n";
    text += "screen: x=" + std::to_string(capture.screen.x) +
            " y=" + std::to_string(capture.screen.y) +
            " width=" + std::to_string(capture.screen.width) +
            " height=" + std::to_string(capture.screen.height) + "\n";
    text += "image: width=" + std::to_string(capture.imageWidth) +
            " height=" + std::to_string(capture.imageHeight) +
            " scale=" + std::to_string(capture.scale) + "\n";
    text += "coordinates: use coordinate_space=image with x/y from this image and "
            "the screen_x/screen_y/screen_width/screen_height values above; "
            "or use coordinate_space=screen with absolute screen pixels.\n";
    if (attached) text += "screenshot attached to the next model turn.\n";
    if (!observation.empty()) {
        text += "\nvisual observation:\n" + truncate(observation, 16000);
    }
    return text;
}

bool captureAndObserve(const core::Json& args, ToolContext& context,
                       CaptureResult& capture, std::string& text,
                       std::vector<std::string>& images, std::string& error) {
    CaptureRequest request;
    request.target = lower(stringArg(args, "target", "all"));
    request.monitor = intArg(args, "monitor", 0);
    request.windowId = idArg(args, "window_id", 0);
    request.includeCursor = boolArg(args, "include_cursor", false);
    request.maxWidth = context.computerUse.screenshotWidth;
    if (request.maxWidth <= 0) request.maxWidth = 1280;
    if (args.find("width") != nullptr || args.find("height") != nullptr) {
        request.target = "region";
        request.region.x = intArg(args, "x", 0);
        request.region.y = intArg(args, "y", 0);
        request.region.width = intArg(args, "width", 0);
        request.region.height = intArg(args, "height", 0);
    }
    const std::filesystem::path path = screenshotPath(context);
    if (!context.computer->captureScreen(request, path, capture, error)) return false;
    text = screenshotText(capture, core::toUtf8(path.wstring()), false, {});
    if (context.includeComputerImages) {
        std::string dataUrl;
        if (!imageFileToDataUrl(path, dataUrl, error)) return false;
        images.push_back(std::move(dataUrl));
        text = screenshotText(capture, core::toUtf8(path.wstring()), true, {});
    } else if (context.useVisionSubagent && context.subagents != nullptr &&
               context.subagentParent != nullptr) {
        domain::ImageInspectRequest inspect;
        inspect.paths = {core::toUtf8(path.wstring())};
        inspect.question =
            "Read this desktop screenshot for computer use. Return a concise list of "
            "visible controls and text. For every actionable item include its center "
            "in screenshot image coordinates and its screen rectangle if visible. "
            "Focus on what the user can click or type into. Do not invent controls.";
        if (!context.scratchRoot.empty()) {
            inspect.scratchPath = core::toUtf8(context.scratchRoot.wstring());
        }
        std::string report;
        if (context.subagents->inspectImage(inspect, *context.subagentParent,
                                            &context.cancelled, report, error)) {
            text = screenshotText(capture, core::toUtf8(path.wstring()), false,
                                  report);
        } else {
            text += "\nvision observation unavailable: " + error + "\n";
            error.clear();
        }
    }
    return true;
}

bool resolvePoint(const core::Json& args, const char* xKey, const char* yKey,
                  int& x, int& y, std::string& error) {
    x = intArg(args, xKey, 0);
    y = intArg(args, yKey, 0);
    if (args.find(xKey) == nullptr || args.find(yKey) == nullptr) {
        error = std::string(xKey) + " and " + yKey + " are required";
        return false;
    }
    const std::string space = lower(stringArg(args, "coordinate_space", "screen"));
    if (space == "image") {
        const int imageWidth = intArg(args, "image_width", 0);
        const int imageHeight = intArg(args, "image_height", 0);
        const int screenX = intArg(args, "screen_x", 0);
        const int screenY = intArg(args, "screen_y", 0);
        const int screenWidth = intArg(args, "screen_width", imageWidth);
        const int screenHeight = intArg(args, "screen_height", imageHeight);
        if (imageWidth <= 0 || imageHeight <= 0 || screenWidth <= 0 ||
            screenHeight <= 0) {
            error = "image coordinates require image_width, image_height, "
                    "screen_x, screen_y, screen_width and screen_height";
            return false;
        }
        x = screenX + static_cast<int>(
                          static_cast<long long>(x) * screenWidth / imageWidth);
        y = screenY + static_cast<int>(
                          static_cast<long long>(y) * screenHeight / imageHeight);
    } else if (!space.empty() && space != "screen") {
        error = "coordinate_space must be image or screen";
        return false;
    }
    return true;
}

core::Json windowToJson(const WindowInfo& info) {
    core::Json item = core::Json::makeObject();
    item.set("id", core::Json(std::to_string(info.id)));
    item.set("title", core::Json(info.title));
    item.set("class", core::Json(info.className));
    item.set("process", core::Json(info.processName));
    item.set("pid", core::Json(static_cast<int64_t>(info.processId)));
    core::Json bounds = core::Json::makeObject();
    bounds.set("x", core::Json(info.bounds.x));
    bounds.set("y", core::Json(info.bounds.y));
    bounds.set("width", core::Json(info.bounds.width));
    bounds.set("height", core::Json(info.bounds.height));
    item.set("bounds", std::move(bounds));
    item.set("minimized", core::Json(info.minimized));
    item.set("maximized", core::Json(info.maximized));
    item.set("foreground", core::Json(info.foreground));
    return item;
}

core::Json uiNodeToJson(const UiNode& node) {
    core::Json item = core::Json::makeObject();
    item.set("name", core::Json(node.name));
    item.set("automation_id", core::Json(node.automationId));
    item.set("type", core::Json(node.controlType));
    core::Json bounds = core::Json::makeObject();
    bounds.set("x", core::Json(node.bounds.x));
    bounds.set("y", core::Json(node.bounds.y));
    bounds.set("width", core::Json(node.bounds.width));
    bounds.set("height", core::Json(node.bounds.height));
    item.set("bounds", std::move(bounds));
    item.set("enabled", core::Json(node.enabled));
    item.set("offscreen", core::Json(node.offscreen));
    core::Json children = core::Json::makeArray();
    for (const auto& child : node.children) {
        children.push(uiNodeToJson(child));
    }
    if (!children.array().empty()) item.set("children", std::move(children));
    return item;
}

std::string redactText(const std::string& text) {
    return "[" + std::to_string(text.size()) + " chars]";
}

void addComputerTool(ToolRegistry& registry, const std::string& name,
                     const std::string& description, const char* parameters,
                     Tool::Handler handler, Tool::DetailBuilder detail) {
    Tool tool{name, description, core::Json::parse(parameters), false,
              std::move(handler), std::move(detail), "builtin", "", "computer"};
    tool.category = "桌面控制";
    registry.add(std::move(tool));
}

}  // namespace

bool isComputerToolName(const char* name) {
    if (name == nullptr) return false;
    return std::string(name) == "computer" ||
           std::string(name) == "computer_window" ||
           std::string(name) == "computer_ui";
}

void registerComputerTools(ToolRegistry& registry) {
    addComputerTool(
        registry, "computer",
        "Control the Windows desktop with screenshots, mouse, keyboard and waits. "
        "Full-automatic when Computer Use is enabled. Use screenshot first, then "
        "operate from the latest coordinates. Requires Computer Use in settings.",
        R"({"type":"object","properties":{
            "action":{"type":"string","enum":["screenshot","observe","cursor","move","click","double_click","right_click","middle_click","mouse_down","mouse_up","drag","scroll","type","key","hold","release","wait"],"description":"Action to perform."},
            "target":{"type":"string","enum":["all","primary","monitor","window","region"],"description":"Screenshot target. Default all."},
            "monitor":{"type":"integer","description":"1-based monitor index for target=monitor."},
            "window_id":{"type":"string","description":"Window id for target=window."},
            "x":{"type":"integer","description":"X coordinate or region left."},
            "y":{"type":"integer","description":"Y coordinate or region top."},
            "width":{"type":"integer","description":"Region width."},
            "height":{"type":"integer","description":"Region height."},
            "end_x":{"type":"integer","description":"Drag end X."},
            "end_y":{"type":"integer","description":"Drag end Y."},
            "coordinate_space":{"type":"string","enum":["screen","image"],"description":"Coordinate space. Default screen."},
            "image_width":{"type":"integer","description":"Screenshot image width for image coordinates."},
            "image_height":{"type":"integer","description":"Screenshot image height for image coordinates."},
            "screen_x":{"type":"integer","description":"Screenshot screen origin X for image coordinates."},
            "screen_y":{"type":"integer","description":"Screenshot screen origin Y for image coordinates."},
            "screen_width":{"type":"integer","description":"Screenshot screen width for image coordinates."},
            "screen_height":{"type":"integer","description":"Screenshot screen height for image coordinates."},
            "button":{"type":"string","enum":["left","right","middle"],"description":"Mouse button. Default left."},
            "count":{"type":"integer","description":"Click count, 1-3. Default 1."},
            "amount":{"type":"integer","description":"Scroll notches, positive is up/left."},
            "horizontal":{"type":"boolean","description":"Scroll horizontally."},
            "text":{"type":"string","description":"Text to type."},
            "key":{"type":"string","description":"Key or combo, e.g. enter, ctrl+c, f5."},
            "duration_ms":{"type":"integer","description":"Drag duration in milliseconds."},
            "include_cursor":{"type":"boolean","description":"Draw the cursor into screenshots."}
        },"required":["action"]})",
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            std::string error;
            if (!computerEnabled(context, error)) return {false, "error: " + error};
            const std::string action = lower(stringArg(args, "action"));
            if (action.empty()) return {false, "error: action is required"};

            if (action == "screenshot" || action == "observe") {
                CaptureResult capture;
                std::string text;
                std::vector<std::string> images;
                if (!captureAndObserve(args, context, capture, text, images, error)) {
                    return {false, "error: " + error};
                }
                return {true, std::move(text), std::move(images)};
            }
            if (action == "cursor") {
                int x = 0;
                int y = 0;
                if (!context.computer->cursorPosition(x, y, error)) {
                    return {false, "error: " + error};
                }
                return {true, "cursor: x=" + std::to_string(x) +
                                  " y=" + std::to_string(y)};
            }
            if (action == "wait") {
                int milliseconds = intArg(args, "duration_ms", 500);
                milliseconds = std::clamp(milliseconds, 0, 30000);
                const auto deadline = std::chrono::steady_clock::now() +
                                      std::chrono::milliseconds(milliseconds);
                while (std::chrono::steady_clock::now() < deadline) {
                    if (context.cancelled.load()) {
                        context.computer->releaseAllInputs();
                        return {false, "error: cancelled"};
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                return {true, "waited " + std::to_string(milliseconds) + " ms"};
            }

            int x = 0;
            int y = 0;
            if (action == "type") {
                if (!context.computer->typeText(stringArg(args, "text"), &context.cancelled,
                                        error)) {
                    return {false, "error: " + error};
                }
                return {true, "typed " + redactText(stringArg(args, "text"))};
            }
            if (action == "key") {
                const std::string key = stringArg(args, "key");
                if (!context.computer->pressKey(key, error)) {
                    return {false, "error: " + error};
                }
                return {true, "pressed " + key};
            }
            if (action == "hold") {
                const std::string key = stringArg(args, "key");
                if (!context.computer->holdKey(key, error)) {
                    return {false, "error: " + error};
                }
                return {true, "holding " + key};
            }
            if (action == "release") {
                const std::string key = stringArg(args, "key");
                if (!context.computer->releaseKey(key, error)) {
                    return {false, "error: " + error};
                }
                return {true, "released " + key};
            }
            if (action == "mouse_down" || action == "mouse_up") {
                if (args.find("x") != nullptr && args.find("y") != nullptr) {
                    if (!resolvePoint(args, "x", "y", x, y, error)) {
                        return {false, "error: " + error};
                    }
                    if (!context.computer->moveMouse(x, y, error)) {
                        return {false, "error: " + error};
                    }
                }
                const std::string button = lower(stringArg(args, "button", "left"));
                const bool ok = action == "mouse_down"
                                    ? context.computer->holdMouse(button, error)
                                    : context.computer->releaseMouse(button, error);
                if (!ok) return {false, "error: " + error};
                return {true, action == "mouse_down" ? "mouse down" : "mouse up"};
            }
            if (!resolvePoint(args, "x", "y", x, y, error)) {
                return {false, "error: " + error};
            }
            if (action == "move") {
                if (!context.computer->moveMouse(x, y, error)) {
                    return {false, "error: " + error};
                }
                return {true, "moved to " + std::to_string(x) + "," +
                                  std::to_string(y)};
            }
            if (action == "click" || action == "double_click" ||
                action == "right_click" || action == "middle_click") {
                std::string button = lower(stringArg(args, "button", "left"));
                int count = std::clamp(
                    intArg(args, "count", action == "double_click" ? 2 : 1), 1, 3);
                if (action == "double_click") count = 2;
                if (action == "right_click") button = "right";
                if (action == "middle_click") button = "middle";
                if (!context.computer->clickMouse(x, y, button, count, error)) {
                    return {false, "error: " + error};
                }
                return {true, "clicked " + button + " at " + std::to_string(x) +
                                  "," + std::to_string(y)};
            }
            if (action == "scroll") {
                const int amount = intArg(args, "amount", 0);
                if (!context.computer->scrollMouse(x, y, amount,
                                           boolArg(args, "horizontal", false),
                                           error)) {
                    return {false, "error: " + error};
                }
                return {true, "scrolled " + std::to_string(amount)};
            }
            if (action == "drag") {
                int endX = 0;
                int endY = 0;
                if (!resolvePoint(args, "end_x", "end_y", endX, endY, error)) {
                    return {false, "error: " + error};
                }
                const std::string button = lower(stringArg(args, "button", "left"));
                if (!context.computer->dragMouse(x, y, endX, endY, button,
                                         intArg(args, "duration_ms", 500),
                                         &context.cancelled, error)) {
                    return {false, "error: " + error};
                }
                return {true, "dragged to " + std::to_string(endX) + "," +
                                  std::to_string(endY)};
            }
            return {false, "error: unknown computer action"};
        },
        [](const core::Json& args) {
            const std::string action = lower(stringArg(args, "action"));
            std::string text = "action: " + action;
            if (action == "type") {
                text += "\ntext: " + redactText(stringArg(args, "text"));
            } else if (action == "key" || action == "hold" || action == "release") {
                text += "\nkey: " + stringArg(args, "key");
            } else if (action == "screenshot" || action == "observe") {
                text += "\ntarget: " + stringArg(args, "target", "all");
            } else {
                text += "\nx: " + std::to_string(intArg(args, "x", 0)) +
                        "\ny: " + std::to_string(intArg(args, "y", 0));
            }
            return text;
        });

    addComputerTool(
        registry, "computer_window",
        "List, focus, move, resize, minimize, maximize, restore, close or launch "
        "Windows applications. Requires Computer Use in settings.",
        R"({"type":"object","properties":{
            "action":{"type":"string","enum":["list","monitors","info","focus","move","resize","state","close","launch"],"description":"Window action."},
            "window_id":{"type":"string","description":"Window id."},
            "state":{"type":"string","enum":["minimize","maximize","restore"],"description":"Window state."},
            "x":{"type":"integer"},"y":{"type":"integer"},
            "width":{"type":"integer"},"height":{"type":"integer"},
            "path":{"type":"string","description":"Application or file path for launch."},
            "arguments":{"type":"string","description":"Launch arguments."},
            "workdir":{"type":"string","description":"Launch working directory."},
            "include_untitled":{"type":"boolean","description":"Include windows without titles."},
            "include_self":{"type":"boolean","description":"Include Benben Agent's own windows."}
        },"required":["action"]})",
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            std::string error;
            if (!computerEnabled(context, error)) return {false, "error: " + error};
            const std::string action = lower(stringArg(args, "action"));
            if (action == "monitors") {
                std::vector<MonitorInfo> monitors;
                if (!context.computer->listMonitors(monitors, error)) {
                    return {false, "error: " + error};
                }
                core::Json result = core::Json::makeArray();
                for (const auto& monitor : monitors) {
                    core::Json item = core::Json::makeObject();
                    item.set("index", core::Json(monitor.index));
                    item.set("device", core::Json(monitor.device));
                    item.set("primary", core::Json(monitor.primary));
                    item.set("dpi", core::Json(monitor.dpi));
                    core::Json bounds = core::Json::makeObject();
                    bounds.set("x", core::Json(monitor.bounds.x));
                    bounds.set("y", core::Json(monitor.bounds.y));
                    bounds.set("width", core::Json(monitor.bounds.width));
                    bounds.set("height", core::Json(monitor.bounds.height));
                    item.set("bounds", std::move(bounds));
                    core::Json work = core::Json::makeObject();
                    work.set("x", core::Json(monitor.work.x));
                    work.set("y", core::Json(monitor.work.y));
                    work.set("width", core::Json(monitor.work.width));
                    work.set("height", core::Json(monitor.work.height));
                    item.set("work", std::move(work));
                    result.push(std::move(item));
                }
                return {true, result.dump(2)};
            }
            if (action == "list") {
                std::vector<WindowInfo> windows;
                if (!context.computer->listWindows(
                        windows, boolArg(args, "include_untitled", false),
                        context.computerUse.includeSelf ||
                            boolArg(args, "include_self", false),
                        error)) {
                    return {false, "error: " + error};
                }
                core::Json result = core::Json::makeArray();
                for (size_t i = 0; i < windows.size() && i < 200; ++i) {
                    result.push(windowToJson(windows[i]));
                }
                return {true, result.dump(2)};
            }
            const uint64_t windowId = idArg(args, "window_id", 0);
            if (action == "launch") {
                const std::string path = stringArg(args, "path");
                uint64_t pid = 0;
                if (!context.computer->launchApp(path, stringArg(args, "arguments"),
                                         stringArg(args, "workdir"), pid, error)) {
                    return {false, "error: " + error};
                }
                return {true, "launched " + path + " pid=" + std::to_string(pid)};
            }
            if (windowId == 0) {
                return {false, "error: window_id is required"};
            }
            if (action == "info") {
                WindowInfo info;
                if (!context.computer->windowInfo(windowId, info, error)) {
                    return {false, "error: " + error};
                }
                return {true, windowToJson(info).dump(2)};
            }
            if (action == "focus") {
                if (!context.computer->focusWindow(windowId, error)) {
                    return {false, "error: " + error};
                }
                return {true, "focused"};
            }
            if (action == "state") {
                if (!context.computer->setWindowState(windowId, lower(stringArg(args, "state")),
                                              error)) {
                    return {false, "error: " + error};
                }
                return {true, "state updated"};
            }
            if (action == "close") {
                if (!context.computer->closeWindow(windowId, error)) {
                    return {false, "error: " + error};
                }
                return {true, "close requested"};
            }
            if (action == "move" || action == "resize") {
                WindowInfo info;
                if (!context.computer->windowInfo(windowId, info, error)) {
                    return {false, "error: " + error};
                }
                ScreenRect rect = info.bounds;
                if (action == "move") {
                    rect.x = intArg(args, "x", rect.x);
                    rect.y = intArg(args, "y", rect.y);
                } else {
                    rect.width = intArg(args, "width", rect.width);
                    rect.height = intArg(args, "height", rect.height);
                }
                if (!context.computer->moveWindow(windowId, rect, error)) {
                    return {false, "error: " + error};
                }
                return {true, "window updated"};
            }
            return {false, "error: unknown window action"};
        },
        [](const core::Json& args) {
            return "action: " + lower(stringArg(args, "action")) +
                   "\nwindow_id: " + std::to_string(idArg(args, "window_id", 0));
        });

    addComputerTool(
        registry, "computer_ui",
        "Inspect and control native Windows accessibility elements with UI "
        "Automation. Prefer this over coordinates for standard controls. Requires "
        "Computer Use in settings.",
        R"({"type":"object","properties":{
            "action":{"type":"string","enum":["tree","invoke","set_value","get_value","toggle","select","expand","collapse","focus"],"description":"UI action."},
            "window_id":{"type":"string","description":"Target window id."},
            "name":{"type":"string","description":"Element name."},
            "automation_id":{"type":"string","description":"Element automation id."},
            "control_type":{"type":"string","description":"Element control type, e.g. Button, Edit."},
            "value":{"type":"string","description":"Value for set_value."},
            "max_depth":{"type":"integer","description":"Tree depth, 1-20. Default 6."},
            "max_nodes":{"type":"integer","description":"Tree node cap, 1-2000. Default 400."}
        },"required":["action","window_id"]})",
        [](const core::Json& args, ToolContext& context) -> ToolResult {
            std::string error;
            if (!computerEnabled(context, error)) return {false, "error: " + error};
            if (!context.computerUse.uiAutomation) {
                return {false, "error: UI Automation is disabled in settings"};
            }
            const uint64_t windowId = idArg(args, "window_id", 0);
            if (windowId == 0) return {false, "error: window_id is required"};
            const std::string action = lower(stringArg(args, "action"));
            if (action == "tree") {
                std::vector<UiNode> roots;
                if (!context.computer->uiElementTree(
                        windowId, intArg(args, "max_depth", 6),
                        intArg(args, "max_nodes", 400), roots, error)) {
                    return {false, "error: " + error};
                }
                core::Json result = core::Json::makeArray();
                for (const auto& root : roots) result.push(uiNodeToJson(root));
                return {true, result.dump(2)};
            }
            std::string value;
            if (!context.computer->uiElementAction(
                    windowId, stringArg(args, "name"),
                    stringArg(args, "automation_id"),
                    stringArg(args, "control_type"), action,
                    stringArg(args, "value"), value, error)) {
                return {false, "error: " + error};
            }
            return {true, value};
        },
        [](const core::Json& args) {
            return "action: " + lower(stringArg(args, "action")) +
                   "\nwindow_id: " + std::to_string(idArg(args, "window_id", 0)) +
                   "\nname: " + stringArg(args, "name") +
                   "\nautomation_id: " + stringArg(args, "automation_id");
        });
}

}  // namespace agent
