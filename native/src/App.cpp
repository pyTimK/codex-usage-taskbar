#include "App.h"
#include "Diagnostics.h"
#include "TaskbarPlacement.h"

#include <d2d1helper.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <ShlObj.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <numbers>
#include <string_view>

using Microsoft::WRL::ComPtr;

namespace {
constexpr wchar_t CounterClass[] = L"CodexUsageTaskbar.Native.Counter";
constexpr wchar_t PopupClass[] = L"CodexUsageTaskbar.Native.Popup";
constexpr UINT MessageSnapshot = WM_APP + 1;
constexpr UINT MessageConnection = WM_APP + 2;
constexpr UINT MessageForeground = WM_APP + 3;
constexpr UINT MessageRunningChats = WM_APP + 4;
constexpr UINT TimerPosition = 1;
constexpr UINT TimerClock = 2;
constexpr UINT TimerPopupAnimation = 50;
constexpr UINT TimerRepair1 = 101;
constexpr UINT TimerRepair2 = 102;
constexpr UINT TimerRepair3 = 103;
constexpr UINT TimerStartupPopup = 999;
constexpr UINT TimerStartupConfetti = 998;
constexpr UINT TimerStartupEffects = 997;

D2D1_COLOR_F Color(BYTE red, BYTE green, BYTE blue, BYTE alpha = 255) {
    return D2D1::ColorF(red / 255.0f, green / 255.0f, blue / 255.0f, alpha / 255.0f);
}

bool RectEqual(const RECT& left, const RECT& right) {
    return left.left == right.left && left.top == right.top && left.right == right.right && left.bottom == right.bottom;
}

std::wstring ProcessName(HWND window) {
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (!processId) return {};
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return {};
    wchar_t path[32768]{};
    DWORD length = ARRAYSIZE(path);
    std::wstring result;
    if (QueryFullProcessImageNameW(process, 0, path, &length)) {
        const wchar_t* name = wcsrchr(path, L'\\');
        result = name ? name + 1 : path;
        if (auto dot = result.rfind(L'.'); dot != std::wstring::npos) result.resize(dot);
    }
    CloseHandle(process);
    return result;
}

std::wstring WindowClass(HWND window) {
    wchar_t value[256]{};
    GetClassNameW(window, value, ARRAYSIZE(value));
    return value;
}

void SetFormatDefaults(IDWriteTextFormat* format, DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING) {
    if (!format) return;
    format->SetTextAlignment(alignment);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}
}

App* App::active_ = nullptr;

App::App(HINSTANCE instance) : instance_(instance) { active_ = this; }

App::~App() {
    watchdog_.Stop();
    ShutdownClient();
    if (foregroundHook_) UnhookWinEvent(foregroundHook_);
    ReleasePopupTarget();
    ReleaseCounterSurface();
    active_ = nullptr;
}

