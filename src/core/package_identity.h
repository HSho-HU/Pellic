#pragma once

#include <optional>
#include <string>

namespace pellic {

// Packaged (MSIX / Microsoft Store) mode. A process has package identity when
// GetCurrentPackageFullName succeeds; every unpackaged build (installer, portable zip, dev
// build) fails with APPMODEL_ERROR_NO_PACKAGE. The answer is resolved once per process.
//
// Packaged rules (see docs/architecture.md): no legacy-name migration, no portable mode,
// autostart goes through the manifest's StartupTask, and elevated relaunches use the app
// execution alias because the real exe lives in the read-only WindowsApps folder.
bool IsPackagedApp();

// "<name>_<publisher id>" of the running package, or empty when unpackaged.
std::wstring GetPackageFamilyName();

// Name of the app execution alias declared in the manifest (the file in
// %LOCALAPPDATA%\Microsoft\WindowsApps that starts the packaged exe with identity).
const wchar_t* AppExecutionAliasFileName();

// Full path of that alias for the current user, or empty when it cannot be resolved.
std::wstring GetAppExecutionAliasPath();

// Executable used to start a new Pellic process from outside the package context (UAC
// relaunch): the alias when packaged and it exists, otherwise the running executable.
std::wstring GetRelaunchExecutablePath();

// Forces the packaged / unpackaged answer. std::nullopt restores the real detection. Tests use
// it so that routing can be checked on any machine without installing a package.
void SetPackagedOverrideForTest(std::optional<bool> packaged);

}  // namespace pellic
