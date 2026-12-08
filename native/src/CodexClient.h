#pragma once

#include "Usage.h"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

class CodexClient {
public:
    using SnapshotCallback = std::function<void(UsageSnapshot)>;
    using StateCallback = std::function<void(bool, std::wstring)>;
    using ExecutableFinder = std::wstring (*)();

    CodexClient(SnapshotCallback snapshotCallback, StateCallback stateCallback,
        ExecutableFinder findExecutable = FindCodexExecutable);
    ~CodexClient();

    CodexClient(const CodexClient&) = delete;
    CodexClient& operator=(const CodexClient&) = delete;

    void Start();
    void Stop();
    void Refresh();

private:
    void Run();
    bool RunConnection();
    static std::wstring FindCodexExecutable();
    void CloseProcess();

    SnapshotCallback snapshotCallback_;
    StateCallback stateCallback_;
    ExecutableFinder findExecutable_;
    std::atomic_bool stopping_{false};
    std::atomic_bool refreshRequested_{false};
    std::thread worker_;
    std::mutex processMutex_;
    HANDLE process_ = nullptr;
};
