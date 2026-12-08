#include "Confetti.h"
#include "Diagnostics.h"
#include "Watchdog.h"

#include <d2d1helper.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <string>
#include <chrono>

using Microsoft::WRL::ComPtr;

namespace {
constexpr wchar_t ClassName[] = L"CodexUsageTaskbar.Native.Confetti";
constexpr UINT_PTR AnimationTimer = 1;
constexpr float Duration = 5.2f;
float Smooth(float value) { value = std::clamp(value, 0.0f, 1.0f); return value * value * (3 - 2 * value); }
}

ConfettiOverlay::Surface::~Surface() {
    if (window) DestroyWindow(window);
    brush.Reset();
    headlineBrush.Reset();
    headlineBitmap.Reset();
    particleAtlas.Reset(); spriteBatch.Reset(); spriteContext.Reset();
    target.Reset();
    dcTarget.Reset();
    visual.Reset();
    compositionTarget.Reset();
    swapChain.Reset();
    if (dc && oldBitmap) SelectObject(dc, oldBitmap);
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
}

ConfettiOverlay::~ConfettiOverlay() { Stop(); }

void ConfettiOverlay::Stop() {
    pending_.clear();
    ReleaseSurfaces();
}

void ConfettiOverlay::ReleaseSurfaces() {
    UiScope scope(UiStage::ConfettiCleanup);
    if (stopFrames_) SetEvent(stopFrames_);
    if (frameThread_.joinable()) frameThread_.join();
    if (frameTimer_) { CloseHandle(frameTimer_); frameTimer_ = nullptr; }
    if (stopFrames_) { CloseHandle(stopFrames_); stopFrames_ = nullptr; }
    framePending_ = false;
    if (!surfaces_.empty()) KillTimer(surfaces_.front()->window, AnimationTimer);
    surfaces_.clear();
    if (timerResolution_) { timeEndPeriod(1); timerResolution_ = false; }
}

bool ConfettiOverlay::StartFrames(HWND window) {
    frameTimer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!frameTimer_) {
        frameTimer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_MODIFY_STATE | SYNCHRONIZE);
        timerResolution_ = timeBeginPeriod(1) == TIMERR_NOERROR;
    }
    stopFrames_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!frameTimer_ || !stopFrames_) return false;
    try {
        frameThread_ = std::thread([this, window] {
            using Clock = std::chrono::steady_clock;
            auto next = Clock::now();
            const HANDLE handles[]{stopFrames_, frameTimer_};
            for (;;) {
                next += std::chrono::nanoseconds(16'666'667);
                const auto now = Clock::now();
                if (next < now) next = now;
                LARGE_INTEGER due{};
                due.QuadPart = -std::max<LONGLONG>(1, std::chrono::duration_cast<std::chrono::nanoseconds>(next - now).count() / 100);
                if (!SetWaitableTimer(frameTimer_, &due, 0, nullptr, nullptr, FALSE)) break;
                if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
                // Keep at most one pending frame; a busy UI must never receive
                // a backlog of obsolete animation frames.
                if (!framePending_.exchange(true) && !PostMessageW(window, FrameMessage, 0, 0)) break;
            }
        });
    } catch (...) { return false; }
    return true;
}

bool ConfettiOverlay::InitializeComposition() {
    if (composition_) return true;
    ComPtr<ID3D11Device> graphics;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, graphics.GetAddressOf(), nullptr, nullptr))) return false;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<ID2D1Device> device;
    ComPtr<IDCompositionDevice> composition;
    if (FAILED(graphics.As(&dxgi)) || FAILED(factory_->CreateDevice(dxgi.Get(), device.GetAddressOf())) ||
        FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(composition.GetAddressOf())))) return false;
    graphics_ = std::move(graphics); device_ = std::move(device); composition_ = std::move(composition);
    return true;
}

