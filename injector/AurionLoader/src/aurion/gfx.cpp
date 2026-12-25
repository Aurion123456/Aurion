#include "gfx.h"
#include "localization.hpp"
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace {


constexpr size_t kMaxCachedBitmaps = 48;

struct AccentPolicy {
    int state;
    int flags;
    int color;
    int animationId;
};
struct WindowCompositionAttribData {
    int attrib;
    void* data;
    ULONG size;
};
using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, WindowCompositionAttribData*);









bool EnableWindowBlur(HWND hwnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return false;
    auto fn = reinterpret_cast<SetWindowCompositionAttributeFn>(
        reinterpret_cast<void*>(GetProcAddress(user32, "SetWindowCompositionAttribute")));
    if (!fn) return false;
    AccentPolicy policy{ 4 , 2, 0x40181818, 0 };
    WindowCompositionAttribData data{ 19 , &policy, sizeof(policy) };
    const BOOL ok = fn(hwnd, &data);
    return ok != FALSE;
}







bool EnsureSystemTransparencyEnabled() {
    HKEY key = nullptr;
    LONG open = RegCreateKeyExW(HKEY_CURRENT_USER,
                                L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, nullptr,
                                0, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr);
    if (open != ERROR_SUCCESS) return true;

    DWORD value = 1, size = sizeof(value), type = 0;
    const LONG status = RegQueryValueExW(key, L"EnableTransparency", nullptr, &type,
                                         reinterpret_cast<BYTE*>(&value), &size);
    const bool known = status == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(value);
    bool changed = false;
    if (!known || value == 0) {
        const DWORD on = 1;
        changed = RegSetValueExW(key, L"EnableTransparency", 0, REG_DWORD,
                                 reinterpret_cast<const BYTE*>(&on), sizeof(on)) == ERROR_SUCCESS;
        if (changed) value = 1;
    }
    RegCloseKey(key);
    if (changed) {
        DWORD_PTR result = 0;
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                            reinterpret_cast<LPARAM>(L"ImmersiveColorSet"), SMTO_ABORTIFHUNG, 1500, &result);


        Sleep(80);
    }
    return !known ? true : value != 0;
}
}

void Gfx::SetBackdropEnabled(bool enabled) {
    if (!hwnd_) return;
    if (!enabled) {




        backdrop_ = Backdrop::Off;
        return;
    }




    backdropAffinity_ = SetWindowDisplayAffinity(hwnd_, 0x00000011) != FALSE;
    backdrop_ = (EnsureSystemTransparencyEnabled() && EnableWindowBlur(hwnd_)) ? Backdrop::Native
                                                                              : Backdrop::Translucent;
}

bool Gfx::BackdropNeedsRefresh() const {
    return backdrop_ != Backdrop::Off && backdropAffinity_ &&
           GetTickCount64() - backdropTick_ >= 110;
}

