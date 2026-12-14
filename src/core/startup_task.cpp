#include "core/startup_task.h"

#include <windows.h>

#include "core/log.h"
#include "core/package_identity.h"
#include "core/settings.h"

namespace pellic {

namespace {

StartupTaskBackend* g_backendOverride = nullptr;

StartupTaskState RunHelper(const wchar_t* command) {
    const std::wstring exePath = GetCurrentExecutablePath();
    if (exePath.empty()) {
        return StartupTaskState::Unavailable;
    }
    std::wstring cmdLine = L"\"" + exePath + L"\" " + kStartupTaskSwitch + command;

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(exePath.c_str(), cmdLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        LogError(L"startup", L"startup task helper could not start: " + FormatErrorCode(::GetLastError()));
        return StartupTaskState::Unavailable;
    }
    ::CloseHandle(pi.hThread);
    StartupTaskState state = StartupTaskState::Unavailable;
    if (::WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0) {
        DWORD code = 0;
        if (::GetExitCodeProcess(pi.hProcess, &code)) {
            state = StartupTaskStateFromExitCode(code);
        }
    } else {
        LogError(L"startup", L"startup task helper did not finish in 30 s");
        ::TerminateProcess(pi.hProcess, 1);  // the helper this function started
    }
    ::CloseHandle(pi.hProcess);
    return state;
}

}  // namespace

bool IsStartupTaskEnabled(StartupTaskState state) noexcept {
    return state == StartupTaskState::Enabled || state == StartupTaskState::EnabledByPolicy;
}

StartupTaskState StartupTaskStateFromExitCode(unsigned long exitCode) noexcept {
    switch (exitCode) {
        case 1: return StartupTaskState::Disabled;
        case 2: return StartupTaskState::DisabledByUser;
        case 3: return StartupTaskState::DisabledByPolicy;
        case 4: return StartupTaskState::Enabled;
        case 5: return StartupTaskState::EnabledByPolicy;
        default: return StartupTaskState::Unavailable;
    }
}

AutostartBackend ChooseAutostartBackend(bool packaged) noexcept {
    return packaged ? AutostartBackend::StartupTask : AutostartBackend::RunKeyOrTask;
}

void SetStartupTaskBackendForTest(StartupTaskBackend* backend) {
    g_backendOverride = backend;
}

StartupTaskState QueryStartupTask() {
    if (g_backendOverride) {
        return g_backendOverride->Query();
    }
    if (!IsPackagedApp()) {
        return StartupTaskState::Unavailable;
    }
    return RunHelper(L"query");
}

StartupTaskState SetStartupTask(bool enabled) {
    if (g_backendOverride) {
        return g_backendOverride->SetEnabled(enabled);
    }
    if (!IsPackagedApp()) {
        return StartupTaskState::Unavailable;
    }
    return RunHelper(enabled ? L"enable" : L"disable");
}

}  // namespace pellic