int App::Run(bool showDetailsOnLoad, bool previewConfetti, bool showEffects) {
    detailsPreview_ = showDetailsOnLoad;
    LogEvent(L"process starting");
    if (!InitializeGraphics()) {
        LogEvent(L"startup failed: graphics initialization");
        return 2;
    }
    if (!RegisterClasses()) {
        LogEvent(L"startup failed: window registration");
        return 2;
    }
    hasSnapshot_ = LoadUsageCache(snapshot_);
    lightTheme_ = IsLightTheme();
    if (!CreateCounter()) {
        LogEvent(L"startup failed: counter window creation");
        return 3;
    }
    watchdog_.Start(counter_);

    taskbarCreatedMessage_ = RegisterWindowMessageW(L"TaskbarCreated");
    foregroundHook_ = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, ForegroundProc,
        0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    SetTimer(counter_, TimerPosition, 500, nullptr);
    SetTimer(counter_, TimerClock, 30'000, nullptr);
    if (showDetailsOnLoad) SetTimer(counter_, TimerStartupPopup, 1'800, nullptr);
    if (previewConfetti) SetTimer(counter_, TimerStartupConfetti, 800, nullptr);
    if (showEffects) SetTimer(counter_, TimerStartupEffects, 500, nullptr);
    PositionCounter(true);
    SetTimer(counter_, TimerRepair1, 80, nullptr);
    SetTimer(counter_, TimerRepair2, 300, nullptr);
    SetTimer(counter_, TimerRepair3, 780, nullptr);
    StartClient();

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (effectSettings_.Translate(message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    watchdog_.Stop();
    ShutdownClient();
    LogEvent(L"process stopped");
    return static_cast<int>(message.wParam);
}

bool App::InitializeGraphics() {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.ReleaseAndGetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(writeFactory_.ReleaseAndGetAddressOf())))) return false;

    auto create = [&](float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& format) {
        return writeFactory_->CreateTextFormat(
            L"Segoe UI Variable Text", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"en-US", format.ReleaseAndGetAddressOf());
    };
    if (FAILED(create(12.0f, DWRITE_FONT_WEIGHT_REGULAR, counterRegular_)) ||
        FAILED(create(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, counterSemibold_)) ||
        FAILED(create(11.5f, DWRITE_FONT_WEIGHT_REGULAR, counterSmall_)) ||
        FAILED(create(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, badgeFormat_)) ||
        FAILED(create(17.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, popupTitle_)) ||
        FAILED(create(12.0f, DWRITE_FONT_WEIGHT_REGULAR, popupBody_)) ||
        FAILED(create(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, popupBodySemibold_)) ||
        FAILED(create(11.5f, DWRITE_FONT_WEIGHT_REGULAR, popupMuted_)) ||
        FAILED(create(24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, popupPercent_))) return false;

    SetFormatDefaults(counterRegular_.Get());
    SetFormatDefaults(counterSemibold_.Get());
    SetFormatDefaults(counterSmall_.Get(), DWRITE_TEXT_ALIGNMENT_TRAILING);
    SetFormatDefaults(badgeFormat_.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);
    SetFormatDefaults(popupTitle_.Get());
    SetFormatDefaults(popupBody_.Get());
    SetFormatDefaults(popupBodySemibold_.Get());
    SetFormatDefaults(popupMuted_.Get());
    SetFormatDefaults(popupPercent_.Get(), DWRITE_TEXT_ALIGNMENT_TRAILING);
    return true;
}

bool App::RegisterClasses() {
    WNDCLASSEXW counterClass{sizeof(counterClass)};
    counterClass.style = CS_HREDRAW | CS_VREDRAW;
    counterClass.lpfnWndProc = CounterProc;
    counterClass.hInstance = instance_;
    counterClass.hCursor = LoadCursorW(nullptr, IDC_HAND);
    counterClass.lpszClassName = CounterClass;
    if (!RegisterClassExW(&counterClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    WNDCLASSEXW popupClass{sizeof(popupClass)};
    popupClass.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
    popupClass.lpfnWndProc = PopupProc;
    popupClass.hInstance = instance_;
    popupClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    popupClass.lpszClassName = PopupClass;
    if (!RegisterClassExW(&popupClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    return true;
}

bool App::CreateCounter() {
    counter_ = CreateWindowExW(
        TaskbarCounterExtendedStyle,
        CounterClass, L"Codex usage", WS_POPUP,
        -32'000, -32'000, 190, 48, nullptr, nullptr, instance_, this);
    return counter_ != nullptr;
}

void App::StartClient() {
    client_ = std::make_unique<CodexClient>(
        [this](UsageSnapshot snapshot) {
            auto* payload = new UsageSnapshot(snapshot);
            if (!PostMessageW(counter_, MessageSnapshot, 0, reinterpret_cast<LPARAM>(payload))) delete payload;
            // Slow or unavailable storage must never stop the window pumping messages.
            SaveUsageCache(snapshot);
        },
        [this](bool connected, std::wstring message) {
            auto* payload = new ConnectionUpdate{connected, std::move(message)};
            if (!PostMessageW(counter_, MessageConnection, 0, reinterpret_cast<LPARAM>(payload))) delete payload;
        });
    client_->Start();
    runningChatsClient_ = std::make_unique<RunningChatsClient>([this](RunningChatCount count, std::vector<std::wstring> completed) {
        DiagnosticScope timing(L"activity", L"completion lookup");
        auto effects = ResolveCompletionEffects(CodexHome(), EffectConfigPath(), completed);
        auto* payload = new ActivityUpdate{count, std::move(effects)};
        if (!PostMessageW(counter_, MessageRunningChats, 0, reinterpret_cast<LPARAM>(payload))) delete payload;
    });
    runningChatsClient_->Start();
}

void App::ShutdownClient() {
    if (runningChatsClient_) {
        runningChatsClient_->Stop();
        runningChatsClient_.reset();
    }
    if (client_) {
        client_->Stop();
        client_.reset();
    }
}

LRESULT CALLBACK App::CounterProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    UiScope scope(UiStage::Dispatch);
    SetUiMessage(message);
    App* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        app = static_cast<App*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    return app ? app->CounterMessage(window, message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK App::PopupProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    UiScope scope(UiStage::Dispatch);
    SetUiMessage(message);
    App* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        app = static_cast<App*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    return app ? app->PopupMessage(window, message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

void CALLBACK App::ForegroundProc(HWINEVENTHOOK, DWORD, HWND window, LONG, LONG, DWORD, DWORD) {
    if (active_ && active_->counter_ && window) PostMessageW(active_->counter_, MessageForeground, 0, reinterpret_cast<LPARAM>(window));
}

LRESULT App::CounterMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == UiHealthPing) { watchdog_.Acknowledge(); return 0; }
    static const UINT settingsMessage = RegisterWindowMessageW(L"CodexUsageTaskbar.EffectSettings");
    if (message == settingsMessage) { ShowEffectSettings(); return 0; }
    static const UINT previewMessage = RegisterWindowMessageW(L"CodexUsageTaskbar.PreviewConfetti");
    if (message == previewMessage) {
        LogEvent(confetti_.Fire(taskbar_) ? L"confetti preview started" : L"confetti preview failed");
        return 0;
    }
    if (taskbarCreatedMessage_ && message == taskbarCreatedMessage_) {
        taskbar_ = nullptr;
        hasPlacement_ = false;
        PositionCounter(true);
        return 0;
    }
    switch (message) {
    case WM_TIMER:
        if (wParam == TimerPosition) PositionCounter(IsShellPanelOpen());
        else if (wParam == TimerClock) { RenderCounter(); if (popup_) RenderPopup(); }
        else if (wParam >= TimerRepair1 && wParam <= TimerRepair3) { KillTimer(counter_, static_cast<UINT_PTR>(wParam)); PositionCounter(true); }
        else if (wParam == TimerStartupPopup) { KillTimer(counter_, TimerStartupPopup); ShowPopup(); }
        else if (wParam == TimerStartupConfetti) {
            KillTimer(counter_, TimerStartupConfetti);
            LogEvent(confetti_.Fire(taskbar_) ? L"confetti preview started" : L"confetti preview failed");
        }
        else if (wParam == TimerStartupEffects) { KillTimer(counter_, TimerStartupEffects); ShowEffectSettings(); }
        return 0;
    case WM_DISPLAYCHANGE:
    case WM_THEMECHANGED:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        lightTheme_ = IsLightTheme(); hasPlacement_ = false; ReleasePopupTarget(); PositionCounter(true); RenderCounter(); if (popup_) { ConfigurePopupDwm(); RenderPopup(); }
        return 0;
    case WM_SETTINGCHANGE:
        lightTheme_ = IsLightTheme(); hasPlacement_ = false; PositionCounter(true); RenderCounter(); if (popup_) RenderPopup();
        return 0;
    case WM_DPICHANGED:
        dpi_ = HIWORD(wParam); hasPlacement_ = false; ReleaseCounterSurface(); PositionCounter(true); return 0;
    case WM_MOUSEMOVE:
        if (!counterHover_) {
            counterHover_ = true;
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, counter_, 0};
            TrackMouseEvent(&tracking);
            RenderCounter();
        }
        return 0;
    case WM_MOUSELEAVE:
        counterHover_ = false; RenderCounter(); return 0;
    case WM_LBUTTONUP:
        ShowPopup(); return 0;
    case WM_RBUTTONUP:
        ShowEffectSettings(); return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case MessageSnapshot: {
        std::unique_ptr<UsageSnapshot> payload(reinterpret_cast<UsageSnapshot*>(lParam));
        ApplySnapshot(std::move(*payload));
        return 0;
    }
    case MessageConnection: {
        std::unique_ptr<ConnectionUpdate> payload(reinterpret_cast<ConnectionUpdate*>(lParam));
        ApplyConnection(payload->connected, std::move(payload->message));
        return 0;
    }
    case MessageForeground:
        HandleForeground(reinterpret_cast<HWND>(lParam)); return 0;
    case MessageRunningChats: {
        std::unique_ptr<ActivityUpdate> payload(reinterpret_cast<ActivityUpdate*>(lParam));
        runningChats_ = payload->running;
        if (!payload->effects.empty()) Celebrate(payload->effects);
        PositionCounter();
        RenderCounter();
        return 0;
    }
    case WM_CLOSE:
        if (!shuttingDown_) {
            shuttingDown_ = true;
            watchdog_.Stop(); // A deliberate close must never trigger recovery.
            UiScope scope(UiStage::Shutdown);
            ClosePopup();
            confetti_.Stop();
            effectSettings_.Close();
            ShutdownClient();
            DestroyWindow(window);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void App::PositionCounter(bool forceZOrder) {
    UiScope scope(UiStage::Position);
    if (!counter_) return;
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    RECT rectangle{};
    if (!taskbar || !IsWindowVisible(taskbar) || !GetWindowRect(taskbar, &rectangle) ||
        rectangle.right - rectangle.left <= 0 || rectangle.bottom - rectangle.top < 8 ||
        rectangle.right - rectangle.left < rectangle.bottom - rectangle.top) {
        HideCounter(L"taskbar unavailable or hidden");
        return;
    }
    if (IsForegroundFullscreen(taskbar)) {
        HWND foreground = GetForegroundWindow();
        HideCounter(L"fullscreen " + ProcessName(foreground) + L"/" + WindowClass(foreground));
        return;
    }

    if (taskbar_ != taskbar) {
        taskbar_ = taskbar;
        // Keep an independent top-level tool window. An Explorer-owned window
        // implicitly shares Explorer's input queue and can hang during shell work.
        hasPlacement_ = false;
    }
    dpi_ = GetDpiForWindow(taskbar);
    if (!dpi_) dpi_ = 96;
    int desiredWidth = std::min(MulDiv(CounterWidthDip(), static_cast<int>(dpi_), 96), static_cast<int>((rectangle.right - rectangle.left) / 3));
    bool changed = !hasPlacement_ || !RectEqual(lastTaskbarRect_, rectangle) || lastCounterWidth_ != desiredWidth;
    const bool needsZOrderRepair = NeedsTaskbarZOrderRepair(counter_, taskbar);
    if (!changed && !forceZOrder && counterVisible_ && !needsZOrderRepair) return;
    if (hasPlacement_ && counterVisible_ && needsZOrderRepair)
        LogEvent(L"repairing counter stacking order above taskbar");

    UINT flags = SWP_NOACTIVATE | SWP_SHOWWINDOW;
    if (!changed) flags |= SWP_NOMOVE | SWP_NOSIZE;
    if (SetWindowPos(counter_, HWND_TOPMOST, rectangle.left, rectangle.top, desiredWidth,
        rectangle.bottom - rectangle.top, flags)) {
        lastTaskbarRect_ = rectangle;
        lastCounterWidth_ = desiredWidth;
        hasPlacement_ = true;
        ShowCounter();
        EnsureCounterSurface(desiredWidth, rectangle.bottom - rectangle.top);
        RenderCounter();
    } else {
        LogEvent(L"SetWindowPos failed error=" + std::to_wstring(GetLastError()));
    }
    if (popup_) PositionPopup();
}

void App::ShowEffectSettings() {
    UiScope scope(UiStage::Effects);
    ClosePopup();
    effectSettings_.Show(counter_, CodexHome(), [this](const ProjectEffect& effect) {
        const bool fired = confetti_.Fire(taskbar_, 1, effect);
        LogEvent(fired ? L"project effect preview started" : L"project effect preview failed");
        return fired;
    });
}

void App::Celebrate(const std::vector<std::pair<ProjectEffect, unsigned>>& effects) {
    for (const auto& [effect, count] : effects) {
        const bool fired = confetti_.Fire(taskbar_, count, effect);
        LogEvent(L"completed chats=" + std::to_wstring(count) + (fired ? L" confetti started or queued" : L" confetti failed"));
    }
}

void App::HandleForeground(HWND foreground) {
    KillTimer(counter_, TimerRepair1);
    KillTimer(counter_, TimerRepair2);
    KillTimer(counter_, TimerRepair3);
    PositionCounter(true);
    if (IsShellSurface(foreground)) {
        SetTimer(counter_, TimerRepair1, 80, nullptr);
        SetTimer(counter_, TimerRepair2, 300, nullptr);
        SetTimer(counter_, TimerRepair3, 780, nullptr);
    } else {
        SetTimer(counter_, TimerRepair1, 120, nullptr);
    }
}

bool App::IsShellSurface(HWND window) const {
    if (!window) return false;
    const auto process = ProcessName(window);
    constexpr std::array<std::wstring_view, 8> processes{
        L"StartMenuExperienceHost", L"SearchHost", L"SearchApp", L"ShellExperienceHost",
        L"ShellHost", L"TextInputHost", L"Widgets", L"WidgetService"};
    for (auto name : processes) if (_wcsicmp(process.c_str(), name.data()) == 0) return true;
    if (_wcsicmp(process.c_str(), L"explorer") == 0) {
        const auto cls = WindowClass(window);
        return cls == L"Windows.UI.Composition.DesktopWindowContentBridge" || cls == L"XamlExplorerHostIslandWindow" || cls == L"Windows.UI.Core.CoreWindow";
    }
    return false;
}

bool App::IsShellPanelOpen() const {
    struct SearchContext { const App* app; bool found; } context{this, false};
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
        auto& state = *reinterpret_cast<SearchContext*>(parameter);
        if (!IsWindowVisible(window) || !state.app->IsShellSurface(window)) return TRUE;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) return TRUE;
        RECT bounds{};
        if (!GetWindowRect(window, &bounds) || bounds.right - bounds.left < 100 || bounds.bottom - bounds.top < 100) return TRUE;
        state.found = true;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&context));
    return context.found;
}

bool App::IsForegroundFullscreen(HWND taskbar) const {
    HWND foreground = GetForegroundWindow();
    if (!foreground || foreground == taskbar || foreground == counter_ || foreground == popup_ || IsIconic(foreground)) return false;
    const auto cls = WindowClass(foreground);
    if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" || IsShellSurface(foreground)) return false;
    HMONITOR monitor = MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info)};
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return false;
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(foreground, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) && !GetWindowRect(foreground, &bounds)) return false;
    constexpr int tolerance = 2;
    return bounds.left <= info.rcMonitor.left + tolerance && bounds.top <= info.rcMonitor.top + tolerance &&
           bounds.right >= info.rcMonitor.right - tolerance && bounds.bottom >= info.rcMonitor.bottom - tolerance;
}

void App::ShowCounter() {
    if (!counterVisible_) {
        counterVisible_ = true;
        lastVisibilityReason_ = L"visible";
        LogEvent(L"counter visible foreground=" + ProcessName(GetForegroundWindow()) + L"/" + WindowClass(GetForegroundWindow()));
        ShowWindow(counter_, SW_SHOWNOACTIVATE);
    }
}

void App::HideCounter(std::wstring reason) {
    if (lastVisibilityReason_ != reason) {
        lastVisibilityReason_ = reason;
        LogEvent(L"counter hidden reason=" + reason);
    }
    if (counterVisible_) {
        counterVisible_ = false;
        ClosePopup();
        ShowWindow(counter_, SW_HIDE);
    }
}

void App::LogEvent(const std::wstring& message) const {
    LogDiagnostic(L"ui", message);
}

void App::EnsureCounterSurface(int width, int height) {
    if (counterTarget_ && width == counterSurfaceWidth_ && height == counterSurfaceHeight_) return;
    ReleaseCounterSurface();
    counterDc_ = CreateCompatibleDC(nullptr);
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = width;
    bitmap.bmiHeader.biHeight = -height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    counterBitmap_ = CreateDIBSection(counterDc_, &bitmap, DIB_RGB_COLORS, &counterBits_, nullptr, 0);
    if (!counterBitmap_) return;
    counterOldBitmap_ = SelectObject(counterDc_, counterBitmap_);
    auto properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi_), static_cast<float>(dpi_));
    if (FAILED(d2dFactory_->CreateDCRenderTarget(&properties, counterTarget_.ReleaseAndGetAddressOf()))) return;
    counterSurfaceWidth_ = width;
    counterSurfaceHeight_ = height;
}

