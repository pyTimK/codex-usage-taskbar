#include "RunningChats.h"
#include "Diagnostics.h"

#include <RestartManager.h>
#include <ShlObj.h>
#include <TlHelp32.h>
#include <winsqlite/winsqlite3.h>
#include <algorithm>
#include <ctime>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <winrt/base.h>

#pragma comment(lib, "winsqlite3.lib")
#pragma comment(lib, "rstrtmgr.lib")

namespace {
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Database OpenReadOnly(const std::filesystem::path& path) {
    sqlite3* database = nullptr;
    auto name = path.u8string();
    int result = sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()), &database,
        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
    Database handle(database, sqlite3_close);
    if (result != SQLITE_OK) return Database(nullptr, sqlite3_close);
    sqlite3_busy_timeout(database, 100);
    return handle;
}

Statement Prepare(sqlite3* database, const char* query) {
    sqlite3_stmt* statement = nullptr;
    int result = sqlite3_prepare_v2(database, query, -1, &statement, nullptr);
    Statement handle(statement, sqlite3_finalize);
    if (result != SQLITE_OK) return Statement(nullptr, sqlite3_finalize);
    return handle;
}

bool IsThreadId(const std::wstring& id) {
    if (id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (id[i] != L'-') return false; }
        else if (!((id[i] >= L'0' && id[i] <= L'9') || (id[i] >= L'a' && id[i] <= L'f'))) return false;
    }
    return true;
}

std::optional<std::wstring> RuntimeThreadId(const std::wstring& chatId, const std::filesystem::path& rollout) {
    const auto filename = rollout.extension() == L".zst" ? rollout.stem() : rollout.filename();
    const auto stem = filename.stem().wstring();
    if (filename.extension() != L".jsonl" || !stem.starts_with(L"rollout-") || stem.size() < 36) return std::nullopt;
    auto runtimeId = stem.substr(stem.size() - 36);
    if (!IsThreadId(runtimeId)) return std::nullopt;
    if (runtimeId == chatId) return runtimeId;
    // Resuming can rotate the runtime session while the sidebar chat ID and
    // writer lock remain stable: rollout-<timestamp>-<chat>_<runtime>.jsonl.
    if (stem.size() < 73 || stem[stem.size() - 37] != L'_' ||
        stem.substr(stem.size() - 73, 36) != chatId) return std::nullopt;
    return runtimeId;
}

std::optional<bool> WriterIsLive(const std::filesystem::path& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
        return std::nullopt;
    }
    // Windows enforces the runtime's exclusive byte-range lock even for this
    // zero-length file. Reading cannot acquire a lock or interfere with Codex.
    char byte{};
    DWORD read = 0;
    BOOL success = ReadFile(file, &byte, 1, &read, nullptr);
    DWORD error = success ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (success) return false;
    if (error == ERROR_LOCK_VIOLATION) return true;
    return std::nullopt;
}

std::optional<bool> OwnedByDesktop(const std::filesystem::path& path, const std::vector<DWORD>& runtimeIds) {
    DWORD session = 0;
    wchar_t key[CCH_RM_SESSION_KEY + 1]{};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return std::nullopt;
    struct SessionEnd { DWORD id; ~SessionEnd() { RmEndSession(id); } } end{session};
    const wchar_t* resource = path.c_str();
    if (RmRegisterResources(session, 1, &resource, 0, nullptr, 0, nullptr) != ERROR_SUCCESS) return std::nullopt;
    std::vector<RM_PROCESS_INFO> processes(8);
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT needed = 0;
        UINT count = static_cast<UINT>(processes.size());
        DWORD reasons = 0;
        DWORD result = RmGetList(session, &needed, &count, processes.data(), &reasons);
        if (result == ERROR_MORE_DATA) { processes.resize(needed); continue; }
        if (result != ERROR_SUCCESS) return std::nullopt;
        for (UINT i = 0; i < count; ++i) {
            if (std::find(runtimeIds.begin(), runtimeIds.end(), processes[i].Process.dwProcessId) != runtimeIds.end()) return true;
        }
        return false;
    }
    return std::nullopt;
}
}

std::filesystem::path CodexHome() {
    wchar_t configured[32768]{};
    DWORD length = GetEnvironmentVariableW(L"CODEX_HOME", configured, ARRAYSIZE(configured));
    if (length > 0 && length < ARRAYSIZE(configured)) return configured;
    PWSTR profile = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DEFAULT, nullptr, &profile))) return {};
    auto result = std::filesystem::path(profile) / L".codex";
    CoTaskMemFree(profile);
    return result;
}