namespace {


void BoxBlurBgra(uint8_t* bytes, int w, int h, int radius, int passes) {
    if (w <= 0 || h <= 0 || radius <= 0) return;
    std::vector<uint8_t> tmp(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    const int span = radius * 2 + 1;
    std::vector<int> colSums(static_cast<size_t>(w) * 3);
    for (int pass = 0; pass < passes; ++pass) {



        for (int y = 0; y < h; ++y) {
            const uint8_t* src = bytes + static_cast<size_t>(y) * w * 4;
            uint8_t* dst = tmp.data() + static_cast<size_t>(y) * w * 4;
            int sb = 0, sg = 0, sr = 0;
            for (int k = -radius; k <= radius; ++k) {
                const uint8_t* p = src + static_cast<size_t>(std::clamp(k, 0, w - 1)) * 4;
                sb += p[0]; sg += p[1]; sr += p[2];
            }
            for (int x = 0; x < w; ++x) {
                uint8_t* q = dst + static_cast<size_t>(x) * 4;
                q[0] = static_cast<uint8_t>(sb / span);
                q[1] = static_cast<uint8_t>(sg / span);
                q[2] = static_cast<uint8_t>(sr / span);
                q[3] = 255;
                if (x + 1 < w) {
                    const uint8_t* out = src + static_cast<size_t>(std::clamp(x - radius, 0, w - 1)) * 4;
                    const uint8_t* in = src + static_cast<size_t>(std::clamp(x + 1 + radius, 0, w - 1)) * 4;
                    sb += in[0] - out[0]; sg += in[1] - out[1]; sr += in[2] - out[2];
                }
            }
        }

        for (int x = 0; x < w; ++x) {
            int* sums = &colSums[static_cast<size_t>(x) * 3];
            sums[0] = sums[1] = sums[2] = 0;
            for (int k = -radius; k <= radius; ++k) {
                const uint8_t* p = tmp.data() + (static_cast<size_t>(std::clamp(k, 0, h - 1)) * w + x) * 4;
                sums[0] += p[0]; sums[1] += p[1]; sums[2] += p[2];
            }
        }
        for (int y = 0; y < h; ++y) {
            uint8_t* row = bytes + static_cast<size_t>(y) * w * 4;
            for (int x = 0; x < w; ++x) {
                const int* sums = &colSums[static_cast<size_t>(x) * 3];
                uint8_t* q = row + static_cast<size_t>(x) * 4;
                q[0] = static_cast<uint8_t>(sums[0] / span);
                q[1] = static_cast<uint8_t>(sums[1] / span);
                q[2] = static_cast<uint8_t>(sums[2] / span);
                q[3] = 255;
            }
            if (y + 1 < h) {
                const uint8_t* outRow = tmp.data() + static_cast<size_t>(std::clamp(y - radius, 0, h - 1)) * w * 4;
                const uint8_t* inRow = tmp.data() + static_cast<size_t>(std::clamp(y + 1 + radius, 0, h - 1)) * w * 4;
                for (int x = 0; x < w; ++x) {
                    int* sums = &colSums[static_cast<size_t>(x) * 3];
                    const uint8_t* out = outRow + static_cast<size_t>(x) * 4;
                    const uint8_t* in = inRow + static_cast<size_t>(x) * 4;
                    sums[0] += in[0] - out[0]; sums[1] += in[1] - out[1]; sums[2] += in[2] - out[2];
                }
            }
        }
    }
}
}

void Gfx::ReleaseBackdropBuffer() {
    if (capDc_) {
        if (oldCap_) SelectObject(capDc_, oldCap_);
        if (capDib_) DeleteObject(capDib_);
        if (capDc_) DeleteDC(capDc_);
    }
    capDc_ = nullptr;
    capDib_ = nullptr;
    oldCap_ = nullptr;
    capBits_ = nullptr;
    capW_ = capH_ = 0;
}

bool Gfx::CaptureBackdrop() {
    if (!hwnd_ || !backdropAffinity_) return false;



    const int sw = std::clamp(static_cast<int>(pixelW_ / 8), 1, 320);
    const int sh = std::clamp(static_cast<int>(pixelH_ / 8), 1, 240);
    if (!capDc_) {
        capDc_ = CreateCompatibleDC(nullptr);
        if (!capDc_) return false;
    }
    if (!capDib_ || capW_ != static_cast<UINT>(sw) || capH_ != static_cast<UINT>(sh)) {
        if (capDib_) {
            if (oldCap_) SelectObject(capDc_, oldCap_);
            DeleteObject(capDib_);
            capDib_ = nullptr;
            oldCap_ = nullptr;
            capBits_ = nullptr;
        }
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = sw;
        bi.bmiHeader.biHeight = -sh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        capDib_ = CreateDIBSection(capDc_, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!capDib_ || !bits) {
            if (capDib_) { DeleteObject(capDib_); capDib_ = nullptr; }
            capBits_ = nullptr;
            return false;
        }
        oldCap_ = SelectObject(capDc_, capDib_);
        capBits_ = bits;
        capW_ = static_cast<UINT>(sw);
        capH_ = static_cast<UINT>(sh);
    }
    POINT origin{ 0, 0 };
    ClientToScreen(hwnd_, &origin);
    HDC sdc = GetDC(nullptr);
    if (!sdc) return false;
    const int prevMode = SetStretchBltMode(capDc_, HALFTONE);
    SetBrushOrgEx(capDc_, 0, 0, nullptr);
    const BOOL ok = StretchBlt(capDc_, 0, 0, sw, sh, sdc, origin.x, origin.y,
                               static_cast<int>(pixelW_), static_cast<int>(pixelH_), SRCCOPY);
    SetStretchBltMode(capDc_, prevMode);
    ReleaseDC(nullptr, sdc);
    if (!ok || !capBits_) return false;
    BoxBlurBgra(static_cast<uint8_t*>(capBits_), sw, sh, 3, 3);



    const uint8_t* px = static_cast<const uint8_t*>(capBits_);
    const size_t count = static_cast<size_t>(sw) * static_cast<size_t>(sh);
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* p = px + i * 4;
        sum += 0.114 * p[0] + 0.587 * p[1] + 0.299 * p[2];
    }
    backdropLuma_ = count ? static_cast<float>(sum / (count * 255.0)) : 0.5f;
    return true;
}