void App::ReleaseCounterSurface() {
    counterTarget_.Reset();
    if (counterDc_ && counterOldBitmap_) SelectObject(counterDc_, counterOldBitmap_);
    if (counterBitmap_) DeleteObject(counterBitmap_);
    if (counterDc_) DeleteDC(counterDc_);
    counterDc_ = nullptr; counterBitmap_ = nullptr; counterOldBitmap_ = nullptr; counterBits_ = nullptr;
    counterSurfaceWidth_ = counterSurfaceHeight_ = 0;
}

void App::RenderCounter() {
    UiScope scope(UiStage::CounterRender);
    if (!counterTarget_ || !counterDc_ || counterSurfaceWidth_ <= 0 || counterSurfaceHeight_ <= 0) return;
    RECT pixels{0, 0, counterSurfaceWidth_, counterSurfaceHeight_};
    counterTarget_->BindDC(counterDc_, &pixels);
    counterTarget_->BeginDraw();
    counterTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
    // Per-pixel-alpha layered windows pass mouse input through pixels whose
    // alpha is exactly zero. A practically invisible alpha keeps the complete
    // counter rectangle interactive, including every gap between text runs.
    counterTarget_->Clear(Color(0, 0, 0, 1));
    if (counterHover_) {
        ComPtr<ID2D1SolidColorBrush> hover;
        auto color = lightTheme_ ? Color(0, 0, 0, 18) : Color(255, 255, 255, 22);
        counterTarget_->CreateSolidColorBrush(color, hover.GetAddressOf());
        counterTarget_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(3, 3, CounterWidthDip() - 3.0f, 45), 6, 6), hover.Get());
    }
    auto primaryColor = lightTheme_ ? Color(30, 30, 30) : Color(244, 244, 244);
    auto secondaryColor = lightTheme_ ? Color(85, 85, 85) : Color(189, 189, 189);
    ComPtr<ID2D1SolidColorBrush> primary, secondary, warning, critical, separator;
    counterTarget_->CreateSolidColorBrush(primaryColor, primary.GetAddressOf());
    counterTarget_->CreateSolidColorBrush(secondaryColor, secondary.GetAddressOf());
    counterTarget_->CreateSolidColorBrush(Color(255, 184, 107), warning.GetAddressOf());
    counterTarget_->CreateSolidColorBrush(Color(255, 112, 112), critical.GetAddressOf());
    counterTarget_->CreateSolidColorBrush(lightTheme_ ? Color(0, 0, 0, 34) : Color(255, 255, 255, 40), separator.GetAddressOf());
    auto draw = [&](const std::wstring& text, IDWriteTextFormat* format, D2D1_RECT_F rect, ID2D1Brush* brush) {
        counterTarget_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), format, rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    auto percentBrush = [&](const LimitWindow& limit) -> ID2D1Brush* {
        if (!limit.present) return primary.Get();
        switch (UsageLevelForRemaining(limit.Remaining())) {
        case UsageLevel::Critical: return critical.Get();
        case UsageLevel::Warning: return warning.Get();
        default: return primary.Get();
        }
    };
    auto now = UnixNow();
    auto drawRow = [&](const wchar_t* label, const LimitWindow& limit, float y) {
        draw(label, counterRegular_.Get(), D2D1::RectF(10, y, 46, y + 20), secondary.Get());
        draw(std::to_wstring(limit.RemainingRounded()) + L"% left", counterSemibold_.Get(),
            D2D1::RectF(46, y, 126, y + 20), percentBrush(limit));
        draw(FormatCountdown(limit.resetsAt, now), counterSmall_.Get(), D2D1::RectF(130, y, 180, y + 20), secondary.Get());
    };
    if (snapshot_.fiveHour.present && snapshot_.weekly.present) {
        drawRow(L"5h", snapshot_.fiveHour, 3);
        drawRow(L"Week", snapshot_.weekly, 23);
    } else {
        const auto& limit = snapshot_.weekly.present ? snapshot_.weekly : snapshot_.fiveHour;
        if (limit.present) {
            draw(std::to_wstring(limit.RemainingRounded()) + L"% left", counterSemibold_.Get(), D2D1::RectF(12, 3, 77, 23), percentBrush(limit));
        } else draw(hasSnapshot_ ? L"Unknown" : L"Loading…", counterRegular_.Get(), D2D1::RectF(12, 3, 77, 23), secondary.Get());
        counterTarget_->DrawLine(D2D1::Point2F(82.5f, 11), D2D1::Point2F(82.5f, 37), separator.Get(), 1.0f);
        draw(L"↻", counterRegular_.Get(), D2D1::RectF(95, 3, 108, 23), secondary.Get());
        draw(snapshot_.resetCreditsKnown ? std::to_wstring(snapshot_.resetCredits) : L"—", counterSemibold_.Get(), D2D1::RectF(111, 3, 137, 23), primary.Get());
        std::wstring expiry;
        if (!connected_ || snapshot_.stale) expiry = L"offline";
        else if (snapshot_.resetCreditsKnown && snapshot_.resetCredits > 0) expiry = FormatCountdown(snapshot_.earliestCreditExpiry, now);
        else expiry = L"—";
        counterSmall_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        draw(limit.present ? FormatCountdown(limit.resetsAt, now) : L"—", counterSmall_.Get(), D2D1::RectF(12, 23, 77, 44), secondary.Get());
        draw(expiry, counterSmall_.Get(), D2D1::RectF(95, 23, 138, 44), !connected_ || snapshot_.stale ? warning.Get() : secondary.Get());
        counterSmall_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    const bool dual = snapshot_.fiveHour.present && snapshot_.weekly.present;
    if (dual) {
        counterTarget_->DrawLine(D2D1::Point2F(188, 15), D2D1::Point2F(188, 33), separator.Get(), 1.0f);
        if (!connected_ || snapshot_.stale) counterTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(184, 24), 2, 2), warning.Get());
        draw(L"↻", counterRegular_.Get(), D2D1::RectF(195, 14, 207, 34), secondary.Get());
        draw(snapshot_.resetCreditsKnown ? std::to_wstring(snapshot_.resetCredits) : L"—", counterSemibold_.Get(), D2D1::RectF(207, 14, 223, 34), primary.Get());
    }
    if (runningChats_.value_or(0) > 0) {
        ComPtr<ID2D1SolidColorBrush> teal, white, edge;
        counterTarget_->CreateSolidColorBrush(Color(0, 115, 108), teal.GetAddressOf());
        counterTarget_->CreateSolidColorBrush(Color(255, 255, 255), white.GetAddressOf());
        counterTarget_->CreateSolidColorBrush(Color(110, 231, 217, 95), edge.GetAddressOf());
        const float center = UsageWidthDip() + 16.0f;
        auto circle = D2D1::Ellipse(D2D1::Point2F(center, 24), 13, 13);
        counterTarget_->FillEllipse(circle, teal.Get());
        counterTarget_->DrawEllipse(circle, edge.Get(), 1.0f);
        auto text = *runningChats_ > 99 ? L"99+" : std::to_wstring(*runningChats_);
        draw(text, badgeFormat_.Get(), D2D1::RectF(center - 13, 11, center + 13, 37), white.Get());
    }
    HRESULT drawResult = counterTarget_->EndDraw();
    if (FAILED(drawResult)) LogDiagnostic(L"graphics", L"counter EndDraw failed", drawResult);
    if (drawResult == D2DERR_RECREATE_TARGET) { ReleaseCounterSurface(); hasPlacement_ = false; return; }

    POINT source{0, 0};
    SIZE size{counterSurfaceWidth_, counterSurfaceHeight_};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(counter_, nullptr, nullptr, &size, counterDc_, &source, 0, &blend, ULW_ALPHA))
        LogDiagnostic(L"graphics", L"counter presentation failed", GetLastError());
    UpdateAccessibleTitle();
}

