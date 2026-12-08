#include "Usage.h"
#include "Diagnostics.h"

#include <ShlObj.h>
#include <fstream>
#include <sstream>
#include <vector>

using namespace winrt;
using namespace Windows::Data::Json;

namespace {
constexpr int FiveHourMinutes = 300;
constexpr int WeeklyMinutes = 10'080;

bool TryObject(const JsonObject& parent, const wchar_t* name, JsonObject& value) {
    if (!parent.HasKey(name)) return false;
    try {
        auto candidate = parent.GetNamedValue(name);
        if (candidate.ValueType() != JsonValueType::Object) return false;
        value = candidate.GetObject();
        return true;
    } catch (...) {
        return false;
    }
}

bool TryNumber(const JsonObject& parent, const wchar_t* name, double& value) {
    if (!parent.HasKey(name)) return false;
    try {
        auto candidate = parent.GetNamedValue(name);
        if (candidate.ValueType() != JsonValueType::Number) return false;
        value = candidate.GetNumber();
        return true;
    } catch (...) {
        return false;
    }
}

std::wstring ReadString(const JsonObject& parent, const wchar_t* name) {
    if (!parent.HasKey(name)) return {};
    try {
        auto candidate = parent.GetNamedValue(name);
        return candidate.ValueType() == JsonValueType::String
            ? std::wstring(candidate.GetString()) : std::wstring{};
    } catch (...) {
        return {};
    }
}

void ReadLimit(const JsonObject& rateLimits, const wchar_t* name, std::vector<LimitWindow>& windows) {
    JsonObject value{nullptr};
    if (!TryObject(rateLimits, name, value)) return;
    double used = 0.0;
    double duration = 0.0;
    if (!TryNumber(value, L"usedPercent", used) || !TryNumber(value, L"windowDurationMins", duration)) return;

    LimitWindow limit;
    limit.present = true;
    limit.usedPercent = used;
    limit.durationMinutes = static_cast<int>(std::lround(duration));
    double reset = 0.0;
    if (TryNumber(value, L"resetsAt", reset) && reset > 0) {
        limit.resetsAt = static_cast<std::int64_t>(reset);
    }
    windows.push_back(limit);
}

std::wstring LocalAppDataDirectory() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &raw))) return {};
    std::wstring path(raw);
    CoTaskMemFree(raw);
    path += L"\\CodexUsageTaskbar";
    return path;
}

std::wstring CachePath() {
    auto directory = LocalAppDataDirectory();
    return directory.empty() ? std::wstring{} : directory + L"\\usage-cache-native.json";
}

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0) return {};
    std::wstring result(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), count);
    return result;
}

std::string WideToUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string result(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), count, nullptr, nullptr);
    return result;
}

JsonObject LimitToJson(const LimitWindow& limit) {
    JsonObject object;
    object.Insert(L"present", JsonValue::CreateBooleanValue(limit.present));
    object.Insert(L"used", JsonValue::CreateNumberValue(limit.usedPercent));
    object.Insert(L"duration", JsonValue::CreateNumberValue(limit.durationMinutes));
    if (limit.resetsAt) object.Insert(L"reset", JsonValue::CreateNumberValue(static_cast<double>(*limit.resetsAt)));
    return object;
}

LimitWindow LimitFromJson(const JsonObject& object) {
    LimitWindow limit;
    try { limit.present = object.GetNamedBoolean(L"present", false); } catch (...) {}
    double value = 0.0;
    if (TryNumber(object, L"used", value)) limit.usedPercent = value;
    if (TryNumber(object, L"duration", value)) limit.durationMinutes = static_cast<int>(std::lround(value));
    if (TryNumber(object, L"reset", value) && value > 0) limit.resetsAt = static_cast<std::int64_t>(value);
    return limit;
}

std::wstring FormatLocal(std::int64_t unixSeconds, bool includeYear) {
    constexpr std::uint64_t EpochDifference = 11'644'473'600ULL;
    const auto ticks = (static_cast<std::uint64_t>(unixSeconds) + EpochDifference) * 10'000'000ULL;
    FILETIME utc{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    FILETIME local{};
    SYSTEMTIME system{};
    if (!FileTimeToLocalFileTime(&utc, &local) || !FileTimeToSystemTime(&local, &system)) return L"unavailable";

    wchar_t date[96]{};
    wchar_t time[64]{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &system, includeYear ? L"MMM d, yyyy" : L"ddd, MMM d", date, ARRAYSIZE(date), nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &system, L"h:mm tt", time, ARRAYSIZE(time));
    return std::wstring(date) + L" · " + time;
}
}

