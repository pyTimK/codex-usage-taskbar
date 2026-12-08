#pragma once

#include "Effects.h"
#include <windows.h>
#include <functional>

class EffectSettingsWindow {
public:
    ~EffectSettingsWindow();
    void Show(HWND owner, const std::filesystem::path& home, std::function<bool(const ProjectEffect&)> preview,
        const std::filesystem::path& config = EffectConfigPath());
    bool IsOpen() const { return window_ != nullptr; }
    bool Translate(MSG& message) const;
    void Close();
private:
    friend struct EffectSettingsTestAccess;
    static LRESULT CALLBACK WindowProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK ControlProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT Message(HWND, UINT, WPARAM, LPARAM);
    void CreateControls();
    void Paint();
    void DrawButton(const DRAWITEMSTRUCT& draw);
    void DrawChoice(const DRAWITEMSTRUCT& draw);
    void DrawControl(HWND control, HDC dc);
    void DrawScrollBar(HWND control);
    void RefreshThemes();
    void NewRule();
    void SelectRule(int index);
    void RefreshList(int select);
    bool ReadForm(ProjectEffect& effect);
    bool ReadAppearance(EffectAppearance& appearance);
    bool Save();
    void Remove();
    bool MayDiscard(bool includeAppearance = false);
    void Status(const std::wstring& text, bool error = false);
    std::wstring ControlText(HWND control) const;

    HWND window_{}, list_{}, project_{}, text_{}, showText_{}, size_{}, duration_{}, delay_{}, status_{};
    HFONT bodyFont_{}, titleFont_{}, smallFont_{}, boldFont_{};
    HBRUSH background_{}, surface_{};
    std::wstring previousProject_;
    float scale_ = 1;
    bool filling_ = false, dirty_ = false, statusError_ = false, unreadable_ = false;
    bool appearanceDirty_ = false;
    size_t theme_ = 0;
    int selected_ = -1;
    ProjectCatalog catalog_;
    EffectProfiles profiles_;
    std::filesystem::path config_;
    std::vector<ProjectIdentity> choices_;
    std::function<bool(const ProjectEffect&)> preview_;
};
