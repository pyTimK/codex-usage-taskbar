#include "App.h"
#include "Diagnostics.h"
#include "Watchdog.h"

#include <shellapi.h>
#include <shellscalingapi.h>
#include <exception>
#include <string_view>
#include <winrt/base.h>

namespace {
LONG WINAPI UnhandledFailure(EXCEPTION_POINTERS* exception) {
    LogDiagnostic(L"crash", L"unhandled Windows exception", exception && exception->ExceptionRecord ? exception->ExceptionRecord->ExceptionCode : 0);
    StopDiagnosticLog();
    return EXCEPTION_EXECUTE_HANDLER;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int) {
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        const int helper = RunDiagnosticHelper(argc, argv);
        LocalFree(argv);
        if (helper >= 0) return helper;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    const bool previewConfetti = commandLine && std::wstring_view(commandLine).find(L"--preview-confetti") != std::wstring_view::npos;
    const bool showEffects = commandLine && std::wstring_view(commandLine).find(L"--effects") != std::wstring_view::npos;

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\CodexUsageTaskbar.SingleInstance");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (showEffects) {
            if (HWND counter = FindWindowW(L"CodexUsageTaskbar.Native.Counter", nullptr)) {
                DWORD processId = 0;
                GetWindowThreadProcessId(counter, &processId);
                if (processId) AllowSetForegroundWindow(processId);
                PostMessageW(counter, RegisterWindowMessageW(L"CodexUsageTaskbar.EffectSettings"), 0, 0);
            }
        }
        if (previewConfetti) {
            if (HWND counter = FindWindowW(L"CodexUsageTaskbar.Native.Counter", nullptr))
                PostMessageW(counter, RegisterWindowMessageW(L"CodexUsageTaskbar.PreviewConfetti"), 0, 0);
        }
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    int result = 1;
    StartDiagnosticLog();
    SetUnhandledExceptionFilter(UnhandledFailure);
    std::set_terminate([] {
        LogDiagnostic(L"crash", L"unhandled C++ exception or worker failure");
        StopDiagnosticLog();
        TerminateProcess(GetCurrentProcess(), 78);
    });
    LogDiagnostic(L"lifecycle", L"build=" + std::wstring(winrt::to_hstring(__DATE__ " " __TIME__)));
    try {
        App app(instance);
        const bool showDetails = commandLine && std::wstring_view(commandLine).find(L"--show-details") != std::wstring_view::npos;
        result = app.Run(showDetails, previewConfetti, showEffects);
    } catch (const winrt::hresult_error& error) {
        LogDiagnostic(L"crash", L"startup or UI exception", static_cast<DWORD>(error.code().value));
    } catch (const std::exception&) {
        LogDiagnostic(L"crash", L"startup or UI C++ exception");
    } catch (...) {
        LogDiagnostic(L"crash", L"startup or UI unknown exception");
        MessageBoxW(nullptr, L"Codex Usage Taskbar could not start.", L"Codex Usage Taskbar", MB_OK | MB_ICONERROR);
    }

    ReleaseMutex(mutex);
    CloseHandle(mutex);
    LogDiagnostic(L"lifecycle", L"process exit code=" + std::to_wstring(result));
    StopDiagnosticLog();
    return result;
}
