#include "..\src\Usage.h"
#include "..\src\CodexClient.h"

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
}

int main(int argc, char** argv) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    try {
        TestParsing();
        std::cout << "PASS  Parses rate-limit windows and reset credits\n";
        TestAlternativeShapeAndMissingBucket();
        std::cout << "PASS  Handles alternate shapes, clamping, missing buckets, and count-only credits\n";
        TestWeeklyOnlyProAndPlanTransition();
        std::cout << "PASS  Weekly-only Pro, bucket precedence, and Plus-to-Pro transition\n";
        TestUnreportedAndUnsupportedLimits();
        std::cout << "PASS  Unreported limits, unknown resets, and unsupported responses\n";
        TestCountdownBoundaries();
        std::cout << "PASS  Formats countdown boundaries\n";
        TestUsageLevelBoundaries();
        std::cout << "PASS  Applies normal, orange, and red usage thresholds\n";
        if (argc > 1 && std::string(argv[1]) == "--live") {
            TestLiveConnection();
            std::cout << "PASS  Authenticated native app-server connection\n";
        }
        std::cout << "\nAll native self-tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL  " << error.what() << "\n";
        return 1;
    }
}