void App::UpdateAccessibleTitle() {
    auto now = UnixNow();
    std::wstring title = L"Codex usage";
    if (snapshot_.fiveHour.present) title += L". 5-hour " + std::to_wstring(snapshot_.fiveHour.RemainingRounded()) + L" percent left, resets in " + FormatCountdown(snapshot_.fiveHour.resetsAt, now);
    if (snapshot_.weekly.present) title += L". Weekly " + std::to_wstring(snapshot_.weekly.RemainingRounded()) + L" percent left, resets in " + FormatCountdown(snapshot_.weekly.resetsAt, now);
    if (!snapshot_.fiveHour.present && !snapshot_.weekly.present) title += L". No windows reported";
    title += snapshot_.resetCreditsKnown ? L". Usage resets " + std::to_wstring(snapshot_.resetCredits) + L" available" : L". Usage resets unavailable";
    if (snapshot_.resetCreditsKnown && snapshot_.resetCredits > 0) title += L". Earliest reset-credit expiry: " + FormatCreditExpiry(snapshot_.earliestCreditExpiry);
    if (!connected_ || snapshot_.stale) title += L". Offline, saved reading";
    if (runningChats_.value_or(0) > 0) title += L". " + std::to_wstring(*runningChats_) + L" Codex chats running";
    SetWindowTextW(counter_, title.c_str());
}

