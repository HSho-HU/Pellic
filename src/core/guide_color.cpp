#include "core/guide_color.h"

#include <dwmapi.h>

#include <algorithm>
#include <string>

namespace pellic {

namespace {

constexpr COLORREF Rgb(int r, int g, int b) noexcept {
    return static_cast<COLORREF>(r | (g << 8) | (b << 16));
}

constexpr COLORREF kDefaultBlue = Rgb(0x3B, 0x82, 0xF6);
constexpr COLORREF kPresetRed = Rgb(0xEF, 0x44, 0x44);
constexpr COLORREF kPresetGreen = Rgb(0x22, 0xC5, 0x5E);
constexpr COLORREF kPresetYellow = Rgb(0xEA, 0xB3, 0x08);
constexpr COLORREF kPresetPink = Rgb(0xEC, 0x48, 0x99);
constexpr COLORREF kPresetWhite = Rgb(0xFF, 0xFF, 0xFF);

constexpr int kHoverBlendPercent = 18;   // 0x3B82F6 -> ~0x60A5FA
constexpr int kDarkLiftPercent = 40;
constexpr int kDarkLumaLimit = 80;       // 0..255; below this the accent is lifted

int Luma(COLORREF c) noexcept {
    return (GetRValue(c) * 299 + GetGValue(c) * 587 + GetBValue(c) * 114) / 1000;
}

}  // namespace

const char* GuideColorModeIniValue(GuideColorMode mode) noexcept {
    switch (mode) {
        case GuideColorMode::System: return "system";
        case GuideColorMode::Red: return "red";
        case GuideColorMode::Green: return "green";
        case GuideColorMode::Yellow: return "yellow";
        case GuideColorMode::Pink: return "pink";
        case GuideColorMode::White: return "white";
        case GuideColorMode::Default: break;
    }
    return "default";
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
    if (lower == "red") {
        out = GuideColorMode::Red;
        return true;
    }
    if (lower == "green") {
        out = GuideColorMode::Green;
        return true;
    }
    if (lower == "yellow") {
        out = GuideColorMode::Yellow;
        return true;
    }
    if (lower == "pink") {
        out = GuideColorMode::Pink;
        return true;
    }
    if (lower == "white") {
        out = GuideColorMode::White;
        return true;
    }
    return false;
}

COLORREF GuideColorPresetAccent(GuideColorMode mode) noexcept {
    switch (mode) {
        case GuideColorMode::Red: return kPresetRed;
        case GuideColorMode::Green: return kPresetGreen;
        case GuideColorMode::Yellow: return kPresetYellow;
        case GuideColorMode::Pink: return kPresetPink;
        case GuideColorMode::White: return kPresetWhite;
        case GuideColorMode::Default:
        case GuideColorMode::System:
            break;
    }
    return kDefaultBlue;
}

GuideColors DefaultGuideColors() noexcept {
    return GuideColors{kDefaultBlue, Rgb(0x60, 0xA5, 0xFA)};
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
    if (mode == GuideColorMode::Default) {
        return DefaultGuideColors();
    }
    if (mode != GuideColorMode::System) {
        return GuideColorsFromAccent(GuideColorPresetAccent(mode));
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
