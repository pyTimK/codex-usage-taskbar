#pragma once

#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

struct LimitWindow {
    bool present = false;
    double usedPercent = 0.0;
    int durationMinutes = 0;
    std::optional<std::int64_t> resetsAt;

    [[nodiscard]] double Remaining() const noexcept {
        return std::clamp(100.0 - usedPercent, 0.0, 100.0);
    }
    [[nodiscard]] int RemainingRounded() const noexcept {
        return static_cast<int>(std::floor(Remaining() + 0.5));
    }
};

enum class UsageLevel {
    Normal,
    Warning,
    Critical,
};

struct UsageSnapshot {
    LimitWindow fiveHour;
    LimitWindow weekly;
    std::wstring planType;
    int resetCredits = 0;
    bool resetCreditsKnown = false;
    std::optional<std::int64_t> earliestCreditExpiry;
    std::int64_t updatedAt = 0;
    bool stale = true;
    std::wstring error;
};

std::int64_t UnixNow() noexcept;
UsageLevel UsageLevelForRemaining(double remainingPercent) noexcept;
bool ParseRateLimits(const winrt::Windows::Data::Json::JsonObject& result, UsageSnapshot& snapshot);
std::wstring FormatCountdown(const std::optional<std::int64_t>& resetAt, std::int64_t now);
std::wstring FormatExactReset(const std::optional<std::int64_t>& resetAt);
std::wstring FormatCreditExpiry(const std::optional<std::int64_t>& expiry);
std::wstring FormatCreditExpiryShort(const std::optional<std::int64_t>& expiry);
std::wstring FormatLastUpdated(std::int64_t updatedAt, std::int64_t now);
std::wstring Capitalize(std::wstring value);
std::wstring FormatPlanName(const std::wstring& planType);
bool LoadUsageCache(UsageSnapshot& snapshot);
void SaveUsageCache(const UsageSnapshot& snapshot);
