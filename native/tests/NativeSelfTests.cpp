#include "..\src\Usage.h"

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

void TestCountdownBoundaries() {
    const std::int64_t now = 1'000'000;
    Expect(FormatCountdown(now, now) == L"now", "elapsed countdown should be now");
    Expect(FormatCountdown(now + 1, now) == L"1m", "one second should round up to one minute");
    Expect(FormatCountdown(now + 3'900, now) == L"1h 5m", "hour countdown should format");
    Expect(FormatCountdown(now + 90'000, now) == L"1d 1h", "day countdown should format");
    Expect(FormatCountdown(std::nullopt, now) == L"—", "missing countdown should be dash");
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

int main() {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    try {
        TestParsing();
        std::cout << "PASS  Parses rate-limit windows and reset credits\n";
        TestAlternativeShapeAndMissingBucket();
        std::cout << "PASS  Handles alternate shapes, clamping, missing buckets, and count-only credits\n";
        TestCountdownBoundaries();
        std::cout << "PASS  Formats countdown boundaries\n";
        TestUsageLevelBoundaries();
        std::cout << "PASS  Applies normal, orange, and red usage thresholds\n";
        std::cout << "\nAll native self-tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL  " << error.what() << "\n";
        return 1;
    }
}
