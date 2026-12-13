#pragma once

#include <windows.h>

namespace pellic {

enum class BarSide {
    Below,
    Above,
    Right,
    Left,
    Inside,
};

struct BarPlacement {
    RECT rect{};
    BarSide side = BarSide::Inside;
};

// Where the recording control bar goes. The bar stays on the monitor (work area) holding the
// region and sits outside the region when it fits: below first, then above, then to the right
// or left. When no side has room, it goes inside the region near the bottom edge (kept inside
// the work area). Pure function: no window state is touched.
//   gap          space between the region (frame included) and the bar
//   edgeMargin   space to the region's edge when the bar has to sit inside
BarPlacement PlaceControlBar(
    const RECT& region,
    const RECT& monitorWork,
    SIZE barSize,
    int gap,
    int edgeMargin) noexcept;

}  // namespace pellic
