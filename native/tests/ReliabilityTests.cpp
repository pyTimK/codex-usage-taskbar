#include "../src/Diagnostics.h"
#include "../src/Watchdog.h"
#include "../src/TaskbarPlacement.h"

#include <fstream>
#include <DbgHelp.h>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <winrt/base.h>

namespace {
void Check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
std::string Read(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {(std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>()};
}
UiWatchdog* fixtureWatchdog = nullptr;
unsigned fixturePings = 0, fixtureTimers = 0;
bool fixtureHang = false;
LRESULT CALLBACK FixtureProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    SetUiMessage(message);
    if (message == UiHealthPing) { ++fixturePings; if (fixtureWatchdog) fixtureWatchdog->Acknowledge(); return 0; }
    if (message == WM_TIMER) {
        ++fixtureTimers;
        UiScope stage(UiStage::ConfettiRender);
        if (fixtureHang) Sleep(INFINITE); // Only this disposable fixture is deliberately frozen.
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

int Fixture(const std::filesystem::path& directory, bool hang, bool recover) {
    StartDiagnosticLog(directory);
    if (recover) SetEnvironmentVariableW(L"CODEX_TRACKER_RELIABILITY_FIXTURE", directory.c_str());
    WNDCLASSW cls{}; cls.lpfnWndProc = FixtureProc; cls.lpszClassName = L"CodexUsageTaskbar.Test.Health";
    RegisterClassW(&cls);
    HWND window = CreateWindowW(cls.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
    if (!window) return 3;
    UiWatchdog monitor; fixtureWatchdog = &monitor;
    fixtureHang = hang;
    fixturePings = fixtureTimers = 0;
    if (!monitor.Start(window, {1000, 100, 4000, recover})) return 4;
    SetTimer(window, 1, hang ? 400 : 100, nullptr);
    if (!hang) {
        std::ofstream(directory / L"healthy.txt") << GetCurrentProcessId();
    }
    const auto deadline = GetTickCount64() + 3000;
    while (hang || GetTickCount64() < deadline) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    }
    monitor.Stop(); fixtureWatchdog = nullptr;
    if (!hang) std::ofstream(directory / L"message-counts.txt") << fixturePings << ' ' << fixtureTimers;
    DestroyWindow(window);
    StopDiagnosticLog();
    return 0;
}

struct Child {
    HANDLE process{}, job{};
    Child(const std::filesystem::path& directory, const wchar_t* mode) {
        wchar_t self[32768]{}; GetModuleFileNameW(nullptr, self, ARRAYSIZE(self));
        auto command = L"\"" + std::wstring(self) + L"\" --reliability-fixture \"" + directory.wstring() + L"\" " + mode;
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        Check(job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)), "fixture cleanup job must initialize");
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION child{};
        Check(CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
            nullptr, nullptr, &startup, &child), "fixture must launch");
        process = child.hProcess;
        if (!AssignProcessToJobObject(job, process)) { TerminateProcess(process, 3); CloseHandle(child.hThread); throw std::runtime_error("fixture cleanup job must attach"); }
        ResumeThread(child.hThread); CloseHandle(child.hThread);
    }
    ~Child() { if (job) CloseHandle(job); if (process) CloseHandle(process); }
    DWORD Exit() {
        Check(WaitForSingleObject(process, 15000) == WAIT_OBJECT_0, "fixture must exit within 15 seconds");
        DWORD result = 0; GetExitCodeProcess(process, &result); return result;
    }
};
}

int RunReliabilityFixture(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--reliability-fixture") {
        const std::string mode = argv[3];
        return Fixture(std::wstring(winrt::to_hstring(argv[2])), mode != "healthy", mode == "recover");
    }
    wchar_t directory[32768]{};
    if (argc == 1 && GetEnvironmentVariableW(L"CODEX_TRACKER_RELIABILITY_FIXTURE", directory, ARRAYSIZE(directory)))
        return Fixture(directory, false, false);
    return -1;
}

