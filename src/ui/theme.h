#pragma once

#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cstdint>

#include "util/win_utils.h"

namespace pellic::theme {

constexpr COLORREF RgbHex(uint8_t r, uint8_t g, uint8_t b) noexcept {
    return static_cast<COLORREF>(
        static_cast<uint32_t>(r) |
        (static_cast<uint32_t>(g) << 8) |
        (static_cast<uint32_t>(b) << 16));
}

// Dark modern Windows 11 palette
inline constexpr COLORREF kBgWindow = RgbHex(0x14, 0x16, 0x1A);
inline constexpr COLORREF kBgSurface = RgbHex(0x1C, 0x20, 0x28);
inline constexpr COLORREF kBgSurfaceHover = RgbHex(0x25, 0x2B, 0x36);
inline constexpr COLORREF kBgSurfaceActive = RgbHex(0x2D, 0x35, 0x45);
inline constexpr COLORREF kBorderSubtle = RgbHex(0x2A, 0x30, 0x3C);
inline constexpr COLORREF kTextPrimary = RgbHex(0xF1, 0xF5, 0xF9);
inline constexpr COLORREF kTextSecondary = RgbHex(0x94, 0xA3, 0xB8);
inline constexpr COLORREF kAccent = RgbHex(0x3B, 0x82, 0xF6);
inline constexpr COLORREF kAccentHover = RgbHex(0x60, 0xA5, 0xFA);
inline constexpr COLORREF kDanger = RgbHex(0xEF, 0x44, 0x44);
inline constexpr COLORREF kSuccess = RgbHex(0x22, 0xC5, 0x5E);

// Editor annotation swatch colors
inline constexpr COLORREF kSwatchRed = RgbHex(0xEF, 0x44, 0x44);
inline constexpr COLORREF kSwatchAmber = RgbHex(0xF5, 0x9E, 0x0B);
inline constexpr COLORREF kSwatchGreen = RgbHex(0x22, 0xC5, 0x5E);
inline constexpr COLORREF kSwatchBlue = RgbHex(0x3B, 0x82, 0xF6);
inline constexpr COLORREF kSwatchWhite = RgbHex(0xF8, 0xFA, 0xFC);
inline constexpr COLORREF kSwatchBlack = RgbHex(0x0F, 0x17, 0x2A);

// Corner radii & spacing (in DIPs)
inline constexpr int kRadiusSmall = 6;
inline constexpr int kRadiusMedium = 8;
inline constexpr int kRadiusLarge = 12;
inline constexpr int kSpacingXs = 4;
inline constexpr int kSpacingSm = 8;
inline constexpr int kSpacingMd = 12;
inline constexpr int kSpacingLg = 16;

inline Gdiplus::Color ToGdiplusColor(COLORREF rgb, BYTE alpha = 255) noexcept {
    return Gdiplus::Color(alpha, GetRValue(rgb), GetGValue(rgb), GetBValue(rgb));
}

inline Gdiplus::RectF ToGdiplusRectF(const RECT& rc) noexcept {
    return Gdiplus::RectF(
        static_cast<Gdiplus::REAL>(rc.left),
        static_cast<Gdiplus::REAL>(rc.top),
        static_cast<Gdiplus::REAL>(rc.right - rc.left),
        static_cast<Gdiplus::REAL>(rc.bottom - rc.top));
}

inline void AddRoundedRect(
    Gdiplus::GraphicsPath& path,
    const Gdiplus::RectF& rect,
    float radius) {
    if (rect.Width <= 0.0f || rect.Height <= 0.0f) {
        return;
    }
    const float maxRadius = (std::min)(rect.Width, rect.Height) * 0.5f;
    const float r = (std::min)(radius, maxRadius);
    if (r <= 0.01f) {
        path.AddRectangle(rect);
        return;
    }

    const float d = r * 2.0f;
    const float right = rect.X + rect.Width;
    const float bottom = rect.Y + rect.Height;

    path.StartFigure();
    path.AddArc(rect.X, rect.Y, d, d, 180.0f, 90.0f);
    path.AddArc(right - d, rect.Y, d, d, 270.0f, 90.0f);
    path.AddArc(right - d, bottom - d, d, d, 0.0f, 90.0f);
    path.AddArc(rect.X, bottom - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

inline void AddRoundedRect(
    Gdiplus::GraphicsPath& path,
    float x,
    float y,
    float w,
    float h,
    float radius) {
    AddRoundedRect(path, Gdiplus::RectF(x, y, w, h), radius);
}

inline const wchar_t* ResolvePreferredUiFontName() noexcept {
    static const wchar_t* const resolved = []() -> const wchar_t* {
        HDC hdc = ::GetDC(nullptr);
        if (!hdc) {
            return L"Segoe UI";
        }
        bool found = false;
        LOGFONTW lf{};
        lf.lfCharSet = DEFAULT_CHARSET;
        ::wcscpy_s(lf.lfFaceName, L"Segoe UI Variable Text");
        ::EnumFontFamiliesExW(
            hdc,
            &lf,
            [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lParam) -> int {
                *reinterpret_cast<bool*>(lParam) = true;
                return 0;
            },
            reinterpret_cast<LPARAM>(&found),
            0);
        ::ReleaseDC(nullptr, hdc);
        return found ? L"Segoe UI Variable Text" : L"Segoe UI";
    }();
    return resolved;
}

inline UniqueHFont CreateUiFont(
    float dpiScale,
    int dipSize,
    int weight = FW_NORMAL,
    bool italic = false) noexcept {
    LOGFONTW lf{};
    lf.lfHeight = -ScaleDip(dipSize, dpiScale);
    lf.lfWeight = weight;
    lf.lfItalic = italic ? TRUE : FALSE;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    ::wcscpy_s(lf.lfFaceName, ResolvePreferredUiFontName());
    return UniqueHFont(::CreateFontIndirectW(&lf));
}

}  // namespace pellic::theme
