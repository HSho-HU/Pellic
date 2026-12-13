#pragma once

#include <windows.h>

#include <functional>
#include <memory>

#include "core/settings.h"

namespace pellic {

struct SettingsCallbacks {
    std::function<void(const AppSettings& updated)> onSettingsChanged;
    std::function<bool(bool targetElevated)> onRequestElevationChange; // returns true if relaunch/switch succeeded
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
    HWND Handle() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pellic
