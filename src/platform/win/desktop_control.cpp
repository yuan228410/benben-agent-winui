#include "platform/win/desktop_control.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <wincodec.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include "core/com_ptr.hpp"
#include "core/utf8.hpp"

namespace platform {
namespace {

constexpr int kWheelDelta = 120;
std::mutex g_inputMutex;
std::set<WORD> g_heldKeys;
std::set<std::string> g_heldMouse;

bool validWindow(HWND hwnd) {
    return hwnd != nullptr && ::IsWindow(hwnd) == TRUE;
}

HWND windowFromId(uint64_t id) {
    return reinterpret_cast<HWND>(static_cast<uintptr_t>(id));
}

ScreenRect virtualScreen() {
    ScreenRect rect;
    rect.x = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
    rect.y = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
    rect.width = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
    rect.height = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (rect.width <= 0) rect.width = ::GetSystemMetrics(SM_CXSCREEN);
    if (rect.height <= 0) rect.height = ::GetSystemMetrics(SM_CYSCREEN);
    return rect;
}

bool pointInside(const ScreenRect& rect, int x, int y) {
    return x >= rect.x && y >= rect.y && x < rect.x + rect.width &&
           y < rect.y + rect.height;
}

bool clientRect(HWND hwnd, RECT& rect) {
    RECT value{};
    if (::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &value,
                                sizeof(value)) == S_OK &&
        value.right > value.left && value.bottom > value.top) {
        rect = value;
        return true;
    }
    if (!::GetWindowRect(hwnd, &value)) return false;
    rect = value;
    return true;
}

ScreenRect rectFromWindow(HWND hwnd) {
    RECT rect{};
    if (!clientRect(hwnd, rect)) return {};
    ScreenRect out;
    out.x = rect.left;
    out.y = rect.top;
    out.width = std::max(0, static_cast<int>(rect.right - rect.left));
    out.height = std::max(0, static_cast<int>(rect.bottom - rect.top));
    return out;
}

std::string processNameForPid(DWORD pid) {
    if (pid == 0) return {};
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) return {};
    wchar_t buffer[1024]{};
    DWORD size = static_cast<DWORD>(std::size(buffer));
    std::string name;
    if (::QueryFullProcessImageNameW(process, 0, buffer, &size)) {
        name = core::toUtf8(std::wstring(buffer, size));
    }
    ::CloseHandle(process);
    return name;
}

bool getDpiForMonitor(HMONITOR monitor, int& dpi) {
    dpi = 96;
    HMODULE shcore = ::LoadLibraryW(L"shcore.dll");
    if (shcore == nullptr) return false;
    using Fn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    auto fn = reinterpret_cast<Fn>(::GetProcAddress(shcore, "GetDpiForMonitor"));
    bool ok = false;
    if (fn != nullptr) {
        UINT x = 0;
        UINT y = 0;
        if (SUCCEEDED(fn(monitor, 0, &x, &y)) && x > 0) {
            dpi = static_cast<int>(x);
            ok = true;
        }
    }
    ::FreeLibrary(shcore);
    return ok;
}

BOOL CALLBACK monitorCallback(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto* context = reinterpret_cast<std::pair<std::vector<MonitorInfo>*, int>*>(data);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!::GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) return TRUE;
    MonitorInfo entry;
    entry.index = ++context->second;
    entry.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    entry.device = core::toUtf8(std::wstring(info.szDevice));
    entry.bounds.x = info.rcMonitor.left;
    entry.bounds.y = info.rcMonitor.top;
    entry.bounds.width = info.rcMonitor.right - info.rcMonitor.left;
    entry.bounds.height = info.rcMonitor.bottom - info.rcMonitor.top;
    entry.work.x = info.rcWork.left;
    entry.work.y = info.rcWork.top;
    entry.work.width = info.rcWork.right - info.rcWork.left;
    entry.work.height = info.rcWork.bottom - info.rcWork.top;
    getDpiForMonitor(monitor, entry.dpi);
    context->first->push_back(std::move(entry));
    return TRUE;
}

