#include "CodexClient.h"

#include <ShlObj.h>
#include <array>
#include <filesystem>
#include <vector>
#include <winrt/base.h>

using namespace winrt;
using namespace Windows::Data::Json;

namespace {
std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0) return {};
    std::wstring result(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), count);
    return result;
}

bool WriteUtf8Line(HANDLE pipe, const std::string& line) {
    std::string payload = line;
    payload.push_back('\n');
    size_t offset = 0;
    while (offset < payload.size()) {
        DWORD written = 0;
        if (!WriteFile(pipe, payload.data() + offset, static_cast<DWORD>(payload.size() - offset), &written, nullptr) || written == 0) return false;
        offset += written;
    }
    return true;
}

bool IsDirectory(const std::filesystem::directory_entry& entry) {
    std::error_code error;
    return entry.is_directory(error) && !error;
}
}

CodexClient::CodexClient(SnapshotCallback snapshotCallback, StateCallback stateCallback)
    : snapshotCallback_(std::move(snapshotCallback)), stateCallback_(std::move(stateCallback)) {}

CodexClient::~CodexClient() { Stop(); }

void CodexClient::Start() {
    if (worker_.joinable()) return;
    stopping_ = false;
    worker_ = std::thread([this] { Run(); });
}

void CodexClient::Stop() {
    stopping_ = true;
    {
        std::scoped_lock lock(processMutex_);
        if (process_) TerminateProcess(process_, 0);
    }
    if (worker_.joinable()) worker_.join();
}

void CodexClient::Refresh() { refreshRequested_ = true; }

void CodexClient::Run() {
    init_apartment(apartment_type::multi_threaded);
    constexpr std::array<int, 6> retrySeconds{2, 5, 15, 30, 60, 300};
    size_t retry = 0;
    while (!stopping_) {
        bool connected = false;
        try {
            connected = RunConnection();
        } catch (...) {
            stateCallback_(false, L"Could not refresh Codex usage. Showing the last available reading.");
        }
        if (stopping_) break;
        retry = connected ? 0 : std::min(retry + 1, retrySeconds.size() - 1);
        auto delay = retrySeconds[retry];
        stateCallback_(false, L"Codex is unavailable. Retrying in " + std::to_wstring(delay) + L"s.");
        for (int elapsed = 0; elapsed < delay * 10 && !stopping_; ++elapsed) Sleep(100);
    }
}

