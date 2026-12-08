#include "Effects.h"
#include "Diagnostics.h"

#include <windows.h>
#include <ShlObj.h>
#include <winsqlite/winsqlite3.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>

using namespace winrt;
using namespace Windows::Data::Json;

const std::array<EffectTheme, 5>& EffectThemes() {
    static const std::array<EffectTheme, 5> themes{{
        {L"aurora", L"Aurora", {{{.24f,.89f,.74f,1},{.97f,.77f,.33f,1},{1,.46f,.45f,1},{.71f,.57f,.98f,1},{.34f,.76f,1,1},{1,.68f,.83f,1},{1,.94f,.71f,1}}}},
        {L"ocean", L"Ocean", {{{.27f,.76f,1,1},{.26f,.93f,.86f,1},{.39f,.54f,1,1},{.68f,.89f,1,1},{.28f,.65f,.87f,1},{.59f,.98f,.83f,1},{.84f,.96f,1,1}}}},
        {L"sunset", L"Sunset", {{{1,.58f,.32f,1},{1,.34f,.49f,1},{1,.79f,.39f,1},{.92f,.44f,.70f,1},{1,.72f,.62f,1},{.78f,.46f,.93f,1},{1,.94f,.77f,1}}}},
        {L"orchid", L"Orchid", {{{.72f,.55f,1,1},{.97f,.50f,.84f,1},{.50f,.60f,1,1},{.86f,.73f,1,1},{1,.73f,.90f,1},{.62f,.84f,1,1},{.95f,.89f,1,1}}}},
        {L"gold", L"Golden", {{{1,.77f,.30f,1},{1,.90f,.57f,1},{.95f,.57f,.27f,1},{1,.96f,.81f,1},{.80f,.64f,.38f,1},{1,.79f,.57f,1},{1,.99f,.92f,1}}}}
    }};
    return themes;
}

size_t ThemeIndex(const std::wstring& id) {
    const auto& themes = EffectThemes();
    auto found = std::find_if(themes.begin(), themes.end(), [&](const auto& theme) { return id == theme.id; });
    return found == themes.end() ? themes.size() : static_cast<size_t>(found - themes.begin());
}

namespace {
JsonObject ReadJson(const std::filesystem::path& path) {
    std::error_code ec;
    auto size = std::filesystem::file_size(path, ec);
    if (ec || size > 16 * 1024 * 1024) throw std::runtime_error("Cannot read settings");
    std::ifstream input(path, std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (!input || data.empty()) throw std::runtime_error("Cannot read settings");
    if (data.starts_with("\xEF\xBB\xBF")) data.erase(0, 3);
    return JsonObject::Parse(to_hstring(data));
}
std::wstring String(const JsonObject& object, const wchar_t* name) { return object.GetNamedString(name, L"").c_str(); }
JsonValue Text(const std::wstring& text) { return JsonValue::CreateStringValue(text); }
}

std::filesystem::path EffectConfigPath() {
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &local))) return {};
    auto path = std::filesystem::path(local) / L"CodexUsageTaskbar" / L"completion-effects.json";
    CoTaskMemFree(local);
    return path;
}

void ApplyEffectAppearance(ProjectEffect& rule, const EffectAppearance& appearance) {
    rule.textSize = appearance.textSize;
    rule.textDurationSeconds = appearance.textDurationSeconds;
    rule.textDelaySeconds = appearance.textDelaySeconds;
}

bool ValidateEffectAppearance(const EffectAppearance& appearance, std::wstring& error) {
    if (appearance.textSize < ProjectEffect::MinTextSize || appearance.textSize > ProjectEffect::MaxTextSize)
        error = L"Enter a text size from 48 to 320 pixels.";
    else if (!std::isfinite(appearance.textDurationSeconds) || appearance.textDurationSeconds < ProjectEffect::MinTextDuration ||
        appearance.textDurationSeconds > ProjectEffect::MaxTextDuration) error = L"Enter a text duration from 0.5 to 30 seconds.";
    else if (!std::isfinite(appearance.textDelaySeconds) || appearance.textDelaySeconds < ProjectEffect::MinTextDelay ||
        appearance.textDelaySeconds > ProjectEffect::MaxTextDelay) error = L"Enter a name delay from 0 to 5 seconds.";
    else { error.clear(); return true; }
    return false;
}

