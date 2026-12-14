#include "core/guide_color.h"

#include <dwmapi.h>

#include <algorithm>
#include <string>

namespace pellic {

namespace {

constexpr COLORREF Rgb(int r, int g, int b) noexcept {
    return static_cast<COLORREF>(r | (g << 8) | (b << 16));
}

constexpr int kHoverBlendPercent = 18;   // 0x3B82F6 -> ~0x60A5FA
constexpr int kDarkLiftPercent = 40;
constexpr int kDarkLumaLimit = 80;       // 0..255; below this the accent is lifted

int Luma(COLORREF c) noexcept {
    return (GetRValue(c) * 299 + GetGValue(c) * 587 + GetBValue(c) * 114) / 1000;
}

}  // namespace

const char* GuideColorModeIniValue(GuideColorMode mode) noexcept {
    return mode == GuideColorMode::System ? "system" : "default";
}

bool ParseGuideColorMode(std::string_view text, GuideColorMode& out) noexcept {
    std::string lower;
    for (char ch : text) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        lower.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch);
    }
    if (lower == "default") {
        out = GuideColorMode::Default;
        return true;
    }
    if (lower == "system") {
        out = GuideColorMode::System;
        return true;
    }
    return false;
}

GuideColors DefaultGuideColors() noexcept {
    return GuideColors{Rgb(0x3B, 0x82, 0xF6), Rgb(0x60, 0xA5, 0xFA)};
}

COLORREF ColorRefFromAbgr(uint32_t abgr) noexcept {
    return Rgb(static_cast<int>(abgr & 0xFF), static_cast<int>((abgr >> 8) & 0xFF),
               static_cast<int>((abgr >> 16) & 0xFF));
}

COLORREF ColorRefFromArgb(uint32_t argb) noexcept {
    return Rgb(static_cast<int>((argb >> 16) & 0xFF), static_cast<int>((argb >> 8) & 0xFF),
               static_cast<int>(argb & 0xFF));
}

COLORREF LightenColor(COLORREF color, int amountPercent) noexcept {
    const int a = (std::clamp)(amountPercent, 0, 100);
    auto mix = [a](int c) { return c + ((255 - c) * a + 50) / 100; };
    return Rgb(mix(GetRValue(color)), mix(GetGValue(color)), mix(GetBValue(color)));
}

GuideColors GuideColorsFromAccent(COLORREF accent) noexcept {
    if (Luma(accent) < kDarkLumaLimit) {
        accent = LightenColor(accent, kDarkLiftPercent);
    }
    return GuideColors{accent, LightenColor(accent, kHoverBlendPercent)};
}

GuideColors ResolveGuideColors(GuideColorMode mode) noexcept {
    if (mode != GuideColorMode::System) {
        return DefaultGuideColors();
    }
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (::RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor",
                       RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS) {
        return GuideColorsFromAccent(ColorRefFromAbgr(value));
    }
    DWORD argb = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(::DwmGetColorizationColor(&argb, &opaque))) {
        return GuideColorsFromAccent(ColorRefFromArgb(argb));
    }
    return DefaultGuideColors();
}

}  // namespace pellic