void App::ShowPopup() {
    if (popup_) { ClosePopup(); return; }
    dpi_ = taskbar_ ? GetDpiForWindow(taskbar_) : dpi_;
    int width = MulDiv(356, static_cast<int>(dpi_), 96);
    int height = MulDiv(PopupHeightDip(), static_cast<int>(dpi_), 96);
    popup_ = CreateWindowExW(
        (detailsPreview_ ? WS_EX_APPWINDOW : WS_EX_TOOLWINDOW) | WS_EX_TOPMOST | WS_EX_LAYERED,
        PopupClass, L"Codex usage details", WS_POPUP,
        0, 0, width, height, counter_, nullptr, instance_, this);
    if (!popup_) return;
    popupHover_ = PopupControl::None;
    popupPressed_ = PopupControl::None;
    popupFocus_ = PopupControl::Refresh;
    popupKeyboardFocus_ = false;
    refreshing_ = false;
    ConfigurePopupDwm();
    PositionPopup();
    SetLayeredWindowAttributes(popup_, 0, 0, LWA_ALPHA);
    popupAnimationStart_ = GetTickCount64();
    BOOL animations = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    ShowWindow(popup_, SW_SHOW);
    SetForegroundWindow(popup_);
    SetFocus(popup_);
    if (animations) SetTimer(popup_, TimerPopupAnimation, 16, nullptr);
    else SetLayeredWindowAttributes(popup_, 0, 255, LWA_ALPHA);
    InvalidateRect(popup_, nullptr, FALSE);
}

