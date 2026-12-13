#pragma once

#include <windows.h>

#include <vector>

namespace pellic {

// Index of the monitor with the largest overlap with `rect`; -1 when nothing overlaps.
int PickMonitorByLargestOverlap(const RECT& rect, const std::vector<RECT>& monitors) noexcept;

// The "active" display: the monitor of the foreground window (largest overlap), falling back
// to the monitor holding the cursor, then the nearest monitor, then index 0. -1 only when
// there are no monitors. `foregroundRect` is null (or empty) when there is no usable window.
int SelectActiveMonitorIndex(
    const std::vector<RECT>& monitors,
    const RECT* foregroundRect,
    POINT cursor) noexcept;

// Rectangles of every attached monitor (full area), and optionally their work areas.
std::vector<RECT> EnumerateMonitorRects(std::vector<RECT>* workAreas = nullptr);

}  // namespace pellic
