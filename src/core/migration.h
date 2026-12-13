#pragma once

#include <functional>
#include <string>

namespace pellic {

// One-time migration of the data written by the previous product name. All legacy names live in
// migration.cpp; nothing else in the code base refers to them.
struct MigrationPaths {
    std::wstring picturesParentDir;  // folder that contains the capture folder
    std::wstring localAppDataDir;    // folder that contains the per-profile settings folder
    std::wstring runSubKey;          // HKCU subkey holding the autostart value
    std::wstring exePath;            // executable a rewritten autostart value points at
    bool migrateScheduledTask = true;
};

// Replaceable operations, so the failure paths are testable without a real failing file system.
struct MigrationOps {
    std::function<bool(const std::wstring& from, const std::wstring& to)> moveDirectory;
    std::function<bool(const std::wstring& from, const std::wstring& to)> copyFile;
};

struct MigrationResult {
    bool picturesRenamed = false;
    bool legacyPicturesLeftInPlace = false;  // target folder already existed, or the rename failed
    bool settingsCopied = false;
    bool legacyAutostartRemoved = false;
    bool autostartRewritten = false;

    bool AnyChange() const noexcept {
        return picturesRenamed || settingsCopied || legacyAutostartRemoved || autostartRewritten;
    }
};

// Moves the capture folder, copies settings.ini, and moves the autostart registration over to the
// current names. Never deletes or overwrites user data: an existing new folder wins over the
// legacy one, and the legacy folder survives a failed rename.
MigrationResult MigrateLegacyProfile(
    const MigrationPaths& paths,
    bool launchAtStartup,
    bool elevated,
    const MigrationOps& ops = {});

// Production entry point: migrates the real profile once at startup. It never runs while a storage
// or settings override is active, so tests and benchmarks stay inside their scratch directories.
MigrationResult MigrateLegacyProfileAtStartup();

// The decision behind MigrateLegacyProfileAtStartup: false while a storage or settings override is
// active, in portable mode, and when running as a package.
bool ShouldMigrateLegacyProfile();

}  // namespace pellic