void App::ClosePopup() {
    if (popup_) DestroyWindow(popup_);
}

void App::PositionPopup() {
    if (!popup_ || !taskbar_) return;
    RECT taskbarRect{};
    if (!GetWindowRect(taskbar_, &taskbarRect)) return;
    int width = MulDiv(356, static_cast<int>(dpi_), 96);
    int height = MulDiv(PopupHeightDip(), static_cast<int>(dpi_), 96);
    int x = taskbarRect.left + MulDiv(6, static_cast<int>(dpi_), 96);
    popupFinalY_ = taskbarRect.top - height - MulDiv(2, static_cast<int>(dpi_), 96);
    SetWindowPos(popup_, HWND_TOPMOST, x, popupFinalY_, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void App::ConfigurePopupDwm() {
    if (!popup_) return;
    BOOL dark = lightTheme_ ? FALSE : TRUE;
    int corner = 2; // DWMWCP_ROUND
    int backdrop = 3; // DWMSBT_TRANSIENTWINDOW
    DwmSetWindowAttribute(popup_, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(popup_, 33, &corner, sizeof(corner));
    DwmSetWindowAttribute(popup_, 38, &backdrop, sizeof(backdrop));
}

void App::EnsurePopupTarget() {
    if (!popup_ || popupTarget_) return;
    RECT client{};
    GetClientRect(popup_, &client);
    auto size = D2D1::SizeU(client.right, client.bottom);
    d2dFactory_->CreateHwndRenderTarget(
        D2D1::RenderTargetProperties(),
        D2D1::HwndRenderTargetProperties(popup_, size, D2D1_PRESENT_OPTIONS_IMMEDIATELY),
        popupTarget_.ReleaseAndGetAddressOf());
    if (popupTarget_) popupTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
}

void App::ReleasePopupTarget() { popupTarget_.Reset(); }

void App::RenderPopup() {
    UiScope scope(UiStage::PopupRender);
    if (!popup_) return;
    EnsurePopupTarget();
    if (!popupTarget_) return;
    auto primaryColor = lightTheme_ ? Color(28, 28, 28) : Color(248, 248, 248);
    auto secondaryColor = lightTheme_ ? Color(85, 85, 85) : Color(184, 184, 184);
    auto mutedColor = lightTheme_ ? Color(112, 112, 112) : Color(140, 140, 140);
    ComPtr<ID2D1SolidColorBrush> primary, secondary, muted, border, accent, track, success, warning;
    popupTarget_->CreateSolidColorBrush(primaryColor, primary.GetAddressOf());
    popupTarget_->CreateSolidColorBrush(secondaryColor, secondary.GetAddressOf());
    popupTarget_->CreateSolidColorBrush(mutedColor, muted.GetAddressOf());
    popupTarget_->CreateSolidColorBrush(lightTheme_ ? Color(0, 0, 0, 35) : Color(255, 255, 255, 42), border.GetAddressOf());
    popupTarget_->CreateSolidColorBrush(Color(138, 169, 255), accent.GetAddressOf());
    popupTarget_->CreateSolidColorBrush(lightTheme_ ? Color(0, 0, 0, 18) : Color(255, 255, 255, 38), track.GetAddressOf());
    popupTarget_->CreateSolidColorBrush(Color(89, 194, 140), success.GetAddressOf());
    popupTarget_->CreateSolidColorBrush(Color(255, 184, 107), warning.GetAddressOf());

    popupTarget_->BeginDraw();
    popupTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
    popupTarget_->Clear(lightTheme_ ? Color(245, 245, 245) : Color(41, 41, 41));
    popupTarget_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, 355.5f, static_cast<float>(PopupHeightDip()) - 0.5f), 14, 14), border.Get(), 1.0f);
    auto draw = [&](const std::wstring& text, IDWriteTextFormat* format, D2D1_RECT_F rect, ID2D1Brush* brush) {
        popupTarget_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), format, rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    draw(L"Codex usage", popupTitle_.Get(), D2D1::RectF(20, 14, 250, 42), primary.Get());
    popupTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(23, 52), 3, 3), connected_ ? success.Get() : warning.Get());
    std::wstring status = connected_ ? L"Live" : L"Offline";
    if (!snapshot_.planType.empty()) status += L" · " + FormatPlanName(snapshot_.planType);
    draw(status, popupMuted_.Get(), D2D1::RectF(31, 42, 250, 62), secondary.Get());

    auto drawButton = [&](PopupControl control, D2D1_RECT_F rectangle, const std::wstring& text) {
        bool hover = popupHover_ == control;
        bool pressed = popupPressed_ == control;
        bool focused = popupKeyboardFocus_ && popupFocus_ == control;
        ComPtr<ID2D1SolidColorBrush> fill;
        BYTE alpha = pressed ? 40 : hover ? 24 : control == PopupControl::Refresh ? 14 : 0;
        popupTarget_->CreateSolidColorBrush(lightTheme_ ? Color(0, 0, 0, alpha) : Color(255, 255, 255, alpha), fill.GetAddressOf());
        popupTarget_->FillRoundedRectangle(D2D1::RoundedRect(rectangle, 7, 7), fill.Get());
        if (focused) popupTarget_->DrawRoundedRectangle(D2D1::RoundedRect(rectangle, 7, 7), accent.Get(), 1.2f);
        draw(text, popupBody_.Get(), rectangle, control == PopupControl::Close ? secondary.Get() : primary.Get());
    };
    auto originalAlignment = DWRITE_TEXT_ALIGNMENT_LEADING;
    popupBody_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    drawButton(PopupControl::Close, D2D1::RectF(308, 14, 340, 46), L"×");
    drawButton(PopupControl::Effects, D2D1::RectF(224, 14, 300, 44), L"Effects");

    auto drawLimit = [&](const wchar_t* label, const LimitWindow& limit, float y) {
        draw(label, popupBody_.Get(), D2D1::RectF(20, y, 180, y + 20), secondary.Get());
        std::wstring exact = limit.present && limit.resetsAt ? L"Resets " + FormatExactReset(limit.resetsAt) : L"Reset time unavailable";
        draw(exact, popupMuted_.Get(), D2D1::RectF(20, y + 21, 245, y + 41), muted.Get());
        std::wstring percent = limit.present ? std::to_wstring(limit.RemainingRounded()) + L"%" : L"—";
        draw(percent, popupPercent_.Get(), D2D1::RectF(255, y - 4, 336, y + 27), primary.Get());
        std::wstring countdown = limit.present ? FormatCountdown(limit.resetsAt, UnixNow()) + L" left" : L"";
        counterSmall_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        draw(countdown, counterSmall_.Get(), D2D1::RectF(255, y + 25, 336, y + 45), secondary.Get());
        auto trackRect = D2D1::RoundedRect(D2D1::RectF(20, y + 47, 246, y + 51), 2, 2);
        popupTarget_->FillRoundedRectangle(trackRect, track.Get());
        if (limit.present) {
            float width = 226.0f * static_cast<float>(limit.Remaining() / 100.0);
            ComPtr<ID2D1SolidColorBrush> valueBrush;
            D2D1_COLOR_F valueColor;
            switch (UsageLevelForRemaining(limit.Remaining())) {
            case UsageLevel::Critical: valueColor = Color(255, 112, 112); break;
            case UsageLevel::Warning: valueColor = Color(255, 184, 107); break;
            default: valueColor = Color(138, 169, 255); break;
            }
            popupTarget_->CreateSolidColorBrush(valueColor, valueBrush.GetAddressOf());
            popupTarget_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(20, y + 47, 20 + width, y + 51), 2, 2), valueBrush.Get());
        }
    };
    popupBody_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    if (snapshot_.fiveHour.present && snapshot_.weekly.present) {
        drawLimit(L"5-hour limit", snapshot_.fiveHour, 76);
        drawLimit(L"Weekly limit", snapshot_.weekly, 145);
    } else {
        if (snapshot_.weekly.present) drawLimit(L"Weekly limit", snapshot_.weekly, 76);
        else if (snapshot_.fiveHour.present) drawLimit(L"5-hour limit", snapshot_.fiveHour, 76);
        else draw(L"No quota windows reported", popupBodySemibold_.Get(), D2D1::RectF(20, 76, 336, 103), primary.Get());
        const auto explanation = !hasSnapshot_ ? L"Waiting for account limits…"
            : !snapshot_.fiveHour.present && snapshot_.weekly.present ? L"No 5-hour window reported by Codex."
            : snapshot_.fiveHour.present ? L"No weekly window reported by Codex."
            : L"Missing limits do not mean unlimited usage.";
        draw(explanation, popupMuted_.Get(), D2D1::RectF(20, 138, 336, 158), muted.Get());
    }

    const float offset = static_cast<float>(382 - PopupHeightDip());
    popupTarget_->DrawLine(D2D1::Point2F(20, 216 - offset), D2D1::Point2F(336, 216 - offset), border.Get(), 0.5f);
    draw(L"Usage resets", popupBodySemibold_.Get(), D2D1::RectF(20, 226 - offset, 190, 248 - offset), primary.Get());
    std::wstring expiry = !snapshot_.resetCreditsKnown ? L"Reset availability not reported"
        : snapshot_.resetCredits == 0 ? L"No active expiration"
        : snapshot_.earliestCreditExpiry ? L"Expires " + FormatCreditExpiry(snapshot_.earliestCreditExpiry) : L"Expiration unavailable";
    draw(expiry, popupMuted_.Get(), D2D1::RectF(20, 250 - offset, 336, 270 - offset), muted.Get());
    popupBodySemibold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    draw(snapshot_.resetCreditsKnown ? std::to_wstring(snapshot_.resetCredits) + L" available" : L"Unavailable", popupBodySemibold_.Get(), D2D1::RectF(230, 226 - offset, 336, 248 - offset), secondary.Get());
    popupBodySemibold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

    std::wstring error = !connected_ ? connectionMessage_ : snapshot_.stale ? snapshot_.error : L"";
    if (!error.empty()) draw(error, popupMuted_.Get(), D2D1::RectF(20, 286 - offset, 336, 324 - offset), warning.Get());
    const float footerY = PopupFooterY();
    draw(FormatLastUpdated(snapshot_.updatedAt, UnixNow()), popupMuted_.Get(), D2D1::RectF(20, footerY, 192, footerY + 32), muted.Get());
    popupBody_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    drawButton(PopupControl::Refresh, D2D1::RectF(194, footerY, 268, footerY + 32), refreshing_ ? L"Refreshing…" : L"Refresh");
    drawButton(PopupControl::Dashboard, D2D1::RectF(274, footerY, 344, footerY + 32), L"Dashboard");
    popupBody_->SetTextAlignment(originalAlignment);

    HRESULT result = popupTarget_->EndDraw();
    if (FAILED(result)) LogDiagnostic(L"graphics", L"popup EndDraw failed", result);
    if (result == D2DERR_RECREATE_TARGET) ReleasePopupTarget();
}