bool CodexClient::RunConnection() {
    const auto executable = FindCodexExecutable();
    if (executable.empty()) {
        stateCallback_(false, L"Codex is installed, but codex.exe could not be found.");
        return false;
    }

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE childInputRead = nullptr;
    HANDLE parentInputWrite = nullptr;
    HANDLE parentOutputRead = nullptr;
    HANDLE childOutputWrite = nullptr;
    if (!CreatePipe(&childInputRead, &parentInputWrite, &security, 0) ||
        !CreatePipe(&parentOutputRead, &childOutputWrite, &security, 0)) {
        if (childInputRead) CloseHandle(childInputRead);
        if (parentInputWrite) CloseHandle(parentInputWrite);
        if (parentOutputRead) CloseHandle(parentOutputRead);
        if (childOutputWrite) CloseHandle(childOutputWrite);
        return false;
    }
    SetHandleInformation(parentInputWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parentOutputRead, HANDLE_FLAG_INHERIT, 0);
    HANDLE nullError = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = childInputRead;
    startup.hStdOutput = childOutputWrite;
    startup.hStdError = nullError;
    PROCESS_INFORMATION process{};
    std::wstring command = L"\"" + executable + L"\" app-server";
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');

    wchar_t userProfile[32768]{};
    DWORD userLength = GetEnvironmentVariableW(L"USERPROFILE", userProfile, ARRAYSIZE(userProfile));
    BOOL started = CreateProcessW(
        executable.c_str(), mutableCommand.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
        nullptr, userLength > 0 ? userProfile : nullptr, &startup, &process);

    CloseHandle(childInputRead);
    CloseHandle(childOutputWrite);
    if (nullError != INVALID_HANDLE_VALUE) CloseHandle(nullError);
    if (!started) {
        CloseHandle(parentInputWrite);
        CloseHandle(parentOutputRead);
        return false;
    }

    {
        std::scoped_lock lock(processMutex_);
        process_ = process.hProcess;
    }
    CloseHandle(process.hThread);

    bool everConnected = false;
    bool initialized = false;
    unsigned long long nextRequest = 2;
    ULONGLONG startedAt = GetTickCount64();
    ULONGLONG nextPoll = startedAt + 60'000;
    std::string buffered;
    WriteUtf8Line(parentInputWrite,
        R"({"method":"initialize","id":1,"params":{"clientInfo":{"name":"codex_usage_taskbar_native","title":"Codex Usage Taskbar","version":"2.0.0"}}})");

    auto sendRateLimits = [&] {
        auto request = std::string{"{\"method\":\"account/rateLimits/read\",\"id\":"} + std::to_string(nextRequest++) + "}";
        return WriteUtf8Line(parentInputWrite, request);
    };

    while (!stopping_) {
        if (WaitForSingleObject(process.hProcess, 25) == WAIT_OBJECT_0) break;
        auto nowTicks = GetTickCount64();
        if (initialized && (refreshRequested_.exchange(false) || nowTicks >= nextPoll)) {
            if (!sendRateLimits()) break;
            nextPoll = nowTicks + 60'000;
        }
        if (!initialized && nowTicks - startedAt > 15'000) {
            stateCallback_(false, L"Codex is taking longer than expected to answer.");
            break;
        }

        DWORD available = 0;
        if (!PeekNamedPipe(parentOutputRead, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available == 0) {
            Sleep(25);
            continue;
        }
        std::array<char, 8192> chunk{};
        DWORD read = 0;
        if (!ReadFile(parentOutputRead, chunk.data(), std::min<DWORD>(available, static_cast<DWORD>(chunk.size())), &read, nullptr) || read == 0) break;
        buffered.append(chunk.data(), read);

        size_t newline = 0;
        while ((newline = buffered.find('\n')) != std::string::npos) {
            auto line = buffered.substr(0, newline);
            buffered.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            try {
                auto root = JsonObject::Parse(Utf8ToWide(line));
                if (root.HasKey(L"id")) {
                    auto id = static_cast<unsigned long long>(root.GetNamedNumber(L"id", 0));
                    if (root.HasKey(L"error")) {
                        stateCallback_(false, L"Codex returned an error. Showing the last available reading.");
                        continue;
                    }
                    if (id == 1 && root.HasKey(L"result")) {
                        WriteUtf8Line(parentInputWrite, R"({"method":"initialized","params":{}})");
                        initialized = true;
                        everConnected = true;
                        stateCallback_(true, {});
                        sendRateLimits();
                        continue;
                    }
                    if (id > 1 && root.HasKey(L"result")) {
                        UsageSnapshot snapshot;
                        if (ParseRateLimits(root.GetNamedObject(L"result"), snapshot)) {
                            snapshotCallback_(snapshot);
                            stateCallback_(true, {});
                        }
                    }
                    continue;
                }
                if (root.GetNamedString(L"method", L"") == L"account/rateLimits/updated") refreshRequested_ = true;
            } catch (...) {
                // Ignore non-protocol output.
            }
        }
    }

    TerminateProcess(process.hProcess, 0);
    WaitForSingleObject(process.hProcess, 1'000);
    {
        std::scoped_lock lock(processMutex_);
        if (process_ == process.hProcess) process_ = nullptr;
    }
    CloseHandle(process.hProcess);
    CloseHandle(parentInputWrite);
    CloseHandle(parentOutputRead);
    if (!stopping_) stateCallback_(false, L"Codex connection closed. Showing the last available reading.");
    return everConnected;
}

std::wstring CodexClient::FindCodexExecutable() const {
    wchar_t found[32768]{};
    DWORD length = SearchPathW(nullptr, L"codex.exe", nullptr, ARRAYSIZE(found), found, nullptr);
    if (length > 0 && length < ARRAYSIZE(found)) return found;

    PWSTR localRaw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &localRaw))) return {};
    std::filesystem::path root(localRaw);
    CoTaskMemFree(localRaw);
    root /= L"OpenAI\\Codex\\bin";
    std::error_code error;
    if (!std::filesystem::exists(root, error)) return {};

    std::filesystem::path newest;
    std::filesystem::file_time_type newestTime{};
    for (std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, error), end;
         it != end; it.increment(error)) {
        if (error) { error.clear(); continue; }
        if (IsDirectory(*it)) continue;
        if (_wcsicmp(it->path().filename().c_str(), L"codex.exe") != 0) continue;
        auto time = it->last_write_time(error);
        if (!error && (newest.empty() || time > newestTime)) { newest = it->path(); newestTime = time; }
    }
    return newest.wstring();
}

void CodexClient::CloseProcess() {
    std::scoped_lock lock(processMutex_);
    if (process_) TerminateProcess(process_, 0);
}