bool Gfx::Init(HWND hwnd) {
    hwnd_ = hwnd;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dw_.GetAddressOf())))) return false;
    LoadBundledFonts();

    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory),
                     reinterpret_cast<void**>(wic_.GetAddressOf()));
    return true;
}





bool Gfx::LoadBundledFonts() {
    if (!dw_) return false;
    ComPtr<IDWriteFactory5> factory5;
    if (FAILED(dw_.As(&factory5))) return false;
    ComPtr<IDWriteInMemoryFontFileLoader> loader;
    if (FAILED(factory5->CreateInMemoryFontFileLoader(&loader))) return false;
    if (FAILED(factory5->RegisterFontFileLoader(loader.Get()))) return false;
    ComPtr<IDWriteFontSetBuilder> builder;
    ComPtr<IDWriteFontSetBuilder1> builder1;
    if (FAILED(factory5->CreateFontSetBuilder(&builder)) || FAILED(builder.As(&builder1))) {
        factory5->UnregisterFontFileLoader(loader.Get());
        return false;
    }


    static constexpr int kFontResources[] = { 202, 203, 204, 207, 205, 206 };
    fontBlobs_.reserve(std::size(kFontResources));
    bool anyAdded = false;
    for (const int resourceId : kFontResources) {
        const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
        if (!resource) continue;
        const HGLOBAL loaded = LoadResource(nullptr, resource);
        const void* data = loaded ? LockResource(loaded) : nullptr;
        const DWORD size = SizeofResource(nullptr, resource);
        if (!data || size == 0) continue;
        const auto* bytes = static_cast<const uint8_t*>(data);
        fontBlobs_.emplace_back(bytes, bytes + size);
        ComPtr<IDWriteFontFile> file;
        if (FAILED(loader->CreateInMemoryFontFileReference(dw_.Get(), fontBlobs_.back().data(),
                                                           static_cast<UINT32>(fontBlobs_.back().size()),
                                                           nullptr, &file)))
            continue;
        if (SUCCEEDED(builder1->AddFontFile(file.Get()))) anyAdded = true;
    }
    ComPtr<IDWriteFontSet> fontSet;
    ComPtr<IDWriteFontCollection1> collection;
    if (!anyAdded || FAILED(builder->CreateFontSet(&fontSet)) ||
        FAILED(factory5->CreateFontCollectionFromFontSet(fontSet.Get(), &collection))) {
        factory5->UnregisterFontFileLoader(loader.Get());
        fontBlobs_.clear();
        return false;
    }
    fontCollection_ = collection;
    fontLoader_ = loader;
    dw5_ = factory5;
    return true;
}

bool Gfx::SystemHasFamily(const std::wstring& family) {
    const auto cached = systemFamilies_.find(family);
    if (cached != systemFamilies_.end()) return cached->second;
    bool present = false;
    ComPtr<IDWriteFontCollection> system;
    if (SUCCEEDED(dw_->GetSystemFontCollection(&system, FALSE)) && system) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(system->FindFamilyName(family.c_str(), &index, &exists)))
            present = exists != FALSE;
    }
    systemFamilies_[family] = present;
    return present;
}

void Gfx::ReleaseSurface() {
    if (memDc_) {
        if (oldDib_) {
            SelectObject(memDc_, oldDib_);
            oldDib_ = nullptr;
        }
        DeleteDC(memDc_);
        memDc_ = nullptr;
    }
    if (dib_) {
        DeleteObject(dib_);
        dib_ = nullptr;
    }
    dibBits_ = nullptr;
    dibW_ = 0;
    dibH_ = 0;
}

void Gfx::EnsureSurface(UINT pixelW, UINT pixelH) {
    if (memDc_ && dib_ && dibW_ == pixelW && dibH_ == pixelH)
        return;
    ReleaseSurface();
    memDc_ = CreateCompatibleDC(nullptr);
    if (!memDc_)
        return;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = static_cast<LONG>(pixelW);
    bi.bmiHeader.biHeight = -static_cast<LONG>(pixelH);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    dib_ = CreateDIBSection(memDc_, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib_ || !bits) {
        ReleaseSurface();
        return;
    }
    oldDib_ = SelectObject(memDc_, dib_);
    if (!oldDib_ || oldDib_ == HGDI_ERROR) {
        oldDib_ = nullptr;
        ReleaseSurface();
        return;
    }
    dibBits_ = bits;
    dibW_ = pixelW;
    dibH_ = pixelH;
}

