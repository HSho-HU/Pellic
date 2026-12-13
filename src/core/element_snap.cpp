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

int RectWidthPx(const RECT& rc) noexcept {
    return static_cast<int>(rc.right - rc.left);
}

int RectHeightPx(const RECT& rc) noexcept {
    return static_cast<int>(rc.bottom - rc.top);
}

// Closest level to a target size among the levels getRect(i) supplies. requirePoint
// restricts to levels containing pt. Scanning innermost-first and replacing only on a
// strictly smaller distance makes ties keep the inner level.
template <typename GetRect>
int ClosestLevelsUpToSizeImpl(int count, GetRect getRect, const POINT* pt, int targetWidth,
                              int targetHeight) noexcept {
    if (count <= 0 || targetWidth <= 0 || targetHeight <= 0) {
        return -1;
    }
    const double logTargetW = std::log(static_cast<double>(targetWidth));
    const double logTargetH = std::log(static_cast<double>(targetHeight));
    double best = 0.0;
    int bestIdx = -1;
    for (int i = count - 1; i >= 0; --i) {
        const RECT& rc = getRect(i);
        const int w = RectWidthPx(rc);
        const int h = RectHeightPx(rc);
        if (w <= 0 || h <= 0) {
            continue;
        }
        if (pt && ::PtInRect(&rc, *pt) == FALSE) {
            continue;
        }
        const double d = std::fabs(std::log(static_cast<double>(w)) - logTargetW) +
                         std::fabs(std::log(static_cast<double>(h)) - logTargetH);
        if (bestIdx < 0 || d < best - 1e-12) {
            best = d;
            bestIdx = i;
        }
    }
    return bestIdx < 0 ? -1 : count - 1 - bestIdx;
}

}  // namespace

int MinElementSizePx(unsigned dpi) {
    const unsigned d = dpi == 0 ? 96u : dpi;
    return static_cast<int>((static_cast<int64_t>(kMinElementSizeDip) * d + 48) / 96);
}

ElementChain BuildElementChainLevels(
    const RECT& window,
    const std::vector<ElementRect>& rawInnerRects,
    const RECT& virtualRect,
    int minSizePx) {
    ElementChain chain;
    RECT outer{};
    if (!::IntersectRect(&outer, &window, &virtualRect) || IsEmpty(outer)) {
        return chain;
    }
    chain.push_back(ElementLevel{outer, ElementKind::Window, true});

    const int tolerancePx = NearDuplicateTolerancePx(minSizePx);
    size_t largeBelowWindow = 0;
    for (const ElementRect& raw : rawInnerRects) {
        if (chain.size() - 1 >= kMaxTotalElementLevelsBelowWindow) {
            break;  // window + at most kMaxTotalElementLevelsBelowWindow kept levels in total
        }
        if (!IsSnapElementKind(raw.kind)) {
            continue;
        }
        RECT clipped{};
        if (!::IntersectRect(&clipped, &raw.rect, &chain.back().rect) || IsEmpty(clipped)) {
            continue;
        }
        if (RectWidthPx(clipped) < kMinSnappableSidePx || RectHeightPx(clipped) < kMinSnappableSidePx) {
            continue;
        }
        if (SameRect(clipped, chain.back().rect)) {
            continue;
        }
        if (IsNearDuplicate(clipped, chain.back().rect, tolerancePx)) {
            continue;
        }
        // Only large region levels count toward kMaxElementLevelsBelowWindow, and an excess
        // large region is skipped rather than ending the scan: smaller elements below it are
        // still kept (clipped to the last kept level), so they stay reachable by wheel-down.
        // Controls never count as large and never mayBeDefault, however big they are.
        const bool region = IsRegionElementKind(raw.kind);
        const bool largeRegion = region && IsLargeLevel(clipped, minSizePx);
        if (largeRegion && largeBelowWindow >= kMaxElementLevelsBelowWindow) {
            continue;
        }
        if (largeRegion) {
            ++largeBelowWindow;
        }
        chain.push_back(ElementLevel{clipped, raw.kind, largeRegion});
    }
    return chain;
}

