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

int64_t Area(const RECT& rc) noexcept {
    return static_cast<int64_t>(rc.right - rc.left) * static_cast<int64_t>(rc.bottom - rc.top);
}

}  // namespace

int MinElementSizePx(unsigned dpi) {
    const unsigned d = dpi == 0 ? 96u : dpi;
    return static_cast<int>((static_cast<int64_t>(kMinElementSizeDip) * d + 48) / 96);
}

std::vector<RECT> BuildElementChain(
    const RECT& window,
    const std::vector<RECT>& rawInnerRects,
    const RECT& virtualRect,
    int minSizePx) {
    std::vector<RECT> chain;
    RECT outer{};
    if (!::IntersectRect(&outer, &window, &virtualRect) || IsEmpty(outer)) {
        return chain;
    }
    chain.push_back(outer);

    for (const RECT& raw : rawInnerRects) {
        RECT clipped{};
        if (!::IntersectRect(&clipped, &raw, &chain.back()) || IsEmpty(clipped)) {
            continue;
        }
        if (SameRect(clipped, chain.back())) {
            continue;
        }
        if ((clipped.right - clipped.left) < minSizePx || (clipped.bottom - clipped.top) < minSizePx) {
            continue;
        }
        if (static_cast<double>(Area(clipped)) >= kNearDuplicateAreaRatio * static_cast<double>(Area(chain.back()))) {
            continue;
        }
        chain.push_back(clipped);
    }
    return chain;
}

int DefaultLevelsUp(
    const std::vector<RECT>& chain,
    const RECT& window,
    const std::vector<RECT>& rawInnerRects,
    int minSizePx) {
    if (chain.size() <= 1 || rawInnerRects.empty()) {
        return 0;
    }
    RECT leaf{};
    if (!::IntersectRect(&leaf, &rawInnerRects.back(), &window) || IsEmpty(leaf) ||
        (leaf.right - leaf.left) < minSizePx || (leaf.bottom - leaf.top) < minSizePx) {
        return static_cast<int>(chain.size()) - 1;
    }
    return 0;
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
