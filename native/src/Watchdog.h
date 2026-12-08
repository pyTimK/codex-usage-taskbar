#pragma once
#include <windows.h>

constexpr UINT UiHealthPing = WM_APP + 91;
enum class UiStage : LONG { Idle, Dispatch, Position, CounterRender, PopupRender, Effects,
    ConfettiStart, ConfettiRender, ConfettiCleanup, Shutdown };

class UiScope {
public:
    explicit UiScope(UiStage stage) noexcept;
    ~UiScope();
private:
    LONG previous_ = 0;
    bool active_ = false;
};
void SetUiMessage(UINT message) noexcept;

struct WatchdogOptions {
    DWORD timeoutMs = 20000;
    DWORD pollMs = 2000;
    DWORD dumpTimeoutMs = 8000;
    bool restart = true;
};

class UiWatchdog {
public:
    ~UiWatchdog();
    bool Start(HWND window, WatchdogOptions options = {});
    void Acknowledge() noexcept;
    void Stop() noexcept;
private:
    HANDLE process_{}, stop_{}, pong_{}, mapping_{};
    void* view_{};
};

// Helper modes run before COM, graphics, or the single-instance mutex.
// They receive only explicitly inherited handles to the process they monitor.
int RunDiagnosticHelper(int argc, wchar_t** argv);
