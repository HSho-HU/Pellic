#pragma once

#include <windows.h>

namespace pellic {

// True when the tray's low-level keyboard hook must swallow this key while the capture overlay
// is active. The overlay is shown from the hook flow and is not always the foreground window
// (foreground lock), so Escape would otherwise go to the previously active app and never cancel
// the selection. The hook posts the Escape to the overlay instead.
inline bool ShouldSwallowCaptureEscapeKey(unsigned vk, bool isDown, bool isUp, bool overlayActive) noexcept {
    return overlayActive && vk == VK_ESCAPE && (isDown || isUp);
}

}  // namespace pellic
