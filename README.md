# Codex Usage Taskbar

A lightweight native Windows 11 taskbar companion that displays the Codex limits reported by the authenticated local Codex installation.

## What it shows

- Remaining percentage and reset countdown for reported 5-hour and weekly windows. Single-window accounts use a compact 148-DIP readout without redundant plan/window labels; absent windows are never presented as zero or unlimited.
- The complete counter rectangle is clickable, including spaces between text and numbers.
- Taskbar percentages turn orange at 20% remaining and red at 10% remaining.
- A compact `↻` indicator at the right edge shows the authoritative available reset-credit count, including zero, or a dash when the count is unavailable.
- A teal circular badge shows running local desktop chats, refreshed about every two seconds. It has no tooltip and takes no space at zero or when the reading is unavailable. Counts above 99 display as `99+`.
- Successful task completions launch a five-second fan of teal, gold, coral, lilac, and blue confetti from behind the taskbar across each display. The transparent surfaces pass mouse input through and never take focus. Only configured custom project text is shown; there is no bottom completion notice. Windows' reduced-motion setting shows configured text without animation.
- A subtle vertical separator divides the single-window readout into two groups: percentage above quota-reset countdown on the left, reset-credit count above earliest credit-expiry countdown on the right. Both timers use `3d 21h`-style formatting; exact dates remain in the popup.
- A compact popup with exact reset times, refresh status, and usage-reset availability. The popup adapts its height to the number of reported windows.
- The available reset count and the earliest known expiration when reset-credit details are supplied.
- Stable taskbar visibility when switching apps or opening Start and Search, while still yielding to true fullscreen apps.

The C++ counter uses one non-activating taskbar-aligned surface. Direct2D and
DirectWrite preserve the Windows 11 visual quality without loading WPF, WinUI,
or a browser runtime. The window is created with `WS_EX_TOPMOST`, so unattended sign-in does not
depend on a later promotion. It checks the actual stacking order and repairs it
after a foreground-window transition or when the taskbar is actually covering
the counter, including during sign-in and Windows shell flyouts. It does not continuously toggle
topmost state, which avoids idle flicker.

The app never reads, copies, or stores authentication tokens. It starts `codex app-server` and requests `account/rateLimits/read`, the same documented account surface available to Codex clients.

The running-chat reader opens Codex's local turn and metadata databases read-only,
maps each sidebar chat to the runtime session in its current rollout filename,
checks that session's latest turn, and requires the sidebar chat's Windows writer
lock to be held by a runtime belonging to the desktop app. This also covers
resumed chats whose internal session ID changed. Completed, failed, interrupted,
archived, abandoned and sub-agent work do not count. CLI and IDE runtimes are
excluded, as are chats running on remote hosts or in the cloud. Waiting for input
or approval still counts while the turn remains in progress.

This reader uses the installed desktop app's internal database schema and lock
convention, rather than a public cross-process status API. If a future Codex
update makes that data incompatible or unreadable, the badge hides instead of
reusing a stale count. The reader does not load chats, take writer locks, read
message contents, or change Codex files.

Completion alerts read successful turn IDs and completion timestamps from the
same read-only databases and require a desktop-owned chat writer. They detect
short tasks between polls even when the total running count stays unchanged.
Startup establishes a baseline without replaying old completions; later reads
deduplicate turn IDs and retain that memory through temporary database outages.
Stopped, failed, archived, remote, CLI, and sub-agent tasks do not trigger an
alert. Completions close together share one effect and an updated count.
The alert follows database updates on the existing two-second polling interval.

## Project completion effects

Right-click the taskbar counter, or open its popup and choose **Effects**, to open
the dark settings window. Its neutral colors match the installed Codex theme
tokens (`#181818` surface, `#212121` raised surfaces, and `#dfdfdf` text).

Choose a Codex project (or type its exact name), enter your screen message, select
**Aurora**, **Ocean**, **Sunset**, **Orchid**, or **Golden**, then choose **Save
changes**. The chosen palette colors the confetti and a large gradient message
appears near the start, by default after 0.15 seconds. Only
your custom text is drawn in the lower-right corner, with no project header or
background panel. **Timing & size · All projects** contains shared settings:
**Name appears after (s)** accepts 0–5 seconds, including immediate display at
zero. **Text duration (s)** controls how long the name remains visible,
including its fades, from 0.5 to 30 seconds (default 2.6). **Text
size (px)** accepts 48–320, with a large default of 160; long messages shrink to
fit the screen. Changing any of these settings applies to all existing and
future projects when you choose **Save changes**, including when no project is
selected. Switching projects keeps pending shared edits. Each project retains
its own custom message, palette, and message visibility.
Older files inherit their first saved project's size and duration as the shared
starting point and keep the original file unchanged until you save.
Messages support 120 characters and up to four lines. Clear **Show large message** for themed confetti
alone. **Preview effect** works before saving. **Remove** restores the default
celebration for the selected project. Projects without rules keep the default
effect.

Rules are stored in `%LOCALAPPDATA%\CodexUsageTaskbar\completion-effects.json`
and are read for each completion, so saved changes take effect immediately.
The editor writes atomically, validates messages and palettes, and preserves
unreadable settings files instead of overwriting them. Selected projects use
stable project IDs so a rename does not detach their rules. A manually typed
name matches exactly, ignoring case, when no project ID is known yet.