std::vector<DWORD> DesktopRuntimeProcessIds() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return {};
    std::map<DWORD, PROCESSENTRY32W> processes;
    PROCESSENTRY32W entry{sizeof(entry)};
    if (Process32FirstW(snapshot, &entry)) {
        do { processes.emplace(entry.th32ProcessID, entry); } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    std::vector<DWORD> result;
    for (const auto& [pid, process] : processes) {
        if (_wcsicmp(process.szExeFile, L"codex.exe") != 0) continue;
        auto parent = processes.find(process.th32ParentProcessID);
        if (parent == processes.end() ||
            (_wcsicmp(parent->second.szExeFile, L"ChatGPT.exe") != 0 && _wcsicmp(parent->second.szExeFile, L"Codex.exe") != 0)) continue;
        HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent->first);
        if (!handle) continue;
        wchar_t executable[32768]{};
        DWORD length = ARRAYSIZE(executable);
        BOOL found = QueryFullProcessImageNameW(handle, 0, executable, &length);
        CloseHandle(handle);
        // Identify the desktop Electron application, not another CLI runtime.
        std::error_code error;
        if (found && std::filesystem::is_regular_file(std::filesystem::path(executable).parent_path() / L"resources" / L"app.asar", error)) result.push_back(pid);
    }
    return result;
}

RunningChatCount ReadRunningChatCount(const std::filesystem::path& home, const std::vector<DWORD>& runtimeIds) {
    if (runtimeIds.empty()) return 0;
    if (home.empty()) return std::nullopt;
    auto history = OpenReadOnly(home / L"thread_history_1.sqlite");
    auto metadata = OpenReadOnly(home / L"state_5.sqlite");
    if (!history || !metadata) return std::nullopt;
    // Only the latest turn matters: old abandoned inProgress rows must not
    // survive a later completed, failed, or interrupted turn in the same chat.
    auto turns = Prepare(history.get(),
        "SELECT p.thread_id FROM thread_turns p WHERE p.status = 'inProgress' "
        "AND NOT EXISTS (SELECT 1 FROM thread_turns newer WHERE newer.thread_id = p.thread_id "
        "AND newer.rollout_ordinal > p.rollout_ordinal) GROUP BY p.thread_id");
    auto threads = Prepare(metadata.get(),
        "SELECT id, source, agent_path, rollout_path FROM threads WHERE archived = 0");
    if (!turns || !threads) return std::nullopt;
    std::set<std::wstring> activeRuntimeIds;
    int step = SQLITE_DONE;
    while ((step = sqlite3_step(turns.get())) == SQLITE_ROW) {
        const auto* value = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(turns.get(), 0));
        if (!value) return std::nullopt;
        std::wstring id(value);
        if (!IsThreadId(id)) return std::nullopt;
        activeRuntimeIds.insert(std::move(id));
    }
    if (step != SQLITE_DONE) return std::nullopt;
    unsigned count = 0;
    while ((step = sqlite3_step(threads.get())) == SQLITE_ROW) {
        auto* source = reinterpret_cast<const char*>(sqlite3_column_text(threads.get(), 1));
        // Spawned agents and guardian work are not separate user chats.
        if (!source || source[0] == '{' || sqlite3_column_type(threads.get(), 2) != SQLITE_NULL) continue;
        const auto* value = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(threads.get(), 0));
        const auto* rollout = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(threads.get(), 3));
        if (!value || !rollout) return std::nullopt;
        std::wstring id(value);
        if (!IsThreadId(id)) return std::nullopt;
        const auto runtimeId = RuntimeThreadId(id, std::filesystem::path(rollout));
        if (!runtimeId) return std::nullopt;
        if (!activeRuntimeIds.contains(*runtimeId)) continue;
        auto path = home / L"thread-writer-locks" / (id + L".lock");
        auto live = WriterIsLive(path);
        if (!live) return std::nullopt;
        if (!*live) continue;
        auto desktop = OwnedByDesktop(path, runtimeIds);
        if (!desktop) return std::nullopt;
        if (*desktop) ++count;
    }
    return step == SQLITE_DONE ? RunningChatCount(count) : std::nullopt;
}