bool ValidateProjectEffect(const ProjectEffect& rule, std::wstring& error) {
    unsigned lines = 1;
    for (size_t i = 0; i < rule.text.size(); ++i) if (rule.text[i] == L'\n' ||
        (rule.text[i] == L'\r' && (i + 1 == rule.text.size() || rule.text[i + 1] != L'\n'))) ++lines;
    if (rule.projectName.empty() || rule.projectName.size() > 160 || rule.projectName.find_first_of(L"\r\n\t") != std::wstring::npos)
        error = L"Enter a project name (up to 160 characters).";
    else if (rule.text.size() > 120 || (rule.showText && rule.text.find_first_not_of(L" \t\r\n") == std::wstring::npos))
        error = L"Enter screen text (up to 120 characters).";
    else if (rule.theme >= EffectThemes().size()) error = L"Choose one of the five color themes.";
    else if (lines > 4) error = L"Use up to four lines in the screen text.";
    else return ValidateEffectAppearance({rule.textSize, rule.textDurationSeconds, rule.textDelaySeconds}, error);
    return false;
}

EffectProfiles LoadEffectProfiles(const std::filesystem::path& path) {
    EffectProfiles result;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) && !ec) return result;
    try {
        auto json = ReadJson(path);
        const auto version = json.GetNamedNumber(L"version");
        if (version != 1 && version != 2) throw std::runtime_error("Unsupported version");
        if (version == 2) {
            auto appearance = json.GetNamedObject(L"appearance");
            const auto size = appearance.GetNamedNumber(L"textSize");
            result.appearance.textSize = size >= ProjectEffect::MinTextSize && size <= ProjectEffect::MaxTextSize &&
                std::floor(size) == size ? static_cast<unsigned>(size) : 0;
            result.appearance.textDurationSeconds = appearance.GetNamedNumber(L"textDurationSeconds");
            result.appearance.textDelaySeconds = appearance.GetNamedNumber(L"textDelaySeconds");
            std::wstring error;
            if (!ValidateEffectAppearance(result.appearance, error)) throw std::runtime_error("Invalid appearance");
        }
        for (const auto& value : json.GetNamedArray(L"projects")) {
            auto item = value.GetObject();
            ProjectEffect rule{String(item, L"projectId"), String(item, L"projectName"), String(item, L"text"),
                ThemeIndex(String(item, L"theme")), item.GetNamedBoolean(L"showText", true)};
            const double textSize = item.GetNamedNumber(L"textSize", ProjectEffect::DefaultTextSize);
            rule.textSize = textSize >= ProjectEffect::MinTextSize && textSize <= ProjectEffect::MaxTextSize &&
                std::floor(textSize) == textSize ? static_cast<unsigned>(textSize) : 0;
            rule.textDurationSeconds = item.GetNamedNumber(L"textDurationSeconds", ProjectEffect::DefaultTextDuration);
            if (version == 2) ApplyEffectAppearance(rule, result.appearance);
            std::wstring error;
            if (!ValidateProjectEffect(rule, error) || FindProjectEffect(result.rules, {rule.projectId, rule.projectName}))
                throw std::runtime_error("Invalid or duplicate project rule");
            result.rules.push_back(std::move(rule));
        }
        // Older files stored these per project. Preserve the first saved
        // project's preferences as the shared starting point, without rewriting.
        if (version == 1 && !result.rules.empty()) {
            result.appearance.textSize = result.rules.front().textSize;
            result.appearance.textDurationSeconds = result.rules.front().textDurationSeconds;
        }
        for (auto& rule : result.rules) ApplyEffectAppearance(rule, result.appearance);
    } catch (...) {
        result.rules.clear();
        result.appearance = {};
        result.error = L"The effects file could not be read. Fix completion-effects.json, then reopen settings. Your file has been preserved.";
    }
    return result;
}

