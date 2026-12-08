#include "Watchdog.h"
#include "Diagnostics.h"

#include <DbgHelp.h>
#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>
#pragma comment(lib, "dbghelp.lib")

namespace {
struct SharedUiState { volatile LONG stage = 0, message = 0; DWORD thread = 0; };
SharedUiState* uiState = nullptr;

std::wstring SelfPath() {
    wchar_t path[32768]{};
    DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    return length && length < ARRAYSIZE(path) ? std::wstring(path, length) : std::wstring{};
}

std::wstring Number(HANDLE handle) { return std::to_wstring(reinterpret_cast<UINT_PTR>(handle)); }
HANDLE Handle(const wchar_t* text) {
    wchar_t* end = nullptr;
    const auto value = _wcstoui64(text, &end, 10);
    return end && end != text && !*end ? reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value)) : nullptr;
}

bool Spawn(const std::wstring& arguments, const std::vector<HANDLE>& inherited, PROCESS_INFORMATION& process) {
    auto executable = SelfPath();
    std::wstring command = L"\"" + executable + L"\" " + arguments;
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<BYTE> storage(bytes);
    auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) return false;
    const bool handlesSet = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        const_cast<HANDLE*>(inherited.data()), inherited.size() * sizeof(HANDLE), nullptr, nullptr) != FALSE;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.lpAttributeList = attributes;
    const bool started = handlesSet && CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &process);
    const auto error = GetLastError();
    DeleteProcThreadAttributeList(attributes);
    if (!started) LogDiagnostic(L"watchdog", L"helper launch failed", error);
    return started;
}

ULONGLONG AwakeMilliseconds() {
    ULONGLONG time = 0;
    QueryUnbiasedInterruptTime(&time); // Excludes sleep and hibernation.
    return time / 10000;
}

void PruneDumps(const std::filesystem::path& directory) {
    std::error_code error;
    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        auto name = it->path().filename().wstring();
        if (name.starts_with(L"hang-") && it->path().extension() == L".dmp") files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    while (files.size() > 3) {
        std::filesystem::remove(files.front(), error);
        files.erase(files.begin());
    }
}

int WriteHangDump(HANDLE target, const std::filesystem::path& directory) {
    StartDiagnosticLog(directory, L"dump-events.log");
    SYSTEMTIME time{}; GetSystemTime(&time);
    wchar_t name[128]{};
    swprintf_s(name, L"hang-%04u%02u%02u-%02u%02u%02u-%lu.dmp", time.wYear, time.wMonth, time.wDay,
        time.wHour, time.wMinute, time.wSecond, GetProcessId(target));
    const auto path = directory / name;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool written = false;
    if (file != INVALID_HANDLE_VALUE) {
        // Minimal thread stacks and modules, never a full memory dump or child process.
        written = MiniDumpWriteDump(target, GetProcessId(target), file, MiniDumpNormal, nullptr, nullptr, nullptr) != FALSE;
        const auto error = GetLastError();
        CloseHandle(file);
        if (!written) { DeleteFileW(path.c_str()); LogDiagnostic(L"dump", L"minidump failed", error); }
        else LogDiagnostic(L"dump", L"minimal hang dump saved");
    } else LogDiagnostic(L"dump", L"could not create minidump", GetLastError());
    PruneDumps(directory);
    CloseHandle(target);
    StopDiagnosticLog();
    return written ? 0 : 1;
}

