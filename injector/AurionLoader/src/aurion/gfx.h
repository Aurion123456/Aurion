// Thin Direct2D / DirectWrite wrapper: brushes, shapes, text, gradients.
#pragma once
#include "theme.h"
#include <d2d1.h>
#include <dwrite.h>
#include <dwrite_3.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <deque>
#include <unordered_map>
#include <vector>
#include <utility>

using Microsoft::WRL::ComPtr;

enum class Align { Near = 0, Center = 1, Far = 2 };

class Gfx {
public:
    bool Init(HWND hwnd);
    void Resize(UINT pixelW, UINT pixelH, float dpi);
    // Enables the translucent glass shell. The frame is pushed as a
    // per-pixel-alpha layered surface with UpdateLayeredWindow. Windows
    // transparency effects are auto-enabled for the current user and DWM's
    // acrylic accent is applied behind the surface for a live blur; the same
    // dense smoked wash is painted on every PC regardless of whether the OS
    // honours the accent, so the glass reads identically everywhere with no
    // capture pass, cloak or periodic recapture and never flickers.
    void SetBackdropEnabled(bool enabled);
    // True when the frosted backdrop capture is stale and the shell should
    // schedule another paint so the glass tracks whatever is behind the window.
    bool BackdropNeedsRefresh() const;
    void ReleaseDeviceResources();
    // Releases every COM/D2D object while COM is still initialized; the
    // process exits with CoUninitialize before global destructors run.
    void Shutdown();
    bool Begin();
    bool End();

    float Width()  const { return width_; }
    float Height() const { return height_; }
    float Dpi()    const { return dpi_; }

    ID2D1RenderTarget* RT() const { return rt_.Get(); }
    ID2D1Factory* Factory() const { return d2d_.Get(); }
    ID2D1StrokeStyle* RoundStroke(float w);
    ID2D1StrokeStyle* FlatStroke(float w);

    ID2D1SolidColorBrush* Brush(Color c);
    void FillRect(const RectF& r, Color c);
    void FillRound(const RectF& r, float radius, Color c);
    void StrokeRound(const RectF& r, float radius, Color c, float width = 1.0f);
    void StrokeRect(const RectF& r, Color c, float width = 1.0f);
    void Line(float x1, float y1, float x2, float y2, Color c, float w = 1.0f);
    void Circle(float cx, float cy, float r, Color c);
    void Ring(float cx, float cy, float r, Color c, float w = 1.0f);
    void Ellipse(float cx, float cy, float rx, float ry, Color c);
    void FillEllipse(float cx, float cy, float rx, float ry, Color c);
    void FillGradient(const RectF& r, float radius, const std::vector<std::pair<float, Color>>& stops,
                      D2D1_POINT_2F p1, D2D1_POINT_2F p2);
    void RadialGlow(float cx, float cy, float radius, Color inner, float midPos = 0.55f, float midMul = 0.32f);

    // Decodes an image file via WIC into a cached D2D bitmap (null on
    // failure, cached so a broken file is not retried every frame).
    ID2D1Bitmap* LoadBitmap(const std::wstring& path);
    // The embedded Aurion logo (PNG resource 201), decoded once and cached.
    ID2D1Bitmap* LogoBitmap();
    // Draws a bitmap covering dest (center-crop), inside the caller's clip.
    void DrawBitmapCover(ID2D1Bitmap* bitmap, const RectF& dest);

    void PushClip(const RectF& r);
    void PopClip();
    void SetRotate(float cx, float cy, float degrees);
    void ResetTransform();

    float MeasureW(std::wstring_view s, float size, int weight = 400, bool mono = false);
    float CharW(float size, bool mono = true);
    void Text(const RectF& r, std::wstring_view s, float size, Color c, int weight = 400,
              bool mono = false, Align ha = Align::Near, Align va = Align::Near, bool ellipsis = false);
    // Top-left anchored single line; rect is given generous room so nothing clips.
    void TextXY(float x, float y, std::wstring_view s, float size, Color c, int weight = 400, bool mono = false);
    // Letter-spaced single line (spacing in em units, e.g. 0.08).
    void TextSpaced(const RectF& r, std::wstring_view s, float size, Color c, int weight, float spacing,
                    Align ha = Align::Near, Align va = Align::Near);
    void SetMonoFont(const std::wstring& name);
    // When false, text is drawn verbatim (user script contents, file names).
    void SetLocalize(bool enabled) { localize_ = enabled; }

private:
    enum class Backdrop { Off, Native, Translucent };

    IDWriteTextFormat* GetFormat(float size, int weight, bool mono, Align ha, Align va, bool ellipsis);
    ComPtr<IDWriteTextLayout> MakeLayout(std::wstring_view s, float size, int weight, bool mono);
    bool LoadBundledFonts();
    bool SystemHasFamily(const std::wstring& family);
    void RememberBitmap(const std::wstring& path);
    void EnsureSurface(UINT pixelW, UINT pixelH);
    void ReleaseSurface();
    bool PushLayered();
    void ApplyCornerMask();
    bool CaptureBackdrop();
    void ReleaseBackdropBuffer();

    HWND hwnd_ = nullptr;
    ComPtr<ID2D1Factory> d2d_;
    ComPtr<ID2D1DCRenderTarget> rt_;
    HDC memDc_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldDib_ = nullptr;
    void* dibBits_ = nullptr;
    UINT dibW_ = 0, dibH_ = 0;
    // How the glass backdrop is produced; see SetBackdropEnabled.
    Backdrop backdrop_ = Backdrop::Off;
    // Live desktop capture blurred into the frosted backdrop. The window is
    // excluded from screen captures via SetWindowDisplayAffinity so the
    // capture always reads what sits behind it.
    bool backdropAffinity_ = false;
    HDC capDc_ = nullptr;
    HBITMAP capDib_ = nullptr;
    HGDIOBJ oldCap_ = nullptr;
    void* capBits_ = nullptr;
    UINT capW_ = 0, capH_ = 0;
    ComPtr<ID2D1Bitmap> backdropBitmap_;
    UINT backdropBmpW_ = 0, backdropBmpH_ = 0;
    ULONGLONG backdropTick_ = 0;
    int backdropOriginX_ = 0, backdropOriginY_ = 0;
    float backdropLuma_ = 0.5f;
    ComPtr<IDWriteFactory> dw_;
    ComPtr<IDWriteFactory5> dw5_;
    ComPtr<IDWriteInMemoryFontFileLoader> fontLoader_;
    ComPtr<IDWriteFontCollection> fontCollection_;
    std::vector<std::vector<uint8_t>> fontBlobs_;
    std::unordered_map<std::wstring, bool> systemFamilies_;
    ComPtr<IWICImagingFactory> wic_;
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> bitmaps_;
    std::deque<std::wstring> bitmapLru_;
    ComPtr<ID2D1Bitmap> logoBitmap_;
    bool logoTried_ = false;
    std::unordered_map<std::wstring, ComPtr<IDWriteTextFormat>> formats_;
    std::unordered_map<unsigned long long, ComPtr<ID2D1SolidColorBrush>> brushes_;
    std::unordered_map<int, ComPtr<ID2D1StrokeStyle>> roundStrokes_;
    std::unordered_map<int, ComPtr<ID2D1StrokeStyle>> flatStrokes_;
    UINT pixelW_ = 0, pixelH_ = 0;
    float width_ = 0, height_ = 0, dpi_ = 96.0f;
    std::wstring monoFont_ = Metrics::MonoFont;
    bool localize_ = true;
};