void TestReliability() {
    {
        // Nonactivating offscreen windows reproduce shell promotion without touching Explorer.
        struct Windows {
            HWND counter = CreateWindowExW(TaskbarCounterExtendedStyle, L"STATIC", L"", WS_POPUP | WS_VISIBLE,
                -32000, -32000, 1, 1, nullptr, nullptr, nullptr, nullptr);
            HWND taskbar = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP | WS_VISIBLE,
                -32000, -32000, 1, 1, nullptr, nullptr, nullptr, nullptr);
            ~Windows() { if (counter) DestroyWindow(counter); if (taskbar) DestroyWindow(taskbar); }
        } windows;
        Check(windows.counter && windows.taskbar, "stacking fixtures must initialize");
        const HWND foreground = GetForegroundWindow();
        constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
        Check(GetWindowLongPtrW(windows.counter, GWL_EXSTYLE) & WS_EX_TOPMOST,
            "counter must be topmost from creation without activation or a later promotion");
        Check(SetWindowPos(windows.counter, HWND_NOTOPMOST, 0, 0, 0, 0, flags), "fixture counter demotion must succeed");
        Check(NeedsTaskbarZOrderRepair(windows.counter, windows.taskbar), "lost topmost style must request repair");
        Check(SetWindowPos(windows.counter, HWND_TOPMOST, 0, 0, 0, 0, flags), "fixture counter promotion must succeed");
        Check(!NeedsTaskbarZOrderRepair(windows.counter, windows.taskbar), "healthy stacking must remain untouched");
        Check(SetWindowPos(windows.taskbar, HWND_TOPMOST, 0, 0, 0, 0, flags), "fixture shell promotion must succeed");
        Check(GetWindowLongPtrW(windows.counter, GWL_EXSTYLE) & WS_EX_TOPMOST, "covered counter must retain topmost style");
        Check(NeedsTaskbarZOrderRepair(windows.counter, windows.taskbar), "shell coverage must be detected even with topmost style");
        Check(SetWindowPos(windows.counter, HWND_TOPMOST, 0, 0, 0, 0, flags), "fixture repair must succeed");
        Check(!NeedsTaskbarZOrderRepair(windows.counter, windows.taskbar), "repair must restore actual stacking");
        Check(GetForegroundWindow() == foreground, "stacking repair must preserve keyboard focus");
    }
    const auto root = std::filesystem::temp_directory_path() /
        (L"CodexTracker-Reliability-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root);
    const auto logs = root / L"logging";
    StartDiagnosticLog(logs, L"test.log", 4096);
    std::vector<std::thread> writers;
    for (int thread = 0; thread < 4; ++thread) writers.emplace_back([] {
        for (int line = 0; line < 400; ++line) LogDiagnostic(L"test", L"concurrent diagnostic event", ERROR_ACCESS_DENIED);
    });
    for (auto& writer : writers) writer.join();
    StopDiagnosticLog();
    Check(std::filesystem::exists(logs / L"test.log.1"), "error logs must rotate");
    Check(!std::filesystem::exists(logs / L"test.log.4"), "only three log backups may be retained");
    Check(Read(logs / L"test.log").find("error=0x00000005") != std::string::npos, "errors must retain numeric diagnostic codes");
    for (const auto& file : std::filesystem::directory_iterator(logs))
        Check(file.file_size() <= 4608, "rotated log files must stay bounded");

    const auto lockedLogs = root / L"locked-logging";
    std::filesystem::create_directories(lockedLogs);
    const auto lockedFile = lockedLogs / L"test.log";
    { std::ofstream stream(lockedFile); stream << std::string(4096, 'x'); }
    HANDLE reader = CreateFileW(lockedFile.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(reader != INVALID_HANDLE_VALUE, "locked log fixture must open");
    StartDiagnosticLog(lockedLogs, L"test.log", 4096);
    for (int line = 0; line < 100; ++line) LogDiagnostic(L"test", L"rotation denied by reader");
    StopDiagnosticLog();
    CloseHandle(reader);
    Check(std::filesystem::file_size(lockedFile) == 4096, "a reader blocking rotation must not cause unbounded logs");

    for (const auto* mode : {L"healthy", L"hang", L"recover"}) {
        const auto directory = root / mode;
        std::filesystem::create_directories(directory);
        Child child(directory, mode);
        const bool hangs = std::wstring(mode) != L"healthy";
        Check(child.Exit() == (hangs ? 77u : 0u), "only a stalled fixture may be terminated by the watchdog");
        if (!hangs) {
            unsigned pings = 0, timers = 0;
            std::ifstream(directory / L"message-counts.txt") >> pings >> timers;
            Check(pings >= 10 && pings <= 40, "health acknowledgments must not create a ping flood");
            Check(timers >= 10, "healthy UI timers must keep running while monitored");
        }
        if (hangs) {
            bool validDump = false;
            for (const auto& file : std::filesystem::directory_iterator(directory)) {
                if (file.path().extension() == L".dmp") {
                    auto bytes = Read(file.path());
                    MINIDUMP_HEADER header{};
                    if (bytes.size() >= sizeof(header)) {
                        std::memcpy(&header, bytes.data(), sizeof(header));
                        const auto end = static_cast<size_t>(header.StreamDirectoryRva) +
                            static_cast<size_t>(header.NumberOfStreams) * sizeof(MINIDUMP_DIRECTORY);
                        validDump = header.Signature == MINIDUMP_SIGNATURE && header.NumberOfStreams > 0 && end <= bytes.size();
                        bool hasThreads = false;
                        for (ULONG32 stream = 0; validDump && stream < header.NumberOfStreams; ++stream) {
                            MINIDUMP_DIRECTORY entry{};
                            std::memcpy(&entry, bytes.data() + header.StreamDirectoryRva + stream * sizeof(entry), sizeof(entry));
                            validDump = static_cast<size_t>(entry.Location.Rva) + entry.Location.DataSize <= bytes.size();
                            hasThreads |= entry.StreamType == ThreadListStream;
                        }
                        validDump = validDump && hasThreads;
                    }
                }
            }
            Check(validDump, "a stalled UI must leave a valid local minidump");
            auto events = Read(directory / L"watchdog-events.log");
            Check(events.find("UI stall") != std::string::npos && events.find("stage=7") != std::string::npos,
                "the independent monitor must log the stalled UI operation");
        } else Check(Read(directory / L"watchdog-events.log").find("UI stall") == std::string::npos,
            "a responsive UI and deliberate shutdown must never trigger hang recovery");
        if (std::wstring(mode) == L"recover") {
            const auto deadline = GetTickCount64() + 10000;
            while (!std::filesystem::exists(directory / L"healthy.txt") && GetTickCount64() < deadline) Sleep(100);
            Check(std::filesystem::exists(directory / L"healthy.txt"), "hang recovery must launch a responsive replacement");
            const auto pid = static_cast<DWORD>(std::stoul(Read(directory / L"healthy.txt")));
            HANDLE replacement = OpenProcess(SYNCHRONIZE, FALSE, pid);
            if (replacement) {
                const auto wait = WaitForSingleObject(replacement, 10000); CloseHandle(replacement);
                Check(wait == WAIT_OBJECT_0, "the replacement fixture must close cleanly");
            }
        }
    }
    std::cout << "INFO  Reliability artifacts: " << root.string() << "\n";
}