CompletedChatTurns ReadCompletedChatTurns(const std::filesystem::path& home,
    const std::vector<DWORD>& runtimeIds, int64_t since) {
    if (runtimeIds.empty()) return std::map<std::wstring, std::wstring>{};
    if (home.empty()) return std::nullopt;
    auto history = OpenReadOnly(home / L"thread_history_1.sqlite");
    auto metadata = OpenReadOnly(home / L"state_5.sqlite");
    if (!history || !metadata) return std::nullopt;
    auto turns = Prepare(history.get(),
        "SELECT thread_id, turn_id FROM thread_turns WHERE status = 'completed' AND completed_at >= ?");
    auto threads = Prepare(metadata.get(),
        "SELECT id, source, agent_path, rollout_path FROM threads WHERE archived = 0");
    if (!turns || !threads || sqlite3_bind_int64(turns.get(), 1, since) != SQLITE_OK) return std::nullopt;
    std::map<std::wstring, std::set<std::wstring>> completed;
    int step = SQLITE_DONE;
    while ((step = sqlite3_step(turns.get())) == SQLITE_ROW) {
        const auto* runtime = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(turns.get(), 0));
        const auto* turn = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(turns.get(), 1));
        if (!runtime || !turn || !IsThreadId(runtime) || !*turn) return std::nullopt;
        completed[runtime].insert(std::wstring(runtime) + L"/" + turn);
    }
    if (step != SQLITE_DONE) return std::nullopt;
    std::map<std::wstring, std::wstring> result;
    while ((step = sqlite3_step(threads.get())) == SQLITE_ROW) {
        const auto* source = reinterpret_cast<const char*>(sqlite3_column_text(threads.get(), 1));
        if (!source || source[0] == '{' || sqlite3_column_type(threads.get(), 2) != SQLITE_NULL) continue;
        const auto* id = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(threads.get(), 0));
        const auto* rollout = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(threads.get(), 3));
        if (!id || !rollout || !IsThreadId(id)) return std::nullopt;
        auto runtime = RuntimeThreadId(id, std::filesystem::path(rollout));
        if (!runtime) return std::nullopt;
        auto found = completed.find(*runtime);
        if (found == completed.end()) continue;
        auto path = home / L"thread-writer-locks" / (std::wstring(id) + L".lock");
        auto live = WriterIsLive(path);
        if (!live) return std::nullopt;
        if (!*live) continue;
        auto desktop = OwnedByDesktop(path, runtimeIds);
        if (!desktop) return std::nullopt;
        if (*desktop) for (const auto& key : found->second) result.emplace(key, id);
    }
    return step == SQLITE_DONE ? CompletedChatTurns(std::move(result)) : std::nullopt;
}

unsigned CompletionTracker::Observe(const CompletedChatTurns& turns) {
    newThreads_.clear();
    if (!turns) return 0;
    unsigned added = 0;
    for (const auto& [key, thread] : *turns) if (seen_.insert(key).second) {
        ++added;
        if (initialized_) newThreads_.push_back(thread);
    }
    if (!initialized_) { initialized_ = true; return 0; }
    return added;
}

RunningChatsClient::RunningChatsClient(Callback callback) : callback_(std::move(callback)) {}
RunningChatsClient::~RunningChatsClient() { Stop(); }

void RunningChatsClient::Start() {
    if (worker_.joinable()) return;
    stopping_ = false;
    worker_ = std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        const auto home = CodexHome();
        RunningChatCount previous;
        CompletionTracker completions;
        const auto since = static_cast<int64_t>(std::time(nullptr));
        bool first = true;
        bool unavailable = false;
        while (true) {
            RunningChatCount count;
            unsigned completed = 0;
            std::vector<std::wstring> completedThreads;
            try {
                auto runtimes = DesktopRuntimeProcessIds();
                count = ReadRunningChatCount(home, runtimes);
                completed = completions.Observe(ReadCompletedChatTurns(home, runtimes, since));
                completedThreads = completions.NewThreads();
            } catch (...) { LogDiagnostic(L"activity", L"chat polling exception"); }
            const bool failed = !count.has_value();
            if (failed != unavailable) {
                LogDiagnostic(L"activity", failed ? L"desktop chat data unavailable" : L"desktop chat data recovered");
                unavailable = failed;
            }
            if (first || count != previous || completed) {
                try { callback_(count, std::move(completedThreads)); }
                catch (...) { LogDiagnostic(L"activity", L"activity update preparation failed"); }
                previous = count; first = false;
            }
            std::unique_lock lock(mutex_);
            if (wake_.wait_for(lock, std::chrono::seconds(2), [this] { return stopping_; })) break;
        }
        winrt::uninit_apartment();
    });
}

void RunningChatsClient::Stop() {
    { std::scoped_lock lock(mutex_); stopping_ = true; }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}