void Gfx::ReleaseDeviceResources() {
    rt_.Reset();
    ReleaseSurface();
    brushes_.clear();
    bitmaps_.clear();
    bitmapLru_.clear();
    logoBitmap_.Reset();
    logoTried_ = false;
    backdropBitmap_.Reset();
    backdropBmpW_ = backdropBmpH_ = 0;
    backdropTick_ = 0;
}

void Gfx::Shutdown() {
    ReleaseDeviceResources();
    ReleaseBackdropBuffer();
    formats_.clear();
    roundStrokes_.clear();
    flatStrokes_.clear();
    logoBitmap_.Reset();
    if (dw_ && fontLoader_)
        dw_->UnregisterFontFileLoader(fontLoader_.Get());
    fontCollection_.Reset();
    fontLoader_.Reset();
    dw5_.Reset();
    fontBlobs_.clear();
    systemFamilies_.clear();
    wic_.Reset();
    dw_.Reset();
    d2d_.Reset();
    hwnd_ = nullptr;
}

void Gfx::Resize(UINT pixelW, UINT pixelH, float dpi) {
    pixelW_ = std::max(1u, pixelW);
    pixelH_ = std::max(1u, pixelH);
    dpi_ = dpi;
    backdropTick_ = 0;
    width_ = float(pixelW_) * 96.0f / dpi_ / Metrics::UiScale;
    height_ = float(pixelH_) * 96.0f / dpi_ / Metrics::UiScale;
    if (rt_)
        rt_->SetDpi(dpi, dpi);




}

bool Gfx::Begin() {
    if (!d2d_) return false;
    if (!rt_) {
        auto rtProps = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            dpi_, dpi_, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
        if (FAILED(d2d_->CreateDCRenderTarget(&rtProps, rt_.GetAddressOf()))) return false;
    }
    if (pixelW_ == 0 || pixelH_ == 0) {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        pixelW_ = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
        pixelH_ = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
        width_ = float(pixelW_) * 96.0f / dpi_ / Metrics::UiScale;
        height_ = float(pixelH_) * 96.0f / dpi_ / Metrics::UiScale;
    }
    EnsureSurface(pixelW_, pixelH_);
    if (!memDc_ || !dib_) return false;
    RECT bounds{ 0, 0, static_cast<LONG>(pixelW_), static_cast<LONG>(pixelH_) };
    if (FAILED(rt_->BindDC(memDc_, &bounds))) return false;
    rt_->BeginDraw();


    const bool glass = backdrop_ != Backdrop::Off;
    if (glass) rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    rt_->SetTransform(D2D1::Matrix3x2F::Scale(Metrics::UiScale, Metrics::UiScale));



    rt_->Clear(glass ? Col::Clear : Col::Bg);
    if (glass) {
        const ULONGLONG now = GetTickCount64();
        POINT origin{ 0, 0 };
        ClientToScreen(hwnd_, &origin);




        if (backdropAffinity_ &&
            (!backdropBitmap_ || now - backdropTick_ >= 110)) {
            backdropTick_ = now;
            backdropOriginX_ = origin.x;
            backdropOriginY_ = origin.y;
            if (CaptureBackdrop()) {
                if (!backdropBitmap_ || backdropBmpW_ != capW_ || backdropBmpH_ != capH_) {
                    backdropBitmap_.Reset();
                    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                        dpi_, dpi_);
                    if (FAILED(rt_->CreateBitmap(D2D1::SizeU(capW_, capH_), props,
                                                 backdropBitmap_.GetAddressOf())))
                        backdropBitmap_.Reset();
                    backdropBmpW_ = backdropBitmap_ ? capW_ : 0;
                    backdropBmpH_ = backdropBitmap_ ? capH_ : 0;
                }
                if (backdropBitmap_) {
                    const UINT32 pitch = capW_ * 4;
                    backdropBitmap_->CopyFromMemory(nullptr, capBits_, pitch);
                }
            }
        }
        if (backdropBitmap_) {


            const D2D1_RECT_F dst = D2D1::RectF(0.0f, 0.0f, width_, height_);
            rt_->DrawBitmap(backdropBitmap_.Get(), &dst, 1.0f,
                            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }



        FillRect(R(0.0f, 0.0f, width_, height_), Col::GlassFallback);
    }
    return true;
}

