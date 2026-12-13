// `Pellic.exe --startup-task=<query|enable|disable>`: talks to Windows.ApplicationModel.StartupTask
// for the packaged (Microsoft Store) build and reports the resulting state as the exit code
// (see StartupTaskState). It runs in its own short-lived process so the tray never loads WinRT.
#include <windows.h>

#include <thread>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/base.h>

#include "core/startup_task.h"

namespace pellic {

namespace {

StartupTaskState FromWinRt(winrt::Windows::ApplicationModel::StartupTaskState state) {
    using S = winrt::Windows::ApplicationModel::StartupTaskState;
    switch (state) {
        case S::Disabled: return StartupTaskState::Disabled;
        case S::DisabledByUser: return StartupTaskState::DisabledByUser;
        case S::DisabledByPolicy: return StartupTaskState::DisabledByPolicy;
        case S::Enabled: return StartupTaskState::Enabled;
        case S::EnabledByPolicy: return StartupTaskState::EnabledByPolicy;
        default: return StartupTaskState::Unavailable;
    }
}

StartupTaskState Execute(std::wstring_view command) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        auto task = winrt::Windows::ApplicationModel::StartupTask::GetAsync(kStartupTaskId).get();
        if (command == L"enable") {
            // Only a plain "Disabled" can be turned on; DisabledByUser / DisabledByPolicy stay as
            // they are (the request would be refused, and it must not nag the user).
            if (task.State() == winrt::Windows::ApplicationModel::StartupTaskState::Disabled) {
                return FromWinRt(task.RequestEnableAsync().get());
            }
        } else if (command == L"disable") {
            task.Disable();
        }
        return FromWinRt(task.State());
    } catch (...) {
        return StartupTaskState::Unavailable;
    }
}

}  // namespace

int RunStartupTaskHelper(std::wstring_view command) {
    if (command != L"query" && command != L"enable" && command != L"disable") {
        return static_cast<int>(StartupTaskState::Unavailable);
    }
    // The main thread is an OLE STA; WinRT runs on its own MTA thread.
    StartupTaskState state = StartupTaskState::Unavailable;
    std::thread worker([&] { state = Execute(command); });
    worker.join();
    return static_cast<int>(state);
}

}  // namespace pellic
