#pragma once
#include <windows.h>

// Sign-in launches must establish topmost state when the counter is created.
inline constexpr DWORD TaskbarCounterExtendedStyle =
    WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED;

inline bool NeedsTaskbarZOrderRepair(HWND counter, HWND taskbar) noexcept {
    if (!counter || !taskbar) return false;
    if (!(GetWindowLongPtrW(counter, GWL_EXSTYLE) & WS_EX_TOPMOST)) return true;
    // Explorer may cover another topmost window without clearing its style.
    // Inspect the actual order, and avoid any repositioning while it is healthy.
    HWND window = taskbar;
    for (unsigned checked = 0; window && checked < 4096; ++checked) {
        window = GetWindow(window, GW_HWNDPREV);
        if (window == counter) return false;
    }
    return true;
}
