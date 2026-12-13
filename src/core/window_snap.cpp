#include "core/window_snap.h"

#include <dwmapi.h>

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <cstdint>

namespace pellic {

namespace {

struct EnumContext {
    DWORD currentPid = 0;
    HWND excludeOwner = nullptr;
    std::vector<WindowSnapRect> results;
};

bool IsEmptyRect(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

// Intersection area with the monitor (the rect area when the monitor is unknown/empty);
// 0 when the rect does not touch the monitor at all.
int64_t VisibleArea(const RECT& rc, const RECT& monitorRect) noexcept {
    if (IsEmptyRect(rc)) {
        return 0;
    }
    RECT inter = rc;
    if (!IsEmptyRect(monitorRect) && !::IntersectRect(&inter, &rc, &monitorRect)) {
        return 0;
    }
    return static_cast<int64_t>(inter.right - inter.left) * static_cast<int64_t>(inter.bottom - inter.top);
}

}  // namespace

bool IsExcludedDesktopClassName(std::wstring_view className) noexcept {
    return className == L"Progman" || className == L"WorkerW";
}

bool IsTaskbarClassName(std::wstring_view className) noexcept {
    return className == L"Shell_TrayWnd" || className == L"Shell_SecondaryTrayWnd";
}

bool IsVisibleTaskbarRect(const RECT& taskbarRect, const RECT& monitorRect) noexcept {
    if (IsEmptyRect(taskbarRect)) {
        return false;
    }
    RECT visible = taskbarRect;
    if (!IsEmptyRect(monitorRect)) {
        if (!::IntersectRect(&visible, &taskbarRect, &monitorRect)) {
            return false;
        }
    }
    // More than the 1-2 px reveal strip of an auto-hidden taskbar must be on the monitor.
    return (visible.right - visible.left) > 2 && (visible.bottom - visible.top) > 2;
}

RECT ChooseTaskbarRect(
    const RECT& dwmRect, bool dwmOk, const RECT& windowRect, bool windowOk, const RECT& monitorRect) noexcept {
    const bool hasDwm = dwmOk && !IsEmptyRect(dwmRect);
    const bool hasWindow = windowOk && !IsEmptyRect(windowRect);
    if (!hasDwm && !hasWindow) {
        return RECT{};
    }
    if (!hasWindow) {
        return dwmRect;
    }
    if (!hasDwm) {
        return windowRect;
    }
    // The source that actually shows the taskbar on its monitor wins; ties go to DWM.
    return VisibleArea(windowRect, monitorRect) > VisibleArea(dwmRect, monitorRect) ? windowRect : dwmRect;
}

bool RectFullyContains(const RECT& outer, const RECT& inner) noexcept {
    return !IsEmptyRect(outer) && !IsEmptyRect(inner) && inner.left >= outer.left && inner.top >= outer.top &&
           inner.right <= outer.right && inner.bottom <= outer.bottom;
}

void RemoveTaskbarSubWindows(std::vector<WindowSnapRect>& rects) {
    std::vector<RECT> taskbarRects;
    for (const auto& item : rects) {
        if (item.isTaskbar) {
            taskbarRects.push_back(item.rect);
        }
    }
    if (taskbarRects.empty()) {
        return;
    }
    rects.erase(
        std::remove_if(rects.begin(), rects.end(), [&taskbarRects](const WindowSnapRect& item) {
            if (item.isTaskbar) {
                return false;
            }
            return std::any_of(taskbarRects.begin(), taskbarRects.end(), [&item](const RECT& taskbar) {
                return RectFullyContains(taskbar, item.rect);
            });
        }),
        rects.end());
}

namespace {

bool GetClassNameString(HWND hwnd, wchar_t (&className)[128]) noexcept {
    const int len = ::GetClassNameW(hwnd, className, static_cast<int>(std::size(className)));
    return len > 0;
}

RECT MonitorRectForWindow(HWND hwnd) noexcept {
    RECT rc{};
    HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (mon) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (::GetMonitorInfoW(mon, &mi)) {
            rc = mi.rcMonitor;
        }
    }
    return rc;
}

BOOL CALLBACK EnumWindowProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumContext*>(lParam);
    if (!ctx) {
        return FALSE;
    }

    if (!::IsWindowVisible(hwnd) || ::IsIconic(hwnd)) {
        return TRUE;
    }

    if (ctx->excludeOwner != nullptr) {
        if (hwnd == ctx->excludeOwner || ::GetAncestor(hwnd, GA_ROOTOWNER) == ctx->excludeOwner) {
            return TRUE;
        }
    }

    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->currentPid) {
        return TRUE;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    wchar_t className[128]{};
    const bool hasClass = GetClassNameString(hwnd, className);
    // The desktop (Progman/WorkerW) stays excluded so the whole display means "desktop", but
    // the taskbars are kept: hovering a taskbar snaps to that taskbar alone.
    if (hasClass && IsExcludedDesktopClassName(className)) {
        return TRUE;
    }
    const bool isTaskbar = hasClass && IsTaskbarClassName(className);

    RECT rc{};
    if (isTaskbar) {
        RECT dwmRc{};
        const bool dwmOk = SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &dwmRc, sizeof(dwmRc)));
        RECT windowRc{};
        const bool windowOk = ::GetWindowRect(hwnd, &windowRc) != FALSE;
        const RECT monitorRect = MonitorRectForWindow(hwnd);
        rc = ChooseTaskbarRect(dwmRc, dwmOk, windowRc, windowOk, monitorRect);
        if (IsEmptyRect(rc) || !IsVisibleTaskbarRect(rc, monitorRect)) {
            return TRUE;  // auto-hidden (off-screen / 1-2 px reveal strip): no snap target
        }
    } else if (FAILED(::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
        if (!::GetWindowRect(hwnd, &rc)) {
            return TRUE;
        }
    }

    if (IsEmptyRect(rc)) {
        return TRUE;
    }

    ctx->results.push_back(WindowSnapRect{hwnd, rc, isTaskbar});
    return TRUE;
}

}  // namespace

std::vector<WindowSnapRect> CaptureVisibleWindowRects(HWND excludeOwner) {
    EnumContext ctx;
    ctx.currentPid = ::GetCurrentProcessId();
    ctx.excludeOwner = excludeOwner;
    ::EnumWindows(EnumWindowProc, reinterpret_cast<LPARAM>(&ctx));
    RemoveTaskbarSubWindows(ctx.results);
    return ctx.results;
}

const WindowSnapRect* FindWindowSnapAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt) {
    const WindowSnapRect* first = nullptr;
    for (const auto& item : rects) {
        if (!::PtInRect(&item.rect, pt)) {
            continue;
        }
        if (item.isTaskbar) {
            return &item;  // on the taskbar strip the taskbar itself wins over sub-windows
        }
        if (!first) {
            first = &item;  // topmost normal entry; a taskbar further down still wins
        }
    }
    return first;
}

bool FindWindowAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt, RECT& outRect) {
    const WindowSnapRect* item = FindWindowSnapAtPoint(rects, pt);
    if (!item) {
        return false;
    }
    outRect = item->rect;
    return true;
}

}  // namespace pellic