bool Gfx::PushLayered() {
    HDC sdc = GetDC(nullptr);
    if (!sdc) return false;
    POINT src{ 0, 0 };
    SIZE sz{ static_cast<LONG>(pixelW_), static_cast<LONG>(pixelH_) };
    RECT wr{};
    GetWindowRect(hwnd_, &wr);
    POINT dst{ wr.left, wr.top };
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    const BOOL updated = UpdateLayeredWindow(hwnd_, sdc, &dst, &sz, memDc_, &src, 0, &blend, ULW_ALPHA);
    ReleaseDC(nullptr, sdc);
    return updated != FALSE;
}

void Gfx::ApplyCornerMask() {
    if (!dibBits_ || dibW_ == 0 || dibH_ == 0)
        return;



    const float radius = 16.0f * dpi_ / 96.0f;
    const int r = static_cast<int>(std::ceil(radius));
    if (r <= 0)
        return;
    auto* px = static_cast<unsigned char*>(dibBits_);
    const UINT pitch = dibW_ * 4;
    const int W = static_cast<int>(dibW_);
    const int H = static_cast<int>(dibH_);
    auto apply_corner = [&](int ox, int oy, float cx, float cy) {
        for (int y = 0; y < r; ++y) {
            for (int x = 0; x < r; ++x) {
                const float dx = cx - (static_cast<float>(ox + x) + 0.5f);
                const float dy = cy - (static_cast<float>(oy + y) + 0.5f);
                const float dist = std::sqrt(dx * dx + dy * dy);
                float cov = radius - dist + 0.5f;
                if (cov >= 1.0f)
                    continue;
                if (cov < 0.0f)
                    cov = 0.0f;
                unsigned char* p = px + static_cast<size_t>(oy + y) * pitch + static_cast<size_t>(ox + x) * 4;
                p[0] = static_cast<unsigned char>(p[0] * cov);
                p[1] = static_cast<unsigned char>(p[1] * cov);
                p[2] = static_cast<unsigned char>(p[2] * cov);
                p[3] = static_cast<unsigned char>(p[3] * cov);
            }
        }
    };
    apply_corner(0, 0, radius, radius);
    apply_corner(W - r, 0, static_cast<float>(W) - radius, radius);
    apply_corner(0, H - r, radius, static_cast<float>(H) - radius);
    apply_corner(W - r, H - r, static_cast<float>(W) - radius, static_cast<float>(H) - radius);
}
bool Gfx::End() {
    if (!rt_ || !memDc_) return false;
    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        ReleaseDeviceResources();
        return false;
    }
    if (FAILED(hr)) return false;




    ApplyCornerMask();
    return PushLayered();
}

ID2D1StrokeStyle* Gfx::RoundStroke(float w) {
    int key = int(w * 100.0f + 0.5f);
    auto it = roundStrokes_.find(key);
    if (it != roundStrokes_.end()) return it->second.Get();
    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND,
        10.0f, D2D1_DASH_STYLE_SOLID, 0.0f);
    ComPtr<ID2D1StrokeStyle> style;
    if (FAILED(d2d_->CreateStrokeStyle(props, nullptr, 0, style.GetAddressOf()))) return nullptr;
    roundStrokes_[key] = style;
    return style.Get();
}

ID2D1StrokeStyle* Gfx::FlatStroke(float w) {
    int key = int(w * 100.0f + 0.5f);
    auto it = flatStrokes_.find(key);
    if (it != flatStrokes_.end()) return it->second.Get();
    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER);
    ComPtr<ID2D1StrokeStyle> style;
    if (FAILED(d2d_->CreateStrokeStyle(props, nullptr, 0, style.GetAddressOf()))) return nullptr;
    flatStrokes_[key] = style;
    return style.Get();
}

ID2D1SolidColorBrush* Gfx::Brush(Color c) {
    if (!rt_) return nullptr;
    unsigned a = (unsigned)std::lround(std::clamp(c.a, 0.0f, 1.0f) * 255.0f);
    unsigned r = (unsigned)std::lround(std::clamp(c.r, 0.0f, 1.0f) * 255.0f);
    unsigned g = (unsigned)std::lround(std::clamp(c.g, 0.0f, 1.0f) * 255.0f);
    unsigned b = (unsigned)std::lround(std::clamp(c.b, 0.0f, 1.0f) * 255.0f);
    unsigned long long key = (unsigned long long(a) << 24) | (unsigned long long(r) << 16) | (g << 8) | b;
    auto it = brushes_.find(key);
    if (it != brushes_.end()) return it->second.Get();
    ComPtr<ID2D1SolidColorBrush> brush;
    D2D1_COLOR_F col{ r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f };
    if (FAILED(rt_->CreateSolidColorBrush(col, brush.GetAddressOf()))) return nullptr;
    brushes_[key] = brush;
    return brush.Get();
}

