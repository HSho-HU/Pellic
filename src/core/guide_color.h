#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <string_view>

namespace pellic {

// Colour of the capture overlay's guide lines (settings.ini `guide_color`).
enum class GuideColorMode {
    Default,  // the app's blue
    System,   // the Windows accent colour
    Red,      // preset #EF4444
    Green,    // preset #22C55E
    Yellow,   // preset #EAB308
    Pink,     // preset #EC4899
    White,    // preset #FFFFFF
};

constexpr int kGuideColorModeCount = 7;

// Preset order shown by the settings window.
inline constexpr std::array<GuideColorMode, kGuideColorModeCount> kGuideColorModes = {
    GuideColorMode::Default,
    GuideColorMode::System,
    GuideColorMode::Red,
    GuideColorMode::Green,
    GuideColorMode::Yellow,
    GuideColorMode::Pink,
    GuideColorMode::White,
};

struct GuideColors {
    COLORREF accent;  // selection border, loupe edge
    COLORREF hover;   // lighter variant (loupe crosshair)
};

const char* GuideColorModeIniValue(GuideColorMode mode) noexcept;
// Unknown text leaves `out` untouched and returns false.
bool ParseGuideColorMode(std::string_view text, GuideColorMode& out) noexcept;

// Raw accent of a preset, or the app blue for Default / System. Never touches the registry, so
// the settings window can fill its swatches without caching anything; System's live accent comes
// from ResolveGuideColors.
COLORREF GuideColorPresetAccent(GuideColorMode mode) noexcept;
// The app's default blue pair (same values as theme::kAccent / kAccentHover).
GuideColors DefaultGuideColors() noexcept;
// DWM AccentColor registry value (0xAABBGGRR) to COLORREF; alpha is ignored.
COLORREF ColorRefFromAbgr(uint32_t abgr) noexcept;
// DwmGetColorizationColor value (0xAARRGGBB) to COLORREF; alpha is ignored.
COLORREF ColorRefFromArgb(uint32_t argb) noexcept;
// Blend toward white; amountPercent is clamped to 0..100.
COLORREF LightenColor(COLORREF color, int amountPercent) noexcept;
// Accent plus its hover variant. A dark accent is lifted first so it stays visible on the dimmed screen.
GuideColors GuideColorsFromAccent(COLORREF accent) noexcept;
// Resolves the colours for a mode. Presets derive their hover from the accent; System reads the
// Windows accent now (registry, then DWM) and falls back to the default blue on failure. Nothing
// is cached.
GuideColors ResolveGuideColors(GuideColorMode mode) noexcept;

}  // namespace pellic