int Monitor(HANDLE target, HANDLE stop, HANDLE pong, HANDLE mapping, HWND window,
    const WatchdogOptions& options, const std::filesystem::path& directory) {
    StartDiagnosticLog(directory, L"watchdog-events.log");
    auto* shared = static_cast<SharedUiState*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(SharedUiState)));
    LogDiagnostic(L"watchdog", L"monitor started target_pid=" + std::to_wstring(GetProcessId(target)));
    const HANDLE signals[]{stop, target, pong};
    ULONGLONG healthy = AwakeMilliseconds();
    ULONGLONG lastPoll = healthy;
    ULONGLONG nextPing = healthy;
    bool outstanding = false;
    int result = 0;
    for (;;) {
        DWORD wait = WaitForMultipleObjects(3, signals, FALSE, options.pollMs);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_OBJECT_0 + 1) break;
        auto now = AwakeMilliseconds();
        // Give the UI a new grace period after a paused/suspended monitor.
        if (now - lastPoll > options.timeoutMs) { healthy = now; nextPing = now; outstanding = false; }
        lastPoll = now;
        if (wait == WAIT_OBJECT_0 + 2) { healthy = now; outstanding = false; }
        // A pong wakes this wait immediately. Do not turn each acknowledgment
        // into another ping: posted messages can starve the UI's WM_TIMER work.
        if (!outstanding && now >= nextPing) {
            ResetEvent(pong);
            if (!PostMessageW(window, UiHealthPing, 0, 0)) {
                LogDiagnostic(L"watchdog", L"UI ping could not be posted", GetLastError());
            }
            outstanding = true;
            nextPing = now + options.pollMs;
        }
        if (now - healthy < options.timeoutMs) continue;
        LogDiagnostic(L"watchdog", L"UI stall target_pid=" + std::to_wstring(GetProcessId(target)) +
            L" ui_tid=" + std::to_wstring(shared ? shared->thread : 0) +
            L" stage=" + std::to_wstring(shared ? shared->stage : -1) +
            L" message=" + std::to_wstring(shared ? shared->message : 0) +
            L" unresponsive_ms=" + std::to_wstring(now - healthy));
        // A separate, time-limited dumper cannot block recovery indefinitely.
        SetHandleInformation(target, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        PROCESS_INFORMATION dump{};
        if (Spawn(L"--dump " + Number(target) + L" \"" + directory.wstring() + L"\"", {target}, dump)) {
            CloseHandle(dump.hThread);
            const HANDLE dumpSignals[]{stop, target, dump.hProcess};
            const auto dumpResult = WaitForMultipleObjects(3, dumpSignals, FALSE, options.dumpTimeoutMs);
            if (dumpResult != WAIT_OBJECT_0 + 2) {
                TerminateProcess(dump.hProcess, 1);
                WaitForSingleObject(dump.hProcess, 2000);
                LogDiagnostic(L"watchdog", L"dump interrupted or timed out");
            }
            CloseHandle(dump.hProcess);
        }
        if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0 || WaitForSingleObject(target, 0) == WAIT_OBJECT_0) break;
        // Retest after diagnostics: never kill a UI which recovered meanwhile.
        if (WaitForSingleObject(pong, 0) == WAIT_OBJECT_0) {
            LogDiagnostic(L"watchdog", L"UI recovered before restart");
            healthy = AwakeMilliseconds(); nextPing = healthy; outstanding = false; continue;
        }
        LogDiagnostic(L"watchdog", L"terminating stalled tracker; recovery requested=" + std::to_wstring(options.restart));
        if (!TerminateProcess(target, 77) || WaitForSingleObject(target, 10000) != WAIT_OBJECT_0) {
            LogDiagnostic(L"watchdog", L"could not stop stalled tracker", GetLastError()); result = 1; break;
        }
        if (options.restart) {
            // Release the old singleton before launching; preserve saved preferences.
            auto executable = SelfPath();
            std::wstring command = L"\"" + executable + L"\"";
            STARTUPINFOW startup{sizeof(startup)};
            startup.dwFlags = STARTF_USESHOWWINDOW; startup.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION replacement{};
            if (CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW, nullptr, nullptr, &startup, &replacement)) {
                LogDiagnostic(L"watchdog", L"tracker restarted pid=" + std::to_wstring(replacement.dwProcessId));
                CloseHandle(replacement.hThread); CloseHandle(replacement.hProcess);
            } else { LogDiagnostic(L"watchdog", L"tracker restart failed; scheduled task remains fallback", GetLastError()); result = 1; }
        }
        break;
    }
    if (shared) UnmapViewOfFile(shared);
    for (HANDLE handle : {target, stop, pong, mapping}) CloseHandle(handle);
    LogDiagnostic(L"watchdog", L"monitor stopped");
    StopDiagnosticLog();
    return result;
}
}