void Gfx::FillRect(const RectF& r, Color c) {
    if (c.a <= 0.0f) return;
    rt_->FillRectangle(r, Brush(c));
}

void Gfx::FillRound(const RectF& r, float radius, Color c) {
    if (c.a <= 0.0f) return;
    float rad = std::min(radius, std::min(W(r), H(r)) * 0.5f);
    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), Brush(c));
}

void Gfx::StrokeRound(const RectF& r, float radius, Color c, float width) {
    if (c.a <= 0.0f) return;
    float rad = std::min(radius, std::min(W(r), H(r)) * 0.5f);
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, rad, rad), Brush(c), width);
}

void Gfx::StrokeRect(const RectF& r, Color c, float width) {
    if (c.a <= 0.0f) return;
    rt_->DrawRectangle(r, Brush(c), width);
}

void Gfx::Line(float x1, float y1, float x2, float y2, Color c, float w) {
    if (c.a <= 0.0f) return;
    rt_->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), Brush(c), w, RoundStroke(w));
}

void Gfx::Circle(float cx, float cy, float r, Color c) {
    if (c.a <= 0.0f) return;
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), Brush(c));
}

void Gfx::Ring(float cx, float cy, float r, Color c, float w) {
    if (c.a <= 0.0f) return;
    rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), Brush(c), w, RoundStroke(w));
}

void Gfx::Ellipse(float cx, float cy, float rx, float ry, Color c) {
    if (c.a <= 0.0f) return;
    rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), Brush(c), 1.0f);
}

void Gfx::FillEllipse(float cx, float cy, float rx, float ry, Color c) {
    if (c.a <= 0.0f) return;
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), Brush(c));
}

void Gfx::FillGradient(const RectF& r, float radius, const std::vector<std::pair<float, Color>>& stops,
                       D2D1_POINT_2F p1, D2D1_POINT_2F p2) {
    if (stops.size() < 2) return;
    std::vector<D2D1_GRADIENT_STOP> gs;
    gs.reserve(stops.size());
    for (auto& s : stops) gs.push_back(D2D1::GradientStop(s.first, s.second));
    ComPtr<ID2D1GradientStopCollection> coll;
    if (FAILED(rt_->CreateGradientStopCollection(gs.data(), (UINT32)gs.size(), coll.GetAddressOf()))) return;
    ComPtr<ID2D1LinearGradientBrush> brush;
    if (FAILED(rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p1, p2), coll.Get(),
                                              brush.GetAddressOf()))) return;
    float rad = std::min(radius, std::min(W(r), H(r)) * 0.5f);
    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush.Get());
}

void Gfx::RadialGlow(float cx, float cy, float radius, Color inner, float midPos, float midMul) {
    D2D1_GRADIENT_STOP gs[3] = {
        { 0.0f, inner },
        { midPos, Color{ inner.r, inner.g, inner.b, inner.a * midMul } },
        { 1.0f, Color{ inner.r, inner.g, inner.b, 0.0f } },
    };
    ComPtr<ID2D1GradientStopCollection> coll;
    if (FAILED(rt_->CreateGradientStopCollection(gs, 3, coll.GetAddressOf()))) return;
    D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES props{};
    props.center = D2D1::Point2F(cx, cy);
    props.gradientOriginOffset = D2D1::Point2F(0, 0);
    props.radiusX = radius;
    props.radiusY = radius;
    ComPtr<ID2D1RadialGradientBrush> brush;
    if (FAILED(rt_->CreateRadialGradientBrush(props, coll.Get(), brush.GetAddressOf()))) return;
    rt_->FillRectangle(R(cx - radius, cy - radius, radius * 2, radius * 2), brush.Get());
}

void Gfx::RememberBitmap(const std::wstring& path) {
    for (auto it = bitmapLru_.begin(); it != bitmapLru_.end(); ++it) {
        if (*it == path) {
            bitmapLru_.erase(it);
            break;
        }
    }
    bitmapLru_.push_back(path);
    while (bitmapLru_.size() > kMaxCachedBitmaps) {
        const std::wstring victim = bitmapLru_.front();
        bitmapLru_.pop_front();
        if (victim != path)
            bitmaps_.erase(victim);
    }
}

