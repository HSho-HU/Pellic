#pragma once

#include <windows.h>

#include <vector>

namespace pellic {

struct WindowSnapRect {
    HWND hwnd = nullptr;
    RECT rect{};
};

std::vector<WindowSnapRect> CaptureVisibleWindowRects(HWND excludeOwner = nullptr);
// Topmost entry containing pt (nullptr when none); the pointer stays valid while `rects` does.
const WindowSnapRect* FindWindowSnapAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt);
bool FindWindowAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt, RECT& outRect);

}  // namespace pellic
