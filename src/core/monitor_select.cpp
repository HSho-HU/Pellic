#include "core/monitor_select.h"

#include <algorithm>
#include <cstdint>

namespace pellic {

namespace {

int64_t OverlapArea(const RECT& a, const RECT& b) noexcept {
    const int64_t w = static_cast<int64_t>((std::min)(a.right, b.right)) - (std::max)(a.left, b.left);
    const int64_t h = static_cast<int64_t>((std::min)(a.bottom, b.bottom)) - (std::max)(a.top, b.top);
    return (w > 0 && h > 0) ? w * h : 0;
}

bool Contains(const RECT& rc, POINT pt) noexcept {
    return pt.x >= rc.left && pt.x < rc.right && pt.y >= rc.top && pt.y < rc.bottom;
}

int64_t DistanceSq(const RECT& rc, POINT pt) noexcept {
    const int64_t dx = pt.x < rc.left ? rc.left - pt.x : (pt.x >= rc.right ? pt.x - rc.right + 1 : 0);
    const int64_t dy = pt.y < rc.top ? rc.top - pt.y : (pt.y >= rc.bottom ? pt.y - rc.bottom + 1 : 0);
    return dx * dx + dy * dy;
}

}  // namespace

int PickMonitorByLargestOverlap(const RECT& rect, const std::vector<RECT>& monitors) noexcept {
    int best = -1;
    int64_t bestArea = 0;
    for (size_t i = 0; i < monitors.size(); ++i) {
        const int64_t area = OverlapArea(rect, monitors[i]);
        if (area > bestArea) {
            bestArea = area;
            best = static_cast<int>(i);
        }
    }
    return best;
}

int SelectActiveMonitorIndex(
    const std::vector<RECT>& monitors,
    const RECT* foregroundRect,
    POINT cursor) noexcept {
    if (monitors.empty()) {
        return -1;
    }

    if (foregroundRect != nullptr &&
        foregroundRect->right > foregroundRect->left &&
        foregroundRect->bottom > foregroundRect->top) {
        // Largest overlap wins; a tie goes to the monitor holding the cursor, then the first.
        int best = -1;
        int64_t bestArea = 0;
        for (size_t i = 0; i < monitors.size(); ++i) {
            const int64_t area = OverlapArea(*foregroundRect, monitors[i]);
            if (area > bestArea || (area == bestArea && area > 0 && Contains(monitors[i], cursor))) {
                bestArea = area;
                best = static_cast<int>(i);
            }
        }
        if (best >= 0) {
            return best;
        }
    }

    int nearest = 0;
    int64_t nearestDist = DistanceSq(monitors[0], cursor);
    for (size_t i = 0; i < monitors.size(); ++i) {
        if (Contains(monitors[i], cursor)) {
            return static_cast<int>(i);
        }
        const int64_t d = DistanceSq(monitors[i], cursor);
        if (d < nearestDist) {
            nearestDist = d;
            nearest = static_cast<int>(i);
        }
    }
    return nearest;
}

std::vector<RECT> EnumerateMonitorRects(std::vector<RECT>* workAreas) {
    struct Collect {
        std::vector<RECT> rects;
        std::vector<RECT> work;
    } collect;

    ::EnumDisplayMonitors(
        nullptr,
        nullptr,
        [](HMONITOR monitor, HDC, LPRECT rc, LPARAM data) -> BOOL {
            auto* out = reinterpret_cast<Collect*>(data);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (rc != nullptr && ::GetMonitorInfoW(monitor, &mi)) {
                out->rects.push_back(mi.rcMonitor);
                out->work.push_back(mi.rcWork);
            } else if (rc != nullptr) {
                out->rects.push_back(*rc);
                out->work.push_back(*rc);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&collect));

    if (workAreas != nullptr) {
        *workAreas = std::move(collect.work);
    }
    return std::move(collect.rects);
}

}  // namespace pellic
