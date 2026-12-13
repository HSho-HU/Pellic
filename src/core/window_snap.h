#pragma once

#include <windows.h>

#include <string_view>
#include <vector>

namespace pellic {

struct WindowSnapRect {
    HWND hwnd = nullptr;
    RECT rect{};
    // True for the taskbar windows (Shell_TrayWnd on the primary display, Shell_SecondaryTrayWnd
    // on the others). Taskbars snap to the taskbar alone: no element regions inside them.
    bool isTaskbar = false;
};

// Pure class-name rules (unit-tested without a live desktop).
// Desktop classes are excluded so hovering the desktop means the whole display; the taskbar
// classes are kept so every display's taskbar snaps to the taskbar alone.
bool IsExcludedDesktopClassName(std::wstring_view className) noexcept;
bool IsTaskbarClassName(std::wstring_view className) noexcept;

// A taskbar only counts when a real strip of it is on its monitor: an auto-hidden taskbar is
// moved off-screen leaving a 1-2 px reveal strip, which must not become the snap target.
// An empty monitorRect means "unknown monitor" and the rect itself is judged.
bool IsVisibleTaskbarRect(const RECT& taskbarRect, const RECT& monitorRect) noexcept;

// Picks the taskbar rectangle to snap to. DWMWA_EXTENDED_FRAME_BOUNDS and GetWindowRect agree
// on Windows 11 taskbars (measured on a per-monitor-v2 process), so ties go to the DWM rect
// (the preference every other window uses); when one source reports the window off its monitor
// (auto-hide) and the other reports it visible, the visible one wins.
RECT ChooseTaskbarRect(
    const RECT& dwmRect, bool dwmOk, const RECT& windowRect, bool windowOk, const RECT& monitorRect) noexcept;

// True when inner lies fully inside outer (edges may coincide).
bool RectFullyContains(const RECT& outer, const RECT& inner) noexcept;

// Drops non-taskbar entries fully contained in a taskbar entry (taskbar sub-windows such as
// XAML islands or overflow hosts sitting on the taskbar strip), so they cannot steal the hover
// from the taskbar itself.
void RemoveTaskbarSubWindows(std::vector<WindowSnapRect>& rects);

std::vector<WindowSnapRect> CaptureVisibleWindowRects(HWND excludeOwner = nullptr);
// Topmost entry containing pt (nullptr when none); the pointer stays valid while `rects` does.
// A taskbar entry containing pt wins over any entry above it: the cursor is on the taskbar
// strip itself, so taskbar sub-windows there do not steal the hover.
const WindowSnapRect* FindWindowSnapAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt);
bool FindWindowAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt, RECT& outRect);

}  // namespace pellic