BOOL CALLBACK windowCallback(HWND hwnd, LPARAM data) {
    struct Context {
        std::vector<WindowInfo>* windows;
        bool includeUntitled;
        DWORD ownPid;
    };
    auto* context = reinterpret_cast<Context*>(data);
    const DWORD pid = [&]() {
        DWORD value = 0;
        ::GetWindowThreadProcessId(hwnd, &value);
        return value;
    }();
    if (pid == context->ownPid) return TRUE;
    if (!::IsWindowVisible(hwnd)) return TRUE;
    const int length = ::GetWindowTextLengthW(hwnd);
    if (length <= 0 && !context->includeUntitled) return TRUE;
    std::wstring title(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(hwnd, title.data(), length + 1);
    title.resize(static_cast<size_t>(length));
    wchar_t className[256]{};
    ::GetClassNameW(hwnd, className, static_cast<int>(std::size(className)));
    WindowInfo info;
    info.id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
    info.title = core::toUtf8(title);
    info.className = core::toUtf8(std::wstring(className));
    info.processId = pid;
    info.processName = processNameForPid(pid);
    info.bounds = rectFromWindow(hwnd);
    info.visible = true;
    info.minimized = ::IsIconic(hwnd) == TRUE;
    info.maximized = ::IsZoomed(hwnd) == TRUE;
    info.foreground = ::GetForegroundWindow() == hwnd;
    context->windows->push_back(std::move(info));
    return TRUE;
}

bool targetRect(const CaptureRequest& request, ScreenRect& rect, std::string& error) {
    const ScreenRect virtualRect = virtualScreen();
    if (request.target == "region") {
        rect = request.region;
    } else if (request.target == "window") {
        if (request.windowId == 0) {
            error = "window_id is required";
            return false;
        }
        HWND hwnd = windowFromId(request.windowId);
        if (!validWindow(hwnd)) {
            error = "window not found";
            return false;
        }
        if (::IsIconic(hwnd)) {
            error = "window is minimized";
            return false;
        }
        rect = rectFromWindow(hwnd);
    } else {
        std::vector<MonitorInfo> monitors;
        if (!listMonitors(monitors, error)) return false;
        if (request.target == "primary") {
            auto found = std::find_if(monitors.begin(), monitors.end(),
                                      [](const MonitorInfo& item) { return item.primary; });
            if (found == monitors.end()) {
                error = "primary monitor not found";
                return false;
            }
            rect = found->bounds;
        } else if (request.target == "monitor") {
            const int index = request.monitor;
            auto found = std::find_if(monitors.begin(), monitors.end(),
                                      [index](const MonitorInfo& item) {
                                          return item.index == index;
                                      });
            if (found == monitors.end()) {
                error = "monitor not found";
                return false;
            }
            rect = found->bounds;
        } else {
            rect = virtualRect;
        }
    }
    if (rect.width <= 0 || rect.height <= 0) {
        error = "invalid screenshot region";
        return false;
    }
    const int left = std::max(rect.x, virtualRect.x);
    const int top = std::max(rect.y, virtualRect.y);
    const int right = std::min(rect.x + rect.width, virtualRect.x + virtualRect.width);
    const int bottom = std::min(rect.y + rect.height, virtualRect.y + virtualRect.height);
    if (right <= left || bottom <= top) {
        error = "screenshot region is outside the desktop";
        return false;
    }
    rect.x = left;
    rect.y = top;
    rect.width = right - left;
    rect.height = bottom - top;
    return true;
}

bool encodePng(const std::filesystem::path& path, int width, int height,
               const std::vector<unsigned char>& pixels, std::string& error) {
    const HRESULT init = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = SUCCEEDED(init);
    core::ComPtr<IWICImagingFactory> factory;
    ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                       __uuidof(IWICImagingFactory),
                       reinterpret_cast<void**>(factory.put()));
    core::ComPtr<IWICStream> stream;
    core::ComPtr<IWICBitmapEncoder> encoder;
    core::ComPtr<IWICBitmapFrameEncode> frame;
    bool ok = factory && SUCCEEDED(factory->CreateStream(stream.put())) &&
              SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                               encoder.put())) &&
              SUCCEEDED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache)) &&
              SUCCEEDED(encoder->CreateNewFrame(frame.put(), nullptr)) &&
              SUCCEEDED(frame->Initialize(nullptr)) &&
              SUCCEEDED(frame->SetSize(static_cast<UINT>(width),
                                       static_cast<UINT>(height)));
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (ok) ok = SUCCEEDED(frame->SetPixelFormat(&format));
    if (ok) {
        ok = SUCCEEDED(frame->WritePixels(
            static_cast<UINT>(height), static_cast<UINT>(width) * 4,
            static_cast<UINT>(pixels.size()), const_cast<BYTE*>(pixels.data())));
    }
    if (ok) ok = SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    if (!ok) error = "cannot encode PNG";
    frame.reset();
    encoder.reset();
    stream.reset();
    factory.reset();
    if (uninit) ::CoUninitialize();
    return ok;
}