bool ConfettiOverlay::CreateGpuTarget(Surface& surface, int width, int height) {
    if (!InitializeComposition()) return false;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<ID2D1DeviceContext> context;
    if (FAILED(graphics_.As(&dxgi)) || FAILED(dxgi->GetAdapter(adapter.GetAddressOf())) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf()))) ||
        FAILED(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context.GetAddressOf()))) return false;
    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = width; description.Height = height;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    description.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(factory->CreateSwapChainForComposition(graphics_.Get(), &description, nullptr, surface.swapChain.GetAddressOf()))) return false;
    ComPtr<IDXGISurface> backBuffer;
    ComPtr<ID2D1Bitmap1> bitmap;
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(description.Format, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(surface.swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()))) ||
        FAILED(context->CreateBitmapFromDxgiSurface(backBuffer.Get(), &properties, bitmap.GetAddressOf()))) return false;
    context->SetTarget(bitmap.Get());
    surface.target = context;
    if (SUCCEEDED(context.As(&surface.spriteContext)) &&
        FAILED(surface.spriteContext->CreateSpriteBatch(surface.spriteBatch.GetAddressOf()))) surface.spriteContext.Reset();
    if (FAILED(composition_->CreateTargetForHwnd(surface.window, TRUE, surface.compositionTarget.GetAddressOf())) ||
        FAILED(composition_->CreateVisual(surface.visual.GetAddressOf())) ||
        FAILED(surface.visual->SetContent(surface.swapChain.Get())) ||
        FAILED(surface.compositionTarget->SetRoot(surface.visual.Get())) || FAILED(composition_->Commit())) return false;
    return SetLayeredWindowAttributes(surface.window, 0, 255, LWA_ALPHA) != FALSE;
}

bool ConfettiOverlay::CreateSoftwareTarget(Surface& surface, int width, int height) {
    // Remote sessions and systems without a usable GPU retain the same effect.
    SetWindowLongPtrW(surface.window, GWL_EXSTYLE, GetWindowLongPtrW(surface.window, GWL_EXSTYLE) & ~WS_EX_NOREDIRECTIONBITMAP);
    // Reset layered state before using UpdateLayeredWindow after a GPU failure.
    const auto style = GetWindowLongPtrW(surface.window, GWL_EXSTYLE);
    SetWindowLongPtrW(surface.window, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
    SetWindowLongPtrW(surface.window, GWL_EXSTYLE, style);
    surface.spriteBatch.Reset(); surface.spriteContext.Reset();
    surface.target.Reset(); surface.visual.Reset(); surface.compositionTarget.Reset(); surface.swapChain.Reset();
    surface.dc = CreateCompatibleDC(nullptr);
    if (!surface.dc) return false;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = width; bitmap.bmiHeader.biHeight = -height;
    bitmap.bmiHeader.biPlanes = 1; bitmap.bmiHeader.biBitCount = 32; bitmap.bmiHeader.biCompression = BI_RGB;
    surface.bitmap = CreateDIBSection(surface.dc, &bitmap, DIB_RGB_COLORS, &surface.bits, nullptr, 0);
    if (!surface.bitmap) return false;
    surface.oldBitmap = SelectObject(surface.dc, surface.bitmap);
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(factory_->CreateDCRenderTarget(&properties, surface.dcTarget.GetAddressOf()))) return false;
    RECT pixels{0, 0, width, height};
    if (FAILED(surface.dcTarget->BindDC(surface.dc, &pixels))) return false;
    surface.target = surface.dcTarget;
    return true;
}

bool ConfettiOverlay::Fire(HWND anchor, unsigned completed, const ProjectEffect& effect) {
    if (!surfaces_.empty()) {
        const float elapsed = static_cast<float>(GetTickCount64() - started_) / 1000;
        if (effect == effect_ && elapsed < Duration) completed_ += completed;
        else if (!pending_.empty() && pending_.back().effect == effect) pending_.back().count += completed;
        else pending_.push_back({completed, effect});
        return true;
    }
    return Start(anchor, completed, effect);
}

