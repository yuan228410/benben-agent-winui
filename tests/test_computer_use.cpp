#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "core/utf8.hpp"
#include "platform/win/desktop_control.hpp"

namespace {

constexpr wchar_t kWindowTitle[] = L"Benben Computer Use Test Window";

LRESULT CALLBACK testWindowProc(HWND hwnd, UINT message, WPARAM wParam,
                                LPARAM lParam) {
    return ::DefWindowProcW(hwnd, message, wParam, lParam);
}

void pumpMessages(int milliseconds) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < deadline) {
        MSG message{};
        while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            ::TranslateMessage(&message);
            ::DispatchMessageW(&message);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

int fail(const std::string& message) {
    std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    return 1;
}

}  // namespace

int main() {
    std::string error;
    if (platform::secureDesktopActive(error)) {
        std::printf("SKIP: secure desktop: %s\n", error.c_str());
        return 0;
    }

    std::vector<platform::MonitorInfo> monitors;
    if (!platform::listMonitors(monitors, error) || monitors.empty()) {
        return fail("listMonitors: " + error);
    }

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = testWindowProc;
    windowClass.hInstance = ::GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"BenbenComputerUseTestClass";
    windowClass.hCursor = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    if (::RegisterClassExW(&windowClass) == 0) {
        return fail("RegisterClassExW failed");
    }
    HWND window = ::CreateWindowExW(
        0, windowClass.lpszClassName, kWindowTitle, WS_OVERLAPPEDWINDOW,
        80, 80, 520, 240, nullptr, nullptr, windowClass.hInstance, nullptr);
    if (window == nullptr) {
        return fail("CreateWindowExW failed");
    }
    HWND edit = ::CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        16, 16, 420, 32, window, nullptr, windowClass.hInstance, nullptr);
    if (edit == nullptr) {
        ::DestroyWindow(window);
        return fail("CreateWindowExW edit failed");
    }
    ::ShowWindow(window, SW_SHOWNORMAL);
    ::UpdateWindow(window);
    ::SetForegroundWindow(window);
    ::SetFocus(edit);
    pumpMessages(250);

    const uint64_t windowId =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window));
    platform::WindowInfo info;
    if (!platform::windowInfo(windowId, info, error)) {
        ::DestroyWindow(window);
        return fail("windowInfo: " + error);
    }
    if (info.title != core::toUtf8(kWindowTitle)) {
        ::DestroyWindow(window);
        return fail("window title mismatch");
    }

    std::vector<platform::WindowInfo> windows;
    if (!platform::listWindows(windows, true, true, error)) {
        ::DestroyWindow(window);
        return fail("listWindows: " + error);
    }
    bool found = false;
    for (const auto& item : windows) {
        if (item.id == windowId) found = true;
    }
    if (!found) {
        ::DestroyWindow(window);
        return fail("test window not listed");
    }

    if (!platform::focusWindow(windowId, error)) {
        ::DestroyWindow(window);
        return fail("focusWindow: " + error);
    }
    ::SetActiveWindow(window);
    ::SetFocus(edit);
    pumpMessages(150);
    const bool inputActive =
        ::GetForegroundWindow() == window && ::GetFocus() == edit;
    if (inputActive) {
        if (!platform::typeText("hello", nullptr, error)) {
            ::DestroyWindow(window);
            return fail("typeText: " + error);
        }
        pumpMessages(200);
        wchar_t text[64]{};
        ::GetWindowTextW(edit, text, static_cast<int>(std::size(text)));
        if (std::wstring(text) != L"hello") {
            ::DestroyWindow(window);
            return fail("typed text was not received");
        }
    } else {
        std::fprintf(stderr,
                     "SKIP: input injection (test process has no foreground "
                     "desktop)\n");
    }

    platform::CaptureRequest request;
    request.target = "window";
    request.windowId = windowId;
    request.maxWidth = 640;
    platform::CaptureResult capture;
    const std::filesystem::path image =
        std::filesystem::temp_directory_path() / L"benben-computer-use-test.png";
    if (!platform::captureScreen(request, image, capture, error)) {
        ::DestroyWindow(window);
        return fail("captureScreen: " + error);
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(image, ec) ||
        std::filesystem::file_size(image, ec) == 0 || capture.imageWidth <= 0 ||
        capture.imageHeight <= 0) {
        std::filesystem::remove(image, ec);
        ::DestroyWindow(window);
        return fail("screenshot output is invalid");
    }
    std::filesystem::remove(image, ec);

    std::vector<platform::UiNode> roots;
    if (!platform::uiElementTree(windowId, 6, 200, roots, error)) {
        ::DestroyWindow(window);
        return fail("uiElementTree: " + error);
    }
    if (roots.empty()) {
        ::DestroyWindow(window);
        return fail("uiElementTree returned no nodes");
    }
    std::string uiaResult;
    if (!platform::uiElementAction(windowId, "", "", "Edit", "set_value", "uia-value",
                                   uiaResult, error)) {
        std::fprintf(stderr, "WARN: UI Automation set_value failed: %s\n",
                     error.c_str());
    } else {
        wchar_t uiaText[64]{};
        ::GetWindowTextW(edit, uiaText, static_cast<int>(std::size(uiaText)));
        if (std::wstring(uiaText) != L"uia-value") {
            ::DestroyWindow(window);
            return fail("UI Automation set_value did not update the edit");
        }
    }
    platform::releaseAllInputs();
    ::DestroyWindow(window);
    ::UnregisterClassW(windowClass.lpszClassName, windowClass.hInstance);
    std::printf("computer use platform smoke test passed (%zu monitors)\n",
                monitors.size());
    return 0;
}
