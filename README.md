# Codex Usage Taskbar

A lightweight native Windows 11 taskbar companion that displays the remaining Codex 5-hour and weekly limits using the authenticated local Codex installation.

## What it shows

- Two live taskbar rows: remaining percentage and reset countdown.
- The complete counter rectangle is clickable, including spaces between text and numbers.
- Taskbar percentages turn orange at 20% remaining and red at 10% remaining.
- A compact `↻` indicator at the right edge always shows the authoritative available reset-credit count, including zero.
- A click popup with exact reset times, refresh status, and usage-reset availability.
- The available reset count and the earliest known expiration when reset-credit details are supplied.
- Stable taskbar visibility when switching apps or opening Start and Search, while still yielding to true fullscreen apps.

The C++ counter uses one non-activating taskbar-aligned surface. Direct2D and
DirectWrite preserve the Windows 11 visual quality without loading WPF, WinUI,
or a browser runtime. It keeps a stable topmost state and repairs its z-order
only after a real foreground-window
transition, including Windows shell flyouts. It does not continuously toggle
topmost state, which avoids idle flicker.

The app never reads, copies, or stores authentication tokens. It starts `codex app-server` and requests `account/rateLimits/read`, the same documented account surface available to Codex clients.

For troubleshooting taskbar visibility, the app keeps a small rotating event log at `%LOCALAPPDATA%\CodexUsageTaskbar\native-events.log`. It records only window classes, process names, and visibility reasons—never window titles, account data, or authentication material.

## Requirements

- Windows 11
- A signed-in Codex installation with `codex.exe` available
- Visual Studio 2022 with the **Desktop development with C++** workload

## Build, test, and install

Open a Visual Studio 2022 x64 developer shell and run:

```powershell
msbuild .\native\CodexUsageTaskbar.vcxproj /t:Rebuild /p:Configuration=Release /p:Platform=x64
msbuild .\native\NativeSelfTests.vcxproj /t:Rebuild /p:Configuration=Release /p:Platform=x64
.\native\tests\bin\NativeSelfTests.exe
.\Install.ps1
```

The Release build creates `native-package\CodexUsageTaskbar.exe`, which the
installer copies into `%LOCALAPPDATA%\Programs\CodexUsageTaskbar`. The
installer preserves and disables the Windows Widgets button, registers a delayed
per-user sign-in task, and checks once per minute that the counter is still
running. It restarts Explorer once when necessary and starts the counter. If task
registration is blocked by policy, the installer falls back to the per-user Run
key and Startup folder. No administrator privileges or .NET Desktop Runtime are
required.

Build artifacts are intentionally excluded from the repository.

## Uninstall

Run `Uninstall.ps1`. It stops the app, removes its sign-in task and fallback
entries, removes installed files, restores the original Widgets setting, and
restarts Explorer.
