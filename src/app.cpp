#include "app.h"

#include <shellapi.h>

#include <algorithm>
#include <cwchar>
#include <utility>

#include "core/memory_trim.h"
#include "core/migration.h"
#include "core/storage.h"
#include "core/window_snap.h"
#include "resource.h"

namespace pellic {

namespace {

constexpr wchar_t kSingleInstanceMutexName[] = L"Local\\Pellic_SingleInstance_Mutex";
constexpr wchar_t kCoordinatorClassName[] = L"Pellic_Coordinator_Wnd";

constexpr UINT_PTR kTimerCaptureAfterGalleryHide = 1;
constexpr UINT_PTR kTimerIdleTrimFollowup = 2;

constexpr UINT kCaptureAfterGalleryHideDelayMs = 30;
constexpr UINT kIdleTrimFollowupDelayMs = 1500;

constexpr UINT kTrayIconId = 1;

constexpr UINT kCmdCapture = 1001;
constexpr UINT kCmdOpenGallery = 1002;
constexpr UINT kCmdOpenFolder = 1003;
constexpr UINT kCmdSettings = 1004;
constexpr UINT kCmdExit = 1005;

constexpr int kDefaultTestCaptureWidth = 320;
constexpr int kDefaultTestCaptureHeight = 240;

constexpr ULONGLONG kTrayOpenCloseGuardMinMs = 400;
constexpr ULONGLONG kTrayOpenCloseGuardMaxMs = 600;

struct TrayClickState {
    bool ignoreNextLButtonUp = false;
    ULONGLONG dblClickTickMs = 0;
    ULONGLONG lastOpenedTickMs = 0;
};

TrayClickState& GetTrayClickState() noexcept {
    static TrayClickState state;
    return state;
}

}  // namespace

PellicApp* PellicApp::s_instance_ = nullptr;

PellicApp::~PellicApp() {
    ShutdownResources();
}

int PellicApp::Run(HINSTANCE hInstance, const AppOptions& options) {
    hInst_ = hInstance ? hInstance : ::GetModuleHandleW(nullptr);
    options_ = options;
    shuttingDown_ = false;

    if (!options_.storageDir.empty()) {
        SetStorageDirOverrideForTest(options_.storageDir);
    }
    if (!options_.settingsPath.empty()) {
        SetSettingsPathOverrideForTest(options_.settingsPath);
    }

    // Move data written under the previous product name before anything resolves a path.
    MigrateLegacyProfileAtStartup();

    settings_ = LoadSettings();
    if (options_.autoHideMs.has_value()) {
        gallery_.SetAutoHideDurationMs(*options_.autoHideMs);
    } else {
        gallery_.SetAutoHideDurationMs(settings_.galleryAutoHideMs);
    }

    if (!options_.allowMultiInstance) {
        constexpr int kMaxReplaceWaitMs = 3000;
        constexpr int kRetryStepMs = 50;
        int waitedMs = 0;
        for (;;) {
            HANDLE mutex = ::CreateMutexW(nullptr, FALSE, kSingleInstanceMutexName);
            if (mutex == nullptr) {
                break;
            }
            if (::GetLastError() != ERROR_ALREADY_EXISTS) {
                singleInstanceMutex_ = mutex;
                break;
            }
            ::CloseHandle(mutex);
            if (options_.replaceExisting && waitedMs < kMaxReplaceWaitMs) {
                ::Sleep(kRetryStepMs);
                waitedMs += kRetryStepMs;
                continue;
            }
            HWND existing = ::FindWindowW(kCoordinatorClassName, nullptr);
            if (existing && ::IsWindow(existing)) {
                DWORD existingPid = 0;
                ::GetWindowThreadProcessId(existing, &existingPid);
                if (existingPid != 0) {
                    ::AllowSetForegroundWindow(existingPid);
                }
                ::PostMessageW(existing, kMsgShowGallery, 0, 0);
            }
            return 0;
        }
    }

    if (settings_.captureElevatedApps &&
        !IsProcessElevated() &&
        !options_.enableTestIpc &&
        !options_.noAutoElevate) {
        if (RelaunchElevated(nullptr, L"--replace-existing")) {
            if (singleInstanceMutex_) {
                ::CloseHandle(singleInstanceMutex_);
                singleInstanceMutex_ = nullptr;
            }
            return 0;
        }
    }

    taskbarCreatedMsg_ = ::RegisterWindowMessageW(L"TaskbarCreated");

    if (!RegisterCoordinatorClass() || !CreateCoordinatorWindow()) {
        ShutdownResources();
        return 1;
    }

    AddOrUpdateTrayIcon();
    InstallKeyboardHook();

    // Trim startup overhead immediately and schedule a follow-up trim once initialization settles.
    TrimIdleMemory();
    ::SetTimer(hwnd_, kTimerIdleTrimFollowup, kIdleTrimFollowupDelayMs, nullptr);

    MSG msg{};
    BOOL gmRet = 0;
    while ((gmRet = ::GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    ShutdownResources();
    return (gmRet == -1) ? 1 : static_cast<int>(msg.wParam);
}

LRESULT CALLBACK PellicApp::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PellicApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<PellicApp*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) {
            self->hwnd_ = hwnd;
        }
    } else {
        self = reinterpret_cast<PellicApp*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK PellicApp::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    PellicApp* self = s_instance_;
    if (nCode == HC_ACTION && self != nullptr && lParam != 0) {
        const auto* kbd = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if (kbd->vkCode == VK_SNAPSHOT) {
            if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
                const bool ctrlDown = (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool altDown = (::GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
                const bool shiftDown = (::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                const bool lwinDown = (::GetAsyncKeyState(VK_LWIN) & 0x8000) != 0;
                const bool rwinDown = (::GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
                if (!ctrlDown && !altDown && !shiftDown && !lwinDown && !rwinDown) {
                    self->swallowedPrintScreen_ = true;
                    if (self->hwnd_ && !self->shuttingDown_ &&
                        !self->captureOverlay_.IsActive() && !self->pendingCapture_) {
                        ::PostMessageW(self->hwnd_, kMsgStartCapture, 0, 0);
                    }
                    return 1;
                }
            } else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
                if (self->swallowedPrintScreen_) {
                    self->swallowedPrintScreen_ = false;
                    return 1;
                }
            }
        }
    }
    return ::CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT PellicApp::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        trayIconAdded_ = false;
        AddOrUpdateTrayIcon();
        return 0;
    }

    switch (msg) {
    case kMsgTrayCallback: {
        const UINT trayEvent = LOWORD(lParam);
        auto& trayState = GetTrayClickState();
        auto openAndFocusGallery = [this, &trayState]() {
            ::SetForegroundWindow(hwnd_);
            gallery_.Show(hInst_, hwnd_, MakeGalleryCallbacks(), false);
            if (HWND galleryHwnd = gallery_.Handle()) {
                ::SetForegroundWindow(galleryHwnd);
            }
            trayState.lastOpenedTickMs = ::GetTickCount64();
        };

        if (trayEvent == WM_LBUTTONDBLCLK) {
            trayState.ignoreNextLButtonUp = true;
            trayState.dblClickTickMs = ::GetTickCount64();
            if (!captureOverlay_.IsActive() && !pendingCapture_) {
                openAndFocusGallery();
            }
            return 0;
        }
        if (trayEvent == WM_LBUTTONUP) {
            const ULONGLONG nowMs = ::GetTickCount64();
            const ULONGLONG dblClickWindowMs = (std::max)(
                static_cast<ULONGLONG>(::GetDoubleClickTime()),
                kTrayOpenCloseGuardMinMs);
            if (trayState.ignoreNextLButtonUp) {
                trayState.ignoreNextLButtonUp = false;
                if ((nowMs - trayState.dblClickTickMs) <= dblClickWindowMs * 2ull) {
                    return 0;
                }
            }
            if (!captureOverlay_.IsActive() && !pendingCapture_) {
                if (gallery_.IsVisible()) {
                    const ULONGLONG guardMs = std::clamp(
                        static_cast<ULONGLONG>(::GetDoubleClickTime()),
                        kTrayOpenCloseGuardMinMs,
                        kTrayOpenCloseGuardMaxMs);
                    if ((nowMs - trayState.lastOpenedTickMs) < guardMs) {
                        openAndFocusGallery();
                    } else {
                        gallery_.HideAndRelease();
                    }
                } else {
                    openAndFocusGallery();
                }
            }
            return 0;
        }
        if (trayEvent == WM_RBUTTONUP || trayEvent == WM_CONTEXTMENU) {
            ShowTrayContextMenu();
            return 0;
        }
        break;
    }

    case kMsgStartCapture:
        StartCapture();
        return 0;

    case kMsgShowGallery:
        if (!captureOverlay_.IsActive() && !pendingCapture_) {
            const bool startAutoHideTimer = (wParam != 0);
            gallery_.Show(hInst_, hwnd_, MakeGalleryCallbacks(), startAutoHideTimer);
        }
        return 0;

    case kMsgHideGallery:
        if (!options_.enableTestIpc) {
            return 0;
        }
        gallery_.HideAndRelease();
        return 0;

    case kMsgTestCapture:
        if (!options_.enableTestIpc) {
            return 0;
        }
        return HandleTestCapture(wParam, lParam);

    case kMsgExit:
        if (!options_.enableTestIpc) {
            return 0;
        }
        ::DestroyWindow(hwnd);
        return 1;

    case kMsgTestOpenEditor: {
        if (!options_.enableTestIpc) {
            return 0;
        }
        const auto items = ListCaptures();
        if (items.empty()) {
            return 0;
        }
        return editor_.Open(hInst_, hwnd_, items[0].path, MakeEditorCallbacks()) ? 1 : 0;
    }

    case kMsgTestCloseEditor:
        if (!options_.enableTestIpc) {
            return 0;
        }
        editor_.CloseAndRelease();
        return 1;

    case kMsgTestCancelCapture:
        if (!options_.enableTestIpc) {
            return 0;
        }
        if (pendingCapture_) {
            ::KillTimer(hwnd_, kTimerCaptureAfterGalleryHide);
            pendingCapture_ = false;
        }
        captureOverlay_.Cancel();
        return 1;

    case kMsgTestOpenSettings:
        if (!options_.enableTestIpc) {
            return 0;
        }
        OpenSettings();
        return settingsWindow_.IsOpen() ? 1 : 0;

    case kMsgTestCloseSettings:
        if (!options_.enableTestIpc) {
            return 0;
        }
        settingsWindow_.CloseAndRelease();
        return 1;

    case WM_TIMER:
        if (wParam == kTimerCaptureAfterGalleryHide) {
            ::KillTimer(hwnd_, kTimerCaptureAfterGalleryHide);
            pendingCapture_ = false;
            if (!shuttingDown_ && !captureOverlay_.IsActive()) {
                ExecuteCaptureSnapshot();
            }
            return 0;
        }
        if (wParam == kTimerIdleTrimFollowup) {
            ::KillTimer(hwnd_, kTimerIdleTrimFollowup);
            if (!shuttingDown_ && IsIdle()) {
                TrimIdleMemory();
            }
            return 0;
        }
        break;

    case WM_DESTROY:
        shuttingDown_ = true;
        ::KillTimer(hwnd, kTimerCaptureAfterGalleryHide);
        ::KillTimer(hwnd, kTimerIdleTrimFollowup);
        pendingCapture_ = false;
        UninstallKeyboardHook();
        RemoveTrayIcon();
        captureOverlay_.Cancel();
        gallery_.HideAndRelease();
        editor_.CloseAndRelease();
        settingsWindow_.CloseAndRelease();
        frozenScreen_.Reset();
        frozenMonitorRects_.clear();
        GetTrayClickState() = TrayClickState{};
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        hwnd_ = nullptr;
        ::PostQuitMessage(0);
        return 0;

    default:
        break;
    }

    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool PellicApp::RegisterCoordinatorClass() {
    if (!appIconBig_) {
        appIconBig_.reset(static_cast<HICON>(::LoadImageW(
            hInst_,
            MAKEINTRESOURCEW(IDI_APP_ICON),
            IMAGE_ICON,
            ::GetSystemMetrics(SM_CXICON),
            ::GetSystemMetrics(SM_CYICON),
            LR_DEFAULTCOLOR)));
    }
    if (!trayIcon_) {
        trayIcon_.reset(static_cast<HICON>(::LoadImageW(
            hInst_,
            MAKEINTRESOURCEW(IDI_APP_ICON),
            IMAGE_ICON,
            ::GetSystemMetrics(SM_CXSMICON),
            ::GetSystemMetrics(SM_CYSMICON),
            LR_DEFAULTCOLOR)));
    }

    WNDCLASSEXW wc{};
    if (::GetClassInfoExW(hInst_, kCoordinatorClassName, &wc)) {
        return true;
    }

    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &PellicApp::WndProc;
    wc.hInstance = hInst_;
    wc.hIcon = appIconBig_.get();
    wc.hIconSm = trayIcon_.get();
    wc.lpszClassName = kCoordinatorClassName;
    return ::RegisterClassExW(&wc) != 0;
}

bool PellicApp::CreateCoordinatorWindow() {
    // Hidden top-level popup (not HWND_MESSAGE) so TaskbarCreated broadcasts are received.
    HWND created = ::CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kCoordinatorClassName,
        L"Pellic",
        WS_POPUP,
        0,
        0,
        0,
        0,
        nullptr,
        nullptr,
        hInst_,
        this);
    if (!created) {
        return false;
    }

    if (appIconBig_) {
        ::SendMessageW(created, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIconBig_.get()));
    }
    if (trayIcon_) {
        ::SendMessageW(created, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(trayIcon_.get()));
    }
    return true;
}

void PellicApp::AddOrUpdateTrayIcon() {
    if (!hwnd_ || shuttingDown_) {
        return;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = kMsgTrayCallback;
    nid.hIcon = trayIcon_.get();
    ::wcscpy_s(nid.szTip, L"Pellic");

    if (trayIconAdded_) {
        if (::Shell_NotifyIconW(NIM_MODIFY, &nid)) {
            return;
        }
    }

    if (::Shell_NotifyIconW(NIM_ADD, &nid)) {
        trayIconAdded_ = true;
    } else if (::Shell_NotifyIconW(NIM_MODIFY, &nid)) {
        trayIconAdded_ = true;
    }
}

void PellicApp::RemoveTrayIcon() noexcept {
    if (!trayIconAdded_ || !hwnd_) {
        trayIconAdded_ = false;
        return;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    ::Shell_NotifyIconW(NIM_DELETE, &nid);
    trayIconAdded_ = false;
}

void PellicApp::ShowTrayContextMenu() {
    if (trayMenuOpen_ || !hwnd_ || shuttingDown_) {
        return;
    }

    UniqueHMenu menu(::CreatePopupMenu());
    if (!menu) {
        return;
    }

    const bool busyCapturing = captureOverlay_.IsActive() || pendingCapture_;
    const UINT actionFlags = MF_STRING | (busyCapturing ? MF_GRAYED : 0u);

    ::AppendMenuW(menu.get(), actionFlags, kCmdCapture, L"\u753b\u9762\u3092\u30ad\u30e3\u30d7\u30c1\u30e3 (PrintScreen)");
    ::AppendMenuW(menu.get(), actionFlags, kCmdOpenGallery, L"\u30ae\u30e3\u30e9\u30ea\u30fc\u3092\u958b\u304f");
    ::AppendMenuW(menu.get(), MF_STRING, kCmdOpenFolder, L"\u4fdd\u5b58\u30d5\u30a9\u30eb\u30c0\u3092\u958b\u304f");
    ::AppendMenuW(menu.get(), MF_STRING, kCmdSettings, L"\u8a2d\u5b9a...");
    ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu.get(), MF_STRING, kCmdExit, L"\u7d42\u4e86");

    POINT pt{};
    ::GetCursorPos(&pt);

    trayMenuOpen_ = true;
    ::SetForegroundWindow(hwnd_);
    const UINT cmd = static_cast<UINT>(::TrackPopupMenu(
        menu.get(),
        TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
        pt.x,
        pt.y,
        0,
        hwnd_,
        nullptr));
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    trayMenuOpen_ = false;

    switch (cmd) {
    case kCmdCapture:
        ::PostMessageW(hwnd_, kMsgStartCapture, 0, 0);
        break;
    case kCmdOpenGallery:
        if (!captureOverlay_.IsActive() && !pendingCapture_) {
            gallery_.Show(hInst_, hwnd_, MakeGalleryCallbacks(), false);
            if (HWND galleryHwnd = gallery_.Handle()) {
                ::SetForegroundWindow(galleryHwnd);
            }
            GetTrayClickState().lastOpenedTickMs = ::GetTickCount64();
        }
        break;
    case kCmdOpenFolder:
        OpenFolderInExplorer(GetPicturesPellicDir());
        break;
    case kCmdSettings:
        OpenSettings();
        break;
    case kCmdExit:
        ::DestroyWindow(hwnd_);
        break;
    default:
        break;
    }
}

void PellicApp::InstallKeyboardHook() {
    if (keyboardHook_) {
        return;
    }
    s_instance_ = this;
    swallowedPrintScreen_ = false;
    keyboardHook_ = ::SetWindowsHookExW(WH_KEYBOARD_LL, &PellicApp::LowLevelKeyboardProc, hInst_, 0);
}

void PellicApp::UninstallKeyboardHook() noexcept {
    if (keyboardHook_) {
        ::UnhookWindowsHookEx(keyboardHook_);
        keyboardHook_ = nullptr;
    }
    swallowedPrintScreen_ = false;
    if (s_instance_ == this) {
        s_instance_ = nullptr;
    }
}

void PellicApp::StartCapture() {
    if (shuttingDown_ || !hwnd_ || captureOverlay_.IsActive() || pendingCapture_) {
        return;
    }

    ::KillTimer(hwnd_, kTimerIdleTrimFollowup);

    if (gallery_.IsVisible()) {
        gallery_.HideAndRelease();
        ::GdiFlush();
        pendingCapture_ = true;
        ::SetTimer(hwnd_, kTimerCaptureAfterGalleryHide, kCaptureAfterGalleryHideDelayMs, nullptr);
        return;
    }

    ExecuteCaptureSnapshot();
}

void PellicApp::ExecuteCaptureSnapshot() {
    if (shuttingDown_ || !hwnd_ || captureOverlay_.IsActive()) {
        return;
    }

    RECT virtualRect{};
    frozenScreen_ = ImageBuffer::CaptureVirtualScreen(virtualRect);
    if (frozenScreen_.Empty()) {
        MaybeTrimIdleMemory();
        return;
    }
    frozenVirtualRect_ = virtualRect;
    frozenMonitorRects_.clear();
    ::EnumDisplayMonitors(
        nullptr,
        nullptr,
        [](HMONITOR, HDC, LPRECT lprcMonitor, LPARAM dwData) -> BOOL {
            if (lprcMonitor) {
                auto* rects = reinterpret_cast<std::vector<RECT>*>(dwData);
                rects->push_back(*lprcMonitor);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&frozenMonitorRects_));

    std::vector<WindowSnapRect> windows = CaptureVisibleWindowRects(hwnd_);
    const bool started = captureOverlay_.Start(
        hInst_,
        hwnd_,
        frozenScreen_,
        frozenVirtualRect_,
        std::move(windows),
        [this](CaptureResult result) {
            OnCaptureFinished(result);
        });

    if (!started) {
        frozenScreen_.Reset();
        frozenMonitorRects_.clear();
        MaybeTrimIdleMemory();
    }
}

void PellicApp::OnCaptureFinished(CaptureResult result) {
    ImageBuffer localFrozen = std::move(frozenScreen_);
    frozenScreen_.Reset();
    std::vector<RECT> localMonitors = std::move(frozenMonitorRects_);
    frozenMonitorRects_.clear();

    if (shuttingDown_) {
        localFrozen.Reset();
        return;
    }

    if (!result.accepted) {
        localFrozen.Reset();
        MaybeTrimIdleMemory();
        return;
    }

    ImageBuffer cropped = localFrozen.CropAndStitchMonitors(
        frozenVirtualRect_,
        result.screenRect,
        localMonitors);
    localFrozen.Reset();
    localMonitors.clear();

    if (cropped.Empty()) {
        MaybeTrimIdleMemory();
        return;
    }

    const std::wstring savedPath = GenerateNewCapturePath();
    const bool saved = !savedPath.empty() && cropped.SaveAsJpeg(savedPath, 92);
    cropped.CopyToClipboard(hwnd_);
    cropped.Reset();

    if (saved) {
        gallery_.Show(hInst_, hwnd_, MakeGalleryCallbacks(), true, savedPath);
    } else {
        MaybeTrimIdleMemory();
    }
}

LRESULT PellicApp::HandleTestCapture(WPARAM wParam, LPARAM lParam) {
    if (shuttingDown_ || !hwnd_ || captureOverlay_.IsActive() || pendingCapture_) {
        return 0;
    }

    ::KillTimer(hwnd_, kTimerIdleTrimFollowup);
    if (gallery_.IsVisible()) {
        gallery_.HideAndRelease();
        ::GdiFlush();
    }

    int reqW = kDefaultTestCaptureWidth;
    int reqH = kDefaultTestCaptureHeight;
    if (lParam != 0) {
        const int customW = static_cast<int>(LOWORD(lParam));
        const int customH = static_cast<int>(HIWORD(lParam));
        if (customW > 0) {
            reqW = customW;
        }
        if (customH > 0) {
            reqH = customH;
        }
    }

    RECT virtualRect{};
    ImageBuffer screen = ImageBuffer::CaptureVirtualScreen(virtualRect);
    if (screen.Empty()) {
        MaybeTrimIdleMemory();
        return 0;
    }

    const int cropW = (std::min)(reqW, screen.Width());
    const int cropH = (std::min)(reqH, screen.Height());
    ImageBuffer cropped = screen.Crop(RECT{0, 0, cropW, cropH});
    screen.Reset();

    if (cropped.Empty()) {
        MaybeTrimIdleMemory();
        return 0;
    }

    const std::wstring savedPath = GenerateNewCapturePath();
    if (savedPath.empty() || !cropped.SaveAsJpeg(savedPath, 92)) {
        cropped.Reset();
        MaybeTrimIdleMemory();
        return 0;
    }

    cropped.CopyToClipboard(hwnd_);
    cropped.Reset();

    const bool startAutoHideTimer = (wParam != 0);
    gallery_.Show(hInst_, hwnd_, MakeGalleryCallbacks(), startAutoHideTimer, savedPath);
    return 1;
}

void PellicApp::OpenSettings() {
    if (shuttingDown_ || !hwnd_) {
        return;
    }
    ::KillTimer(hwnd_, kTimerIdleTrimFollowup);
    settings_ = LoadSettings();
    settingsWindow_.Open(hInst_, hwnd_, settings_, IsProcessElevated(), MakeSettingsCallbacks());
}

GalleryCallbacks PellicApp::MakeGalleryCallbacks() {
    GalleryCallbacks cb;
    cb.onRequestCapture = [this]() {
        StartCapture();
    };
    cb.onOpenEditor = [this](const std::wstring& path) {
        if (!shuttingDown_ && hwnd_) {
            ::KillTimer(hwnd_, kTimerIdleTrimFollowup);
            editor_.Open(hInst_, hwnd_, path, MakeEditorCallbacks());
        }
    };
    cb.onOpenSettings = [this]() {
        OpenSettings();
    };
    cb.onHidden = [this]() {
        MaybeTrimIdleMemory();
    };
    return cb;
}

EditorCallbacks PellicApp::MakeEditorCallbacks() {
    EditorCallbacks cb;
    cb.onSaved = [this](const std::wstring& savedPath, bool /*isCopy*/) {
        if (!shuttingDown_ && gallery_.IsVisible()) {
            gallery_.Refresh(savedPath);
        }
    };
    cb.onClosed = [this]() {
        MaybeTrimIdleMemory();
    };
    return cb;
}

SettingsCallbacks PellicApp::MakeSettingsCallbacks() {
    SettingsCallbacks cb;
    cb.onSettingsChanged = [this](const AppSettings& updated) {
        settings_ = updated;
        SaveSettings(settings_);
        gallery_.SetAutoHideDurationMs(updated.galleryAutoHideMs);
        SyncStartupRegistration(updated.launchAtStartup, IsProcessElevated());
    };
    cb.onRequestElevationChange = [this](bool targetElevated) -> bool {
        settings_.captureElevatedApps = targetElevated;
        SaveSettings(settings_);
        if (targetElevated != IsProcessElevated()) {
            const bool launched = targetElevated
                ? RelaunchElevated(settingsWindow_.Handle(), L"--replace-existing")
                : RelaunchUnelevated(L"--replace-existing");
            if (launched) {
                if (settings_.launchAtStartup) {
                    SyncStartupRegistration(true, targetElevated);
                }
                if (hwnd_ && ::IsWindow(hwnd_)) {
                    ::DestroyWindow(hwnd_);
                }
                return true;
            }
            settings_.captureElevatedApps = IsProcessElevated();
            SaveSettings(settings_);
            return false;
        }
        return true;
    };
    cb.onClosed = [this]() {
        MaybeTrimIdleMemory();
    };
    return cb;
}

bool PellicApp::IsIdle() const noexcept {
    return !captureOverlay_.IsActive() &&
           !pendingCapture_ &&
           !gallery_.IsVisible() &&
           !editor_.IsOpen() &&
           !settingsWindow_.IsOpen();
}

void PellicApp::MaybeTrimIdleMemory() {
    if (shuttingDown_ || !IsIdle()) {
        return;
    }

    TrimIdleMemory();
    if (hwnd_) {
        ::SetTimer(hwnd_, kTimerIdleTrimFollowup, kIdleTrimFollowupDelayMs, nullptr);
    }
}

void PellicApp::ShutdownResources() noexcept {
    shuttingDown_ = true;
    if (hwnd_) {
        ::KillTimer(hwnd_, kTimerCaptureAfterGalleryHide);
        ::KillTimer(hwnd_, kTimerIdleTrimFollowup);
    }
    pendingCapture_ = false;
    UninstallKeyboardHook();
    RemoveTrayIcon();
    captureOverlay_.Cancel();
    gallery_.HideAndRelease();
    editor_.CloseAndRelease();
    settingsWindow_.CloseAndRelease();
    frozenScreen_.Reset();
    frozenMonitorRects_.clear();

    if (hwnd_ && ::IsWindow(hwnd_)) {
        ::DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    trayIcon_.reset();
    appIconBig_.reset();

    if (singleInstanceMutex_) {
        ::CloseHandle(singleInstanceMutex_);
        singleInstanceMutex_ = nullptr;
    }
}

}  // namespace pellic
