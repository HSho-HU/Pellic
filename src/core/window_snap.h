#pragma once

#include <windows.h>

#include <vector>

namespace pellic {

struct WindowSnapRect {
    HWND hwnd = nullptr;
    RECT rect{};
};

std::vector<WindowSnapRect> CaptureVisibleWindowRects(HWND excludeOwner = nullptr);
bool FindWindowAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt, RECT& outRect);

}  // namespace pellic
