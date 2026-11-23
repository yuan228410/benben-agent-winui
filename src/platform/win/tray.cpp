#include "platform/win/tray.hpp"

#include <iterator>

namespace platform {

TrayIcon::~TrayIcon() { remove(); }

bool TrayIcon::add(HWND hwnd, UINT callbackMessage, const wchar_t* tooltip,
                    HICON icon) {
    data_ = {};
    data_.cbSize = sizeof(data_);
    data_.hWnd = hwnd;
    data_.uID = 1;
    data_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data_.uCallbackMessage = callbackMessage;
    data_.hIcon = icon != nullptr ? icon : ::LoadIconW(nullptr, IDI_APPLICATION);
    if (tooltip != nullptr) {
        ::lstrcpynW(data_.szTip, tooltip, static_cast<int>(std::size(data_.szTip)));
    }
    added_ = ::Shell_NotifyIconW(NIM_ADD, &data_) != FALSE;
    if (added_) {
        data_.uVersion = NOTIFYICON_VERSION_4;
        ::Shell_NotifyIconW(NIM_SETVERSION, &data_);
    }
    return added_;
}

void TrayIcon::remove() {
    if (!added_) return;
    ::Shell_NotifyIconW(NIM_DELETE, &data_);
    added_ = false;
}

void TrayIcon::updateTip(const wchar_t* tooltip) {
    if (!added_ || tooltip == nullptr) return;
    ::lstrcpynW(data_.szTip, tooltip, static_cast<int>(std::size(data_.szTip)));
    data_.uFlags = NIF_TIP;
    ::Shell_NotifyIconW(NIM_MODIFY, &data_);
}

void TrayIcon::notify(const wchar_t* title, const wchar_t* text) {
    if (!added_) return;
    data_.uFlags = NIF_INFO;
    ::lstrcpynW(data_.szInfoTitle, title != nullptr ? title : L"Benben Agent",
                static_cast<int>(std::size(data_.szInfoTitle)));
    ::lstrcpynW(data_.szInfo, text != nullptr ? text : L"",
                static_cast<int>(std::size(data_.szInfo)));
    data_.dwInfoFlags = NIIF_INFO;
    ::Shell_NotifyIconW(NIM_MODIFY, &data_);
}

int TrayIcon::popupMenu(HWND hwnd, POINT point) const {
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return 0;
    ::AppendMenuW(menu, MF_STRING, kShow, L"显示主窗口");
    ::AppendMenuW(menu, MF_STRING, kNewChat, L"新建对话");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, kExit, L"退出");
    ::SetForegroundWindow(hwnd);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0, hwnd,
        nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd, WM_NULL, 0, 0);
    return static_cast<int>(command);
}

}  // namespace platform
