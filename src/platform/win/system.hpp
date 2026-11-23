#pragma once

#include <windows.h>

#include <string>

namespace platform {

class SingleInstance {
public:
    SingleInstance() = default;
    ~SingleInstance();
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool acquire(const wchar_t* name);
    bool alreadyRunning() const { return alreadyRunning_; }

private:
    HANDLE mutex_ = nullptr;
    bool alreadyRunning_ = false;
};

void enablePerMonitorDpi();
int dpiForWindow(HWND hwnd);
int scaleForDpi(int value, int dpi);
void applyWin11Chrome(HWND hwnd, bool dark);

}  // namespace platform