ID2D1Bitmap* Gfx::LoadBitmap(const std::wstring& path) {
    const auto cached = bitmaps_.find(path);
    if (cached != bitmaps_.end()) {
        RememberBitmap(path);
        return cached->second.Get();
    }
    auto fail = [this, &path]() {
        bitmaps_[path] = nullptr;
        RememberBitmap(path);
        return static_cast<ID2D1Bitmap*>(nullptr);
    };
    if (!wic_ || !rt_)
        return fail();
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic_->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf())))
        return fail();
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.GetAddressOf())))
        return fail();
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic_->CreateFormatConverter(converter.GetAddressOf())))
        return fail();
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)))
        return fail();
    ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(rt_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, bitmap.GetAddressOf())))
        return fail();
    ID2D1Bitmap* raw = bitmap.Get();
    bitmaps_[path] = bitmap;
    RememberBitmap(path);
    return raw;
}

ID2D1Bitmap* Gfx::LogoBitmap() {
    if (logoTried_)
        return logoBitmap_.Get();
    logoTried_ = true;
    if (!wic_ || !rt_)
        return nullptr;


    const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(201), RT_RCDATA);
    if (!resource)
        return nullptr;
    const HGLOBAL loaded = LoadResource(nullptr, resource);
    if (!loaded)
        return nullptr;
    const void* data = LockResource(loaded);
    const DWORD size = SizeofResource(nullptr, resource);
    if (!data || size == 0)
        return nullptr;
    ComPtr<IWICStream> stream;
    if (FAILED(wic_->CreateStream(stream.GetAddressOf())))
        return nullptr;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(static_cast<const BYTE*>(data)), size)))
        return nullptr;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic_->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                             decoder.GetAddressOf())))
        return nullptr;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.GetAddressOf())))
        return nullptr;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic_->CreateFormatConverter(converter.GetAddressOf())))
        return nullptr;
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)))
        return nullptr;
    if (FAILED(rt_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, logoBitmap_.GetAddressOf())))
        return nullptr;
    return logoBitmap_.Get();
}

