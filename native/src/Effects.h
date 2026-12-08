#pragma once

#include <d2d1.h>
#include <array>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

struct EffectTheme {
    const wchar_t* id;
    const wchar_t* name;
    std::array<D2D1_COLOR_F, 7> colors;
};
const std::array<EffectTheme, 5>& EffectThemes();
size_t ThemeIndex(const std::wstring& id);

struct ProjectIdentity {
    std::wstring id, name;
};
struct ProjectEffect {
    static constexpr unsigned DefaultTextSize = 160, MinTextSize = 48, MaxTextSize = 320;
    static constexpr double DefaultTextDuration = 2.6, MinTextDuration = 0.5, MaxTextDuration = 30;
    static constexpr double DefaultTextDelay = 0.15, MinTextDelay = 0, MaxTextDelay = 5;
    std::wstring projectId, projectName, text;
    size_t theme = 0;
    bool showText = true;
    unsigned textSize = DefaultTextSize;
    double textDurationSeconds = DefaultTextDuration;
    double textDelaySeconds = DefaultTextDelay;
    bool operator==(const ProjectEffect&) const = default;
};
struct EffectAppearance {
    unsigned textSize = ProjectEffect::DefaultTextSize;
    double textDurationSeconds = ProjectEffect::DefaultTextDuration;
    double textDelaySeconds = ProjectEffect::DefaultTextDelay;
    bool operator==(const EffectAppearance&) const = default;
};
struct EffectProfiles {
    std::vector<ProjectEffect> rules;
    std::wstring error;
    EffectAppearance appearance;
};

std::filesystem::path EffectConfigPath();
EffectProfiles LoadEffectProfiles(const std::filesystem::path& path);
bool SaveEffectProfiles(const std::filesystem::path& path, const std::vector<ProjectEffect>& rules,
    std::wstring& error, const EffectAppearance& appearance = {});
void ApplyEffectAppearance(ProjectEffect& rule, const EffectAppearance& appearance);
bool ValidateEffectAppearance(const EffectAppearance& appearance, std::wstring& error);
const ProjectEffect* FindProjectEffect(const std::vector<ProjectEffect>& rules, const ProjectIdentity& project);
bool ValidateProjectEffect(const ProjectEffect& rule, std::wstring& error);

// Membership is explicit. A working-directory name is never treated as a project.
struct ProjectCatalog {
    std::map<std::wstring, ProjectIdentity> projects;
    std::map<std::wstring, std::wstring> aliases, assignments, nativeAssignments;
    std::set<std::wstring> projectless;
    std::wstring error;
    ProjectIdentity Resolve(const std::wstring& threadId) const;
};
ProjectCatalog ReadProjectCatalog(const std::filesystem::path& home);
std::vector<std::pair<ProjectEffect, unsigned>> ResolveCompletionEffects(const std::filesystem::path& home,
    const std::filesystem::path& settings, const std::vector<std::wstring>& threads);