bool ConfettiOverlay::Start(HWND anchor, unsigned completed, const ProjectEffect& effect) {
    UiScope scope(UiStage::ConfettiStart);
    ReleaseSurfaces();
    anchor_ = anchor;
    effect_ = effect;
    effect_.theme = std::min(effect_.theme, EffectThemes().size() - 1);
    completed_ = std::max(1u, completed);
    BOOL animations = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    reducedMotion_ = !animations;

    if (!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
        factory_.ReleaseAndGetAddressOf()))) return false;
    if (!writeFactory_ && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(writeFactory_.ReleaseAndGetAddressOf())))) return false;
    if (!headlineFormat_) {
        if (FAILED(writeFactory_->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, ProjectEffect::DefaultTextSize,
            L"en-US", headlineFormat_.GetAddressOf()))) return false;
        headlineFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        headlineFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    }
    WNDCLASSEXW windowClass{sizeof(windowClass)};
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = ClassName;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    struct Context { ConfettiOverlay* overlay; HWND anchor; unsigned seed; bool success = true; } context{
        this, anchor, static_cast<unsigned>(GetTickCount64())};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM parameter) -> BOOL {
        auto& context = *reinterpret_cast<Context*>(parameter);
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(monitor, &info)) { context.success = false; return TRUE; }
        RECT bounds = info.rcMonitor;
        // Clip at the taskbar edge so the launch appears to come from behind it.
        bounds.bottom = std::min(bounds.bottom, info.rcWork.bottom);
        RECT taskbar{};
        if (context.anchor && MonitorFromWindow(context.anchor, MONITOR_DEFAULTTONEAREST) == monitor &&
            GetWindowRect(context.anchor, &taskbar) && taskbar.top > bounds.top &&
            taskbar.right - taskbar.left > taskbar.bottom - taskbar.top) bounds.bottom = taskbar.top;
        UINT dpi = context.anchor ? GetDpiForWindow(context.anchor) : 96;
        context.success = context.overlay->AddSurface(bounds, static_cast<float>(dpi ? dpi : 96) / 96,
            context.seed++) && context.success;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&context));
    if (!context.success || surfaces_.empty()) { Stop(); return false; }

    started_ = GetTickCount64(); lastElapsed_ = 0;
    for (auto& surface : surfaces_) {
        if (!Render(*surface, 0)) { Stop(); return false; }
        SetWindowPos(surface->window, HWND_TOPMOST, 0, 0, 0, 0,
            SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    }
    // WM_TIMER rounds a nominal 16 ms interval to about 31 ms on many systems.
    // Wake only during motion, on absolute 60 Hz deadlines, without doing any
    // rendering off the UI thread or accumulating missed frames.
    if (reducedMotion_ ? !SetTimer(surfaces_.front()->window, AnimationTimer, 100, nullptr) :
        !StartFrames(surfaces_.front()->window)) { Stop(); return false; }
    return true;
}

bool ConfettiOverlay::AddSurface(const RECT& bounds, float scale, unsigned seed) {
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) return false;
    auto surface = std::make_unique<Surface>();
    surface->bounds = bounds;
    surface->scale = scale;
    surface->window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP, ClassName, L"Codex completion effect", WS_POPUP,
        bounds.left, bounds.top, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!surface->window) return false;
    const UINT dpi = GetDpiForWindow(surface->window);
    scale = static_cast<float>(dpi ? dpi : 96) / 96;
    surface->scale = scale;
    if ((softwareOnly_ || !CreateGpuTarget(*surface, width, height)) && !CreateSoftwareTarget(*surface, width, height)) return false;
    if (FAILED(surface->target->CreateSolidColorBrush(EffectThemes()[effect_.theme].colors[0], surface->brush.GetAddressOf()))) return false;
    surface->target->SetDpi(96, 96);
    if (!effect_.text.empty() && effect_.showText) {
        const float textWidth = std::max(80.0f, std::min(900.0f, width / scale - 64));
        const float textHeight = std::min(360.0f, height / scale * 0.55f);
        if (FAILED(writeFactory_->CreateTextLayout(effect_.text.c_str(), static_cast<UINT32>(effect_.text.size()),
            headlineFormat_.Get(), textWidth, textHeight, surface->headline.GetAddressOf()))) return false;
        DWRITE_TEXT_METRICS metrics{};
        for (float fontSize = static_cast<float>(effect_.textSize); fontSize >= 12; fontSize -= 2) {
            surface->headline->SetFontSize(fontSize, {0, static_cast<UINT32>(effect_.text.size())});
            surface->headline->GetMetrics(&metrics);
            surface->headlineSize = fontSize;
            if (metrics.height <= textHeight && metrics.widthIncludingTrailingWhitespace <= textWidth) break;
        }
        surface->headlineHeight = metrics.height;
        const auto& palette = EffectThemes()[effect_.theme].colors;
        const D2D1_GRADIENT_STOP stops[]{{0, palette[6]}, {0.48f, palette[0]}, {1, palette[1]}};
        ComPtr<ID2D1GradientStopCollection> collection;
        if (FAILED(surface->target->CreateGradientStopCollection(stops, 3, collection.GetAddressOf())) ||
            FAILED(surface->target->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
                D2D1::Point2F(-metrics.width, -metrics.height), D2D1::Point2F(0, 0)),
                collection.Get(), surface->headlineBrush.GetAddressOf()))) return false;
    }
    if (!CacheArtwork(*surface)) return false;
    std::mt19937 random(seed);
    auto between = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); };
    // Five staggered fans create a broad, layered launch, then gravity and
    // flutter carry the pieces into a gentle, screen-wide fall.
    const unsigned count = static_cast<unsigned>(std::clamp(width / scale / 5.0f, 220.0f, 420.0f));
    surface->sprites.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        const float lane = static_cast<float>(i % 5) / 4;
        surface->particles.push_back({width * (0.10f + lane * 0.80f) + between(-25, 25) * scale,
            width * between(-0.30f, 0.30f), height * between(1.10f, 1.48f), height * between(0.70f, 0.88f),
            between(0, 0.48f) + (i % 3 == 0 ? 0.16f : 0), between(3.2f, 6.8f) * scale,
            between(0, 360), between(-200, 200), between(0, 6.2832f), i % 7u,
            i % 17 == 0 ? 2u : (i % 9 == 0 ? 1u : 0u)});
    }
    surfaces_.push_back(std::move(surface));
    return true;
}

