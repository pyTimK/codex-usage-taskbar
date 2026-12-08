#pragma once

#include <windows.h>
#include <d2d1_3.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <memory>
#include <vector>
#include <deque>
#include <thread>
#include <atomic>
#include "Effects.h"

// A short-lived, click-through desktop surface. No window takes focus.
class ConfettiOverlay {
public:
    ConfettiOverlay() = default;
    ~ConfettiOverlay();
    bool Fire(HWND anchor, unsigned completed = 1, const ProjectEffect& effect = {});
    void Stop();

private:
    friend struct ConfettiTestAccess;
    static constexpr UINT FrameMessage = WM_APP + 53;
    struct Particle {
        float x, vx, vy, gravity, delay, size, angle, spin, phase;
        unsigned color, shape;
    };
    struct Surface {
        HWND window{};
        RECT bounds{};
        HDC dc{};
        HBITMAP bitmap{};
        HGDIOBJ oldBitmap{};
        void* bits{};
        float scale = 1;
        std::vector<Particle> particles;
        Microsoft::WRL::ComPtr<ID2D1RenderTarget> target;
        Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcTarget;
        Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;
        Microsoft::WRL::ComPtr<IDCompositionTarget> compositionTarget;
        Microsoft::WRL::ComPtr<IDCompositionVisual> visual;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> particleAtlas;
        Microsoft::WRL::ComPtr<ID2D1DeviceContext3> spriteContext;
        Microsoft::WRL::ComPtr<ID2D1SpriteBatch> spriteBatch;
        struct Sprite { D2D1_RECT_U source; D2D1_COLOR_F tint; D2D1_MATRIX_3X2_F transform; };
        std::vector<Sprite> sprites;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> headlineBitmap;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> headline;
        Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> headlineBrush;
        float headlineHeight = 0;
        float headlineSize = 0;
        ~Surface();
    };
    static LRESULT CALLBACK WindowProc(HWND, UINT, WPARAM, LPARAM);
    bool AddSurface(const RECT& bounds, float scale, unsigned seed);
    bool InitializeComposition();
    bool CreateGpuTarget(Surface& surface, int width, int height);
    bool CreateSoftwareTarget(Surface& surface, int width, int height);
    bool CacheArtwork(Surface& surface);
    bool StartFrames(HWND window);
    bool Start(HWND anchor, unsigned completed, const ProjectEffect& effect);
    void ReleaseSurfaces();
    bool Render(Surface& surface, float elapsed, bool present = true);
    void Tick();

    Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
    Microsoft::WRL::ComPtr<ID3D11Device> graphics_;
    Microsoft::WRL::ComPtr<ID2D1Device> device_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> composition_;
    Microsoft::WRL::ComPtr<IDWriteFactory> writeFactory_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> headlineFormat_;
    std::vector<std::unique_ptr<Surface>> surfaces_;
    ULONGLONG started_ = 0;
    unsigned completed_ = 1;
    bool reducedMotion_ = false;
    bool softwareOnly_ = false, timerResolution_ = false;
    HANDLE frameTimer_{}, stopFrames_{};
    std::thread frameThread_;
    std::atomic_bool framePending_{false};
    float lastElapsed_ = 0;
    ProjectEffect effect_;
    HWND anchor_{};
    struct Pending { unsigned count; ProjectEffect effect; };
    std::deque<Pending> pending_;
};
