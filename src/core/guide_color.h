#pragma once

#include <windows.h>

#include <cstdint>
#include <string_view>

namespace pellic {

// Colour of the capture overlay's guide lines (settings.ini `guide_color`).
enum class GuideColorMode {
    Default,  // the app's blue
    System,   // the Windows accent colour
};

struct GuideColors {
    COLORREF accent;  // selection border, loupe edge
    COLORREF hover;   // lighter variant (loupe crosshair)
};

const char* GuideColorModeIniValue(GuideColorMode mode) noexcept;
// Unknown text leaves `out` untouched and returns false.
bool ParseGuideColorMode(std::string_view text, GuideColorMode& out) noexcept;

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
// Resolves the colours for a mode. System reads the Windows accent now (registry, then DWM) and
// falls back to the default blue on failure. Nothing is cached.
GuideColors ResolveGuideColors(GuideColorMode mode) noexcept;

}  // namespace pellic
