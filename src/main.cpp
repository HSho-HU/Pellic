#include <windows.h>
#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>

#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

#include "app.h"
#include "core/element_probe.h"
#include "core/log.h"
#include "core/record_args.h"
#include "core/startup_task.h"
#include "recorder/session_ui.h"

namespace {

class OleScope {
public:
    OleScope() noexcept : initialized_(SUCCEEDED(::OleInitialize(nullptr))) {}
    ~OleScope() {
        if (initialized_) {
            ::OleUninitialize();
        }
    }

    OleScope(const OleScope&) = delete;
    OleScope& operator=(const OleScope&) = delete;

    bool IsInitialized() const noexcept { return initialized_; }

private:
    bool initialized_ = false;
};

struct LocalFreeDeleter {
    void operator()(wchar_t** ptr) const noexcept {
        if (ptr) {
            ::LocalFree(ptr);
        }
    }
};

bool ParseUintOption(std::wstring_view text, UINT& outValue) noexcept {
    if (text.empty()) {
        return false;
    }
    std::wstring buf(text);
    wchar_t* end = nullptr;
    const unsigned long val = std::wcstoul(buf.c_str(), &end, 10);
    if (end == buf.c_str() || *end != L'\0') {
        return false;
    }
    outValue = static_cast<UINT>(val);
    return true;
}

pellic::AppOptions ParseCommandLineOptions() {
    pellic::AppOptions options;
    int argc = 0;
    std::unique_ptr<wchar_t*, LocalFreeDeleter> argv(::CommandLineToArgvW(::GetCommandLineW(), &argc));
    if (!argv) {
        return options;
    }

    constexpr std::wstring_view kStoragePrefix = L"--storage-dir=";
    constexpr std::wstring_view kAutoHidePrefix = L"--auto-hide-ms=";
    constexpr std::wstring_view kSettingsPrefix = L"--settings-path=";

    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv.get()[i]);
        if (arg == L"--allow-multi-instance") {
            options.allowMultiInstance = true;
        } else if (arg == L"--enable-test-ipc") {
            options.enableTestIpc = true;
        } else if (arg == L"--replace-existing") {
            options.replaceExisting = true;
        } else if (arg == L"--no-auto-elevate") {
            options.noAutoElevate = true;
        } else if (arg.starts_with(kStoragePrefix)) {
            options.storageDir = std::wstring(arg.substr(kStoragePrefix.size()));
        } else if (arg == L"--storage-dir" && (i + 1) < argc) {
            options.storageDir = argv.get()[++i];
        } else if (arg.starts_with(kSettingsPrefix)) {
            options.settingsPath = std::wstring(arg.substr(kSettingsPrefix.size()));
        } else if (arg == L"--settings-path" && (i + 1) < argc) {
            options.settingsPath = argv.get()[++i];
        } else if (arg.starts_with(kAutoHidePrefix)) {
            UINT ms = 0;
            if (ParseUintOption(arg.substr(kAutoHidePrefix.size()), ms)) {
                options.autoHideMs = ms;
            }
        } else if (arg == L"--auto-hide-ms" && (i + 1) < argc) {
            UINT ms = 0;
            if (ParseUintOption(argv.get()[++i], ms)) {
                options.autoHideMs = ms;
            }
        }
    }

    return options;
}

}  // namespace

int WINAPI wWinMain(
    HINSTANCE hInstance,
    HINSTANCE /*hPrevInstance*/,
    PWSTR /*lpCmdLine*/,
    int /*nCmdShow*/) {
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // Every Pellic process (tray and helpers) leaves a local dump and a log line when it crashes.
    pellic::InstallCrashHandler();

    OleScope oleScope;

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    ::InitCommonControlsEx(&icc);

    // Helper processes (screen recorder session, video poster extraction) never start the tray
    // application, so they do not take the single-instance lock.
    {
        int argc = 0;
        std::unique_ptr<wchar_t*, LocalFreeDeleter> argv(::CommandLineToArgvW(::GetCommandLineW(), &argc));
        for (int i = 1; argv && i < argc; ++i) {
            const std::wstring_view arg(argv.get()[i]);
            if (arg.starts_with(pellic::kRecordSessionSwitch)) {
                pellic::SetLogProcessRole(L"record");
                const auto sessionArgs = pellic::ParseRecordArgs(arg.substr(std::wstring_view(pellic::kRecordSessionSwitch).size()));
                if (!sessionArgs) {
                    return pellic::kRecordExitFailed;
                }
                return pellic::RunRecordSession(hInstance, *sessionArgs);
            }
            if (arg == pellic::kElementProbeSwitch) {
                pellic::SetLogProcessRole(L"probe");
                return pellic::RunElementProbeHelper();
            }
            if (arg.starts_with(pellic::kVideoThumbSwitch)) {
                pellic::SetLogProcessRole(L"thumb");
                return pellic::RunVideoThumbHelper(arg.substr(std::wstring_view(pellic::kVideoThumbSwitch).size()));
            }
            if (arg.starts_with(pellic::kStartupTaskSwitch)) {
                pellic::SetLogProcessRole(L"startup");
                return pellic::RunStartupTaskHelper(arg.substr(std::wstring_view(pellic::kStartupTaskSwitch).size()));
            }
        }
    }

    pellic::SetLogProcessRole(L"tray");
    const pellic::AppOptions options = ParseCommandLineOptions();
    if (sizeof(pellic::PellicApp) != pellic::PellicAppObjectSize()) {
        ::MessageBoxW(nullptr, L"Pellic was linked from object files of different versions. Rebuild from a clean build directory.",
                      L"Pellic", MB_OK | MB_ICONERROR);
        return 3;
    }
    pellic::PellicApp app;
    return app.Run(hInstance, options);
}
