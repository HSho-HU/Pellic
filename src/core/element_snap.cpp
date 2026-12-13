#include "core/element_snap.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pellic {

namespace {

bool IsEmpty(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

bool SameRect(const RECT& a, const RECT& b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

int AbsDiff(LONG a, LONG b) noexcept {
    const LONG d = a - b;
    return d < 0 ? -static_cast<int>(d) : static_cast<int>(d);
}

// kNearDuplicateToleranceDip in physical pixels; minSizePx is the DPI-scaled
// kMinElementSizeDip, so the tolerance scales with the same factor.
int NearDuplicateTolerancePx(int minSizePx) noexcept {
    const int scaled = (minSizePx * kNearDuplicateToleranceDip) / kMinElementSizeDip;
    return (std::max)(1, scaled);
}

bool IsNearDuplicate(const RECT& child, const RECT& parent, int tolerancePx) noexcept {
    return AbsDiff(child.left, parent.left) <= tolerancePx && AbsDiff(child.top, parent.top) <= tolerancePx &&
           AbsDiff(child.right, parent.right) <= tolerancePx && AbsDiff(child.bottom, parent.bottom) <= tolerancePx;
}

// A level is large when both sides reach the minimum size (the same rule the default
// highlight uses). Small levels stay in the chain below the large ones (wheel-down only).
bool IsLargeLevel(const RECT& rc, int minSizePx) noexcept {
    return (rc.right - rc.left) >= minSizePx && (rc.bottom - rc.top) >= minSizePx;
}

}  // namespace

int MinElementSizePx(unsigned dpi) {
    const unsigned d = dpi == 0 ? 96u : dpi;
    return static_cast<int>((static_cast<int64_t>(kMinElementSizeDip) * d + 48) / 96);
}

std::vector<RECT> BuildElementChain(
    const RECT& window,
    const std::vector<ElementRect>& rawInnerRects,
    const RECT& virtualRect,
    int minSizePx) {
    std::vector<RECT> chain;
    RECT outer{};
    if (!::IntersectRect(&outer, &window, &virtualRect) || IsEmpty(outer)) {
        return chain;
    }
    chain.push_back(outer);

    const int tolerancePx = NearDuplicateTolerancePx(minSizePx);
    size_t largeBelowWindow = 0;
    for (const ElementRect& raw : rawInnerRects) {
        if (chain.size() - 1 >= kMaxTotalElementLevelsBelowWindow) {
            break;  // window + at most kMaxTotalElementLevelsBelowWindow kept levels in total
        }
        if (!IsRegionElementKind(raw.kind)) {
            continue;
        }
        RECT clipped{};
        if (!::IntersectRect(&clipped, &raw.rect, &chain.back()) || IsEmpty(clipped)) {
            continue;
        }
        if (SameRect(clipped, chain.back())) {
            continue;
        }
        if (IsNearDuplicate(clipped, chain.back(), tolerancePx)) {
            continue;
        }
        // Only large levels count toward kMaxElementLevelsBelowWindow, and an excess large
        // level is skipped rather than ending the scan: smaller region elements below it are
        // still kept (clipped to the last kept level), so they stay reachable by wheel-down.
        const bool large = IsLargeLevel(clipped, minSizePx);
        if (large && largeBelowWindow >= kMaxElementLevelsBelowWindow) {
            continue;
        }
        if (large) {
            ++largeBelowWindow;
        }
        chain.push_back(clipped);
    }
    return chain;
}

std::vector<RECT> WithDisplayLevel(
    std::vector<RECT> chain, const RECT& displayRect, const RECT& virtualRect) {
    if (chain.empty()) {
        return chain;
    }
    RECT clipped{};
    if (!::IntersectRect(&clipped, &displayRect, &virtualRect) || IsEmpty(clipped)) {
        return chain;
    }
    // Already the outermost level, or equal to the window at chain[0] (maximized/fullscreen):
    // a duplicate top level would only make the wheel step to the same rectangle twice.
    if (SameRect(clipped, chain.front())) {
        return chain;
    }
    chain.insert(chain.begin(), clipped);
    return chain;
}

int DefaultLevelsUp(const std::vector<RECT>& chain, POINT pt) {
    return DefaultLevelsUp(chain, pt, false);
}

int DefaultLevelsUp(const std::vector<RECT>& chain, POINT pt, bool hasDisplayLevel, int minSizePx) {
    if (chain.empty()) {
        return 0;
    }
    // The window sits at index 1 when the display level leads the chain, else at index 0.
    // It is the default fallback; the display (index 0) is only reached by the wheel.
    const int windowIdx = (hasDisplayLevel && chain.size() > 1) ? 1 : 0;
    // Small levels below the minimum size are wheel-down only: the default is the innermost
    // large level containing the cursor, else the window.
    for (int i = static_cast<int>(chain.size()) - 1; i >= windowIdx; --i) {
        const RECT& rc = chain[static_cast<size_t>(i)];
        if (::PtInRect(&rc, pt) != FALSE && IsLargeLevel(rc, minSizePx)) {
            return static_cast<int>(chain.size()) - 1 - i;
        }
    }
    return static_cast<int>(chain.size()) - 1 - windowIdx;  // the window
}

bool ElementBoundsToRect(double left, double top, double width, double height, RECT& out) {
    if (!(width > 0.0) || !(height > 0.0) || !std::isfinite(left) || !std::isfinite(top) ||
        !std::isfinite(width) || !std::isfinite(height) || std::fabs(left) > 1e7 || std::fabs(top) > 1e7 ||
        width > 1e7 || height > 1e7) {
        return false;
    }
    out.left = static_cast<LONG>(std::floor(left));
    out.top = static_cast<LONG>(std::floor(top));
    out.right = static_cast<LONG>(std::ceil(left + width));
    out.bottom = static_cast<LONG>(std::ceil(top + height));
    return !IsEmpty(out);
}

int InnermostLevelContaining(const std::vector<RECT>& chain, POINT pt) {
    for (int i = static_cast<int>(chain.size()) - 1; i >= 0; --i) {
        if (::PtInRect(&chain[static_cast<size_t>(i)], pt)) {
            return i;
        }
    }
    return -1;
}

int StepLevelsUp(int levelsUp, int chainSize, int delta) {
    if (chainSize <= 0) {
        return 0;
    }
    return std::clamp(levelsUp + delta, 0, chainSize - 1);
}

RECT RectForLevelsUp(const std::vector<RECT>& chain, int levelsUp) {
    if (chain.empty()) {
        return RECT{};
    }
    const int up = std::clamp(levelsUp, 0, static_cast<int>(chain.size()) - 1);
    return chain[chain.size() - 1 - static_cast<size_t>(up)];
}

}  // namespace pellic
