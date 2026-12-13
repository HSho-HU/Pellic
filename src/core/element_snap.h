#pragma once

#include <windows.h>

#include <vector>

namespace pellic {

// Pure rules for element-level snapping (no UI Automation here, so tests inject the data).
// A "chain" is the nesting of rectangles under the cursor, outermost (the window) first and
// innermost (the smallest element) last. Every rectangle is in virtual-screen pixels.

inline constexpr int kMinElementSizePx = 8;

// Builds the chain from the window rectangle and the raw element rectangles (outer to inner).
// Each rectangle is clipped to the previous kept one (so to the window and the virtual screen);
// empty, smaller-than-minSize and unchanged-from-the-parent rectangles are dropped. The result is
// empty when the window itself is empty after clipping, otherwise chain[0] is the clipped window.
std::vector<RECT> BuildElementChain(
    const RECT& window,
    const std::vector<RECT>& rawInnerRects,
    const RECT& virtualRect,
    int minSizePx = kMinElementSizePx);

// UI Automation reports physical pixels. Converts a (left, top, width, height) bounding box into a
// RECT (rounded outward) and rejects non-positive or absurd sizes.
bool ElementBoundsToRect(double left, double top, double width, double height, RECT& out);

// Index (from the outermost) of the innermost rectangle that contains pt, or -1.
int InnermostLevelContaining(const std::vector<RECT>& chain, POINT pt);

// Selection level counted outward from the innermost rectangle: 0 = smallest element,
// count-1 = the window. Clamped, so the wheel can keep turning at either end.
int StepLevelsUp(int levelsUp, int chainSize, int delta);

// The rectangle shown for a level (clamped); empty RECT when the chain is empty.
RECT RectForLevelsUp(const std::vector<RECT>& chain, int levelsUp);

}  // namespace pellic
