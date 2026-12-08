#pragma once

#include "CodexClient.h"
#include "RunningChats.h"
#include "Confetti.h"
#include "EffectSettingsWindow.h"
#include "Watchdog.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <memory>

class App {
public:
    explicit App(HINSTANCE instance);
    ~App();
    int Run(bool showDetailsOnLoad, bool previewConfetti = false, bool showEffects = false);

private:
    struct ConnectionUpdate { bool connected; std::wstring message; };
    struct ActivityUpdate { RunningChatCount running; std::vector<std::pair<ProjectEffect, unsigned>> effects; };
    enum class PopupControl { None, Refresh, Dashboard, Effects, Close };
    void ShowEffectSettings();
    void Celebrate(const std::vector<std::pair<ProjectEffect, unsigned>>& effects);

    static LRESULT CALLBACK CounterProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK PopupProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static void CALLBACK ForegroundProc(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);

    LRESULT CounterMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT PopupMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    bool InitializeGraphics();
    bool RegisterClasses();
    bool CreateCounter();
    void StartClient();
    void ShutdownClient();

    void PositionCounter(bool forceZOrder = false);
    void HandleForeground(HWND foreground);
    bool IsShellSurface(HWND window) const;
    bool IsShellPanelOpen() const;
    bool IsForegroundFullscreen(HWND taskbar) const;
    void ShowCounter();
    void HideCounter(std::wstring reason);
    void LogEvent(const std::wstring& message) const;
    void RenderCounter();
    void EnsureCounterSurface(int width, int height);
    void ReleaseCounterSurface();
    void UpdateAccessibleTitle();
    int UsageWidthDip() const noexcept { return snapshot_.fiveHour.present && snapshot_.weekly.present ? 224 : 148; }
    int CounterWidthDip() const noexcept { return UsageWidthDip() + (runningChats_.value_or(0) > 0 ? 38 : 0); }

    void ShowPopup();
    void ClosePopup();
    void PositionPopup();
    void ConfigurePopupDwm();
    void EnsurePopupTarget();
    void ReleasePopupTarget();
    void RenderPopup();
    PopupControl HitPopupControl(float x, float y) const;
    void InvokePopupControl(PopupControl control);
    void AdvancePopupFocus(bool backwards);
    void AnimatePopup();
    int PopupHeightDip() const noexcept { return snapshot_.fiveHour.present && snapshot_.weekly.present ? 382 : 334; }
    float PopupFooterY() const noexcept { return static_cast<float>(PopupHeightDip() - 48); }

    void ApplySnapshot(UsageSnapshot snapshot);
    void ApplyConnection(bool connected, std::wstring message);
    bool IsLightTheme() const;
    float Scale() const noexcept { return static_cast<float>(dpi_) / 96.0f; }

    HINSTANCE instance_{};
    HWND counter_{};
    HWND popup_{};
    HWND taskbar_{};
    HWINEVENTHOOK foregroundHook_{};
    UINT taskbarCreatedMessage_{};
    UINT dpi_ = 96;
    RECT lastTaskbarRect_{};
    int lastCounterWidth_ = 0;
    bool hasPlacement_ = false;
    bool counterVisible_ = false;
    std::wstring lastVisibilityReason_;
    bool counterHover_ = false;
    bool connected_ = false;
    bool refreshing_ = false;
    bool lightTheme_ = false;
    std::wstring connectionMessage_ = L"Connecting to Codex…";
    UsageSnapshot snapshot_{};
    bool hasSnapshot_ = false;

    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> writeFactory_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> counterRegular_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> counterSemibold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> counterSmall_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> badgeFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> popupTitle_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> popupBody_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> popupBodySemibold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> popupMuted_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> popupPercent_;

    HDC counterDc_{};
    HBITMAP counterBitmap_{};
    HGDIOBJ counterOldBitmap_{};
    void* counterBits_{};
    int counterSurfaceWidth_ = 0;
    int counterSurfaceHeight_ = 0;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> counterTarget_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> popupTarget_;

    PopupControl popupHover_ = PopupControl::None;
    PopupControl popupPressed_ = PopupControl::None;
    PopupControl popupFocus_ = PopupControl::Refresh;
    ULONGLONG popupAnimationStart_ = 0;
    int popupFinalY_ = 0;
    bool popupTrackingMouse_ = false;
    bool popupKeyboardFocus_ = false;
    bool detailsPreview_ = false;

    std::unique_ptr<CodexClient> client_;
    std::unique_ptr<RunningChatsClient> runningChatsClient_;
    RunningChatCount runningChats_;
    ConfettiOverlay confetti_;
    EffectSettingsWindow effectSettings_;
    bool shuttingDown_ = false;
    UiWatchdog watchdog_;
    static App* active_;
};
