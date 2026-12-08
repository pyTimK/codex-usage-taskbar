#include "..\src\Usage.h"
#include "..\src\CodexClient.h"
#include "..\src\RunningChats.h"
#include "..\src\Watchdog.h"
#include <shellapi.h>
#include <winsqlite/winsqlite3.h>

#include <condition_variable>
#include <iostream>
#include <stdexcept>
#include <string>
#include <winrt/base.h>

using winrt::Windows::Data::Json::JsonObject;

namespace {
void Expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void TestParsing() {
    auto result = JsonObject::Parse(LR"({
      "rateLimits": {
        "primary": {"usedPercent":39,"windowDurationMins":300,"resetsAt":2000000000},
        "secondary": {"usedPercent":7,"windowDurationMins":10080,"resetsAt":2000500000},
        "planType":"plus"
      },
      "rateLimitResetCredits": {
        "availableCount":2,
        "credits":[
          {"status":"available","expiresAt":2000200000},
          {"status":"available","expiresAt":2000100000},
          {"status":"consumed","expiresAt":2000000001}
        ]
      }
    })");
    UsageSnapshot snapshot;
    Expect(ParseRateLimits(result, snapshot), "rate limits should parse");
    Expect(snapshot.fiveHour.RemainingRounded() == 61, "5-hour remaining should be 61");
    Expect(snapshot.weekly.RemainingRounded() == 93, "weekly remaining should be 93");
    Expect(snapshot.resetCredits == 2, "availableCount must be authoritative");
    Expect(snapshot.earliestCreditExpiry && *snapshot.earliestCreditExpiry == 2000100000, "earliest expiry should be selected");
    Expect(snapshot.planType == L"plus", "plan should parse");
}

void TestAlternativeShapeAndMissingBucket() {
    auto result = JsonObject::Parse(LR"({"rateLimitsByLimitId":{"codex":{"primary":{"usedPercent":150,"windowDurationMins":300}}},"rateLimitResetCredits":{"availableCount":3}})");
    UsageSnapshot snapshot;
    Expect(ParseRateLimits(result, snapshot), "alternative response should parse");
    Expect(snapshot.fiveHour.RemainingRounded() == 0, "remaining must clamp at zero");
    Expect(!snapshot.weekly.present, "missing weekly bucket must remain absent");
    Expect(snapshot.resetCredits == 3, "count-only credits should parse");
    Expect(!snapshot.earliestCreditExpiry, "count-only credits have unavailable expiration");
}