bool ConfettiOverlay::CacheArtwork(Surface& surface) {
    // Rasterize paper, dots, and curved ribbons once. Animation then needs
    // one textured quad per piece instead of repeated vector tessellation.
    ComPtr<ID2D1BitmapRenderTarget> atlas;
    if (FAILED(surface.target->CreateCompatibleRenderTarget(D2D1::SizeF(224, 192), atlas.GetAddressOf()))) return false;
    atlas->BeginDraw(); atlas->Clear(D2D1::ColorF(0, 0.0f));
    auto* paper = atlas.Get();
    for (unsigned color = 0; color < 7; ++color) for (unsigned shape = 0; shape < 3; ++shape) {
        paper->SetTransform(D2D1::Matrix3x2F::Translation(16.0f + color * 32, 32.0f + shape * 64));
        auto colorValue = EffectThemes()[effect_.theme].colors[color];
        surface.brush->SetColor(colorValue);
        if (shape == 1) paper->FillEllipse(D2D1::Ellipse(D2D1::Point2F(), 5.2f, 5.2f), surface.brush.Get());
        else if (shape == 2) {
            D2D1_POINT_2F previous{0, -24};
            for (int segment = 1; segment <= 16; ++segment) {
                const float along = static_cast<float>(segment) / 16;
                D2D1_POINT_2F next{std::sin(along * 6.2832f) * 4.8f, -24 + along * 48};
                paper->DrawLine(previous, next, surface.brush.Get(), 2.4f); previous = next;
            }
        } else {
            paper->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(-4.4f, -8, 4.4f, 8), 1.4f, 1.4f), surface.brush.Get());
            colorValue.r = std::min(1.0f, colorValue.r + 0.16f); colorValue.g = std::min(1.0f, colorValue.g + 0.16f);
            colorValue.b = std::min(1.0f, colorValue.b + 0.16f); colorValue.a = 0.55f;
            surface.brush->SetColor(colorValue);
            paper->FillRectangle(D2D1::RectF(-4.4f, -8, -2.24f, 8), surface.brush.Get());
        }
    }
    if (FAILED(atlas->EndDraw()) || FAILED(atlas->GetBitmap(surface.particleAtlas.GetAddressOf()))) return false;
    if (surface.headline) {
        ComPtr<ID2D1BitmapRenderTarget> cache;
        const float width = surface.headline->GetMaxWidth(), height = surface.headlineHeight;
        // Cache at physical display resolution so large names remain crisp.
        if (FAILED(surface.target->CreateCompatibleRenderTarget(D2D1::SizeF((width + 8) * surface.scale,
            (height + 8) * surface.scale), cache.GetAddressOf()))) return false;
        cache->BeginDraw(); cache->Clear(D2D1::ColorF(0, 0.0f));
        cache->SetTransform(D2D1::Matrix3x2F::Scale(surface.scale, surface.scale));
        surface.brush->SetColor(D2D1::ColorF(0, 0.65f));
        for (const auto offset : {D2D1::Point2F(-1.5f, -1.5f), D2D1::Point2F(1.5f, -1.5f),
            D2D1::Point2F(-1.5f, 1.5f), D2D1::Point2F(1.5f, 1.5f)})
            cache->DrawTextLayout(D2D1::Point2F(4 + offset.x, 4 + offset.y), surface.headline.Get(), surface.brush.Get());
        // Translate the existing gradient into the cache's positive coordinates.
        surface.headlineBrush->SetTransform(D2D1::Matrix3x2F::Translation(width + 4, height + 4));
        cache->DrawTextLayout(D2D1::Point2F(4, 4), surface.headline.Get(), surface.headlineBrush.Get());
        if (FAILED(cache->EndDraw()) || FAILED(cache->GetBitmap(surface.headlineBitmap.GetAddressOf()))) return false;
    }
    return true;
}

