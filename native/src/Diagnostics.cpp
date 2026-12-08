#include "Diagnostics.h"

#include <ShlObj.h>
#include <condition_variable>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace {
struct LogState {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::string> lines;
    std::filesystem::path path;
    size_t maxBytes = 0, dropped = 0;
    bool stopping = false;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~LogState() { if (done) CloseHandle(done); }
};
std::atomic<std::shared_ptr<LogState>> state;
std::thread worker;
std::filesystem::path logDirectory;

void Append(const LogState& log, const std::string& line) noexcept {
    try {
        std::error_code error;
        auto size = std::filesystem::file_size(log.path, error);
        if (!error && size + line.size() > log.maxBytes) {
            // Three bounded backups; rotation and disk I/O run only on this worker.
            for (int backup = 3; backup >= 1; --backup) {
                auto from = log.path.wstring() + (backup == 1 ? L"" : L"." + std::to_wstring(backup - 1));
                auto to = log.path.wstring() + L"." + std::to_wstring(backup);
                // If a reader denies renaming, discard new records until it
                // releases the file instead of growing the current log forever.
                if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) && backup == 1) return;
            }
        }
        HANDLE file = CreateFileW(log.path.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
        CloseHandle(file);
    } catch (...) {}
}
}

std::filesystem::path DiagnosticDirectory() {
    if (!logDirectory.empty()) return logDirectory;
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &local))) return {};
    auto path = std::filesystem::path(local) / L"CodexUsageTaskbar";
    CoTaskMemFree(local);
    return path;
}

void StartDiagnosticLog(const std::filesystem::path& directory, const std::wstring& filename, size_t maxBytes) {
    StopDiagnosticLog();
    logDirectory = directory.empty() ? DiagnosticDirectory() : directory;
    std::error_code error;
    std::filesystem::create_directories(logDirectory, error);
    auto log = std::make_shared<LogState>();
    log->path = logDirectory / filename;
    log->maxBytes = maxBytes;
    state.store(log);
    worker = std::thread([log] {
        for (;;) {
            std::deque<std::string> lines;
            size_t dropped = 0;
            {
                std::unique_lock lock(log->mutex);
                log->wake.wait(lock, [&] { return log->stopping || !log->lines.empty(); });
                if (log->stopping && log->lines.empty()) break;
                lines.swap(log->lines);
                dropped = std::exchange(log->dropped, 0);
            }
            for (const auto& line : lines) Append(*log, line);
            if (dropped) Append(*log, "logging queue overflow: dropped=" + std::to_string(dropped) + "\r\n");
        }
        SetEvent(log->done);
    });
}

void StopDiagnosticLog() noexcept {
    auto log = state.load();
    if (!log) return;
    { std::scoped_lock lock(log->mutex); log->stopping = true; }
    log->wake.notify_one();
    if (worker.joinable()) {
        // A failed disk must not prevent exit. The detached worker owns its state.
        if (WaitForSingleObject(log->done, 2000) == WAIT_OBJECT_0) worker.join();
        else worker.detach();
    }
    state.store(nullptr);
}

void LogDiagnostic(const wchar_t* component, const std::wstring& event, DWORD error) noexcept {
    try {
        auto log = state.load();
        if (!log) return;
        SYSTEMTIME time{};
        GetSystemTime(&time);
        wchar_t prefix[192]{};
        swprintf_s(prefix, L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ pid=%lu tid=%lu [%s] ",
            time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
            time.wMilliseconds, GetCurrentProcessId(), GetCurrentThreadId(), component);
        auto message = std::wstring(prefix) + event;
        if (error) {
            wchar_t value[32]{};
            swprintf_s(value, L" error=0x%08lX", error);
            message += value;
        }
        if (message.size() > 1800) message.resize(1800);
        message += L"\r\n";
        int bytes = WideCharToMultiByte(CP_UTF8, 0, message.data(), static_cast<int>(message.size()), nullptr, 0, nullptr, nullptr);
        std::string utf8(static_cast<size_t>(bytes), '\0');
        WideCharToMultiByte(CP_UTF8, 0, message.data(), static_cast<int>(message.size()), utf8.data(), bytes, nullptr, nullptr);
        { std::scoped_lock lock(log->mutex);
            if (log->stopping) return;
            if (log->lines.size() == 512) { ++log->dropped; return; }
            log->lines.push_back(std::move(utf8));
        }
        log->wake.notify_one();
    } catch (...) {}
}

DiagnosticScope::DiagnosticScope(const wchar_t* component, const wchar_t* operation) noexcept
    : component_(component), operation_(operation), started_(GetTickCount64()) {}
DiagnosticScope::~DiagnosticScope() {
    auto elapsed = GetTickCount64() - started_;
    if (elapsed >= 500) LogDiagnostic(component_, std::wstring(operation_) + L" slow duration_ms=" + std::to_wstring(elapsed));
}
