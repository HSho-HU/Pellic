#pragma once

#include <windows.h>

#include <functional>
#include <memory>

#include "core/settings.h"

namespace pellic {

// Posted by the keyboard hook to the settings window while a shortcut is being recorded:
// wParam = virtual-key code, lParam = modifier mask (kMod*).
inline constexpr UINT kMsgSettingsKeyCapture = WM_APP + 40;

struct SettingsCallbacks {
    std::function<void(const AppSettings& updated)> onSettingsChanged;
    std::function<bool(bool targetElevated)> onRequestElevationChange; // returns true if relaunch/switch succeeded
    // The window that currently records a shortcut (the keyboard hook routes keys to it), or null.
    std::function<void(HWND captureWindow)> onKeyCaptureChanged;
    std::function<void()> onClosed;
};

class SettingsWindow {
public:
    SettingsWindow();
    ~SettingsWindow();

    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;

    bool Open(
        HINSTANCE hInst,
        HWND ownerHwnd,
        const AppSettings& currentSettings,
        bool isCurrentlyElevated,
        const SettingsCallbacks& callbacks);

    void CloseAndRelease();
    bool IsOpen() const noexcept;
    // Shows the real autostart state when a change was refused (packaged StartupTask).
    void SetLaunchAtStartup(bool enabled);
    HWND Handle() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pellic
