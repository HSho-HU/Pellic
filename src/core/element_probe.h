#pragma once

#include <windows.h>

#include <memory>
#include <string>
#include <vector>

#include "core/element_snap.h"

namespace pellic {

// Background query of the UI elements under a screen point inside one top-level window.
//
// The capture overlay is topmost while the user hovers, so IUIAutomation::ElementFromPoint would
// return the overlay. The probe instead starts at the known target window (ElementFromHandle):
// first the ElementFromPoint parent walk (works only when nothing covers the point), then a
// z-order-independent MSAA hit test anchored on the target window (deepest Win32 child, then the
// target itself) converted back to UI Automation, and finally the scoped descent through the
// children that contain the point; the overlay's own process is never a target. Win32 child
// windows are the fallback when UI Automation is unavailable or yields nothing.
//
// UI Automation runs in a short-lived helper process (`Pellic.exe --element-probe`, spawned with the
// first request, one binary request/reply per hover query; the reply pipe's tray read end is a
// uniquely named FILE_FLAG_OVERLAPPED pipe so the reply deadline really fires) because
// UIAutomationCore.dll never unloads from a process once it has talked to another process; the
// resident tray must not keep it (or its memory). A worker thread in the tray owns the helper and
// keeps one request in flight (latest wins). Stop() closes the pipe, so the helper exits at once;
// a hung helper is terminated after a timeout and the Win32 child-window chain is used instead.
struct ElementProbeResult {
    HWND hwnd = nullptr;
    POINT point{};
    // Descendants outer -> inner, raw screen pixels, unclipped, each with its coarse kind
    // (UIA control type mapped in the helper; Win32 child windows count as Pane).
    std::vector<ElementRect> elements;
    // Anchor-subtree snapshot carried with the answer (empty when none was collected), so
    // the overlay can hit-test sibling controls locally while the next answer is in flight.
    ElementSnapshot snapshot;
    // Prefetch delivery (see RequestPrefetch): a whole-window snapshot for `hwnd`
    // (elements empty, windowRect = the frozen window rect, snapshot anchor = the
    // window), or the batch terminator isPrefetchEnd (no snapshot). Prefetch results
    // arrive on the same message as real answers; the overlay caches them per HWND.
    bool isPrefetch = false;
    bool isPrefetchEnd = false;
    RECT windowRect{};
};

class ElementProbe {
public:
    ElementProbe();
    ~ElementProbe();
    ElementProbe(const ElementProbe&) = delete;
    ElementProbe& operator=(const ElementProbe&) = delete;

    // `notify` receives `resultMsg` (no parameters) whenever a result is ready.
    bool Start(HWND notify, UINT resultMsg);
    // `wantSnapshot` tells the helper the tray currently holds no usable snapshot for
    // this window (it was dropped, or the point missed it), so the helper must collect
    // and send one even when its anchor is unchanged; without it the helper may skip
    // re-collection and send an anchor-only reply, which keeps the tray's snapshot.
    void Request(HWND targetWindow, POINT screenPt, bool wantSnapshot = false);
    // Asks the helper to collect whole-window snapshots of the given visible windows
    // (ordered nearest-first from cursorPt, the excludeHwnd window skipped) in the
    // background and stream each finished snapshot back as an isPrefetch result,
    // followed by one isPrefetchEnd result. One batch at a time: a duplicate request
    // while one is pending or running is dropped. A real Request is always served
    // first but only pauses the batch: the window being collected is cut short and
    // retried after a short idle gap with no real request, and the batch ends only
    // when every window is done or given up on (a window cut short repeatedly is
    // dropped after a capped number of attempts and keeps the normal probe path),
    // when a new batch supersedes it, or at shutdown. Nothing runs unless the
    // helper session is already running (the overlay only calls this after the
    // first real answer, with snap_regions on).
    void RequestPrefetch(const std::vector<WindowSnapRect>& windows, POINT cursorPt,
                         HWND excludeHwnd);
    bool TakeResult(ElementProbeResult& out);
    // Joins the worker (waits a bounded time; a stuck cross-process call is left to finish alone).
    void Stop();
    bool IsRunning() const noexcept;

    struct State;

private:
    std::shared_ptr<State> state_;
};

inline constexpr wchar_t kElementProbeSwitch[] = L"--element-probe";

// Entry point of the helper process (`Pellic.exe --element-probe`): serves requests on stdin/stdout.
int RunElementProbeHelper();

// Tests run from another executable; they point the probe at the built Pellic.exe.
void SetElementProbeHelperExeForTest(const std::wstring& exePath);

// Win32-only chain (ChildWindowFromPointEx descent, every rect kind Pane); also used as the
// fallback inside the worker.
std::vector<ElementRect> QueryWin32ChildChain(HWND targetWindow, POINT screenPt);

}  // namespace pellic
