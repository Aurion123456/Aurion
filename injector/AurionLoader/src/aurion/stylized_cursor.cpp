#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "stylized_cursor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace {

struct Pt {
    float x, y;
};

float DistSeg(float px, float py, float ax, float ay, float bx, float by) {
    const float vx = bx - ax;
    const float vy = by - ay;
    const float wx = px - ax;
    const float wy = py - ay;
    const float len2 = vx * vx + vy * vy;
    const float t = len2 > 1e-6f ? std::clamp((wx * vx + wy * vy) / len2, 0.0f, 1.0f) : 0.0f;
    const float dx = wx - vx * t;
    const float dy = wy - vy * t;
    return std::sqrt(dx * dx + dy * dy);
}

// Signed distance to a closed polygon: negative inside.
float DistPoly(float px, float py, const Pt* pts, int count) {
    bool inside = false;
    float best = 1e9f;
    for (int i = 0, j = count - 1; i < count; j = i++) {
        const Pt& a = pts[i];
        const Pt& b = pts[j];
        if (((a.y > py) != (b.y > py)) && (px < (b.x - a.x) * (py - a.y) / (b.y - a.y) + a.x))
            inside = !inside;
        best = std::min(best, DistSeg(px, py, a.x, a.y, b.x, b.y));
    }
    return inside ? -best : best;
}

float DistBox(float px, float py, float cx, float cy, float hx, float hy, float radius) {
    const float qx = std::abs(px - cx) - (hx - radius);
    const float qy = std::abs(py - cy) - (hy - radius);
    const float ox = std::max(qx, 0.0f);
    const float oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - radius;
}

float DistCapsule(float px, float py, float ax, float ay, float bx, float by, float radius) {
    return DistSeg(px, py, ax, ay, bx, by) - radius;
}

// 32x32-system-cursor-pixel equivalent at 96 DPI, or 0 on failure.
HCURSOR BuildCursor(int size, float hotX, float hotY, const std::function<float(float, float)>& sdf) {
    constexpr int kSub = 4;
    constexpr float kInk = 0.65f; // outline reaches this far into the shape
    constexpr float kOut = 0.70f; // and this far outside it
    const float scale = static_cast<float>(size) / 32.0f;
    std::vector<uint32_t> pixels(static_cast<size_t>(size) * size, 0u);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            int fill = 0, edge = 0;
            for (int sy = 0; sy < kSub; ++sy) {
                for (int sx = 0; sx < kSub; ++sx) {
                    const float lx = (static_cast<float>(x) + (sx + 0.5f) / kSub) / scale;
                    const float ly = (static_cast<float>(y) + (sy + 0.5f) / kSub) / scale;
                    const float d = sdf(lx, ly);
                    if (d <= -kInk) ++fill;
                    else if (d <= kOut) ++edge;
                }
            }
            const int covered = fill + edge;
            if (covered == 0) continue;
            constexpr float kSamples = static_cast<float>(kSub * kSub);
            const float fa = fill / kSamples;
            const float ea = edge / kSamples;
            const float alpha = fa + ea;
            // Straight-alpha white fill (#F6F6F7) with a near-black outline (#0B0B0D).
            const uint8_t a8 = static_cast<uint8_t>(std::lround(alpha * 255.0f));
            const uint8_t r8 = static_cast<uint8_t>(std::lround((fa * 246.0f + ea * 11.0f) / alpha));
            const uint8_t g8 = static_cast<uint8_t>(std::lround((fa * 246.0f + ea * 11.0f) / alpha));
            const uint8_t b8 = static_cast<uint8_t>(std::lround((fa * 247.0f + ea * 13.0f) / alpha));
            pixels[static_cast<size_t>(y) * size + x] =
                static_cast<uint32_t>(a8) << 24 | static_cast<uint32_t>(r8) << 16 |
                static_cast<uint32_t>(g8) << 8 | static_cast<uint32_t>(b8);
        }
    }

    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = size;
    bi.bV5Height = size; // bottom-up DIB
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000u;
    bi.bV5GreenMask = 0x0000FF00u;
    bi.bV5BlueMask = 0x000000FFu;
    bi.bV5AlphaMask = 0xFF000000u;
    void* dibBits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<const BITMAPINFO*>(&bi), DIB_RGB_COLORS,
                                     &dibBits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color || !dibBits) {
        if (color) DeleteObject(color);
        return nullptr;
    }
    auto* dst = static_cast<uint32_t*>(dibBits);
    for (int y = 0; y < size; ++y) {
        std::memcpy(dst + static_cast<size_t>(size - 1 - y) * size,
                    pixels.data() + static_cast<size_t>(y) * size,
                    static_cast<size_t>(size) * sizeof(uint32_t));
    }
    const int maskStride = ((size + 15) / 16) * 2;
    std::vector<uint8_t> maskBits(static_cast<size_t>(maskStride) * size, 0u);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, maskBits.data());
    ICONINFO info{};
    info.fIcon = FALSE;
    info.xHotspot = static_cast<DWORD>(std::lround(hotX * scale));
    info.yHotspot = static_cast<DWORD>(std::lround(hotY * scale));
    info.hbmMask = mask;
    info.hbmColor = color;
    HCURSOR cursor = mask ? CreateIconIndirect(&info) : nullptr;
    DeleteObject(color);
    if (mask) DeleteObject(mask);
    return cursor;
}