App::PopupControl App::HitPopupControl(float x, float y) const {
    if (x >= 224 && x <= 300 && y >= 14 && y <= 44) return PopupControl::Effects;
    if (x >= 308 && x <= 340 && y >= 14 && y <= 46) return PopupControl::Close;
    const float footerY = PopupFooterY();
    if (x >= 194 && x <= 268 && y >= footerY && y <= footerY + 32) return PopupControl::Refresh;
    if (x >= 274 && x <= 344 && y >= footerY && y <= footerY + 32) return PopupControl::Dashboard;
    return PopupControl::None;
}

void App::InvokePopupControl(PopupControl control) {
    switch (control) {
    case PopupControl::Refresh:
        refreshing_ = true; RenderPopup(); if (client_) client_->Refresh(); break;
    case PopupControl::Dashboard:
        ShellExecuteW(nullptr, L"open", L"https://chatgpt.com/codex/settings/usage", nullptr, nullptr, SW_SHOWNORMAL); break;
    case PopupControl::Close:
        ClosePopup(); break;
    case PopupControl::Effects:
        ShowEffectSettings(); break;
    default: break;
    }
}

void App::AdvancePopupFocus(bool backwards) {
    constexpr std::array<PopupControl, 4> order{PopupControl::Refresh, PopupControl::Dashboard, PopupControl::Effects, PopupControl::Close};
    auto current = std::find(order.begin(), order.end(), popupFocus_);
    int index = current == order.end() ? 0 : static_cast<int>(current - order.begin());
    index = (index + (backwards ? 3 : 1)) % 4;
    popupFocus_ = order[static_cast<size_t>(index)];
    RenderPopup();
}