bool SaveEffectProfiles(const std::filesystem::path& path, const std::vector<ProjectEffect>& rules,
    std::wstring& error, const EffectAppearance& appearance) {
    if (!ValidateEffectAppearance(appearance, error)) return false;
    auto temporary = path;
    temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
    try {
        JsonArray projects;
        std::vector<ProjectEffect> checked;
        for (auto rule : rules) {
            ApplyEffectAppearance(rule, appearance);
            if (!ValidateProjectEffect(rule, error)) return false;
            if (FindProjectEffect(checked, {rule.projectId, rule.projectName})) { error = L"Each project can have only one rule."; return false; }
            checked.push_back(rule);
            JsonObject item;
            item.Insert(L"projectId", Text(rule.projectId)); item.Insert(L"projectName", Text(rule.projectName));
            item.Insert(L"text", Text(rule.text)); item.Insert(L"theme", Text(EffectThemes()[rule.theme].id));
            item.Insert(L"showText", JsonValue::CreateBooleanValue(rule.showText));
            projects.Append(item);
        }
        JsonObject document;
        JsonObject shared;
        shared.Insert(L"textSize", JsonValue::CreateNumberValue(appearance.textSize));
        shared.Insert(L"textDurationSeconds", JsonValue::CreateNumberValue(appearance.textDurationSeconds));
        shared.Insert(L"textDelaySeconds", JsonValue::CreateNumberValue(appearance.textDelaySeconds));
        document.Insert(L"version", JsonValue::CreateNumberValue(2)); document.Insert(L"projects", projects);
        document.Insert(L"appearance", shared);
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        auto data = to_string(document.Stringify());
        output.write(data.data(), static_cast<std::streamsize>(data.size()));
        output.flush();
        if (!output.good()) throw std::runtime_error("Cannot write settings");
        output.close();
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot replace settings");
        error.clear(); return true;
    } catch (...) {
        std::error_code ec; std::filesystem::remove(temporary, ec);
        error = L"Could not save effects. Check that the settings folder is writable and try again.";
        return false;
    }
}

const ProjectEffect* FindProjectEffect(const std::vector<ProjectEffect>& rules, const ProjectIdentity& project) {
    if (project.id.empty() && project.name.empty()) return nullptr;
    for (const auto& rule : rules) if (!project.id.empty() && rule.projectId == project.id) return &rule;
    for (const auto& rule : rules) if (rule.projectId.empty() && !project.name.empty() &&
        _wcsicmp(rule.projectName.c_str(), project.name.c_str()) == 0) return &rule;
    return nullptr;
}

ProjectIdentity ProjectCatalog::Resolve(const std::wstring& threadId) const {
    if (projectless.contains(threadId)) return {};
    auto native = nativeAssignments.find(threadId);
    auto legacy = assignments.find(threadId);
    std::wstring id = native != nativeAssignments.end() ? native->second : legacy != assignments.end() ? legacy->second : L"";
    if (auto alias = aliases.find(id); alias != aliases.end()) id = alias->second;
    auto found = projects.find(id);
    return found == projects.end() ? ProjectIdentity{} : found->second;
}

