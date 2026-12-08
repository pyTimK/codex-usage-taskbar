#include "../src/Effects.h"
#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <limits>

namespace {
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
std::string Read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {(std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>()};
}
void Write(const std::filesystem::path& path, const char* contents) { std::ofstream(path, std::ios::binary) << contents; }
}

void TestProjectEffects() {
    auto root = std::filesystem::temp_directory_path() / (L"CodexEffects-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root);
    struct Cleanup { std::filesystem::path root; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(root, ec); } } cleanup{root};
    auto config = root / L"settings" / L"completion-effects.json";
    Check(LoadEffectProfiles(config).rules.empty() && !std::filesystem::exists(config), "reading absent profiles must not create files");
    std::vector<ProjectEffect> rules{{L"axel-id", L"Axel", L"Axel ready ✓\nAll clear", 2, true},
        {L"", L"Blanco", L"Blanco finished", 1, false}};
    const EffectAppearance appearance{248, 7.5, 0.35};
    for (auto& rule : rules) ApplyEffectAppearance(rule, appearance);
    std::wstring error;
    Check(SaveEffectProfiles(config, rules, error, appearance), "project profiles must save atomically");
    auto loaded = LoadEffectProfiles(config);
    Check(loaded.error.empty() && loaded.rules == rules && loaded.appearance == appearance,
        "Unicode, messages, palettes, and shared size, duration, and name delay must round trip");
    Check(Read(config).find("\"version\":2") != std::string::npos &&
        Read(config).find("textDelaySeconds") == Read(config).rfind("textDelaySeconds"),
        "shared appearance must be stored once rather than duplicated per project");
    Check(FindProjectEffect(loaded.rules, {L"axel-id", L"Axel renamed"})->text == rules[0].text,
        "selected projects must match stable identity after a rename");
    Check(FindProjectEffect(loaded.rules, {L"new-id", L"bLaNcO"}) == &loaded.rules[1], "typed project names must match exactly without case sensitivity");
    Check(!FindProjectEffect(loaded.rules, {L"other-id", L"Axel"}), "an unrelated project with the same name must not match an ID-bound rule");
    Check(!FindProjectEffect(loaded.rules, {L"", L"BlancoNextJS"}), "typed names must not act as prefixes or directory matches");
    Write(config, R"({"version":1,"projects":[{"projectId":"axel-id","projectName":"Axel","text":"AXEL","theme":"ocean","showText":true}]})");
    const auto legacyFile = Read(config);
    auto legacy = LoadEffectProfiles(config);
    Check(legacy.error.empty() && legacy.rules.size() == 1 && legacy.rules[0].textSize == 160 &&
        legacy.rules[0].textDurationSeconds == 2.6 && Read(config) == legacyFile,
        "existing profiles must retain default size and duration without rewriting user settings");
    Check(SaveEffectProfiles(config, rules, error), "fixture profiles must restore");
    const auto original = Read(config);
    auto invalid = rules; invalid[0].theme = 99;
    Check(!SaveEffectProfiles(config, invalid, error) && Read(config) == original, "invalid themes must leave saved settings untouched");
    for (unsigned size : {0u, 47u, 321u}) {
        auto invalidAppearance = appearance; invalidAppearance.textSize = size;
        Check(!SaveEffectProfiles(config, rules, error, invalidAppearance) && Read(config) == original,
            "out-of-range text sizes must preserve the saved file");
    }
    for (double duration : {0.0, 0.49, 30.1, std::numeric_limits<double>::quiet_NaN()}) {
        auto invalidAppearance = appearance; invalidAppearance.textDurationSeconds = duration;
        Check(!SaveEffectProfiles(config, rules, error, invalidAppearance) && Read(config) == original,
            "invalid durations must preserve the saved settings file");
    }
    for (double delay : {-0.1, 5.01, std::numeric_limits<double>::infinity()}) {
        auto invalidAppearance = appearance; invalidAppearance.textDelaySeconds = delay;
        Check(!SaveEffectProfiles(config, rules, error, invalidAppearance) && Read(config) == original,
            "invalid name delays must leave saved preferences untouched");
    }
    Write(config, R"({"version":1,"projects":[{"projectName":"Axel","text":"AXEL","theme":"gold","textSize":120,"textDurationSeconds":1.3},{"projectName":"Blanco","text":"Blanco","theme":"ocean","textSize":200,"textDurationSeconds":7}]})");
    auto migrated = LoadEffectProfiles(config);
    Check(migrated.error.empty() && migrated.appearance == EffectAppearance{120, 1.3, 0.15} &&
        migrated.rules[1].textSize == 120 && migrated.rules[1].textDurationSeconds == 1.3 &&
        migrated.rules[1].text == L"Blanco" && migrated.rules[0].theme == ThemeIndex(L"gold"),
        "legacy preferences must become shared without changing custom names or palettes");
    Check(SaveEffectProfiles(config, {}, error, appearance) && LoadEffectProfiles(config).appearance == appearance,
        "shared preferences must save even before any project is configured");
    Check(SaveEffectProfiles(config, rules, error, appearance), "project rules must restore after shared-only save");
    ProjectEffect generic;
    ApplyEffectAppearance(generic, LoadEffectProfiles(config).appearance);
    Check(generic.textSize == 248 && generic.textDurationSeconds == 7.5 && generic.textDelaySeconds == 0.35,
        "unconfigured projects must inherit the same global appearance");
    Write(config, R"({"version":1,"projects":[{"projectName":"Axel","text":"AXEL","theme":"ocean","textSize":99.5}]})");
    Check(!LoadEffectProfiles(config).error.empty(), "fractional sizes must be rejected rather than silently truncated");
    Check(SaveEffectProfiles(config, rules, error), "valid profiles must restore after size validation");
    invalid = rules; invalid[0].text = std::wstring(121, L'X');
    Check(!SaveEffectProfiles(config, invalid, error), "overlong announcements must be rejected");
    invalid = rules; invalid[0].text = L"   \n";
    Check(!SaveEffectProfiles(config, invalid, error), "enabled announcements require readable text");
    invalid[0].showText = false;
    Check(SaveEffectProfiles(config, invalid, error), "a theme-only project rule does not need announcement text");
    invalid = rules; invalid[0].text = L"one\ntwo\nthree\nfour\nfive";
    Check(!SaveEffectProfiles(config, invalid, error), "too many manual lines must not overflow the screen");
    invalid = rules; invalid.push_back(rules[0]);
    Check(!SaveEffectProfiles(config, invalid, error), "duplicate project IDs must be rejected");
    Write(config, "{broken JSON");
    Check(!LoadEffectProfiles(config).error.empty() && Read(config) == "{broken JSON", "malformed user settings must be preserved with an actionable error");
    Check(EffectThemes().size() == 5, "five palettes must be available");
    for (const auto& theme : EffectThemes()) {
        Check(ThemeIndex(theme.id) < 5, "theme IDs must round trip");
        for (const auto& color : theme.colors) Check(color.r >= 0 && color.r <= 1 && color.g >= 0 && color.g <= 1 && color.b >= 0 && color.b <= 1,
            "theme colors must be valid");
    }

    const auto global = root / L".codex-global-state.json";
    // The migration host key is path-dependent; use WinRT serialization to
    // exercise the same shape Codex writes without hand-escaping a local path.
    using namespace winrt::Windows::Data::Json;
    auto state = JsonObject::Parse(LR"({
      "local-projects":{"legacy-axel":{"name":"Axel"},"legacy-blanco":{"name":"Blanco"}},
      "thread-project-assignments":{"legacy-chat":{"projectKind":"local","projectId":"legacy-axel"},
        "moved-chat":{"projectKind":"local","projectId":"legacy-blanco"},
        "cloud-chat":{"projectKind":"chatgpt","projectId":"legacy-axel"}},
      "projectless-thread-ids":["moved-chat"]
    })");
    JsonObject aliases; aliases.Insert(L"legacy-axel", JsonValue::CreateStringValue(L"native-axel"));
    JsonObject hosts; hosts.Insert(L"local:" + root.wstring(), aliases);
    state.Insert(L"app-server-project-id-by-legacy-project-id-by-host", hosts);
    auto serialized = winrt::to_string(state.Stringify());
    Write(global, serialized.c_str());
    sqlite3* raw = nullptr;
    Check(sqlite3_open16((root / L"state_5.sqlite").c_str(), &raw) == SQLITE_OK, "project metadata fixture must open");
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
    Check(sqlite3_exec(raw,
        "CREATE TABLE projects(id TEXT,name TEXT); CREATE TABLE threads(id TEXT,project_id TEXT,cwd TEXT);"
        "INSERT INTO projects VALUES('native-axel','Axel'),('new-project','New project');"
        "INSERT INTO threads VALUES('native-chat','native-axel','unrelated'),('cwd-only',NULL,'Axel');", nullptr, nullptr, nullptr) == SQLITE_OK,
        "project membership fixtures must initialize");
    auto catalog = ReadProjectCatalog(root);
    Check(catalog.error.empty() && catalog.projects.size() == 3, "migrated project aliases must not create duplicate picker entries");
    Check(catalog.Resolve(L"legacy-chat").id == L"legacy-axel", "legacy explicit assignments must resolve");
    Check(catalog.Resolve(L"native-chat").id == L"legacy-axel", "native assignments must resolve to the same stable picker identity");
    Check(catalog.Resolve(L"moved-chat").id.empty(), "explicitly projectless chats must not retain old assignments");
    Check(catalog.Resolve(L"cloud-chat").id.empty(), "a ChatGPT project assignment must not be mistaken for a local Codex project");
    Check(catalog.Resolve(L"cwd-only").id.empty(), "working directory names must never invent project membership");
    const auto before = Read(global);
    ReadProjectCatalog(root);
    Check(Read(global) == before, "project discovery must not modify Codex global state");
    Write(global, "{updating");
    auto unavailable = ReadProjectCatalog(root);
    Check(!unavailable.error.empty() && unavailable.Resolve(L"native-chat").id.empty(),
        "an unreadable migration snapshot must use the generic effect rather than guess a project");
}