void App::AnimatePopup() {
    if (!popup_) return;
    float progress = std::min(1.0f, static_cast<float>(GetTickCount64() - popupAnimationStart_) / 190.0f);
    float eased = 1.0f - std::pow(1.0f - progress, 3.0f);
    BYTE alpha = static_cast<BYTE>(std::lround(255.0f * eased));
    SetLayeredWindowAttributes(popup_, 0, alpha, LWA_ALPHA);
    RECT bounds{};
    GetWindowRect(popup_, &bounds);
    int y = popupFinalY_ + static_cast<int>(std::lround((1.0f - eased) * 7.0f * Scale()));
    SetWindowPos(popup_, HWND_TOPMOST, bounds.left, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    if (progress >= 1.0f) KillTimer(popup_, TimerPopupAnimation);
}

LRESULT App::PopupMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint{}; BeginPaint(window, &paint); RenderPopup(); EndPaint(window, &paint); return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (popupTarget_) popupTarget_->Resize(D2D1::SizeU(LOWORD(lParam), HIWORD(lParam)));
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        auto* suggested = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left, suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        ReleasePopupTarget(); return 0;
    }
    case WM_TIMER:
        if (wParam == TimerPopupAnimation) AnimatePopup(); return 0;
    case WM_MOUSEMOVE: {
        if (!popupTrackingMouse_) {
            popupTrackingMouse_ = true;
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, popup_, 0}; TrackMouseEvent(&tracking);
        }
        float x = static_cast<float>(GET_X_LPARAM(lParam)) / Scale();
        float y = static_cast<float>(GET_Y_LPARAM(lParam)) / Scale();
        auto hover = HitPopupControl(x, y);
        if (hover != popupHover_) { popupHover_ = hover; RenderPopup(); }
        SetCursor(LoadCursorW(nullptr, hover == PopupControl::None ? IDC_ARROW : IDC_HAND));
        return 0;
    }
    case WM_MOUSELEAVE:
        popupTrackingMouse_ = false; popupHover_ = PopupControl::None; RenderPopup(); return 0;
    case WM_LBUTTONDOWN: {
        popupKeyboardFocus_ = false;
        SetCapture(window);
        popupPressed_ = HitPopupControl(static_cast<float>(GET_X_LPARAM(lParam)) / Scale(), static_cast<float>(GET_Y_LPARAM(lParam)) / Scale());
        if (popupPressed_ != PopupControl::None) popupFocus_ = popupPressed_;
        RenderPopup(); return 0;
    }
    case WM_LBUTTONUP: {
        ReleaseCapture();
        auto released = HitPopupControl(static_cast<float>(GET_X_LPARAM(lParam)) / Scale(), static_cast<float>(GET_Y_LPARAM(lParam)) / Scale());
        auto pressed = popupPressed_; popupPressed_ = PopupControl::None; RenderPopup();
        if (pressed != PopupControl::None && pressed == released) InvokePopupControl(pressed);
        return 0;
    }
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) ClosePopup();
        else if (wParam == VK_TAB) { popupKeyboardFocus_ = true; AdvancePopupFocus((GetKeyState(VK_SHIFT) & 0x8000) != 0); }
        else if (wParam == VK_RETURN || wParam == VK_SPACE) InvokePopupControl(popupFocus_);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && !shuttingDown_) ClosePopup();
        return 0;
    case WM_CLOSE:
        DestroyWindow(window); return 0;
    case WM_NCDESTROY:
        KillTimer(window, TimerPopupAnimation);
        ReleasePopupTarget();
        popup_ = nullptr;
        popupTrackingMouse_ = false;
        return DefWindowProcW(window, message, wParam, lParam);
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void App::ApplySnapshot(UsageSnapshot snapshot) {
    snapshot_ = std::move(snapshot);
    hasSnapshot_ = true;
    connected_ = true;
    refreshing_ = false;
    connectionMessage_.clear();
    PositionCounter();
    RenderCounter();
    if (popup_) { PositionPopup(); RenderPopup(); }
}

void App::ApplyConnection(bool connected, std::wstring message) {
    connected_ = connected;
    connectionMessage_ = std::move(message);
    if (!connected_ && hasSnapshot_) {
        snapshot_.stale = true;
        snapshot_.error = connectionMessage_;
    }
    if (!connected_) refreshing_ = false;
    RenderCounter();
    if (popup_) RenderPopup();
}

bool App::IsLightTheme() const {
    HKEY key = nullptr;
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        RegQueryValueExW(key, L"SystemUsesLightTheme", nullptr, nullptr, reinterpret_cast<BYTE*>(&value), &size);
        RegCloseKey(key);
    }
    return value != 0;
}
