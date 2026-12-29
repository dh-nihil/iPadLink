#include "logger.hpp"
#include "session_manager.hpp"
#include "tray_ui.hpp"

#include <windows.h>
#include <commctrl.h>
#include <mfapi.h>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    // Enforce single instance.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\iPadLinkSingleInstanceMutex");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const HRESULT mfHr = MFStartup(MF_VERSION);

    ipadlink::win::Logger::instance().init();
    IL_LOG_INFO("main", "iPadLink Windows host starting...");

    {
        ipadlink::win::SessionManager session(hInstance);
        ipadlink::win::TrayUI tray(hInstance, session);

        if (tray.create()) {
            session.start([&tray](const ipadlink::win::SessionStatus& st) {
                tray.updateUi(st);
            });

            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        IL_LOG_INFO("main", "iPadLink shutting down cleanly...");
        session.stop();
        tray.destroy();
    }

    if (SUCCEEDED(mfHr)) {
        MFShutdown();
    }
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    CloseHandle(mutex);
    return 0;
}