std::int64_t UnixNow() noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

UsageLevel UsageLevelForRemaining(double remainingPercent) noexcept {
    if (remainingPercent <= 10.0) return UsageLevel::Critical;
    if (remainingPercent <= 20.0) return UsageLevel::Warning;
    return UsageLevel::Normal;
}

bool ParseRateLimits(const JsonObject& result, UsageSnapshot& snapshot) {
    JsonObject rateLimits{nullptr};
    JsonObject byId{nullptr};
    // The named Codex bucket is authoritative; another model's limits must not
    // replace it merely because that bucket happens to be first in the map.
    if (TryObject(result, L"rateLimitsByLimitId", byId)) TryObject(byId, L"codex", rateLimits);
    if (!rateLimits) TryObject(result, L"rateLimits", rateLimits);
    if (!rateLimits) return false;
    const auto limitId = ReadString(rateLimits, L"limitId");
    if (!limitId.empty() && limitId != L"codex") return false;
    if (!rateLimits.HasKey(L"primary") && !rateLimits.HasKey(L"secondary")) return false;

    std::vector<LimitWindow> windows;
    ReadLimit(rateLimits, L"primary", windows);
    ReadLimit(rateLimits, L"secondary", windows);
    // A valid response with null windows means no quota window was reported,
    // not zero remaining and not an unlimited allowance.
    if (windows.empty()) {
        for (const auto* name : {L"primary", L"secondary"}) {
            if (rateLimits.HasKey(name) && rateLimits.GetNamedValue(name).ValueType() != JsonValueType::Null) return false;
        }
    }

    snapshot = {};
    for (const auto& window : windows) {
        if (window.durationMinutes == FiveHourMinutes) snapshot.fiveHour = window;
        if (window.durationMinutes == WeeklyMinutes) snapshot.weekly = window;
    }
    snapshot.planType = ReadString(rateLimits, L"planType");
    snapshot.updatedAt = UnixNow();
    snapshot.stale = false;

    JsonObject credits{nullptr};
    if (TryObject(result, L"rateLimitResetCredits", credits)) {
        double count = 0.0;
        if (TryNumber(credits, L"availableCount", count)) {
            snapshot.resetCredits = std::max(0, static_cast<int>(std::lround(count)));
            snapshot.resetCreditsKnown = true;
        }
        if (credits.HasKey(L"credits")) {
            try {
                auto array = credits.GetNamedArray(L"credits");
                for (const auto& value : array) {
                    if (value.ValueType() != JsonValueType::Object) continue;
                    auto credit = value.GetObject();
                    if (_wcsicmp(ReadString(credit, L"status").c_str(), L"available") != 0) continue;
                    double expires = 0.0;
                    if (!TryNumber(credit, L"expiresAt", expires)) continue;
                    auto expiry = static_cast<std::int64_t>(expires);
                    if (expiry <= snapshot.updatedAt) continue;
                    if (!snapshot.earliestCreditExpiry || expiry < *snapshot.earliestCreditExpiry) snapshot.earliestCreditExpiry = expiry;
                }
            } catch (...) {}
        }
    }
    return windows.empty() || snapshot.fiveHour.present || snapshot.weekly.present;
}