bool ConfettiOverlay::Render(Surface& surface, float elapsed, bool present) {
    UiScope scope(UiStage::ConfettiRender);
    const float width = static_cast<float>(surface.bounds.right - surface.bounds.left);
    const float height = static_cast<float>(surface.bounds.bottom - surface.bounds.top);
    RECT pixels{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    if (surface.dcTarget && FAILED(surface.dcTarget->BindDC(surface.dc, &pixels))) return false;
    auto* target = surface.target.Get();
    target->BeginDraw();
    target->SetTransform(D2D1::Matrix3x2F::Identity());
    target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    if (!reducedMotion_ && elapsed < Duration) {
        surface.sprites.clear();
        const float fade = 1 - Smooth((elapsed - 3.35f) / 1.55f);
        for (const auto& piece : surface.particles) {
            const float time = elapsed - piece.delay;
            if (time < 0) continue;
            const float travel = (1 - std::exp(-0.60f * time)) / 0.60f;
            const float x = piece.x + piece.vx * travel + std::sin(time * 3 + piece.phase) * 17 * surface.scale * time;
            const float y = height + 16 * surface.scale - piece.vy * time + 0.5f * piece.gravity * time * time;
            if (x < -60 || x > width + 60 || y < -60 || y > height + 60) continue;
            const float alpha = fade * Smooth(time / 0.06f);
            const float fold = std::cos(time * 7 + piece.phase);
            const float shade = 0.78f + 0.22f * std::abs(fold);
            const float spriteScale = piece.size / 8;
            const auto transform = D2D1::Matrix3x2F::Scale((0.26f + 0.74f * std::abs(fold)) * spriteScale, spriteScale) *
                D2D1::Matrix3x2F::Rotation(piece.angle + time * piece.spin) * D2D1::Matrix3x2F::Translation(x, y);
            if (surface.spriteBatch) {
                const float opacity = alpha * shade;
                surface.sprites.push_back({D2D1::RectU(piece.color * 32, piece.shape * 64, (piece.color + 1) * 32, (piece.shape + 1) * 64),
                    D2D1::ColorF(opacity, opacity, opacity, opacity), transform});
            } else {
                target->SetTransform(transform);
                target->DrawBitmap(surface.particleAtlas.Get(), D2D1::RectF(-16, -32, 16, 32), alpha * shade,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                    D2D1::RectF(piece.color * 32.0f, piece.shape * 64.0f, (piece.color + 1) * 32.0f, (piece.shape + 1) * 64.0f));
            }
        }
        if (surface.spriteBatch && !surface.sprites.empty()) {
            const auto& first = surface.sprites.front();
            const D2D1_RECT_F destination{-16, -32, 16, 32};
            surface.spriteBatch->Clear();
            const auto added = surface.spriteBatch->AddSprites(static_cast<UINT32>(surface.sprites.size()), &destination,
                &first.source, &first.tint, &first.transform, 0, sizeof(Surface::Sprite), sizeof(Surface::Sprite), sizeof(Surface::Sprite));
            if (FAILED(added)) { target->EndDraw(); return false; }
            target->SetTransform(D2D1::Matrix3x2F::Identity());
            target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            surface.spriteContext->DrawSpriteBatch(surface.spriteBatch.Get(), surface.particleAtlas.Get(),
                D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, D2D1_SPRITE_OPTIONS_CLAMP_TO_SOURCE_RECTANGLE);
            target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        }
    }
    const float announcementStart = static_cast<float>(effect_.textDelaySeconds);
    const bool announcement = surface.headlineBitmap && (reducedMotion_ || elapsed >= announcementStart);
    const float scale = surface.scale;
    if (announcement) {
        const float time = reducedMotion_ ? elapsed : elapsed - announcementStart;
        const float duration = static_cast<float>(effect_.textDurationSeconds);
        const float fadeIn = std::min(0.32f, duration * 0.25f), fadeOut = std::min(0.6f, duration * 0.25f);
        const float arrival = reducedMotion_ ? 1 : Smooth(time / fadeIn);
        const float alpha = reducedMotion_ ? 1 : arrival * (1 - Smooth((time - (duration - fadeOut)) / fadeOut));
        const float textWidth = surface.headline->GetMaxWidth();
        const float zoom = reducedMotion_ ? 1 : 0.96f + 0.04f * arrival;
        const float textHeight = surface.headlineHeight;
        const float right = width - 32 * scale;
        const float bottom = height - 24 * scale + (reducedMotion_ ? 0 : (1 - arrival) * 12 * scale);
        target->SetTransform(D2D1::Matrix3x2F::Scale(zoom, zoom) *
            D2D1::Matrix3x2F::Translation(right, bottom));
        target->DrawBitmap(surface.headlineBitmap.Get(), D2D1::RectF((-textWidth - 4) * scale, (-textHeight - 4) * scale,
            4 * scale, 4 * scale), alpha);
    }
    const auto drawResult = target->EndDraw();
    if (FAILED(drawResult)) { LogDiagnostic(L"confetti", L"EndDraw failed", drawResult); return false; }
    if (!present) return true;
    if (surface.swapChain) {
        const auto result = surface.swapChain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
        if (FAILED(result) && result != DXGI_ERROR_WAS_STILL_DRAWING)
            LogDiagnostic(L"confetti", L"Present failed", result);
        return SUCCEEDED(result) || result == DXGI_ERROR_WAS_STILL_DRAWING;
    }
    POINT source{};
    POINT destination{surface.bounds.left, surface.bounds.top};
    SIZE size{static_cast<LONG>(width), static_cast<LONG>(height)};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    return UpdateLayeredWindow(surface.window, nullptr, &destination, &size, surface.dc, &source, 0, &blend, ULW_ALPHA) != FALSE;
}

void ConfettiOverlay::Tick() {
    const float elapsed = static_cast<float>(GetTickCount64() - started_) / 1000;
    const bool hasAnnouncement = effect_.showText && !effect_.text.empty();
    const float textDuration = static_cast<float>(effect_.textDurationSeconds);
    const float duration = reducedMotion_ ? (hasAnnouncement ? textDuration : 2.4f) :
        std::max(Duration, hasAnnouncement ? static_cast<float>(effect_.textDelaySeconds) + textDuration : 0.0f);
    if (elapsed >= duration) {
        if (pending_.empty()) Stop();
        else {
            auto next = std::move(pending_.front()); pending_.pop_front();
            Start(anchor_, next.count, next.effect);
        }
        return;
    }
    // Still text needs no repeated drawing. Also stop redrawing the hold phase
    // of long announcements once the paper has cleared.
    if (reducedMotion_) return;
    const float textTime = elapsed - static_cast<float>(effect_.textDelaySeconds);
    const float previousTextTime = lastElapsed_ - static_cast<float>(effect_.textDelaySeconds);
    const float fadeOut = std::min(0.6f, textDuration * 0.25f);
    const bool holding = textTime >= 0.32f && textTime < textDuration - fadeOut;
    const bool wasHolding = previousTextTime >= 0.32f && previousTextTime < textDuration - fadeOut;
    if (!(lastElapsed_ >= Duration && holding && wasHolding))
        for (auto& surface : surfaces_) if (!Render(*surface, elapsed)) { Stop(); return; }
    lastElapsed_ = elapsed;
}

LRESULT CALLBACK ConfettiOverlay::WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* overlay = reinterpret_cast<ConfettiOverlay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        overlay = static_cast<ConfettiOverlay*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(overlay));
    }
    switch (message) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: if (overlay && wParam == AnimationTimer) overlay->Tick(); return 0;
    case FrameMessage:
        if (overlay) { overlay->framePending_ = false; overlay->Tick(); }
        return 0;
    case WM_DISPLAYCHANGE: if (overlay) overlay->Stop(); return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
