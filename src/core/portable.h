#pragma once

#include <string>

namespace pellic {

// Portable mode: a file named "portable" (no extension) next to the executable moves the
// per-profile data (settings.ini and the thumbnail cache) to "<exe dir>\data". Captures still go
// to Pictures\Pellic and the legacy-name migration is skipped.
constexpr wchar_t kPortableMarkerFileName[] = L"portable";
constexpr wchar_t kPortableDataFolderName[] = L"data";

// Returns "<exeDir>\data" when "<exeDir>\portable" exists, otherwise an empty string.
std::wstring PortableDataDirForExeDir(const std::wstring& exeDir);

// Same check for the running executable (or the injected directory, see below). The result is
// resolved once per process; tests that change the override get a fresh evaluation.
std::wstring GetPortableDataDir();
bool IsPortableMode();

// Replaces the executable directory used by the detection above. An empty string restores the
// real one. Tests inject a scratch directory so they never look at or touch the real profile.
void SetPortableExeDirOverrideForTest(const std::wstring& exeDir);

}  // namespace pellic
