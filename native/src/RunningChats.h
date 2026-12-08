#pragma once

#include <windows.h>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

// An unavailable reading is different from a verified zero. Neither shows a badge.
using RunningChatCount = std::optional<unsigned>;

std::filesystem::path CodexHome();
std::vector<DWORD> DesktopRuntimeProcessIds();
RunningChatCount ReadRunningChatCount(const std::filesystem::path& home, const std::vector<DWORD>& runtimeIds);
using CompletedChatTurns = std::optional<std::map<std::wstring, std::wstring>>; // turn key -> sidebar chat ID
CompletedChatTurns ReadCompletedChatTurns(const std::filesystem::path& home,
    const std::vector<DWORD>& runtimeIds, int64_t since);

class CompletionTracker {
public:
    unsigned Observe(const CompletedChatTurns& turns);
    const std::vector<std::wstring>& NewThreads() const { return newThreads_; }
private:
    bool initialized_ = false;
    std::set<std::wstring> seen_;
    std::vector<std::wstring> newThreads_;
};

class RunningChatsClient {
public:
    using Callback = std::function<void(RunningChatCount, std::vector<std::wstring> completedThreads)>;
    explicit RunningChatsClient(Callback callback);
    ~RunningChatsClient();
    void Start();
    void Stop();

private:
    Callback callback_;
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
};
