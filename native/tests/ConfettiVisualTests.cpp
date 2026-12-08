#include "../src/Confetti.h"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <iostream>
#include <chrono>
#include <cstring>
#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace {
void Check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
}

// Inspect the renderer's own bitmap, not a capture of the user's desktop.
struct ConfettiTestAccess {
    static bool Start(ConfettiOverlay& effect, HWND anchor, unsigned count = 1, const ProjectEffect& project = {}) {
        const HWND before = GetForegroundWindow();
        const bool started = effect.Fire(anchor, count, project);
        Check(GetForegroundWindow() == before, "starting or queueing an effect must never take foreground focus");
        return started;
    }
    static std::vector<unsigned char> Pixels(ConfettiOverlay& effect, ConfettiOverlay::Surface& surface) {
        const UINT width = surface.bounds.right - surface.bounds.left, height = surface.bounds.bottom - surface.bounds.top;
        std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 4);
        if (surface.bits) { std::memcpy(pixels.data(), surface.bits, pixels.size()); return pixels; }
        ComPtr<ID3D11Texture2D> backBuffer, staging;
        Check(SUCCEEDED(surface.swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()))), "GPU back buffer must be readable for verification");
        D3D11_TEXTURE2D_DESC description{}; backBuffer->GetDesc(&description);
        description.Usage = D3D11_USAGE_STAGING; description.BindFlags = 0; description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Check(SUCCEEDED(effect.graphics_->CreateTexture2D(&description, nullptr, staging.GetAddressOf())), "GPU verification staging texture must allocate");
        ComPtr<ID3D11DeviceContext> context; effect.graphics_->GetImmediateContext(context.GetAddressOf());
        context->CopyResource(staging.Get(), backBuffer.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "GPU frame must map for verification");
        for (UINT y = 0; y < height; ++y) std::memcpy(pixels.data() + static_cast<size_t>(y) * width * 4,
            static_cast<const unsigned char*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(width) * 4);
        context->Unmap(staging.Get(), 0);
        return pixels;
    }

    static void SaveFrame(ConfettiOverlay& effect, float seconds, const std::filesystem::path& path, bool empty = false) {
        auto& surface = *effect.surfaces_.front();
        // Inspect before Present flips the composition buffers.
        Check(effect.Render(surface, seconds, false), "confetti preview frame must render");
        const LONG width = surface.bounds.right - surface.bounds.left;
        const LONG height = surface.bounds.bottom - surface.bounds.top;
        const DWORD bytes = static_cast<DWORD>(width * height * 4);
        BITMAPFILEHEADER file{};
        file.bfType = 0x4D42;
        file.bfOffBits = sizeof(file) + sizeof(BITMAPINFOHEADER);
        file.bfSize = file.bfOffBits + bytes;
        BITMAPINFOHEADER header{};
        header.biSize = sizeof(header);
        header.biWidth = width;
        header.biHeight = -height;
        header.biPlanes = 1;
        header.biBitCount = 32;
        header.biCompression = BI_RGB;
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(&file), sizeof(file));
        output.write(reinterpret_cast<const char*>(&header), sizeof(header));
        const auto frame = Pixels(effect, surface);
        output.write(reinterpret_cast<const char*>(frame.data()), bytes);
        Check(output.good(), "confetti frame must save");
        auto* pixels = frame.data();
        size_t transparent = 0, painted = 0;
        for (DWORD i = 0; i < bytes; i += 4) {
            if (pixels[i + 3] == 0) ++transparent;
            else ++painted;
            Check(pixels[i] <= pixels[i + 3] && pixels[i + 1] <= pixels[i + 3] && pixels[i + 2] <= pixels[i + 3],
                "all overlay pixels must have premultiplied alpha");
        }
        if (empty) Check(painted == 0, "no generic completion label or checkmark may remain");
        else Check(painted > 200 && transparent > painted * 1.5, "effects must draw on a mostly transparent surface");
    }

    static void Run(const std::filesystem::path& output) {
        std::filesystem::create_directories(output);
        const HWND foreground = GetForegroundWindow();
        const DWORD gdiBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        {
            ConfettiOverlay effect;
            HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
            Check(Start(effect, taskbar), "desktop confetti must start");
            Check(GetForegroundWindow() == foreground, "confetti must never steal focus");
            const size_t displays = effect.surfaces_.size();
            Check(displays == static_cast<size_t>(GetSystemMetrics(SM_CMONITORS)), "every display must have one overlay");
            for (const auto& surface : effect.surfaces_) {
                auto style = GetWindowLongPtrW(surface->window, GWL_EXSTYLE);
                const LONG_PTR required = WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_LAYERED;
                Check((style & required) == required, "overlay must be transparent to input and absent from task switching");
                Check(SendMessageW(surface->window, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE, "overlay must reject activation");
                Check(SendMessageW(surface->window, WM_NCHITTEST, 0, 0) == HTTRANSPARENT, "overlay must pass hit tests through");
            }
            effect.reducedMotion_ = false;
            SaveFrame(effect, 0.65f, output / L"launch.bmp");
            SaveFrame(effect, 1.25f, output / L"spread.bmp");
            SaveFrame(effect, 2.1f, output / L"fall.bmp");
            effect.reducedMotion_ = true;
            SaveFrame(effect, 0, output / L"reduced-motion.bmp", true);
            Check(Start(effect, taskbar, 2), "overlapping completions must replace the existing effect");
            Check(effect.completed_ == 3 && effect.surfaces_.size() == displays, "nearby completions share one effect with an accurate count");
            effect.started_ = GetTickCount64() - 6000;
            effect.Tick();
            Check(effect.surfaces_.empty(), "effect must tear down after its duration");
            Check(!FindWindowW(L"CodexUsageTaskbar.Native.Confetti", nullptr), "no desktop overlay may remain after cleanup");
            for (size_t theme = 0; theme < EffectThemes().size(); ++theme) {
                ProjectEffect project{L"axel", L"Axel", L"Axel, beautifully finished.", theme, true};
                Check(Start(effect, taskbar, 1, project), "themed project effect must start");
                effect.reducedMotion_ = false;
                const auto name = std::wstring(EffectThemes()[theme].id);
                SaveFrame(effect, 1.25f, output / (name + L"-confetti.bmp"));
                SaveFrame(effect, 2.35f, output / (name + L"-announcement.bmp"));
                effect.reducedMotion_ = true;
                SaveFrame(effect, 0, output / (name + L"-reduced-motion.bmp"));
                effect.Stop();
            }
            ProjectEffect ocean{L"ocean-project", L"Ocean project", L"First project finished", 1, true};
            ProjectEffect sunset{L"sunset-project", L"Sunset project", L"Second project finished", 2, true};
            Check(Start(effect, taskbar, 1, ocean) && Start(effect, taskbar, 1, sunset), "different projects must be accepted while an effect is running");
            Check(effect.effect_ == ocean && effect.pending_.size() == 1, "another project must queue without replacing the current announcement");
            effect.started_ = GetTickCount64() - 9000;
            effect.Tick();
            Check(effect.effect_ == sunset && effect.pending_.empty() && !effect.surfaces_.empty(), "queued project effect must play after the first finishes");
            effect.Stop();
            ocean.text = std::wstring(120, L'W');
            Check(Start(effect, taskbar, 1, ocean), "maximum-length screen text must render");
            SaveFrame(effect, 2.35f, output / L"long-announcement.bmp");
            Check(effect.surfaces_.front()->headlineHeight <= std::min(360.0f,
                (effect.surfaces_.front()->bounds.bottom - effect.surfaces_.front()->bounds.top) / effect.surfaces_.front()->scale * 0.55f),
                "long announcements must shrink to fit the lower-right message area");
            effect.Stop();
            ocean.text = L"AXEL";
            Check(Start(effect, taskbar, 1, ocean), "short text must render at the large default size");
            auto& surface = *effect.surfaces_.front();
            Check(surface.headlineSize == 160, "short project names must use the full large default size");
            surface.particles.clear();
            const LONG width = surface.bounds.right - surface.bounds.left;
            const LONG height = surface.bounds.bottom - surface.bounds.top;
            std::vector<unsigned char> frame;
            auto paintedPixels = [&] {
                size_t painted = 0;
                frame = Pixels(effect, surface);
                const auto* pixels = frame.data();
                for (LONG i = 0; i < width * height; ++i) if (pixels[i * 4 + 3]) ++painted;
                return painted;
            };
            effect.reducedMotion_ = false;
            Check(effect.Render(surface, 0.10f, false) && paintedPixels() == 0, "text must respect the short configurable name delay");
            SaveFrame(effect, 0.65f, output / L"large-text-only.bmp");
            Check(paintedPixels() > 5000, "large names must be fully visible in the first second");
            const auto* pixels = frame.data();
            const int top = static_cast<int>(height - (24 + surface.headlineHeight) * surface.scale);
            int minX = width, minY = height, maxX = -1, maxY = -1;
            for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
                if (pixels[(y * width + x) * 4 + 3]) { minX = std::min(minX, x); minY = std::min(minY, y); maxX = std::max(maxX, x); maxY = std::max(maxY, y); }
                if (y < top - 8 || y > top + surface.headlineHeight * surface.scale + 8)
                    Check(pixels[(y * width + x) * 4 + 3] == 0, "only the custom text may be painted: no header, panel, footer, or completion pill");
            }
            Check((minX + maxX) / 2 > width / 2 && (minY + maxY) / 2 > height / 2,
                "the message must sit in the lower-right part of the display");
            Check(maxX < width - 16 * surface.scale && maxY < height - 8 * surface.scale,
                "the corner message must retain margins from the display and taskbar");
            Check(effect.Render(surface, 4.6f, false) && paintedPixels() == 0, "default text must clear at the end of its configured duration");
            effect.Stop();
            ocean.textSize = 80;
            Check(Start(effect, taskbar, 1, ocean), "custom text size must start");
            Check(effect.surfaces_.front()->headlineSize == 80, "an explicit text size must override the large default");
            effect.Stop();
            ocean.textDurationSeconds = 7.5;
            Check(Start(effect, taskbar, 1, ocean), "a longer text duration must start");
            effect.reducedMotion_ = false;
            effect.surfaces_.front()->particles.clear();
            SaveFrame(effect, 6.0f, output / L"long-duration.bmp");
            effect.started_ = GetTickCount64() - 6000; effect.Tick();
            Check(!effect.surfaces_.empty(), "a long message duration must outlast the confetti");
            effect.started_ = GetTickCount64() - 10000; effect.Tick();
            Check(effect.surfaces_.empty(), "the overlay must close after the longer duration");
            Check(Start(effect, taskbar, 1, ocean), "a reduced-motion duration must start");
            effect.reducedMotion_ = true;
            effect.started_ = GetTickCount64() - 4000; effect.Tick();
            Check(!effect.surfaces_.empty(), "reduced motion must honor the configured text duration");
            effect.started_ = GetTickCount64() - 8000; effect.Tick();
            Check(effect.surfaces_.empty(), "reduced-motion text must clear after its configured duration");
            ocean.textDelaySeconds = 2;
            Check(Start(effect, taskbar, 1, ocean), "a custom name delay must start");
            effect.reducedMotion_ = false; effect.surfaces_.front()->particles.clear();
            SaveFrame(effect, 1.8f, output / L"delayed-empty.bmp", true);
            SaveFrame(effect, 2.5f, output / L"delayed-name.bmp");
            effect.Stop();
            for (bool software : {false, true}) {
                effect.softwareOnly_ = software;
                Check(Start(effect, taskbar, 1, ocean), "both rendering backends must start");
                const bool gpu = effect.surfaces_.front()->swapChain != nullptr;
                if (software) Check(!gpu, "forced fallback must use a software target");
                std::cout << "INFO  Confetti backend: " << (gpu ? "GPU composition" : "software fallback");
                const auto begin = std::chrono::steady_clock::now();
                for (int i = 0; i < 120; ++i) for (auto& display : effect.surfaces_)
                    Check(effect.Render(*display, 0.5f + i / 60.0f), "animation frames must submit");
                const auto milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                std::cout << ", " << milliseconds / 120 << " ms/frame across " << effect.surfaces_.size() << " display(s)\n";
                if (gpu) {
                    std::vector<ULONGLONG> gaps;
                    ULONGLONG previous = 0;
                    const auto deadline = GetTickCount64() + 1500;
                    while (GetTickCount64() < deadline) {
                        MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
                        MSG message{};
                        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                            if (message.message == ConfettiOverlay::FrameMessage && message.hwnd == effect.surfaces_.front()->window) {
                                const auto now = GetTickCount64();
                                if (previous) gaps.push_back(now - previous);
                                previous = now;
                            }
                            TranslateMessage(&message); DispatchMessageW(&message);
                        }
                    }
                    Check(!gaps.empty(), "the live animation timer must produce frames");
                    std::sort(gaps.begin(), gaps.end());
                    std::cout << "INFO  Live frame intervals: median " << gaps[gaps.size() / 2] << " ms, p95 " << gaps[gaps.size() * 95 / 100] << " ms\n";
                    const POINT point{effect.surfaces_.front()->bounds.left + 100, effect.surfaces_.front()->bounds.top + 100};
                    Check(WindowFromPoint(point) != effect.surfaces_.front()->window,
                        "a GPU overlay must pass real cross-process pointer hit tests through to the desktop");
                }
                if (software) SaveFrame(effect, 0.65f, output / L"software-fallback.bmp");
                effect.Stop();
                Check(!effect.timerResolution_, "animation timer resolution must be released after stopping");
                Check(!effect.frameThread_.joinable() && !effect.frameTimer_ && !effect.stopFrames_,
                    "the frame scheduler must release its thread and timer handles after stopping");
            }
        }
        Check(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) <= gdiBefore + 2, "confetti must release its GDI surfaces");
        // Focus is checked synchronously at every launch. The user may switch
        // applications freely during the longer rendering/timer benchmarks.
    }
};

void TestConfettiVisuals(const std::filesystem::path& output) { ConfettiTestAccess::Run(output); }
