#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "core/element_probe.h"
#include "core/element_snap.h"
#include "core/gdiplus_scope.h"
#include "core/image_buffer.h"
#include "core/window_snap.h"

namespace pellic {

struct CaptureResult {
    bool accepted = false;
    RECT screenRect{};  // Virtual screen coordinates
};

class CaptureOverlay {
public:
    CaptureOverlay() = default;
    ~CaptureOverlay();

    CaptureOverlay(const CaptureOverlay&) = delete;
    CaptureOverlay& operator=(const CaptureOverlay&) = delete;

    bool Start(
        HINSTANCE hInst,
        HWND notifyHwnd,
        const ImageBuffer& frozenScreen,
        RECT virtualRect,
        std::vector<WindowSnapRect> windows,
        std::function<void(CaptureResult)> onFinish);

    // Snap level 1 (default on): window snapping (windows, taskbars, display via wheel).
    // Off = no highlight at all, no probe helper, immediate overlay for drag-select only.
    // Must be called before Start().
    void SetSnapEnabled(bool enabled) noexcept { snapEnabled_ = enabled; }

    // Snap level 2 (default on, needs level 1): element regions via the probe helper.
    // Off = window-level snapping only (wheel window <-> display), no helper, no wait.
    // Must be called before Start().
    void SetSnapRegionsEnabled(bool enabled) noexcept { snapRegions_ = enabled; }

    // Small elements (default on): when off, chains stop at the innermost large region
    // (region kinds at or above the minimum size only; see BuildElementChainLevels).
    // Must be called before Start().
    void SetSnapSmallElementsEnabled(bool enabled) noexcept { snapSmallElements_ = enabled; }

    // Sticky wheel size loaded from settings (sanitized). Must be called before Start();
    // the value also survives captures, so later Starts keep it unless reset here.
    void SetStickySnapTarget(const StickySizeTarget& target) noexcept {
        stickyTarget_ = SanitizeStickySizeTarget(target);
    }
    StickySizeTarget StickySnapTarget() const noexcept { return stickyTarget_; }

    void Cancel();
    bool IsActive() const noexcept;
    HWND Handle() const noexcept;
    // Visible highlight rectangle a click would capture right now (virtual-screen pixels);
    // empty while the first-probe-answer hold suppresses the highlight, and when the
    // snap master toggle is off. Used by tests.
    RECT HoverRect() const noexcept { return highlightHold_ ? RECT{} : hoverRect_; }
    // True once the element-probe worker session exists (tests prove the off and
    // window-only levels never start one).
    bool ProbeRunningForTest() const noexcept { return probe_.IsRunning(); }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void OnPaint();
    void RequestFrameUpdate();
    void ComposeAndPresent();
    void ComposeBackBuffer(std::vector<RECT>& outDirtyRects);
    bool EnsurePillCache(int selW, int selH, float dpiScale);
    void EnsureLoupeMask(int loupeSize, float radius);
    void Finish(CaptureResult result);
    void CleanupResources() noexcept;

    void UpdateHoverAt(POINT screenPt);
    void ApplyElementResult();
    void RefreshHoverFromChain();
    // When a sticky wheel-size target is active, selects the chain level at screenPt
    // whose size is closest (log scale) to the target; otherwise leaves levelsUp_ alone.
    void ApplyStickySelection(POINT screenPt);
    // Resolves screenPt against the last probe answer's snapshot (sibling controls inside
    // its anchor) and, on a hit below the anchor, provisionally replaces the chain so the
    // highlight moves instantly; the next real probe answer still confirms/replaces it.
    bool TryApplySnapshot(POINT screenPt);
    // Suppresses the painted hover highlight until the first applied probe answer for the
    // current point (initial hold) or briefly across a window change (transition hold);
    // wheel input and non-drag clicks are swallowed meanwhile. A timer bounds the wait.
    void BeginHighlightHold(UINT durationMs);
    void ClearHighlightHold() noexcept;
    // Replaces the chain's display level with the monitor rect at screenPt (the cursor can
    // cross to another display over a spanning window), keeping the wheel-selected rectangle.
    void RebuildChainDisplayLevel(POINT screenPt);
    // Minimum element size (physical px) for the chain's window monitor, for DefaultLevelsUp.
    int ChainMinSizePx() const noexcept;
    void UpdateDragRect(POINT screenPt);
    RECT ClampToVirtualRect(const RECT& rc) const noexcept;
    RECT GetMonitorRectAtPoint(POINT screenPt) const noexcept;
    POINT ClientToScreenPoint(LPARAM lParam) const noexcept;
    POINT ClampScreenPoint(POINT pt) const noexcept;