void TestWeeklyOnlyProAndPlanTransition() {
    UsageSnapshot snapshot;
    Expect(ParseRateLimits(JsonObject::Parse(LR"({"rateLimits":{"primary":{"usedPercent":40,"windowDurationMins":300},"secondary":{"usedPercent":12,"windowDurationMins":10080},"planType":"plus"}})"), snapshot), "Plus fixture should parse");
    Expect(ParseRateLimits(JsonObject::Parse(LR"({
      "rateLimits":{"primary":{"usedPercent":99,"windowDurationMins":300},"planType":"plus"},
      "rateLimitsByLimitId":{"codex":{"limitId":"codex","primary":{"usedPercent":0,"windowDurationMins":10080,"resetsAt":2000500000},"secondary":null,"planType":"prolite"}},
      "rateLimitResetCredits":{"availableCount":3,"credits":null}
    })"), snapshot), "weekly-only Pro should parse");
    Expect(!snapshot.fiveHour.present && !snapshot.fiveHour.resetsAt, "old five-hour quota must be removed after upgrade");
    Expect(snapshot.weekly.present && snapshot.weekly.RemainingRounded() == 100, "weekly primary must map by duration");
    Expect(snapshot.planType == L"prolite" && FormatPlanName(snapshot.planType) == L"Pro", "Pro plan name should be readable");
    Expect(snapshot.resetCreditsKnown && snapshot.resetCredits == 3, "reset count must survive a plan transition");
    Expect(!snapshot.stale && snapshot.updatedAt > 0, "valid weekly-only usage is a fresh reading");
}

void TestUnreportedAndUnsupportedLimits() {
    UsageSnapshot snapshot;
    Expect(ParseRateLimits(JsonObject::Parse(LR"({"rateLimits":{"primary":null,"secondary":null,"planType":"pro"},"rateLimitResetCredits":null})"), snapshot), "explicitly absent windows are valid");
    Expect(!snapshot.fiveHour.present && !snapshot.weekly.present, "absent windows must stay absent");
    Expect(!snapshot.resetCreditsKnown, "unreported resets must not be displayed as zero");
    Expect(!ParseRateLimits(JsonObject::Parse(LR"({"rateLimitsByLimitId":{"other-model":{"primary":{"usedPercent":20,"windowDurationMins":10080}}}})"), snapshot), "another model must not become Codex usage");
    Expect(!ParseRateLimits(JsonObject::Parse(LR"({"rateLimits":{"primary":{"windowDurationMins":10080}}})"), snapshot), "malformed windows must not be treated as absent");
    Expect(!ParseRateLimits(JsonObject::Parse(LR"({"rateLimits":{"primary":{"usedPercent":2,"windowDurationMins":15}}})"), snapshot), "unknown duration must report incompatibility");
}

// Each helper returns one fresh reading, then keeps rejecting reads until replaced.
int RunUsageFixture() {
    bool served = false;
    for (std::string line; std::getline(std::cin, line);) {
        auto request = JsonObject::Parse(winrt::to_hstring(line));
        if (!request.HasKey(L"id")) continue;
        int id = static_cast<int>(request.GetNamedNumber(L"id"));
        auto method = request.GetNamedString(L"method");
        if (method == L"initialize") {
            std::cout << "{\"id\":" << id << ",\"result\":{}}" << std::endl;
        } else if (method == L"account/rateLimits/read") {
            std::cout << "{\"id\":" << id
                << (served ? R"(,"error":{"code":-32603,"message":"usage unavailable"}})"
                           : R"(,"result":{"rateLimits":{"primary":{"usedPercent":25,"windowDurationMins":300}}}})")
                << std::endl;
            served = true;
        }
    }
    return 0;
}

void TestRpcRecovery() {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned readings = 0;
    CodexClient client([&](UsageSnapshot snapshot) {
        std::scoped_lock lock(mutex);
        if (!snapshot.stale && snapshot.fiveHour.present && snapshot.fiveHour.RemainingRounded() == 75) ++readings;
        changed.notify_all();
    }, [](bool, std::wstring) {}, [] {
        wchar_t self[32768]{};
        GetModuleFileNameW(nullptr, self, ARRAYSIZE(self));
        return std::wstring(self);
    });
    client.Start();
    std::unique_lock lock(mutex);
    Expect(changed.wait_for(lock, std::chrono::seconds(10), [&] { return readings == 1; }), "fixture must serve first reading");
    client.Refresh();
    Expect(changed.wait_for(lock, std::chrono::seconds(12), [&] { return readings >= 2; }),
        "a persistent RPC error must trigger automatic recovery with a fresh helper");
}

void TestLiveConnection() {
    std::mutex mutex;
    std::condition_variable ready;
    bool received = false;
    int readings = 0;
    UsageSnapshot reading;
    CodexClient client([&](UsageSnapshot snapshot) {
        std::scoped_lock lock(mutex);
        reading = std::move(snapshot);
        received = true;
        ++readings;
        ready.notify_all();
    }, [](bool, std::wstring) {});
    client.Start();
    {
        std::unique_lock lock(mutex);
        ready.wait_for(lock, std::chrono::seconds(30), [&] { return received; });
    }
    client.Refresh();
    {
        std::unique_lock lock(mutex);
        ready.wait_for(lock, std::chrono::seconds(25), [&] { return readings >= 2; });
    }
    client.Stop();
    Expect(received && !reading.stale, "native client must receive fresh authenticated usage within 30s");
    Expect(readings >= 2, "manual refresh must receive a second authenticated reading");
    std::wcout << L"LIVE plan=" << reading.planType << L" fiveHour=" << reading.fiveHour.present
        << L" weekly=" << reading.weekly.present << L" weeklyRemaining=" << reading.weekly.RemainingRounded()
        << L" resetsKnown=" << reading.resetCreditsKnown << L" resets=" << reading.resetCredits << L"\n";
}

void TestCountdownBoundaries() {
    const std::int64_t now = 1'000'000;
    Expect(FormatCountdown(now, now) == L"now", "elapsed countdown should be now");
    Expect(FormatCountdown(now + 1, now) == L"1m", "one second should round up to one minute");
    Expect(FormatCountdown(now + 3'900, now) == L"1h 5m", "hour countdown should format");
    Expect(FormatCountdown(now + 90'000, now) == L"1d 1h", "day countdown should format");
    Expect(FormatCountdown(std::nullopt, now) == L"—", "missing countdown should be dash");
    Expect(FormatCreditExpiryShort(std::nullopt) == L"—", "missing credit expiry should be a dash");
    const auto shortExpiry = FormatCreditExpiryShort(2'000'000'000);
    Expect(!shortExpiry.empty() && shortExpiry.find(L'·') == std::wstring::npos && shortExpiry.find(L',') == std::wstring::npos,
        "compact credit expiry should contain only the local month and day");
}

void TestUsageLevelBoundaries() {
    Expect(UsageLevelForRemaining(100.0) == UsageLevel::Normal, "100 percent should be normal");
    Expect(UsageLevelForRemaining(20.01) == UsageLevel::Normal, "above 20 percent should be normal");
    Expect(UsageLevelForRemaining(20.0) == UsageLevel::Warning, "20 percent should be warning");
    Expect(UsageLevelForRemaining(10.01) == UsageLevel::Warning, "above 10 percent should be warning");
    Expect(UsageLevelForRemaining(10.0) == UsageLevel::Critical, "10 percent should be critical");
    Expect(UsageLevelForRemaining(0.0) == UsageLevel::Critical, "zero percent should be critical");
}

void TestRunningChats() {
    auto home = std::filesystem::temp_directory_path() /
        (L"CodexUsageTaskbar-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    Expect(!std::filesystem::exists(home), "test folder must be new");
    std::filesystem::create_directories(home / L"thread-writer-locks");
    struct Cleanup { std::filesystem::path home; ~Cleanup() { std::error_code error; std::filesystem::remove_all(home, error); } } cleanup{home};
    auto execute = [](sqlite3* database, const char* sql) { Expect(sqlite3_exec(database, sql, nullptr, nullptr, nullptr) == SQLITE_OK, "fixture SQL must succeed"); };
    sqlite3* history = nullptr;
    sqlite3* metadata = nullptr;
    Expect(sqlite3_open16((home / L"thread_history_1.sqlite").c_str(), &history) == SQLITE_OK, "history fixture must open");
    Expect(sqlite3_open16((home / L"state_5.sqlite").c_str(), &metadata) == SQLITE_OK, "metadata fixture must open");
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> closeHistory(history, sqlite3_close), closeMetadata(metadata, sqlite3_close);
    execute(history, "PRAGMA journal_mode=WAL; CREATE TABLE thread_turns(thread_id TEXT, turn_id TEXT, rollout_ordinal INTEGER, status TEXT, completed_at INTEGER DEFAULT 100)");
    execute(metadata, "PRAGMA journal_mode=WAL; CREATE TABLE threads(id TEXT PRIMARY KEY, source TEXT, agent_path TEXT, archived INTEGER, rollout_path TEXT)");
    const char* first = "aaaaaaaa-0000-0000-0000-000000000001";
    const char* second = "aaaaaaaa-0000-0000-0000-000000000002";
    execute(metadata,
        "INSERT INTO threads(id,source,agent_path,archived) VALUES('aaaaaaaa-0000-0000-0000-000000000001','vscode',NULL,0),"
        "('aaaaaaaa-0000-0000-0000-000000000002','vscode',NULL,0),"
        "('aaaaaaaa-0000-0000-0000-000000000003','vscode',NULL,0),"
        "('aaaaaaaa-0000-0000-0000-000000000004','{subagent}',NULL,0),"
        "('aaaaaaaa-0000-0000-0000-000000000005','vscode',NULL,1),"
        "('aaaaaaaa-0000-0000-0000-000000000006','vscode','/root/helper',0)");
    execute(metadata, "UPDATE threads SET rollout_path='/fixture/rollout-2026-10-24T00-00-00-' || id || '.jsonl'");
    execute(metadata, "UPDATE threads SET rollout_path=rollout_path || '.zst' WHERE id='aaaaaaaa-0000-0000-0000-000000000003'");
    execute(history,
        "INSERT INTO thread_turns(thread_id,turn_id,rollout_ordinal,status) VALUES('aaaaaaaa-0000-0000-0000-000000000001','a',1,'inProgress'),"
        "('aaaaaaaa-0000-0000-0000-000000000002','b',1,'inProgress'),"
        "('aaaaaaaa-0000-0000-0000-000000000003','c',1,'inProgress'),"
        "('aaaaaaaa-0000-0000-0000-000000000003','d',2,'completed'),"
        "('aaaaaaaa-0000-0000-0000-000000000004','e',1,'inProgress'),"
        "('aaaaaaaa-0000-0000-0000-000000000005','f',1,'inProgress'),"
        "('aaaaaaaa-0000-0000-0000-000000000006','g',1,'inProgress')");
    struct Writer {
        HANDLE file = INVALID_HANDLE_VALUE;
        explicit Writer(const std::filesystem::path& path) {
            file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            OVERLAPPED overlapped{};
            Expect(file != INVALID_HANDLE_VALUE && LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                0, 1, 0, &overlapped), "fixture writer must hold a real OS lock");
        }
        void Release() { if (file != INVALID_HANDLE_VALUE) { CloseHandle(file); file = INVALID_HANDLE_VALUE; } }
        ~Writer() { Release(); }
    };
    auto path = [&](const char* id) { return home / L"thread-writer-locks" / (std::string(id) + ".lock"); };
    const std::vector<DWORD> owner{GetCurrentProcessId()};
    Expect(ReadRunningChatCount(home, owner) == 0u, "abandoned inProgress records without live locks must not count");
    Writer one(path(first)), old(path("aaaaaaaa-0000-0000-0000-000000000003")),
        child(path("aaaaaaaa-0000-0000-0000-000000000004")), archived(path("aaaaaaaa-0000-0000-0000-000000000005")),
        helper(path("aaaaaaaa-0000-0000-0000-000000000006"));
    Expect(ReadRunningChatCount(home, owner) == 1u, "only the live root chat with a current active turn must count");
    Expect(ReadRunningChatCount(home, {0}) == 0u, "a lock held outside the desktop runtime must not count");
    Writer two(path(second));
    Expect(ReadRunningChatCount(home, owner) == 2u, "two distinct running chats must count as two");
    CompletionTracker completions;
    Expect(completions.Observe(std::nullopt) == 0, "an unavailable reading cannot invent a completion");
    auto baseline = ReadCompletedChatTurns(home, owner, 0);
    Expect(baseline && baseline->size() == 1, "completion baseline excludes archived, child, and active turns");
    Expect(completions.Observe(baseline) == 0, "startup must never replay historical completions");
    one.Release();
    Expect(ReadRunningChatCount(home, owner) == 1u, "a runtime releasing its lock must remove a stale active record");
    Expect(completions.Observe(ReadCompletedChatTurns(home, owner, 0)) == 0,
        "a disappearing task or runtime is not a successful completion");
    execute(history, "UPDATE thread_turns SET status='interrupted' WHERE turn_id='b'");
    Expect(ReadRunningChatCount(home, owner) == 0u, "interrupted turns must disappear even while the chat stays loaded");
    Expect(completions.Observe(ReadCompletedChatTurns(home, owner, 0)) == 0, "interruption must not celebrate");
    execute(history, "UPDATE thread_turns SET status='failed' WHERE turn_id='b'");
    Expect(ReadRunningChatCount(home, owner) == 0u, "failed turns must not count");
    Expect(completions.Observe(ReadCompletedChatTurns(home, owner, 0)) == 0, "failure must not celebrate");
    execute(history, "UPDATE thread_turns SET status='completed' WHERE turn_id='b'");
    Expect(ReadRunningChatCount(home, owner) == 0u, "completed turns must not count");
    Expect(completions.Observe(ReadCompletedChatTurns(home, owner, 0)) == 1, "a successful desktop turn must celebrate");
    Expect(completions.NewThreads() == std::vector<std::wstring>{L"aaaaaaaa-0000-0000-0000-000000000002"},
        "a completion event must retain its sidebar chat ID for project resolution");
    Expect(completions.Observe(ReadCompletedChatTurns(home, owner, 0)) == 0, "a completion must celebrate only once");
    Expect(ReadCompletedChatTurns(home, owner, 101)->empty(), "completion cutoff must exclude older turns");
    Expect(ReadCompletedChatTurns(home, {0}, 0)->empty(), "CLI or unrelated locks cannot trigger confetti");
    execute(history,
        "INSERT INTO thread_turns(thread_id,turn_id,rollout_ordinal,status) VALUES"
        "('aaaaaaaa-0000-0000-0000-000000000002','quick-one',2,'completed'),"
        "('aaaaaaaa-0000-0000-0000-000000000002','quick-two',3,'completed')");
    Expect(completions.Observe(std::nullopt) == 0, "a database outage must leave completion memory intact");
    Expect(completions.Observe(ReadCompletedChatTurns(home, owner, 0)) == 2,
        "recover both quick completions between polls even if the running count is unchanged");
    execute(history, "DELETE FROM thread_turns WHERE turn_id IN ('quick-one','quick-two')");
    Expect(completions.Observe(ReadCompletedChatTurns(home, owner, 0)) == 0,
        "temporary absence of a record must not make old completions replay");
    execute(metadata,
        "UPDATE threads SET rollout_path='/fixture/rollout-2026-10-24T00-00-00-aaaaaaaa-0000-0000-0000-000000000002_bbbbbbbb-0000-0000-0000-000000000002.jsonl' "
        "WHERE id='aaaaaaaa-0000-0000-0000-000000000002'");
    execute(history,
        "UPDATE thread_turns SET status='interrupted' WHERE turn_id='b'; "
        "INSERT INTO thread_turns(thread_id,turn_id,rollout_ordinal,status) VALUES('bbbbbbbb-0000-0000-0000-000000000002','resumed',1,'inProgress')");
    Expect(ReadRunningChatCount(home, owner) == 1u,
        "a resumed runtime without its own metadata row or writer lock must count using its sidebar chat");
    Expect(ReadRunningChatCount(home, {0}) == 0u, "resumed chats must still require a desktop-owned writer lock");
    execute(history,
        "UPDATE thread_turns SET status='inProgress' WHERE turn_id='b'; "
        "UPDATE thread_turns SET status='completed' WHERE turn_id='resumed'");
    Expect(ReadRunningChatCount(home, owner) == 0u,
        "a superseded runtime's abandoned active turn must not override the current completed session");
    Expect(completions.Observe(ReadCompletedChatTurns(home, owner, 0)) == 1,
        "successful completion in a rotated runtime must map back to its desktop chat");
    Expect(completions.NewThreads() == std::vector<std::wstring>{L"aaaaaaaa-0000-0000-0000-000000000002"},
        "project matching must use the sidebar chat ID rather than its rotated runtime ID");
    execute(history, "UPDATE thread_turns SET status='inProgress' WHERE turn_id='resumed'");
    two.Release();
    Expect(ReadRunningChatCount(home, owner) == 0u, "resumed sessions without a live sidebar-chat lock must not count");
    execute(history, "UPDATE thread_turns SET status='completed' WHERE turn_id='resumed'");
    Expect(ReadCompletedChatTurns(home, owner, 0)->size() == 1,
        "closed desktop writers must not invent completion ownership");
    execute(metadata,
        "UPDATE threads SET rollout_path='/fixture/rollout-2026-10-24T00-00-00-aaaaaaaa-0000-0000-0000-000000000001_bbbbbbbb-0000-0000-0000-000000000002.jsonl' "
        "WHERE id='aaaaaaaa-0000-0000-0000-000000000002'");
    Expect(!ReadRunningChatCount(home, owner), "a rollout belonging to another sidebar chat must not invent a runtime mapping");
    Expect(!ReadCompletedChatTurns(home, owner, 0), "an invalid session mapping must make completion data unavailable");
    execute(history, "DROP TABLE thread_turns");
    Expect(!ReadRunningChatCount(home, owner), "an unsupported schema must be unavailable, not a made-up count");
    Expect(!ReadCompletedChatTurns(home, owner, 0), "an unsupported schema must never fire confetti");
    Expect(ReadRunningChatCount(home, {}) == 0u, "no desktop runtime means zero active desktop chats");
    Expect(!ReadRunningChatCount(home / L"missing", owner), "missing databases must be unavailable");
    Expect(!std::filesystem::exists(home / L"missing"), "monitoring must never create Codex state");
}
}

void TestProjectEffects();
void PreviewEffectSettings(const std::filesystem::path& output);

void TestConfettiVisuals(const std::filesystem::path& output);
void TestEffectSettingsWindow();
void TestReliability();
int RunReliabilityFixture(int argc, char** argv);

int main(int argc, char** argv) {
    int wideCount = 0;
    auto wideArgs = CommandLineToArgvW(GetCommandLineW(), &wideCount);
    if (wideArgs) {
        const auto helper = RunDiagnosticHelper(wideCount, wideArgs); LocalFree(wideArgs);
        if (helper >= 0) return helper;
    }
    const auto fixture = RunReliabilityFixture(argc, argv);
    if (fixture >= 0) return fixture;
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    try {
        if (argc == 2 && std::string(argv[1]) == "app-server") return RunUsageFixture();
        if (argc > 2 && std::string(argv[1]) == "--settings-preview") {
            PreviewEffectSettings(std::filesystem::path(argv[2])); return 0;
        }
        TestParsing();
        std::cout << "PASS  Parses rate-limit windows and reset credits\n";
        TestAlternativeShapeAndMissingBucket();
        std::cout << "PASS  Handles alternate shapes, clamping, missing buckets, and count-only credits\n";
        TestWeeklyOnlyProAndPlanTransition();
        std::cout << "PASS  Weekly-only Pro, bucket precedence, and Plus-to-Pro transition\n";
        TestUnreportedAndUnsupportedLimits();
        std::cout << "PASS  Unreported limits, unknown resets, and unsupported responses\n";
        TestRpcRecovery();
        std::cout << "PASS  Automatic usage recovery after persistent app-server RPC errors\n";
        TestCountdownBoundaries();
        std::cout << "PASS  Formats countdown boundaries\n";
        TestReliability();
        std::cout << "PASS  Bounded asynchronous error logs, responsive UI, hang capture, safe termination, and automatic restart\n";
        TestUsageLevelBoundaries();
        std::cout << "PASS  Applies normal, orange, and red usage thresholds\n";
        TestProjectEffects();
        std::cout << "PASS  Project effects: persistence, validation, stable IDs, typed names, migration aliases, and explicit membership\n";
        TestRunningChats();
        std::cout << "PASS  Running chats: resumed session IDs, real writer locks, desktop ownership, stale turns, interruption, failure, subagents, and schema errors\n";
        std::cout << "PASS  Completion notifications: startup baseline, deduplication, quick turns, recovery, rotated runtimes, and false-positive exclusions\n";
        if (argc > 2 && std::string(argv[1]) == "--visual") {
            TestConfettiVisuals(std::filesystem::path(argv[2]));
            std::cout << "PASS  Confetti rendering, per-display surfaces, click-through styles, focus preservation, reduced motion, coalescing, and resource cleanup\n";
            TestEffectSettingsWindow();
            std::cout << "PASS  Shared editor: switching projects, global-only save, custom messages, and invalid input preservation\n";
        }
        if (argc > 1 && std::string(argv[1]) == "--live") {
            TestLiveConnection();
            std::cout << "PASS  Authenticated native app-server connection\n";
            auto count = ReadRunningChatCount(CodexHome(), DesktopRuntimeProcessIds());
            Expect(count.has_value(), "live desktop chat count must be available");
            std::cout << "LIVE runningChats=" << *count << "\n";
            auto completed = ReadCompletedChatTurns(CodexHome(), DesktopRuntimeProcessIds(), UnixNow() - 300);
            Expect(completed.has_value(), "live desktop completion data must be available");
            std::cout << "PASS  Read-only live desktop completion schema and ownership checks\n";
        }
        std::cout << "\nAll native self-tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL  " << error.what() << "\n";
        return 1;
    }
}
