#pragma once

#include <windows.h>

#include <cstdio>
#include <cwchar>

// Test helper: decides whether checks that need a real interactive desktop (live screen reads,
// the system clipboard, enumeration of other applications' windows, timing on shared hardware)
// run. CI sets PELLIC_CI=1; a session without an input desktop (service, SSH) skips them too.
namespace pellic_test {

inline bool IsCiRun() {
    wchar_t value[8]{};
    const DWORD len = ::GetEnvironmentVariableW(L"PELLIC_CI", value, static_cast<DWORD>(std::size(value)));
    return len == 1 && value[0] == L'1';
}

inline bool HasInputDesktop() {
    HDESK desktop = ::OpenInputDesktop(0, FALSE, DESKTOP_SWITCHDESKTOP);
    if (desktop == nullptr) {
        return false;
    }
    ::CloseDesktop(desktop);
    return true;
}

// True when the live-desktop checks must be skipped.
inline bool SkipInteractive() {
    static const bool skip = IsCiRun() || !HasInputDesktop();
    return skip;
}

inline void ReportSkip(const char* what) {
    std::printf("  [SKIP] %s (needs an interactive desktop; PELLIC_CI=1 or no input desktop)\n", what);
}

}  // namespace pellic_test
