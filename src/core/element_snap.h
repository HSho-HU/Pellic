#pragma once

#include <windows.h>

#include <vector>

namespace pellic {

// Pure rules for element-level snapping (no UI Automation here, so tests inject the data).
// A "chain" is the nesting of rectangles under the cursor, outermost (the whole display when
// the chain carries the display level, otherwise the window) first and innermost (the smallest
// kept region element) last. Every rectangle is in virtual-screen pixels.

// Coarse element kind carried per rectangle from the probe helper (the tray never loads UI
// Automation). Only the container/region kinds below are snap targets; everything else
// (ToolBar, TabItem, Button, Text, ...) never counts, however large it is.
enum class ElementKind : int {
    Unknown = 0,
    Window,
    Pane,
    Document,
    Group,
    List,
    Tree,
    DataGrid,
    Table,
    Custom,
    Other,
};

struct ElementRect {
    RECT rect{};
    ElementKind kind = ElementKind::Unknown;
};

inline bool IsRegionElementKind(ElementKind kind) noexcept {
    switch (kind) {
    case ElementKind::Window:
    case ElementKind::Pane:
    case ElementKind::Document:
    case ElementKind::Group:
    case ElementKind::List:
    case ElementKind::Tree:
    case ElementKind::DataGrid:
    case ElementKind::Table:
    case ElementKind::Custom:
        return true;
    default:
        return false;
    }
}

// An element is "large" when both sides are at least this many DIP (scaled with the DPI of the
// monitor the window is on). Only large elements can become the default highlight (see
// DefaultLevelsUp), so the highlight is not split into many small pieces; smaller region
// elements stay in the chain below the large ones and are reached by wheel-down only.
inline constexpr int kMinElementSizeDip = 120;
// An element is a near-duplicate of its kept parent only when every edge is within this many
// DIP of the parent's edge. A browser content area (some 180 px shorter than the window) is
// far more than that and stays a snap target.
inline constexpr int kNearDuplicateToleranceDip = 8;
// Large kept levels below the window: at most this many levels that reach the minimum size.
// Extra large levels are skipped (the default stays the innermost of these), while smaller
// region elements below them are still kept.
inline constexpr size_t kMaxElementLevelsBelowWindow = 3;
// Total kept levels below the window (large and small together): a sane bound on wheel steps.
inline constexpr size_t kMaxTotalElementLevelsBelowWindow = 12;

// kMinElementSizeDip in physical pixels for a monitor DPI (96 = 100%); a bad dpi counts as 96.
int MinElementSizePx(unsigned dpi);

// Builds the chain from the window rectangle and the raw element rectangles (outer to inner).
// Each rectangle is clipped to the previous kept one (so to the window and the virtual screen);
// dropped are: non-region kinds, empty, unchanged from the parent, near-duplicates (every edge
// within the scaled kNearDuplicateToleranceDip of the parent), large levels beyond
// kMaxElementLevelsBelowWindow below the window (skipped; deeper small levels are still kept)
// and anything beyond kMaxTotalElementLevelsBelowWindow kept levels in total. Small region
// elements are kept: minSizePx only marks a level large (both sides at least minSizePx) for
// the caps above and for DefaultLevelsUp. The result is empty when the window itself is empty
// after clipping, otherwise chain[0] is the window.
std::vector<RECT> BuildElementChain(
    const RECT& window,
    const std::vector<ElementRect>& rawInnerRects,
    const RECT& virtualRect,
    int minSizePx = kMinElementSizeDip);

// Adds the whole display (the monitor rect containing the cursor, clipped to the virtual
// screen like every other rect) as the outermost level above the window, so wheel-up from the
// window reaches the display and wheel-down comes back. Skipped when the clipped display
// equals the window (maximized borderless/fullscreen), is empty, or is already the outermost
// level. The input is a window chain from BuildElementChain; an empty chain stays empty.
std::vector<RECT> WithDisplayLevel(
    std::vector<RECT> chain, const RECT& displayRect, const RECT& virtualRect);

// Selection level (counted outward from the innermost, see RectForLevelsUp) shown by default:
// the innermost chain level containing pt that is at least minSizePx on both sides (a large
// region element), or the whole window when none qualifies (cursor over the tabs/toolbar,
// over a small region element only, or outside the window). Levels below the minimum size are
// reached by wheel-down only. The display level is never the default: with hasDisplayLevel
// the fallback is the window level, one below the display.
int DefaultLevelsUp(const std::vector<RECT>& chain, POINT pt);
int DefaultLevelsUp(const std::vector<RECT>& chain, POINT pt, bool hasDisplayLevel,
                    int minSizePx = kMinElementSizeDip);

// UI Automation reports physical pixels. Converts a (left, top, width, height) bounding box into a
// RECT (rounded outward) and rejects non-positive or absurd sizes.
bool ElementBoundsToRect(double left, double top, double width, double height, RECT& out);

// Index (from the outermost) of the innermost rectangle that contains pt, or -1.
int InnermostLevelContaining(const std::vector<RECT>& chain, POINT pt);

// Selection level counted outward from the innermost rectangle: 0 = smallest element,
// count-1 = the outermost level (the display when the chain carries it, else the window).
// Clamped, so the wheel can keep turning at either end.
int StepLevelsUp(int levelsUp, int chainSize, int delta);

// The rectangle shown for a level (clamped); empty RECT when the chain is empty.
RECT RectForLevelsUp(const std::vector<RECT>& chain, int levelsUp);

}  // namespace pellic
