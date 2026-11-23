#include "platform/win/system.hpp"

#include <dwmapi.h>

namespace platform {
namespace {

using SetDpiAwarenessContextFn = BOOL(WINAPI*)(HANDLE);
using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);

HMODULE user32Module() {
    static HMODULE module = ::GetModuleHandleW(L"user32.dll");
    return module;
}

HMODULE dwmapiModule() {
    static HMODULE module = ::LoadLibraryW(L"dwmapi.dll");
    return module;
}

}  // namespace

SingleInstance::~SingleInstance() {
    if (mutex_ != nullptr) {
        ::CloseHandle(mutex_);
        mutex_ = nullptr;
    }
}

bool SingleInstance::acquire(const wchar_t* name) {
    mutex_ = ::CreateMutexW(nullptr, FALSE, name);
    if (mutex_ == nullptr) return false;
    alreadyRunning_ = (::GetLastError() == ERROR_ALREADY_EXISTS);
    return true;
}

void enablePerMonitorDpi() {
    auto fn = reinterpret_cast<SetDpiAwarenessContextFn>(
        ::GetProcAddress(user32Module(), "SetProcessDpiAwarenessContext"));
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4 (Windows 10 1703+).
    if (fn != nullptr && fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) return;
    ::SetProcessDPIAware();
}

int dpiForWindow(HWND hwnd) {
    auto fn = reinterpret_cast<GetDpiForWindowFn>(
        ::GetProcAddress(user32Module(), "GetDpiForWindow"));
    if (fn != nullptr) {
        const UINT dpi = fn(hwnd);
        if (dpi != 0) return static_cast<int>(dpi);
    }
    HDC dc = ::GetDC(hwnd);
    if (dc != nullptr) {
        const int dpi = ::GetDeviceCaps(dc, LOGPIXELSX);
        ::ReleaseDC(hwnd, dc);
        if (dpi > 0) return dpi;
    }
    return 96;
}

int scaleForDpi(int value, int dpi) { return ::MulDiv(value, dpi, 96); }

void applyWin11Chrome(HWND hwnd, bool dark) {
    HMODULE module = dwmapiModule();
    if (module == nullptr) return;
    auto fn = reinterpret_cast<DwmSetWindowAttributeFn>(
        ::GetProcAddress(module, "DwmSetWindowAttribute"));
    if (fn == nullptr) return;

    // DWMWA_USE_IMMERSIVE_DARK_MODE: 20 on newer builds, 19 on early Win10.
    BOOL darkMode = dark ? TRUE : FALSE;
    if (FAILED(fn(hwnd, 20, &darkMode, sizeof(darkMode)))) {
        fn(hwnd, 19, &darkMode, sizeof(darkMode));
    }
    // DWMWA_WINDOW_CORNER_PREFERENCE (Win11): 2 == DWMWCP_ROUND.
    int corner = 2;
    fn(hwnd, 33, &corner, sizeof(corner));
}

}  // namespace platform