int SystemCursorSize() {
    using GetDpiForSystemFn = UINT(WINAPI*)();
    UINT dpi = 96;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto fn = reinterpret_cast<GetDpiForSystemFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "GetDpiForSystem")));
        if (fn) dpi = fn();
    }
    const int size = static_cast<int>(std::lround(32.0 * static_cast<double>(dpi) / 96.0));
    return std::clamp(size, 32, 96);
}

HCURSOR BuildArrow() {
    // Classic pointer with a slightly trimmed tail; hotspot at the tip.
    static const Pt arrow[] = {
        { 3.2f, 2.2f }, { 3.2f, 23.4f }, { 8.2f, 18.6f }, { 11.8f, 27.0f },
        { 15.8f, 25.3f }, { 12.2f, 17.0f }, { 19.0f, 17.0f },
    };
    return BuildCursor(SystemCursorSize(), 3.2f, 2.2f, [](float x, float y) {
        return DistPoly(x, y, arrow, 7);
    });
}

HCURSOR BuildIBeam() {
    return BuildCursor(SystemCursorSize(), 16.0f, 16.0f, [](float x, float y) {
        const float stem = DistBox(x, y, 16.0f, 16.0f, 2.4f, 9.3f, 0.9f);
        const float top = DistBox(x, y, 16.0f, 6.4f, 6.6f, 1.9f, 0.9f);
        const float bottom = DistBox(x, y, 16.0f, 25.6f, 6.6f, 1.9f, 0.9f);
        return std::min(stem, std::min(top, bottom));
    });
}

HCURSOR BuildHand() {
    // Pointing hand: index finger, three folded fingers, palm and thumb.
    return BuildCursor(SystemCursorSize(), 11.5f, 3.1f, [](float x, float y) {
        float d = DistCapsule(x, y, 11.5f, 14.0f, 11.5f, 5.2f, 2.35f);
        d = std::min(d, DistCapsule(x, y, 15.2f, 15.0f, 15.2f, 8.6f, 2.25f));
        d = std::min(d, DistCapsule(x, y, 18.7f, 15.5f, 18.7f, 10.2f, 2.15f));
        d = std::min(d, DistCapsule(x, y, 22.0f, 16.2f, 22.0f, 12.4f, 2.05f));
        d = std::min(d, DistBox(x, y, 16.0f, 21.6f, 7.4f, 6.2f, 4.2f));
        d = std::min(d, DistCapsule(x, y, 9.0f, 18.2f, 5.6f, 13.4f, 2.3f));
        return d;
    });
}

} // namespace

HCURSOR StyledArrowCursor() {
    static HCURSOR cached = BuildArrow();
    return cached;
}

HCURSOR StyledIBeamCursor() {
    static HCURSOR cached = BuildIBeam();
    return cached;
}

HCURSOR StyledHandCursor() {
    static HCURSOR cached = BuildHand();
    return cached;
}
