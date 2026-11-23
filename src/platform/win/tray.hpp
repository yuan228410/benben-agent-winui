#pragma once

#include <windows.h>
#include <shellapi.h>

namespace platform {

class TrayIcon {
public:
    enum MenuCommand { kShow = 1, kNewChat = 2, kExit = 3 };

    TrayIcon() = default;
    ~TrayIcon();
    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool add(HWND hwnd, UINT callbackMessage, const wchar_t* tooltip,
             HICON icon = nullptr);
    void remove();
    void updateTip(const wchar_t* tooltip);
    void notify(const wchar_t* title, const wchar_t* text);
    int popupMenu(HWND hwnd, POINT point) const;

private:
    NOTIFYICONDATAW data_{};
    bool added_ = false;
};

}  // namespace platform
