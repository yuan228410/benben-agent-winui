#include <windows.h>

#include <objbase.h>

#include <memory>
#include <set>
#include <string>

#include "app/scratch_store.hpp"
#include "application/app_controller.hpp"
#include "core/log.hpp"
#include "core/path.hpp"
#include "infrastructure/storage/persona_store.hpp"
#include "platform/win/desktop_control.hpp"
#include "platform/win/system.hpp"
#include "storage/config_store.hpp"
#include "storage/schedule_store.hpp"
#include "storage/session_store.hpp"
#include "ui/app_window.hpp"

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int showCommand) {
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    platform::enablePerMonitorDpi();

    const std::wstring dataDir = core::appDataDir();
    core::ensureDir(dataDir);
    core::logInit(core::joinPath(dataDir, L"logs"));
    core::logInfo("Benben Agent starting");

    platform::SingleInstance instanceGuard;
    std::wstring instanceName = L"Local\\BenbenAgent.WinUI.SingleInstance";
    wchar_t instanceSuffix[64]{};
    const DWORD suffixLength =
        ::GetEnvironmentVariableW(L"BENBEN_INSTANCE_SUFFIX", instanceSuffix,
                                  static_cast<DWORD>(std::size(instanceSuffix)));
    if (suffixLength > 0 && suffixLength < std::size(instanceSuffix)) {
        instanceName += L".";
        instanceName.append(instanceSuffix, suffixLength);
    }
    if (!instanceGuard.acquire(instanceName.c_str())) {
        core::logError("failed to create single-instance mutex");
        ::CoUninitialize();
        return 1;
    }
    if (instanceGuard.alreadyRunning()) {
        if (HWND existing = ::FindWindowW(ui::kWindowClass, nullptr)) {
            ::ShowWindow(existing, SW_RESTORE);
            ::SetForegroundWindow(existing);
        }
        core::logInfo("another instance is already running");
        ::CoUninitialize();
        return 0;
    }

    storage::ConfigStore configStore;
    storage::SessionStore sessionStore;
    storage::PersonaStore personaStore;

    {
        app::ScratchStore scratch;
        std::set<std::string> sessionIds;
        for (const auto& session : sessionStore.list()) {
            if (!session.uuid.empty()) sessionIds.insert(session.uuid);
        }
        scratch.cleanupOrphanSessions(sessionIds);

        storage::ScheduleStore scheduleStore;
        std::vector<storage::ScheduleTask> tasks;
        std::string scheduleError;
        const bool schedulesLoaded = scheduleStore.load(tasks, scheduleError);
        if (!schedulesLoaded && !scheduleError.empty()) {
            core::logWarn("schedule load failed during scratch cleanup: " +
                          scheduleError);
        }
        std::set<std::string> taskIds;
        for (const auto& task : tasks) {
            if (!task.id.empty()) taskIds.insert(task.id);
        }
        scratch.cleanupScheduled(taskIds, 7, schedulesLoaded);
    }
    auto controller = std::make_unique<application::AppController>(
        personaStore, sessionStore, configStore);
    platform::WinComputerGateway computerGateway;
    ui::AppWindow window(std::move(controller), &computerGateway);
    if (!window.create(instance, showCommand)) {
        core::logError("failed to create main window");
        ::CoUninitialize();
        return 1;
    }

    const int result = window.run();
    core::logInfo("Benben Agent stopped");
    ::CoUninitialize();
    return result;
}