ProjectCatalog ReadProjectCatalog(const std::filesystem::path& home) {
    ProjectCatalog result;
    const auto global = home / L".codex-global-state.json";
    std::error_code ec;
    if (std::filesystem::exists(global, ec)) {
        try {
            auto state = ReadJson(global);
            if (state.HasKey(L"local-projects")) for (const auto& pair : state.GetNamedObject(L"local-projects")) {
                auto project = pair.Value().GetObject();
                auto id = std::wstring(pair.Key());
                result.projects[id] = {id, String(project, L"name")};
            }
            if (state.HasKey(L"app-server-project-id-by-legacy-project-id-by-host")) {
                const auto hostKey = L"local:" + home.wstring();
                auto hosts = state.GetNamedObject(L"app-server-project-id-by-legacy-project-id-by-host");
                if (hosts.HasKey(hostKey)) for (const auto& pair : hosts.GetNamedObject(hostKey))
                    result.aliases[std::wstring(pair.Value().GetString())] = std::wstring(pair.Key());
            }
            if (state.HasKey(L"thread-project-assignments")) for (const auto& pair : state.GetNamedObject(L"thread-project-assignments")) {
                auto assignment = pair.Value().GetObject();
                if (String(assignment, L"projectKind") == L"local") result.assignments[std::wstring(pair.Key())] = String(assignment, L"projectId");
            }
            if (state.HasKey(L"projectless-thread-ids")) for (const auto& value : state.GetNamedArray(L"projectless-thread-ids"))
                result.projectless.insert(std::wstring(value.GetString()));
        } catch (...) {
            // Do not guess membership from another source when the desktop's
            // migration/assignment data exists but cannot be read consistently.
            result = {}; result.error = L"Codex project data is unavailable. Reopen settings after Codex finishes updating.";
            return result;
        }
    }
    sqlite3* raw = nullptr;
    const auto filename = (home / L"state_5.sqlite").u8string();
    const int opened = sqlite3_open_v2(reinterpret_cast<const char*>(filename.c_str()), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
    if (opened == SQLITE_OK) {
        sqlite3_busy_timeout(raw, 100);
        auto query = [&](const char* sql, auto row) {
            sqlite3_stmt* rawStatement = nullptr;
            if (sqlite3_prepare_v2(raw, sql, -1, &rawStatement, nullptr) != SQLITE_OK) return;
            std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(rawStatement, sqlite3_finalize);
            while (sqlite3_step(rawStatement) == SQLITE_ROW) {
                const auto* first = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(rawStatement, 0));
                const auto* second = reinterpret_cast<const wchar_t*>(sqlite3_column_text16(rawStatement, 1));
                if (first && second) row(std::wstring(first), std::wstring(second));
            }
        };
        query("SELECT id,name FROM projects", [&](std::wstring id, std::wstring name) {
            auto alias = result.aliases.find(id);
            if (alias != result.aliases.end()) id = alias->second;
            if (!result.projects.contains(id)) result.projects[id] = {id, name};
        });
        query("SELECT id,project_id FROM threads WHERE project_id IS NOT NULL", [&](std::wstring thread, std::wstring id) {
            result.nativeAssignments[thread] = id;
        });
    }
    return result;
}

std::vector<std::pair<ProjectEffect, unsigned>> ResolveCompletionEffects(const std::filesystem::path& home,
    const std::filesystem::path& settings, const std::vector<std::wstring>& threads) {
    std::vector<std::pair<ProjectEffect, unsigned>> groups;
    if (threads.empty()) return groups;
    const auto profiles = LoadEffectProfiles(settings);
    const auto catalog = ReadProjectCatalog(home);
    if (!profiles.error.empty()) LogDiagnostic(L"effects", L"settings unreadable; using default effect");
    if (!catalog.error.empty()) LogDiagnostic(L"effects", L"project membership unavailable; using generic effect");
    for (const auto& thread : threads) {
        const auto project = catalog.Resolve(thread);
        ProjectEffect effect;
        if (const auto* rule = FindProjectEffect(profiles.rules, project)) { effect = *rule; effect.projectName = project.name; }
        ApplyEffectAppearance(effect, profiles.appearance);
        auto group = std::find_if(groups.begin(), groups.end(), [&](const auto& entry) { return entry.first == effect; });
        if (group == groups.end()) groups.emplace_back(effect, 1); else ++group->second;
    }
    return groups;
}