int buttonFlags(const std::string& button, bool down) {
    if (button == "right") return down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    if (button == "middle") return down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    return down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
}

bool validButton(const std::string& button) {
    return button == "left" || button == "right" || button == "middle";
}

bool sendMouse(int flags) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = static_cast<DWORD>(flags);
    return ::SendInput(1, &input, sizeof(input)) == 1;
}

bool sendKey(WORD vk, bool down) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = vk;
    input.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    return ::SendInput(1, &input, sizeof(input)) == 1;
}

bool sendUnicode(wchar_t value, bool down) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wScan = value;
    input.ki.dwFlags = KEYEVENTF_UNICODE | (down ? 0 : KEYEVENTF_KEYUP);
    return ::SendInput(1, &input, sizeof(input)) == 1;
}

std::string lower(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

std::string trim(std::string value) {
    const size_t start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    const size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(start, end - start + 1);
}

bool modifierKey(const std::string& token, WORD& vk) {
    if (token == "ctrl" || token == "control") {
        vk = VK_CONTROL;
        return true;
    }
    if (token == "shift") {
        vk = VK_SHIFT;
        return true;
    }
    if (token == "alt" || token == "menu") {
        vk = VK_MENU;
        return true;
    }
    if (token == "win" || token == "windows" || token == "meta") {
        vk = VK_LWIN;
        return true;
    }
    return false;
}

bool namedKey(const std::string& token, WORD& vk) {
    static const std::pair<const char*, WORD> kKeys[] = {
        {"enter", VK_RETURN},       {"return", VK_RETURN},
        {"tab", VK_TAB},            {"escape", VK_ESCAPE},
        {"esc", VK_ESCAPE},         {"space", VK_SPACE},
        {"backspace", VK_BACK},     {"delete", VK_DELETE},
        {"del", VK_DELETE},         {"insert", VK_INSERT},
        {"home", VK_HOME},          {"end", VK_END},
        {"pageup", VK_PRIOR},       {"pagedown", VK_NEXT},
        {"up", VK_UP},              {"down", VK_DOWN},
        {"left", VK_LEFT},          {"right", VK_RIGHT},
        {"shift", VK_SHIFT},        {"ctrl", VK_CONTROL},
        {"control", VK_CONTROL},    {"alt", VK_MENU},
        {"win", VK_LWIN},           {"windows", VK_LWIN},
        {"capslock", VK_CAPITAL},   {"numlock", VK_NUMLOCK},
        {"scrolllock", VK_SCROLL},  {"printscreen", VK_SNAPSHOT},
        {"pause", VK_PAUSE},        {"apps", VK_APPS},
        {"multiply", VK_MULTIPLY},  {"add", VK_ADD},
        {"subtract", VK_SUBTRACT},  {"decimal", VK_DECIMAL},
        {"divide", VK_DIVIDE},      {"clear", VK_CLEAR},
    };
    for (const auto& [name, value] : kKeys) {
        if (token == name) {
            vk = value;
            return true;
        }
    }
    if (token.size() >= 2 && token[0] == 'f') {
        const int number = std::atoi(token.c_str() + 1);
        if (number >= 1 && number <= 24) {
            vk = static_cast<WORD>(VK_F1 + number - 1);
            return true;
        }
    }
    return false;
}

bool tokenToVk(const std::string& raw, WORD& vk, bool& shift) {
    const std::string token = lower(trim(raw));
    shift = false;
    if (token.empty()) return false;
    if (namedKey(token, vk)) return true;
    if (token.size() == 1) {
        const wchar_t wide = static_cast<wchar_t>(static_cast<unsigned char>(token[0]));
        const SHORT scan = ::VkKeyScanW(wide);
        if (scan == -1) return false;
        vk = static_cast<WORD>(scan & 0xFF);
        shift = (scan & 0x100) != 0;
        return true;
    }
    return false;
}

bool parseCombo(const std::string& text, std::vector<WORD>& modifiers, WORD& key,
                bool& needShift, std::string& error) {
    modifiers.clear();
    key = 0;
    needShift = false;
    std::vector<std::string> tokens;
    std::string current;
    for (const char c : text) {
        if (c == '+') {
            tokens.push_back(trim(current));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    tokens.push_back(trim(current));
    if (tokens.empty()) {
        error = "key is required";
        return false;
    }
    for (size_t i = 0; i < tokens.size(); ++i) {
        const std::string token = lower(tokens[i]);
        WORD modifier = 0;
        if (i + 1 < tokens.size() && modifierKey(token, modifier)) {
            modifiers.push_back(modifier);
            continue;
        }
        if (!tokenToVk(token, key, needShift)) {
            error = "unknown key: " + tokens[i];
            return false;
        }
    }
    if (key == 0) {
        error = "key is required";
        return false;
    }
    return true;
}

bool moveCursor(int x, int y, std::string& error) {
    const ScreenRect screen = virtualScreen();
    if (!pointInside(screen, x, y)) {
        error = "point is outside the virtual desktop";
        return false;
    }
    if (!::SetCursorPos(x, y)) {
        error = "cannot move cursor";
        return false;
    }
    return true;
}

void sleepMilliseconds(int milliseconds) {
    if (milliseconds <= 0) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

}  // namespace

bool secureDesktopActive(std::string& error) {
    error.clear();
    HDESK desktop = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (desktop == nullptr) {
        error = "cannot access the input desktop";
        return true;
    }
    wchar_t name[256]{};
    DWORD needed = 0;
    const bool read = ::GetUserObjectInformationW(
        desktop, UOI_NAME, name, sizeof(name), &needed) == TRUE;
    ::CloseDesktop(desktop);
    if (!read) {
        error = "cannot inspect the input desktop";
        return true;
    }
    if (lower(core::toUtf8(std::wstring(name))) != "default") {
        error = "secure desktop is active";
        return true;
    }
    return false;
}

bool listMonitors(std::vector<MonitorInfo>& monitors, std::string& error) {
    monitors.clear();
    int count = 0;
    std::pair<std::vector<MonitorInfo>*, int> context{&monitors, count};
    if (!::EnumDisplayMonitors(nullptr, nullptr, monitorCallback,
                               reinterpret_cast<LPARAM>(&context))) {
        error = "cannot enumerate monitors";
        return false;
    }
    return true;
}

bool listWindows(std::vector<WindowInfo>& windows, bool includeUntitled,
                 bool includeOwnProcess, std::string& error) {
    windows.clear();
    struct Context {
        std::vector<WindowInfo>* windows;
        bool includeUntitled;
        DWORD ownPid;
    } context{&windows, includeUntitled,
              includeOwnProcess ? 0 : ::GetCurrentProcessId()};
    if (!::EnumWindows(windowCallback, reinterpret_cast<LPARAM>(&context))) {
        error = "cannot enumerate windows";
        return false;
    }
    return true;
}

bool windowInfo(uint64_t id, WindowInfo& info, std::string& error) {
    HWND hwnd = windowFromId(id);
    if (!validWindow(hwnd)) {
        error = "window not found";
        return false;
    }
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    wchar_t title[1024]{};
    ::GetWindowTextW(hwnd, title, static_cast<int>(std::size(title)));
    wchar_t className[256]{};
    ::GetClassNameW(hwnd, className, static_cast<int>(std::size(className)));
    info = {};
    info.id = id;
    info.title = core::toUtf8(std::wstring(title));
    info.className = core::toUtf8(std::wstring(className));
    info.processId = pid;
    info.processName = processNameForPid(pid);
    info.bounds = rectFromWindow(hwnd);
    info.visible = ::IsWindowVisible(hwnd) == TRUE;
    info.minimized = ::IsIconic(hwnd) == TRUE;
    info.maximized = ::IsZoomed(hwnd) == TRUE;
    info.foreground = ::GetForegroundWindow() == hwnd;
    return true;
}

bool focusWindow(uint64_t id, std::string& error) {
    HWND hwnd = windowFromId(id);
    if (!validWindow(hwnd)) {
        error = "window not found";
        return false;
    }
    if (::IsIconic(hwnd)) ::ShowWindow(hwnd, SW_RESTORE);
    if (::SetForegroundWindow(hwnd)) return true;
    HWND foreground = ::GetForegroundWindow();
    const DWORD foregroundThread =
        foreground == nullptr ? 0 : ::GetWindowThreadProcessId(foreground, nullptr);
    const DWORD targetThread = ::GetWindowThreadProcessId(hwnd, nullptr);
    if (foregroundThread != 0 && targetThread != 0 &&
        foregroundThread != targetThread) {
        ::AttachThreadInput(foregroundThread, targetThread, TRUE);
    }
    ::BringWindowToTop(hwnd);
    const bool ok = ::SetForegroundWindow(hwnd) == TRUE;
    if (foregroundThread != 0 && targetThread != 0 &&
        foregroundThread != targetThread) {
        ::AttachThreadInput(foregroundThread, targetThread, FALSE);
    }
    if (!ok) error = "cannot focus window";
    return ok;
}

bool moveWindow(uint64_t id, const ScreenRect& rect, std::string& error) {
    HWND hwnd = windowFromId(id);
    if (!validWindow(hwnd)) {
        error = "window not found";
        return false;
    }
    if (!::SetWindowPos(hwnd, nullptr, rect.x, rect.y, rect.width, rect.height,
                        SWP_NOZORDER | SWP_NOACTIVATE)) {
        error = "cannot move window";
        return false;
    }
    return true;
}

bool setWindowState(uint64_t id, const std::string& state, std::string& error) {
    HWND hwnd = windowFromId(id);
    if (!validWindow(hwnd)) {
        error = "window not found";
        return false;
    }
    if (state == "minimize") {
        if (!::ShowWindow(hwnd, SW_MINIMIZE)) error = "cannot minimize window";
    } else if (state == "maximize") {
        if (!::ShowWindow(hwnd, SW_MAXIMIZE)) error = "cannot maximize window";
    } else if (state == "restore") {
        if (!::ShowWindow(hwnd, SW_RESTORE)) error = "cannot restore window";
    } else {
        error = "invalid window state";
        return false;
    }
    return error.empty();
}

bool closeWindow(uint64_t id, std::string& error) {
    HWND hwnd = windowFromId(id);
    if (!validWindow(hwnd)) {
        error = "window not found";
        return false;
    }
    if (!::PostMessageW(hwnd, WM_CLOSE, 0, 0)) {
        error = "cannot close window";
        return false;
    }
    return true;
}

bool launchApp(const std::string& path, const std::string& arguments,
               const std::string& workingDirectory, uint64_t& processId,
               std::string& error) {
    processId = 0;
    if (path.empty()) {
        error = "path is required";
        return false;
    }
    const std::wstring file = core::toWide(path);
    const std::wstring parameters = core::toWide(arguments);
    const std::wstring directory = core::toWide(workingDirectory);
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"open";
    info.lpFile = file.c_str();
    info.lpParameters = parameters.empty() ? nullptr : parameters.c_str();
    info.lpDirectory = directory.empty() ? nullptr : directory.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!::ShellExecuteExW(&info)) {
        error = "cannot launch application";
        return false;
    }
    if (info.hProcess != nullptr) {
        processId = ::GetProcessId(info.hProcess);
        ::CloseHandle(info.hProcess);
    }
    return true;
}

bool cursorPosition(int& x, int& y, std::string& error) {
    POINT point{};
    if (!::GetCursorPos(&point)) {
        error = "cannot read cursor position";
        return false;
    }
    x = point.x;
    y = point.y;
    return true;
}

bool moveMouse(int x, int y, std::string& error) {
    return moveCursor(x, y, error);
}

bool clickMouse(int x, int y, const std::string& button, int count,
                std::string& error) {
    if (!validButton(button)) {
        error = "invalid mouse button";
        return false;
    }
    if (!moveCursor(x, y, error)) return false;
    count = std::max(1, std::min(count, 3));
    sleepMilliseconds(25);
    for (int i = 0; i < count; ++i) {
        if (!sendMouse(buttonFlags(button, true)) ||
            !sendMouse(buttonFlags(button, false))) {
            error = "cannot send mouse click";
            return false;
        }
        if (i + 1 < count) sleepMilliseconds(35);
    }
    return true;
}

bool scrollMouse(int x, int y, int amount, bool horizontal, std::string& error) {
    if (!moveCursor(x, y, error)) return false;
    amount = std::clamp(amount, -50, 50);
    if (amount == 0) return true;
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(amount * kWheelDelta);
    if (::SendInput(1, &input, sizeof(input)) != 1) {
        error = "cannot scroll";
        return false;
    }
    return true;
}

bool dragMouse(int startX, int startY, int endX, int endY,
               const std::string& button, int durationMs,
               std::atomic<bool>* cancelled, std::string& error) {
    if (!validButton(button)) {
        error = "invalid mouse button";
        return false;
    }
    if (!moveCursor(startX, startY, error)) return false;
    sleepMilliseconds(25);
    if (!sendMouse(buttonFlags(button, true))) {
        error = "cannot start drag";
        return false;
    }
    const int duration = std::clamp(durationMs, 50, 5000);
    const int steps = std::max(6, duration / 25);
    for (int i = 1; i <= steps; ++i) {
        if (cancelled != nullptr && cancelled->load()) {
            sendMouse(buttonFlags(button, false));
            error = "cancelled";
            return false;
        }
        const double ratio = static_cast<double>(i) / steps;
        const int x = startX + static_cast<int>((endX - startX) * ratio);
        const int y = startY + static_cast<int>((endY - startY) * ratio);
        if (!::SetCursorPos(x, y)) {
            sendMouse(buttonFlags(button, false));
            error = "cannot move cursor during drag";
            return false;
        }
        sleepMilliseconds(duration / steps);
    }
    if (!sendMouse(buttonFlags(button, false))) {
        error = "cannot finish drag";
        return false;
    }
    return true;
}

bool holdMouse(const std::string& button, std::string& error) {
    if (!validButton(button)) {
        error = "invalid mouse button";
        return false;
    }
    std::lock_guard<std::mutex> lock(g_inputMutex);
    if (!sendMouse(buttonFlags(button, true))) {
        error = "cannot hold mouse button";
        return false;
    }
    g_heldMouse.insert(button);
    return true;
}

bool releaseMouse(const std::string& button, std::string& error) {
    if (!validButton(button)) {
        error = "invalid mouse button";
        return false;
    }
    std::lock_guard<std::mutex> lock(g_inputMutex);
    if (!sendMouse(buttonFlags(button, false))) {
        error = "cannot release mouse button";
        return false;
    }
    g_heldMouse.erase(button);
    return true;
}

bool typeText(const std::string& text, std::atomic<bool>* cancelled,
              std::string& error) {
    const std::wstring wide = core::toWide(text);
    int sent = 0;
    for (size_t i = 0; i < wide.size(); ++i) {
        const wchar_t value = wide[i];
        if (cancelled != nullptr && cancelled->load()) {
            releaseAllInputs();
            error = "cancelled";
            return false;
        }
        if (value == L'\r' || value == L'\n') {
            if (value == L'\r' && i + 1 < wide.size() && wide[i + 1] == L'\n') {
                ++i;
            }
            if (!sendKey(VK_RETURN, true) || !sendKey(VK_RETURN, false)) {
                error = "cannot type newline";
                return false;
            }
        } else if (value == L'\t') {
            if (!sendKey(VK_TAB, true) || !sendKey(VK_TAB, false)) {
                error = "cannot type tab";
                return false;
            }
        } else {
            if (!sendUnicode(value, true) || !sendUnicode(value, false)) {
                error = "cannot type text";
                return false;
            }
        }
        ++sent;
        if (sent % 32 == 0) sleepMilliseconds(2);
    }
    return true;
}

bool pressKey(const std::string& key, std::string& error) {
    std::vector<WORD> modifiers;
    WORD vk = 0;
    bool needShift = false;
    if (!parseCombo(key, modifiers, vk, needShift, error)) return false;
    std::lock_guard<std::mutex> lock(g_inputMutex);
    for (WORD modifier : modifiers) {
        if (modifier == VK_SHIFT || needShift) continue;
        if (!sendKey(modifier, true)) {
            error = "cannot press modifier";
            return false;
        }
    }
    if (needShift) sendKey(VK_SHIFT, true);
    const bool ok = sendKey(vk, true) && sendKey(vk, false);
    if (needShift) sendKey(VK_SHIFT, false);
    for (auto it = modifiers.rbegin(); it != modifiers.rend(); ++it) {
        if (*it == VK_SHIFT || needShift) continue;
        sendKey(*it, false);
    }
    if (!ok) error = "cannot press key";
    return ok;
}

bool holdKey(const std::string& key, std::string& error) {
    std::vector<WORD> modifiers;
    WORD vk = 0;
    bool needShift = false;
    if (!parseCombo(key, modifiers, vk, needShift, error)) return false;
    std::lock_guard<std::mutex> lock(g_inputMutex);
    for (WORD modifier : modifiers) {
        if (modifier == VK_SHIFT || needShift) continue;
        if (!sendKey(modifier, true)) {
            error = "cannot hold modifier";
            return false;
        }
        g_heldKeys.insert(modifier);
    }
    if (needShift) {
        sendKey(VK_SHIFT, true);
        g_heldKeys.insert(VK_SHIFT);
    }
    if (!sendKey(vk, true)) {
        error = "cannot hold key";
        return false;
    }
    g_heldKeys.insert(vk);
    return true;
}

bool releaseKey(const std::string& key, std::string& error) {
    std::vector<WORD> modifiers;
    WORD vk = 0;
    bool needShift = false;
    if (!parseCombo(key, modifiers, vk, needShift, error)) return false;
    std::lock_guard<std::mutex> lock(g_inputMutex);
    if (!sendKey(vk, false)) {
        error = "cannot release key";
        return false;
    }
    g_heldKeys.erase(vk);
    if (needShift) {
        sendKey(VK_SHIFT, false);
        g_heldKeys.erase(VK_SHIFT);
    }
    for (auto it = modifiers.rbegin(); it != modifiers.rend(); ++it) {
        sendKey(*it, false);
        g_heldKeys.erase(*it);
    }
    return true;
}

void releaseAllInputs() {
    std::lock_guard<std::mutex> lock(g_inputMutex);
    for (const WORD key : g_heldKeys) sendKey(key, false);
    g_heldKeys.clear();
    for (const auto& button : g_heldMouse) sendMouse(buttonFlags(button, false));
    g_heldMouse.clear();
}

bool captureScreen(const CaptureRequest& request, const std::filesystem::path& path,
                   CaptureResult& result, std::string& error) {
    result = {};
    ScreenRect rect;
    if (!targetRect(request, rect, error)) return false;
    const int maxWidth = std::clamp(request.maxWidth, 320, 4096);
    const double scale =
        rect.width > maxWidth ? static_cast<double>(maxWidth) / rect.width : 1.0;
    const int width = std::max(1, static_cast<int>(std::lround(rect.width * scale)));
    const int height = std::max(1, static_cast<int>(std::lround(rect.height * scale)));

    HDC screen = ::GetDC(nullptr);
    if (screen == nullptr) {
        error = "cannot access screen";
        return false;
    }
    HDC memory = ::CreateCompatibleDC(screen);
    HBITMAP bitmap = ::CreateCompatibleBitmap(screen, width, height);
    if (memory == nullptr || bitmap == nullptr) {
        if (memory != nullptr) ::DeleteDC(memory);
        if (bitmap != nullptr) ::DeleteObject(bitmap);
        ::ReleaseDC(nullptr, screen);
        error = "cannot create screenshot bitmap";
        return false;
    }
    HGDIOBJ previous = ::SelectObject(memory, bitmap);
    ::SetStretchBltMode(memory, HALFTONE);
    ::SetBrushOrgEx(memory, 0, 0, nullptr);
    const BOOL copied =
        ::StretchBlt(memory, 0, 0, width, height, screen, rect.x, rect.y, rect.width,
                     rect.height, SRCCOPY | CAPTUREBLT);
    if (!copied) {
        ::SelectObject(memory, previous);
        ::DeleteDC(memory);
        ::DeleteObject(bitmap);
        ::ReleaseDC(nullptr, screen);
        error = "cannot capture screen";
        return false;
    }
    if (request.includeCursor) {
        CURSORINFO cursor{};
        cursor.cbSize = sizeof(cursor);
        if (::GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING) != 0) {
            const int cursorX = static_cast<int>(
                std::lround((cursor.ptScreenPos.x - rect.x) * scale));
            const int cursorY = static_cast<int>(
                std::lround((cursor.ptScreenPos.y - rect.y) * scale));
            const int cursorWidth =
                std::max(1, static_cast<int>(std::lround(32 * scale)));
            const int cursorHeight =
                std::max(1, static_cast<int>(std::lround(32 * scale)));
            ::DrawIconEx(memory, cursorX, cursorY, cursor.hCursor, cursorWidth,
                         cursorHeight, 0, nullptr, DI_NORMAL);
        }
    }
    ::SelectObject(memory, previous);

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 4);
    const int lines = ::GetDIBits(memory, bitmap, 0, static_cast<UINT>(height),
                                  pixels.data(), &info, DIB_RGB_COLORS);
    ::DeleteDC(memory);
    ::DeleteObject(bitmap);
    ::ReleaseDC(nullptr, screen);
    if (lines == 0) {
        error = "cannot read screenshot pixels";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    if (!encodePng(path, width, height, pixels, error)) return false;
    result.screen = rect;
    result.imageWidth = width;
    result.imageHeight = height;
    result.scale = scale;
    result.path = path;
    return true;
}

bool WinComputerGateway::secureDesktopActive(std::string& error) {
    return ::platform::secureDesktopActive(error);
}

bool WinComputerGateway::listMonitors(std::vector<MonitorInfo>& monitors,
                                      std::string& error) {
    return ::platform::listMonitors(monitors, error);
}

bool WinComputerGateway::listWindows(std::vector<WindowInfo>& windows,
                                     bool includeUntitled,
                                     bool includeOwnProcess,
                                     std::string& error) {
    return ::platform::listWindows(windows, includeUntitled, includeOwnProcess,
                                   error);
}

bool WinComputerGateway::windowInfo(uint64_t id, WindowInfo& info,
                                    std::string& error) {
    return ::platform::windowInfo(id, info, error);
}

bool WinComputerGateway::focusWindow(uint64_t id, std::string& error) {
    return ::platform::focusWindow(id, error);
}

bool WinComputerGateway::moveWindow(uint64_t id, const ScreenRect& rect,
                                    std::string& error) {
    return ::platform::moveWindow(id, rect, error);
}

bool WinComputerGateway::setWindowState(uint64_t id, const std::string& state,
                                        std::string& error) {
    return ::platform::setWindowState(id, state, error);
}

bool WinComputerGateway::closeWindow(uint64_t id, std::string& error) {
    return ::platform::closeWindow(id, error);
}

bool WinComputerGateway::launchApp(const std::string& path,
                                   const std::string& arguments,
                                   const std::string& workingDirectory,
                                   uint64_t& processId, std::string& error) {
    return ::platform::launchApp(path, arguments, workingDirectory, processId,
                                 error);
}

bool WinComputerGateway::cursorPosition(int& x, int& y, std::string& error) {
    return ::platform::cursorPosition(x, y, error);
}

bool WinComputerGateway::moveMouse(int x, int y, std::string& error) {
    return ::platform::moveMouse(x, y, error);
}

bool WinComputerGateway::clickMouse(int x, int y, const std::string& button,
                                    int count, std::string& error) {
    return ::platform::clickMouse(x, y, button, count, error);
}

bool WinComputerGateway::scrollMouse(int x, int y, int amount, bool horizontal,
                                     std::string& error) {
    return ::platform::scrollMouse(x, y, amount, horizontal, error);
}

bool WinComputerGateway::dragMouse(int startX, int startY, int endX, int endY,
                                   const std::string& button, int durationMs,
                                   std::atomic<bool>* cancelled,
                                   std::string& error) {
    return ::platform::dragMouse(startX, startY, endX, endY, button, durationMs,
                                 cancelled, error);
}

bool WinComputerGateway::holdMouse(const std::string& button,
                                   std::string& error) {
    return ::platform::holdMouse(button, error);
}

bool WinComputerGateway::releaseMouse(const std::string& button,
                                      std::string& error) {
    return ::platform::releaseMouse(button, error);
}

bool WinComputerGateway::typeText(const std::string& text,
                                  std::atomic<bool>* cancelled,
                                  std::string& error) {
    return ::platform::typeText(text, cancelled, error);
}

bool WinComputerGateway::pressKey(const std::string& key, std::string& error) {
    return ::platform::pressKey(key, error);
}

bool WinComputerGateway::holdKey(const std::string& key, std::string& error) {
    return ::platform::holdKey(key, error);
}

bool WinComputerGateway::releaseKey(const std::string& key,
                                    std::string& error) {
    return ::platform::releaseKey(key, error);
}

void WinComputerGateway::releaseAllInputs() {
    ::platform::releaseAllInputs();
}

bool WinComputerGateway::captureScreen(const CaptureRequest& request,
                                       const std::filesystem::path& path,
                                       CaptureResult& result,
                                       std::string& error) {
    return ::platform::captureScreen(request, path, result, error);
}

bool WinComputerGateway::uiElementTree(uint64_t windowId, int maxDepth,
                                       int maxNodes,
                                       std::vector<UiNode>& roots,
                                       std::string& error) {
    return ::platform::uiElementTree(windowId, maxDepth, maxNodes, roots, error);
}

bool WinComputerGateway::uiElementAction(
    uint64_t windowId, const std::string& name, const std::string& automationId,
    const std::string& controlType, const std::string& action,
    const std::string& value, std::string& result, std::string& error) {
    return ::platform::uiElementAction(windowId, name, automationId, controlType,
                                       action, value, result, error);
}

}  // namespace platform