UiScope::UiScope(UiStage stage) noexcept {
    if (uiState && uiState->thread == GetCurrentThreadId()) {
        previous_ = InterlockedExchange(&uiState->stage, static_cast<LONG>(stage)); active_ = true;
    }
}
UiScope::~UiScope() { if (active_ && uiState) InterlockedExchange(&uiState->stage, previous_); }
void SetUiMessage(UINT message) noexcept {
    if (uiState && uiState->thread == GetCurrentThreadId()) InterlockedExchange(&uiState->message, static_cast<LONG>(message));
}

UiWatchdog::~UiWatchdog() { Stop(); }
bool UiWatchdog::Start(HWND window, WatchdogOptions options) {
    Stop();
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    stop_ = CreateEventW(&security, TRUE, FALSE, nullptr);
    pong_ = CreateEventW(&security, FALSE, FALSE, nullptr);
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0, sizeof(SharedUiState), nullptr);
    view_ = mapping_ ? MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedUiState)) : nullptr;
    HANDLE target = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, TRUE, GetCurrentProcessId());
    bool started = false;
    if (stop_ && pong_ && view_ && target) {
        uiState = static_cast<SharedUiState*>(view_); *uiState = {}; uiState->thread = GetCurrentThreadId();
        PROCESS_INFORMATION process{};
        started = Spawn(L"--monitor " + Number(target) + L" " + Number(stop_) + L" " + Number(pong_) + L" " +
            Number(mapping_) + L" " + std::to_wstring(reinterpret_cast<UINT_PTR>(window)) + L" " +
            std::to_wstring(options.timeoutMs) + L" " + std::to_wstring(options.pollMs) + L" " +
            std::to_wstring(options.restart) + L" " + std::to_wstring(options.dumpTimeoutMs) +
            L" \"" + DiagnosticDirectory().wstring() + L"\"", {target, stop_, pong_, mapping_}, process);
        if (started) { process_ = process.hProcess; CloseHandle(process.hThread); }
    }
    if (target) CloseHandle(target);
    for (HANDLE handle : {stop_, pong_, mapping_}) if (handle) SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0);
    if (!started) { LogDiagnostic(L"watchdog", L"could not start UI monitor", GetLastError()); Stop(); }
    return started;
}
void UiWatchdog::Acknowledge() noexcept { if (pong_) SetEvent(pong_); }
void UiWatchdog::Stop() noexcept {
    if (stop_) SetEvent(stop_);
    if (process_) { WaitForSingleObject(process_, 3000); CloseHandle(process_); process_ = nullptr; }
    if (uiState == view_) uiState = nullptr;
    if (view_) { UnmapViewOfFile(view_); view_ = nullptr; }
    for (HANDLE* handle : {&stop_, &pong_, &mapping_}) if (*handle) { CloseHandle(*handle); *handle = nullptr; }
}

int RunDiagnosticHelper(int argc, wchar_t** argv) {
    if (argc == 4 && std::wstring(argv[1]) == L"--dump") {
        auto target = Handle(argv[2]);
        return target && GetProcessId(target) ? WriteHangDump(target, argv[3]) : 2;
    }
    if (argc == 12 && std::wstring(argv[1]) == L"--monitor") {
        const auto timeout = wcstoul(argv[7], nullptr, 10), poll = wcstoul(argv[8], nullptr, 10), budget = wcstoul(argv[10], nullptr, 10);
        if (timeout < 500 || timeout > 60000 || poll < 50 || poll > timeout || budget < 500 || budget > 15000) return 2;
        auto target = Handle(argv[2]), stop = Handle(argv[3]), pong = Handle(argv[4]), mapping = Handle(argv[5]);
        if (!target || !GetProcessId(target) || !stop || !pong || !mapping) return 2;
        return Monitor(target, stop, pong, mapping, reinterpret_cast<HWND>(Handle(argv[6])),
            {timeout, poll, budget, wcstoul(argv[9], nullptr, 10) != 0}, argv[11]);
    }
    if (argc > 1 && (std::wstring(argv[1]) == L"--monitor" || std::wstring(argv[1]) == L"--dump")) return 2;
    return -1;
}
