#pragma once

#include <string>
#include <string_view>

namespace pellic {

// Windows.ApplicationModel.StartupTask state for the manifest's desktop:StartupTask. The values
// double as the exit code of the `--startup-task=` helper process (0 = not available).
enum class StartupTaskState {
    Unavailable = 0,   // not packaged, the task is missing, or the call failed
    Disabled = 1,      // off; Pellic may ask to turn it on
    DisabledByUser = 2,    // switched off in Settings > Apps > Startup; only the user can undo that
    DisabledByPolicy = 3,  // blocked by policy
    Enabled = 4,
    EnabledByPolicy = 5,
};

constexpr wchar_t kStartupTaskSwitch[] = L"--startup-task=";
constexpr wchar_t kStartupTaskId[] = L"PellicStartup";  // desktop:StartupTask TaskId in the manifest

bool IsStartupTaskEnabled(StartupTaskState state) noexcept;
// Converts a helper exit code into a state; anything unknown is Unavailable.
StartupTaskState StartupTaskStateFromExitCode(unsigned long exitCode) noexcept;

// Where the packaged autostart toggle is routed.
enum class AutostartBackend {
    RunKeyOrTask,  // unpackaged: HKCU Run value, or the elevated scheduled task
    StartupTask,   // packaged: the manifest's StartupTask (the Run key and Task Scheduler are not used)
};
AutostartBackend ChooseAutostartBackend(bool packaged) noexcept;

// The real StartupTask is reached through a short-lived `Pellic.exe --startup-task=<query|enable|
// disable>` child (it inherits the package identity), so the tray never loads WinRT. Tests replace
// that child with a fake.
class StartupTaskBackend {
public:
    virtual ~StartupTaskBackend() = default;
    virtual StartupTaskState Query() = 0;
    virtual StartupTaskState SetEnabled(bool enabled) = 0;  // returns the resulting state
};
void SetStartupTaskBackendForTest(StartupTaskBackend* backend);

// Current real state / request a change. Both return Unavailable when unpackaged.
StartupTaskState QueryStartupTask();
StartupTaskState SetStartupTask(bool enabled);

// Helper-process entry (implemented in src/startup/, linked into Pellic.exe only).
int RunStartupTaskHelper(std::wstring_view command);

}  // namespace pellic