void Gfx::DrawBitmapCover(ID2D1Bitmap* bitmap, const RectF& dest) {
    if (!bitmap || !rt_)
        return;
    const D2D1_SIZE_F srcSize = bitmap->GetSize();
    if (srcSize.width <= 0.0f || srcSize.height <= 0.0f || W(dest) <= 0.0f || H(dest) <= 0.0f)
        return;
    const float destAspect = W(dest) / H(dest);
    const float srcAspect = srcSize.width / srcSize.height;
    D2D1_RECT_F src{};
    if (srcAspect > destAspect) {
        const float cropW = srcSize.height * destAspect;
        src = D2D1::RectF((srcSize.width - cropW) * 0.5f, 0.0f, (srcSize.width + cropW) * 0.5f, srcSize.height);
    } else {
        const float cropH = srcSize.width / destAspect;
        src = D2D1::RectF(0.0f, (srcSize.height - cropH) * 0.5f, srcSize.width, (srcSize.height + cropH) * 0.5f);
    }
    rt_->DrawBitmap(bitmap, dest, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
}

void Gfx::PushClip(const RectF& r) {
    rt_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

void Gfx::PopClip() {
    rt_->PopAxisAlignedClip();
}

void Gfx::SetRotate(float cx, float cy, float degrees) {
    rt_->SetTransform(D2D1::Matrix3x2F::Rotation(degrees, D2D1::Point2F(cx, cy)) *
                      D2D1::Matrix3x2F::Scale(Metrics::UiScale, Metrics::UiScale));
}

void Gfx::ResetTransform() {
    rt_->SetTransform(D2D1::Matrix3x2F::Scale(Metrics::UiScale, Metrics::UiScale));
}

IDWriteTextFormat* Gfx::GetFormat(float size, int weight, bool mono, Align ha, Align va, bool ellipsis) {
    wchar_t key[96];
    swprintf_s(key, L"%d|%d|%d|%d|%d|%d|%d", int(size * 10.0f + 0.5f), weight, mono ? 1 : 0, int(ha), int(va), ellipsis ? 1 : 0, 0);
    auto it = formats_.find(key);
    if (it != formats_.end()) return it->second.Get();
    ComPtr<IDWriteTextFormat> fmt;





    const wchar_t* family = nullptr;
    IDWriteFontCollection* collection = nullptr;
    if (mono) {
        if (monoFont_ == Metrics::MonoFont) {
            if (fontCollection_) {
                family = Metrics::MonoFont;
                collection = fontCollection_.Get();
            } else {
                family = Metrics::MonoFontFallback;
            }
        } else {
            family = SystemHasFamily(monoFont_) ? monoFont_.c_str() : Metrics::MonoFontFallback;
        }
    } else if (fontCollection_) {
        family = Metrics::UiFont;
        collection = fontCollection_.Get();
    } else {
        family = Metrics::UiFontFallback;
    }
    HRESULT hr = dw_->CreateTextFormat(family, collection, (DWRITE_FONT_WEIGHT)weight,
                                       DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us",
                                       fmt.GetAddressOf());
    if (FAILED(hr) && collection) {

        hr = dw_->CreateTextFormat(mono ? Metrics::MonoFontFallback : Metrics::UiFontFallback, nullptr,
                                   (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                   size, L"en-us", fmt.GetAddressOf());
    }
    if (FAILED(hr)) return nullptr;
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    fmt->SetTextAlignment(ha == Align::Near ? DWRITE_TEXT_ALIGNMENT_LEADING
                         : ha == Align::Center ? DWRITE_TEXT_ALIGNMENT_CENTER
                                               : DWRITE_TEXT_ALIGNMENT_TRAILING);
    fmt->SetParagraphAlignment(va == Align::Near ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR
                              : va == Align::Center ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER
                                                    : DWRITE_PARAGRAPH_ALIGNMENT_FAR);
    if (ellipsis) {
        ComPtr<IDWriteInlineObject> sign;
        if (SUCCEEDED(dw_->CreateEllipsisTrimmingSign(fmt.Get(), sign.GetAddressOf()))) {
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            fmt->SetTrimming(&trim, sign.Get());
        }
    }
    formats_[key] = fmt;
    return fmt.Get();
}

ComPtr<IDWriteTextLayout> Gfx::MakeLayout(std::wstring_view s, float size, int weight, bool mono) {
    ComPtr<IDWriteTextLayout> layout;
    IDWriteTextFormat* fmt = GetFormat(size, weight, mono, Align::Near, Align::Near, false);
    if (!fmt) return layout;
    if (FAILED(dw_->CreateTextLayout(s.data(), (UINT32)s.size(), fmt, 100000.0f, 10000.0f, layout.GetAddressOf())))
        return layout;
    return layout;
}

float Gfx::MeasureW(std::wstring_view s, float size, int weight, bool mono) {
    if (s.empty()) return 0.0f;
    std::wstring translated = localize_ ? L10n::Translate(s) : std::wstring(s);
    auto layout = MakeLayout(translated, size, weight, mono);
    if (!layout) return 0.0f;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

float Gfx::CharW(float size, bool mono) {
    return MeasureW(L"0000000000", size, 400, mono) / 10.0f;
}

void Gfx::Text(const RectF& r, std::wstring_view s, float size, Color c, int weight, bool mono, Align ha, Align va, bool ellipsis) {
    if (s.empty() || c.a <= 0.0f) return;
    IDWriteTextFormat* fmt = GetFormat(size, weight, mono, ha, va, ellipsis);
    if (!fmt) return;


    std::wstring translated = localize_ ? L10n::Translate(s) : std::wstring(s);
    rt_->DrawText(translated.data(), (UINT32)translated.size(), fmt, r, Brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
}

void Gfx::TextXY(float x, float y, std::wstring_view s, float size, Color c, int weight, bool mono) {
    if (s.empty()) return;
    RectF r{ x, y, x + 6000.0f, y + 600.0f };
    Text(r, s, size, c, weight, mono, Align::Near, Align::Near, false);
}

void Gfx::TextSpaced(const RectF& r, std::wstring_view s, float size, Color c, int weight, float spacing,
                     Align ha, Align va) {
    if (s.empty() || c.a <= 0.0f) return;

    IDWriteTextFormat* fmt = GetFormat(size, weight, false, Align::Near, va, false);
    if (!fmt) return;


    std::wstring translated = localize_ ? L10n::Translate(s) : std::wstring(s);
    s = translated;
    float extra = spacing * size;
    float total = 0.0f;
    for (size_t i = 0; i < s.size(); ++i) {
        std::wstring_view g(s.data() + i, 1);
        total += MeasureW(g, size, weight, false) + extra;
    }
    if (!s.empty()) total -= extra;
    float x = r.left;
    if (ha == Align::Center) x = Cx(r) - total * 0.5f;
    else if (ha == Align::Far) x = r.right - total;
    for (size_t i = 0; i < s.size(); ++i) {
        std::wstring_view g(s.data() + i, 1);
        RectF gr{ x, r.top, x + 200.0f, r.bottom };
        rt_->DrawText(g.data(), 1, fmt, gr, Brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
        x += MeasureW(g, size, weight, false) + extra;
    }
}

void Gfx::SetMonoFont(const std::wstring& name) {
    if (monoFont_ == name) return;
    monoFont_ = name;
    formats_.clear();
}
