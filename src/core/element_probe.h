#pragma once

#include <windows.h>

#include <memory>
#include <vector>

namespace pellic {

// Background query of the UI elements under a screen point inside one top-level window.
//
// The capture overlay is topmost while the user hovers, so IUIAutomation::ElementFromPoint would
// return the overlay. The probe instead starts at the known target window (ElementFromHandle) and
// descends through the children that contain the point; the overlay's own process is never a
// target. Win32 child windows are the fallback when UI Automation is unavailable or yields nothing.
//
// Everything runs on one worker thread with its own COM apartment (latest request wins). UI
// Automation is created lazily and the worker's CoUninitialize on Stop() lets UIAutomationCore.dll
// unload again, so nothing stays resident after the overlay closes.
struct ElementProbeResult {
    HWND hwnd = nullptr;
    POINT point{};
    std::vector<RECT> rects;  // descendants outer -> inner, raw screen pixels, unclipped
};

class ElementProbe {
public:
    ElementProbe();
    ~ElementProbe();
    ElementProbe(const ElementProbe&) = delete;
    ElementProbe& operator=(const ElementProbe&) = delete;

    // `notify` receives `resultMsg` (no parameters) whenever a result is ready.
    bool Start(HWND notify, UINT resultMsg);
    void Request(HWND targetWindow, POINT screenPt);
    bool TakeResult(ElementProbeResult& out);
    // Joins the worker (waits a bounded time; a stuck cross-process call is left to finish alone).
    void Stop();
    bool IsRunning() const noexcept;

    struct State;

private:
    std::shared_ptr<State> state_;
};

// Win32-only chain (ChildWindowFromPointEx descent); also used as the fallback inside the worker.
std::vector<RECT> QueryWin32ChildChain(HWND targetWindow, POINT screenPt);

}  // namespace pellic