Project routing reads explicit native project membership and the desktop's
legacy assignment/migration records. It never infers membership from a working
directory. All Codex state remains read-only. Unavailable membership data uses
the generic effect. Different projects queue their effects in order; nearby
completions with the same rule share an effect. Reduced motion uses a still
message instead of the animated sequence and honors the configured duration.

The animation uses GPU-backed Direct2D and DirectComposition swap chains, with
cached paper, ribbon, and text artwork. Paper and ribbons share one texture and
one sprite-batch draw per frame on supported devices. Frames stay on the GPU instead of copying
a full-screen bitmap through the CPU. A software fallback covers unavailable
graphics devices. A high-resolution timer targets 60 fps only while the animation
runs and coalesces frames when the UI is busy; static reduced-motion text is drawn once, and long messages stop redrawing
during their hold phase after the confetti clears.

The named `codex` bucket takes precedence over the legacy limits view. Window
durations, not primary/secondary position or subscription name, determine the
display. The client selects the newest installed desktop Codex executable,
reconnects after desktop updates or a 20-second usage timeout, and marks usage
live only after receiving a valid reading. Failed refreshes retain a visibly
offline cached reading.

## Freeze prevention and diagnostics

The counter is an independent top-level tool window. It is aligned with the
taskbar but is not owned by Explorer: cross-process ownership attaches input
queues and can make a shell stall block the tracker. Cache writes, completion
settings reads, and project lookup run off the window thread. Visibility and
focus behavior remain unchanged.

An independent, hidden watchdog checks the real window message loop. After
each reply it waits for the next polling interval before sending another ping;
this keeps UI timers running and avoids a busy acknowledgment loop. After
20 seconds of continuous nonresponse it records the UI operation and message,
asks a separate helper for a minimal hang dump (at most eight seconds), retests
responsiveness, then terminates and restarts only that tracker if still stuck.
Normal closes stop monitoring, and sleep/hibernation time is excluded. The
existing sign-in task remains a fallback. The tracker puts its own Codex
app-server child in a kill-on-close job so forced recovery cleans up that child.
Other Codex processes are unaffected. This prevents a sustained hang from
requiring manual recovery; it cannot guarantee that no OS or driver call ever stalls.

Diagnostics are local to `%LOCALAPPDATA%\CodexUsageTaskbar`:

- `native-events.log`: UTC timestamps, build ID, process/thread IDs, connection
  failures and numeric errors, cache errors, slow operations, and visibility.
- `watchdog-events.log`: monitor lifecycle, stalled UI stage/message, dump timeouts,
  and recovery results.
- `dump-events.log`: dump creation success or failure.
- `hang-*.dmp`: the latest three minimal thread-stack/module dumps, not full-memory
  or Codex child-process dumps. Stacks may contain fragments of tracker data;
  nothing is uploaded automatically.

Each text log rotates at 1 MiB with three backups. A bounded background queue
keeps disk logging off the window thread, records dropped-event counts under
load, and limits exit flushing to two seconds. Logs never include protocol
payloads, account tokens, chat text, custom effect text, or window titles.
The UI stage numbers are: 0 idle, 1 dispatch, 2 positioning, 3 counter rendering,
4 popup rendering, 5 settings, 6 effect startup, 7 effect rendering, 8 effect
cleanup, 9 shutdown. `native/src/Watchdog.h` is the authoritative mapping.

When investigating from a Store-packaged Codex shell, Windows may present an
older redirected copy under its package's `LocalCache\Local\CodexUsageTaskbar`.
Match log process IDs and the build timestamp to the running tracker. The
scheduled sign-in task runs outside that package; use an ordinary PowerShell
session or a temporary scheduled diagnostic task to read its actual local logs.
Keep the matching installed `CodexUsageTaskbar.pdb` for resolving future dump stacks.

The original October 29 hang report did not include a usable stack. Explorer
ownership was a verified architectural hazard, not a proven historical stack
diagnosis. Future sustained hangs now leave the evidence needed to distinguish
shell, graphics, storage, and other blocking calls.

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

To also verify the authenticated local app-server connection, run
`native\tests\bin\NativeSelfTests.exe --live`. This prints only display-safe
usage fields and never consumes usage resets.

The normal self-tests also freeze disposable hidden fixture processes to verify
hang logging, dump creation, termination, automatic replacement, and clean
shutdown. They never freeze the installed tracker or Explorer. Fixture processes
and descendants have a dedicated cleanup job, and diagnostic artifacts are
reported in the test output.

For a visible popup preview, launch `CodexUsageTaskbar.exe --show-details` when
the counter is stopped. Normal startup remains a non-activating taskbar overlay.

Run `CodexUsageTaskbar.exe --preview-confetti` to preview the celebration, including
when the counter is already running. It does not mark any task complete.
`native\tests\bin\NativeSelfTests.exe --visual <output-folder>` verifies native
confetti rendering, transparent input styles, foreground focus, completion
coalescing, and resource cleanup. It exports the renderer's own transparent
bitmap frames for visual review without capturing the desktop.
Run `CodexUsageTaskbar.exe --effects` to open project settings directly.
`NativeSelfTests.exe --settings-preview <output-folder>` opens an isolated editor
that writes only `<output-folder>\preview-settings.json`, for UI verification
without changing live preferences.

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