    struct LoupeMaskPixel {
        uint8_t clipAlpha = 0;
        uint8_t frameR = 0;
        uint8_t frameG = 0;
        uint8_t frameB = 0;
        uint8_t frameAlpha = 0;
    };

    HWND hwnd_ = nullptr;
    HWND notifyHwnd_ = nullptr;
    RECT virtualRect_{};
    std::vector<WindowSnapRect> windows_;

    ImageBuffer frozenCopy_;
    ImageBuffer dimmedBg_;
    ImageBuffer backBuffer_;
    UniqueHDC backDc_;
    UniqueHDC frozenDc_;
    UniqueHDC dimmedDc_;
    HGDIOBJ oldBackBmp_ = nullptr;
    HGDIOBJ oldFrozenBmp_ = nullptr;
    HGDIOBJ oldDimmedBmp_ = nullptr;
    std::optional<GdiplusScope> gdiplusScope_;

    ImageBuffer pillCache_;
    int cachedPillW_ = 0;
    int cachedPillH_ = 0;
    float cachedPillDpi_ = 0.0f;

    std::vector<LoupeMaskPixel> loupeMask_;
    int loupeMaskSize_ = 0;
    float loupeMaskRadius_ = 0.0f;

    std::function<void(CaptureResult)> onFinish_;

    // Element snapping: chain_ nests [display ->] window -> smallest element under the cursor.
    // The display level (chain_[0] when chainHasDisplay_) is the outermost wheel step above
    // the window; it is never the default highlight. Each level carries its kind and whether
    // it may be the default (large region elements and the window only; controls never).
    bool snapEnabled_ = true;   // level 1: window snapping at all
    bool snapRegions_ = true;   // level 2: element regions via the probe helper (needs level 1)
    bool snapSmallElements_ = true;  // level 3: small regions/controls below the default (needs level 2)
    // Highlight hold: while true the overlay paints no hover highlight (the frozen dimmed
    // screen only) so the first thing seen is never a window-level flash that a late probe
    // answer immediately replaces. Cleared when a probe answer is applied for the current
    // point, or when the hold timer expires (bounded wait for a slow/hung helper).
    bool highlightHold_ = false;
    bool holdTimerArmed_ = false;
    bool firstProbeAnswerApplied_ = false;
    ElementProbe probe_;
    HWND chainHwnd_ = nullptr;
    ElementChain chain_;
    bool chainHasDisplay_ = false;
    POINT lastRequestPt_{};   // where the last probe request was issued
    bool probeRequested_ = false;
    int levelsUp_ = 0;        // 0 = smallest kept element, larger = parent (wheel)
    int defaultLevelsUp_ = 0; // level chosen by the last probe answer (window for a small leaf)
    // Sticky wheel size: set by wheeling away from the default level, kept across
    // captures, cleared when a wheel step lands back on the default level (see element_snap.h).
    StickySizeTarget stickyTarget_;
    // Last probe answer's anchor snapshot for chainHwnd_ (local sibling hit-testing while
    // the next answer is in flight); cleared with the chain, never kept past the overlay.
    ElementSnapshot snapshot_;
    HWND snapshotHwnd_ = nullptr;

    bool active_ = false;
    bool finishing_ = false;
    bool mouseDown_ = false;
    bool dragging_ = false;
    bool hasPrevFrame_ = false;
    bool dirtyPending_ = false;
    bool timerArmed_ = false;
    LONGLONG qpcFreq_ = 0;
    LONGLONG lastPresentQpc_ = 0;
    POINT anchorScreenPt_{};
    POINT cursorScreenPt_{};
    RECT hoverRect_{};
    RECT dragRect_{};
    RECT prevSelLocal_{};
    RECT prevBorderOuter_{};
    RECT prevPillLocal_{};
    RECT prevLoupeLocal_{};
};

// sizeof(CaptureOverlay) as the capture_overlay.cpp object sees it. Another translation unit that
// disagrees was built from a stale header (see CMakeLists.txt); the class then lives in memory
// shorter than the code that writes it assumes.
std::size_t CaptureOverlayObjectSize() noexcept;

}  // namespace pellic