std::wstring FormatCountdown(const std::optional<std::int64_t>& resetAt, std::int64_t now) {
    if (!resetAt) return L"—";
    auto remaining = *resetAt - now;
    if (remaining <= 0) return L"now";
    const auto days = remaining / 86'400;
    const auto hours = (remaining % 86'400) / 3'600;
    const auto minutes = (remaining % 3'600 + 59) / 60;
    if (days >= 1) return std::to_wstring(days) + L"d " + std::to_wstring(hours) + L"h";
    if (remaining >= 3'600) return std::to_wstring(remaining / 3'600) + L"h " + std::to_wstring((remaining % 3'600) / 60) + L"m";
    return std::to_wstring(std::max<std::int64_t>(1, minutes)) + L"m";
}

std::wstring FormatExactReset(const std::optional<std::int64_t>& resetAt) {
    return resetAt ? FormatLocal(*resetAt, false) : L"Reset time unavailable";
}

std::wstring FormatCreditExpiry(const std::optional<std::int64_t>& expiry) {
    return expiry ? FormatLocal(*expiry, true) : L"Expiration unavailable";
}

std::wstring FormatCreditExpiryShort(const std::optional<std::int64_t>& expiry) {
    if (!expiry) return L"—";
    const auto local = FormatLocal(*expiry, true);
    return local.substr(0, local.find(L','));
}

std::wstring FormatLastUpdated(std::int64_t updatedAt, std::int64_t now) {
    if (updatedAt <= 0) return L"Waiting for Codex";
    auto elapsed = std::max<std::int64_t>(0, now - updatedAt);
    if (elapsed < 60) return L"Updated just now";
    if (elapsed < 3'600) return L"Updated " + std::to_wstring(std::max<std::int64_t>(1, elapsed / 60)) + L"m ago";
    return L"Updated " + FormatLocal(updatedAt, false).substr(FormatLocal(updatedAt, false).find(L"·") + 2);
}

std::wstring Capitalize(std::wstring value) {
    if (!value.empty()) value[0] = static_cast<wchar_t>(towupper(value[0]));
    return value;
}

std::wstring FormatPlanName(const std::wstring& planType) {
    if (planType == L"prolite" || planType == L"pro") return L"Pro";
    return Capitalize(planType);
}

bool LoadUsageCache(UsageSnapshot& snapshot) {
    auto path = CachePath();
    if (path.empty()) return false;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return false;
    std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    try {
        auto root = JsonObject::Parse(Utf8ToWide(text));
        JsonObject value{nullptr};
        if (TryObject(root, L"five", value)) snapshot.fiveHour = LimitFromJson(value);
        if (TryObject(root, L"week", value)) snapshot.weekly = LimitFromJson(value);
        snapshot.planType = ReadString(root, L"plan");
        double number = 0.0;
        if (TryNumber(root, L"credits", number)) {
            snapshot.resetCredits = std::max(0, static_cast<int>(std::lround(number)));
            snapshot.resetCreditsKnown = true;
        }
        if (TryNumber(root, L"expiry", number) && number > 0) snapshot.earliestCreditExpiry = static_cast<std::int64_t>(number);
        if (TryNumber(root, L"updated", number)) snapshot.updatedAt = static_cast<std::int64_t>(number);
        snapshot.stale = true;
        snapshot.error = L"Waiting for a fresh Codex reading.";
        return snapshot.updatedAt > 0;
    } catch (...) {
        LogDiagnostic(L"cache", L"saved usage could not be parsed");
        return false;
    }
}

void SaveUsageCache(const UsageSnapshot& snapshot) {
    DiagnosticScope timing(L"cache", L"save");
    try {
        auto directory = LocalAppDataDirectory();
        auto path = CachePath();
        if (directory.empty() || path.empty()) return;
        CreateDirectoryW(directory.c_str(), nullptr);
        JsonObject root;
        root.Insert(L"five", LimitToJson(snapshot.fiveHour));
        root.Insert(L"week", LimitToJson(snapshot.weekly));
        root.Insert(L"plan", JsonValue::CreateStringValue(snapshot.planType));
        if (snapshot.resetCreditsKnown) root.Insert(L"credits", JsonValue::CreateNumberValue(snapshot.resetCredits));
        if (snapshot.earliestCreditExpiry) root.Insert(L"expiry", JsonValue::CreateNumberValue(static_cast<double>(*snapshot.earliestCreditExpiry)));
        root.Insert(L"updated", JsonValue::CreateNumberValue(static_cast<double>(snapshot.updatedAt)));
        auto utf8 = WideToUtf8(std::wstring(root.Stringify()));
        auto temporary = path + L".tmp";
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
        stream.close();
        if (!stream) { LogDiagnostic(L"cache", L"usage cache write failed"); return; }
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            LogDiagnostic(L"cache", L"usage cache replacement failed", GetLastError());
    } catch (...) {
        LogDiagnostic(L"cache", L"usage cache save exception");
    }
}
