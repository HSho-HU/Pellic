#include "core/bar_placement.h"

#include <algorithm>

namespace pellic {

namespace {

LONG ClampLong(LONG value, LONG lo, LONG hi) noexcept {
    if (hi < lo) {
        return lo;
    }
    return (std::min)((std::max)(value, lo), hi);
}

RECT MakeRect(LONG x, LONG y, SIZE size) noexcept {
    return RECT{x, y, x + size.cx, y + size.cy};
}

bool Fits(const RECT& rc, const RECT& work) noexcept {
    return rc.left >= work.left && rc.top >= work.top && rc.right <= work.right && rc.bottom <= work.bottom;
}

}  // namespace

BarPlacement PlaceControlBar(
    const RECT& region,
    const RECT& monitorWork,
    SIZE barSize,
    int gap,
    int edgeMargin) noexcept {
    const LONG regionCx = region.left + (region.right - region.left) / 2;
    const LONG regionCy = region.top + (region.bottom - region.top) / 2;

    const LONG xCentered = ClampLong(
        regionCx - barSize.cx / 2, monitorWork.left, monitorWork.right - barSize.cx);
    const LONG yCentered = ClampLong(
        regionCy - barSize.cy / 2, monitorWork.top, monitorWork.bottom - barSize.cy);

    // Below the region.
    RECT below = MakeRect(xCentered, region.bottom + gap, barSize);
    if (Fits(below, monitorWork)) {
        return {below, BarSide::Below};
    }

    // Above the region.
    RECT above = MakeRect(xCentered, region.top - gap - barSize.cy, barSize);
    if (Fits(above, monitorWork)) {
        return {above, BarSide::Above};
    }

    // Right, then left.
    RECT right = MakeRect(region.right + gap, yCentered, barSize);
    if (Fits(right, monitorWork)) {
        return {right, BarSide::Right};
    }
    RECT left = MakeRect(region.left - gap - barSize.cx, yCentered, barSize);
    if (Fits(left, monitorWork)) {
        return {left, BarSide::Left};
    }

    // Inside the region, near the bottom edge; the work area still bounds the bar.
    RECT bound{
        (std::max)(region.left, monitorWork.left),
        (std::max)(region.top, monitorWork.top),
        (std::min)(region.right, monitorWork.right),
        (std::min)(region.bottom, monitorWork.bottom)};
    if (bound.right <= bound.left || bound.bottom <= bound.top) {
        bound = monitorWork;
    }
    const LONG boundCx = bound.left + (bound.right - bound.left) / 2;
    const LONG x = ClampLong(boundCx - barSize.cx / 2, monitorWork.left, monitorWork.right - barSize.cx);
    const LONG y = ClampLong(
        bound.bottom - edgeMargin - barSize.cy, monitorWork.top, monitorWork.bottom - barSize.cy);
    return {MakeRect(x, y, barSize), BarSide::Inside};
}

}  // namespace pellic
