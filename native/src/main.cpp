#include "App.h"

#include <shellscalingapi.h>
#include <string_view>
#include <winrt/base.h>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\CodexUsageTaskbar.SingleInstance");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    int result = 1;
    try {
        App app(instance);
        const bool showDetails = commandLine && std::wstring_view(commandLine).find(L"--show-details") != std::wstring_view::npos;
        result = app.Run(showDetails);
    } catch (...) {
        MessageBoxW(nullptr, L"Codex Usage Taskbar could not start.", L"Codex Usage Taskbar", MB_OK | MB_ICONERROR);
    }

    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return result;
}
