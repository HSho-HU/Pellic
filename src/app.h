#pragma once

#include <windows.h>

#include <optional>
#include <string>
#include <vector>

#include "core/image_buffer.h"
#include "core/settings.h"
#include "ui/capture_overlay.h"
#include "ui/editor_window.h"
#include "ui/gallery_window.h"
#include "ui/settings_window.h"
#include "util/win_utils.h"

namespace pellic {

struct AppOptions {
    std::wstring storageDir;
    std::wstring settingsPath;
    bool allowMultiInstance = false;
    bool enableTestIpc = false;
    bool replaceExisting = false;
    bool noAutoElevate = false;
    std::optional<UINT> autoHideMs;
};

class PellicApp {
public:
    PellicApp() = default;
    ~PellicApp();

    PellicApp(const PellicApp&) = delete;
    PellicApp& operator=(const PellicApp&) = delete;

    int Run(HINSTANCE hInstance, const AppOptions& options);

private:
    static constexpr UINT kMsgStartCapture = WM_APP + 1;
    static constexpr UINT kMsgShowGallery = WM_APP + 2;
    static constexpr UINT kMsgHideGallery = WM_APP + 3;
    static constexpr UINT kMsgTestCapture = WM_APP + 4;
    static constexpr UINT kMsgExit = WM_APP + 5;
    static constexpr UINT kMsgTestOpenEditor = WM_APP + 6;
    static constexpr UINT kMsgTestCloseEditor = WM_APP + 7;
    static constexpr UINT kMsgTestCancelCapture = WM_APP + 8;
    static constexpr UINT kMsgTestOpenSettings = WM_APP + 9;
    static constexpr UINT kMsgTestCloseSettings = WM_APP + 10;
    static constexpr UINT kMsgTrayCallback = WM_APP + 20;

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);

    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    bool RegisterCoordinatorClass();
    bool CreateCoordinatorWindow();
    void AddOrUpdateTrayIcon();
    void RemoveTrayIcon() noexcept;
    void ShowTrayContextMenu();
    void InstallKeyboardHook();
    void UninstallKeyboardHook() noexcept;

    void StartCapture();
    void ExecuteCaptureSnapshot();
    void OnCaptureFinished(CaptureResult result);
    LRESULT HandleTestCapture(WPARAM wParam, LPARAM lParam);
    void OpenSettings();

    GalleryCallbacks MakeGalleryCallbacks();
    EditorCallbacks MakeEditorCallbacks();
    SettingsCallbacks MakeSettingsCallbacks();

    bool IsIdle() const noexcept;
    void MaybeTrimIdleMemory();
    void ShutdownResources() noexcept;

    static PellicApp* s_instance_;

    HINSTANCE hInst_ = nullptr;
    AppOptions options_{};
    HANDLE singleInstanceMutex_ = nullptr;
    HWND hwnd_ = nullptr;
    HHOOK keyboardHook_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;

    UniqueHIcon appIconBig_;
    UniqueHIcon trayIcon_;

    bool trayIconAdded_ = false;
    bool trayMenuOpen_ = false;
    bool swallowedPrintScreen_ = false;
    bool pendingCapture_ = false;
    bool shuttingDown_ = false;

    ImageBuffer frozenScreen_;
    RECT frozenVirtualRect_{};
    std::vector<RECT> frozenMonitorRects_;

    AppSettings settings_{};
    CaptureOverlay captureOverlay_;
    GalleryWindow gallery_;
    EditorWindow editor_;
    SettingsWindow settingsWindow_;
};

}  // namespace pellic