std::vector<RECT> BuildElementChain(
    const RECT& window,
    const std::vector<ElementRect>& rawInnerRects,
    const RECT& virtualRect,
    int minSizePx) {
    const ElementChain levels = BuildElementChainLevels(window, rawInnerRects, virtualRect, minSizePx);
    std::vector<RECT> chain;
    chain.reserve(levels.size());
    for (const ElementLevel& level : levels) {
        chain.push_back(level.rect);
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

ElementChain WithDisplayLevel(
    ElementChain chain, const RECT& displayRect, const RECT& virtualRect) {
    if (chain.empty()) {
        return chain;
    }
    RECT clipped{};
    if (!::IntersectRect(&clipped, &displayRect, &virtualRect) || IsEmpty(clipped)) {
        return chain;
    }
    if (SameRect(clipped, chain.front().rect)) {
        return chain;
    }
    chain.insert(chain.begin(), ElementLevel{clipped, ElementKind::Display, false});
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

int DefaultLevelsUp(const ElementChain& chain, POINT pt) {
    return DefaultLevelsUp(chain, pt, false);
}

int DefaultLevelsUp(const ElementChain& chain, POINT pt, bool hasDisplayLevel, int minSizePx) {
    (void)minSizePx;  // largeness is already folded into mayBeDefault by the builder
    if (chain.empty()) {
        return 0;
    }
    const int windowIdx = (hasDisplayLevel && chain.size() > 1) ? 1 : 0;
    for (int i = static_cast<int>(chain.size()) - 1; i >= windowIdx; --i) {
        const ElementLevel& level = chain[static_cast<size_t>(i)];
        if (level.mayBeDefault && ::PtInRect(&level.rect, pt) != FALSE) {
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

int InnermostLevelContaining(const ElementChain& chain, POINT pt) {
    for (int i = static_cast<int>(chain.size()) - 1; i >= 0; --i) {
        if (::PtInRect(&chain[static_cast<size_t>(i)].rect, pt)) {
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

RECT RectForLevelsUp(const ElementChain& chain, int levelsUp) {
    if (chain.empty()) {
        return RECT{};
    }
    const int up = std::clamp(levelsUp, 0, static_cast<int>(chain.size()) - 1);
    return chain[chain.size() - 1 - static_cast<size_t>(up)].rect;
}

StickySizeTarget StickyTargetForRect(const RECT& rc) noexcept {
    const int w = RectWidthPx(rc);
    const int h = RectHeightPx(rc);
    if (w <= 0 || h <= 0) {
        return StickySizeTarget{};
    }
    return StickySizeTarget{true, w, h};
}

double SizeLogDistance(int width, int height, int targetWidth, int targetHeight) noexcept {
    if (width <= 0 || height <= 0 || targetWidth <= 0 || targetHeight <= 0) {
        return 1e30;
    }
    return std::fabs(std::log(static_cast<double>(width)) - std::log(static_cast<double>(targetWidth))) +
           std::fabs(std::log(static_cast<double>(height)) - std::log(static_cast<double>(targetHeight)));
}

int ClosestLevelsUpToSize(const std::vector<RECT>& chain, POINT pt, int targetWidth, int targetHeight) {
    return ClosestLevelsUpToSizeImpl(static_cast<int>(chain.size()),
                                     [&chain](int i) -> const RECT& { return chain[static_cast<size_t>(i)]; },
                                     &pt, targetWidth, targetHeight);
}

int ClosestLevelsUpToSize(const ElementChain& chain, POINT pt, int targetWidth, int targetHeight) {
    return ClosestLevelsUpToSizeImpl(static_cast<int>(chain.size()),
                                     [&chain](int i) -> const RECT& { return chain[static_cast<size_t>(i)].rect; },
                                     &pt, targetWidth, targetHeight);
}

int ClosestLevelsUpToSize(const std::vector<RECT>& chain, int targetWidth, int targetHeight) {
    return ClosestLevelsUpToSizeImpl(static_cast<int>(chain.size()),
                                     [&chain](int i) -> const RECT& { return chain[static_cast<size_t>(i)]; },
                                     nullptr, targetWidth, targetHeight);
}

int ClosestLevelsUpToSize(const ElementChain& chain, int targetWidth, int targetHeight) {
    return ClosestLevelsUpToSizeImpl(static_cast<int>(chain.size()),
                                     [&chain](int i) -> const RECT& { return chain[static_cast<size_t>(i)].rect; },
                                     nullptr, targetWidth, targetHeight);
}

int ResolveLevelsUp(const ElementChain& chain, POINT pt, bool hasDisplayLevel, int minSizePx,
                    const StickySizeTarget& target) {
    if (target.active) {
        const int closest = ClosestLevelsUpToSize(chain, pt, target.width, target.height);
        if (closest >= 0) {
            return closest;
        }
    }
    return DefaultLevelsUp(chain, pt, hasDisplayLevel, minSizePx);
}

int ResolveLevelsUp(const std::vector<RECT>& chain, POINT pt, bool hasDisplayLevel, int minSizePx,
                    const StickySizeTarget& target) {
    if (target.active) {
        const int closest = ClosestLevelsUpToSize(chain, pt, target.width, target.height);
        if (closest >= 0) {
            return closest;
        }
    }
    return DefaultLevelsUp(chain, pt, hasDisplayLevel, minSizePx);
}

void UpdateStickyTargetAfterWheel(const ElementChain& chain, POINT pt, bool hasDisplayLevel,
                                  int minSizePx, int newLevelsUp, StickySizeTarget& target) {
    if (chain.empty()) {
        target = StickySizeTarget{};
        return;
    }
    const int clamped = std::clamp(newLevelsUp, 0, static_cast<int>(chain.size()) - 1);
    if (clamped == DefaultLevelsUp(chain, pt, hasDisplayLevel, minSizePx)) {
        target = StickySizeTarget{};  // wheeled back to the default at this point
        return;
    }
    target = StickyTargetForRect(RectForLevelsUp(chain, clamped));
}

void UpdateStickyTargetAfterWheel(const std::vector<RECT>& chain, POINT pt, bool hasDisplayLevel,
                                  int minSizePx, int newLevelsUp, StickySizeTarget& target) {
    if (chain.empty()) {
        target = StickySizeTarget{};
        return;
    }
    const int clamped = std::clamp(newLevelsUp, 0, static_cast<int>(chain.size()) - 1);
    if (clamped == DefaultLevelsUp(chain, pt, hasDisplayLevel, minSizePx)) {
        target = StickySizeTarget{};
        return;
    }
    target = StickyTargetForRect(RectForLevelsUp(chain, clamped));
}

}  // namespace pellic
