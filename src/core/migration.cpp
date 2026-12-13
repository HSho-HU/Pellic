#include "core/migration.h"

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <string>

#include "core/package_identity.h"
#include "core/portable.h"
#include "core/settings.h"
#include "core/storage.h"

namespace pellic {

namespace {

// Names written by the previous product name. They are only referenced from here (and the tests
// covering this file), so nothing else in the app can accidentally write the legacy spelling.
constexpr wchar_t kLegacyPicturesFolderName[] = L"ScreenX";
constexpr wchar_t kLegacyProfileFolderName[] = L"ScreenX";
constexpr wchar_t kLegacyRunValueName[] = L"ScreenX";
constexpr wchar_t kLegacyStartupTaskName[] = L"ScreenX_AutoStart";

constexpr wchar_t kSettingsFileName[] = L"settings.ini";

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) {
        return name;
    }
    if (dir.back() == L'\\' || dir.back() == L'/') {
        return dir + name;
    }
    return dir + L'\\' + name;
}

bool DirectoryExists(const std::wstring& path) {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool FileExists(const std::wstring& path) {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool EnsureDirectory(const std::wstring& dir) {
    if (dir.empty()) {
        return false;
    }
    const int res = ::SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return res == ERROR_SUCCESS || res == ERROR_ALREADY_EXISTS || res == ERROR_FILE_EXISTS;
}

// Directories are moved within the volume only: no MOVEFILE_COPY_ALLOWED, so a cross-volume move
// fails instead of silently copying and deleting user captures.
bool MoveDirectory(const std::wstring& from, const std::wstring& to) {
    return ::MoveFileExW(from.c_str(), to.c_str(), 0) != FALSE;
}

bool CopyFileNew(const std::wstring& from, const std::wstring& to) {
    return ::CopyFileW(from.c_str(), to.c_str(), TRUE) != FALSE;
}

std::wstring KnownFolderPath(REFKNOWNFOLDERID folderId) {
    PWSTR raw = nullptr;
    std::wstring dir;
    const HRESULT hr = ::SHGetKnownFolderPath(folderId, KF_FLAG_DONT_VERIFY, nullptr, &raw);
    if (SUCCEEDED(hr) && raw != nullptr) {
        dir = raw;
    }
    if (raw != nullptr) {
        ::CoTaskMemFree(raw);
    }
    return dir;
}

std::wstring EnvironmentPath(const wchar_t* name) {
    wchar_t envBuf[MAX_PATH * 2]{};
    const DWORD len = ::GetEnvironmentVariableW(name, envBuf, static_cast<DWORD>(std::size(envBuf)));
    if (len > 0 && len < std::size(envBuf)) {
        return envBuf;
    }
    return {};
}

// Task Scheduler stores every task as an XML file, so an absent legacy task costs one attribute
// query instead of spawning schtasks.exe on every launch.
bool ScheduledTaskFileExists(const std::wstring& taskName) {
    wchar_t windowsDir[MAX_PATH]{};
    const UINT len = ::GetWindowsDirectoryW(windowsDir, static_cast<UINT>(std::size(windowsDir)));
    if (len == 0 || len >= std::size(windowsDir)) {
        return false;
    }
    const std::wstring tasksDir = JoinPath(JoinPath(windowsDir, L"System32"), L"Tasks");
    return FileExists(JoinPath(tasksDir, taskName));
}

bool RemoveRunValue(const std::wstring& subKey, const std::wstring& valueName) {
    HKEY key = nullptr;
    if (::RegOpenKeyExW(
            HKEY_CURRENT_USER,
            subKey.c_str(),
            0,
            KEY_QUERY_VALUE | KEY_SET_VALUE,
            &key) != ERROR_SUCCESS) {
        return false;
    }

    bool removed = false;
    wchar_t existing[1024]{};
    DWORD size = static_cast<DWORD>(sizeof(existing));
    DWORD type = 0;
    if (::RegQueryValueExW(
            key,
            valueName.c_str(),
            nullptr,
            &type,
            reinterpret_cast<BYTE*>(existing),
            &size) == ERROR_SUCCESS) {
        removed = ::RegDeleteValueW(key, valueName.c_str()) == ERROR_SUCCESS;
    }
    ::RegCloseKey(key);
    return removed;
}

bool WriteRunValue(const std::wstring& subKey, const std::wstring& valueName, const std::wstring& command) {
    HKEY key = nullptr;
    if (::RegCreateKeyExW(
            HKEY_CURRENT_USER,
            subKey.c_str(),
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE,
            nullptr,
            &key,
            nullptr) != ERROR_SUCCESS) {
        return false;
    }

    const DWORD byteSize = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    const LONG res = ::RegSetValueExW(
        key,
        valueName.c_str(),
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(command.c_str()),
        byteSize);
    ::RegCloseKey(key);
    return res == ERROR_SUCCESS;
}

}  // namespace

MigrationResult MigrateLegacyProfile(
    const MigrationPaths& paths,
    bool launchAtStartup,
    bool elevated,
    const MigrationOps& ops) {
    MigrationResult result;
    const MigrationOps& operations = ops;
    const auto moveDirectory = operations.moveDirectory ? operations.moveDirectory : &MoveDirectory;
    const auto copyFile = operations.copyFile ? operations.copyFile : &CopyFileNew;

    if (!paths.picturesParentDir.empty()) {
        const std::wstring legacyDir = JoinPath(paths.picturesParentDir, kLegacyPicturesFolderName);
        const std::wstring currentDir = JoinPath(paths.picturesParentDir, PicturesFolderName());
        if (DirectoryExists(legacyDir)) {
            if (DirectoryExists(currentDir)) {
                // An existing capture folder wins; the legacy folder is left untouched.
                result.legacyPicturesLeftInPlace = true;
            } else if (moveDirectory(legacyDir, currentDir)) {
                result.picturesRenamed = true;
            } else {
                // A failed rename never removes or copies the source folder.
                result.legacyPicturesLeftInPlace = true;
            }
        }
    }

    if (!paths.localAppDataDir.empty()) {
        const std::wstring legacySettings =
            JoinPath(JoinPath(paths.localAppDataDir, kLegacyProfileFolderName), kSettingsFileName);
        const std::wstring currentProfileDir = JoinPath(paths.localAppDataDir, ProfileFolderName());
        const std::wstring currentSettings = JoinPath(currentProfileDir, kSettingsFileName);
        if (FileExists(legacySettings) && !FileExists(currentSettings)) {
            // Only settings.ini is carried over: the thumbnail cache rebuilds itself.
            if (EnsureDirectory(currentProfileDir) && copyFile(legacySettings, currentSettings)) {
                result.settingsCopied = true;
            }
        }
    }

    if (!paths.runSubKey.empty()) {
        result.legacyAutostartRemoved = RemoveRunValue(paths.runSubKey, kLegacyRunValueName);
    }
    if (paths.migrateScheduledTask && ScheduledTaskFileExists(kLegacyStartupTaskName)) {
        result.legacyAutostartRemoved =
            RemoveScheduledStartupTask(kLegacyStartupTaskName) || result.legacyAutostartRemoved;
    }

    // Autostart keeps working across the rename: the legacy entry above is gone, so the current
    // name is registered again when the migrated settings still ask for it.
    if (launchAtStartup && result.legacyAutostartRemoved && !paths.exePath.empty()) {
        if (elevated) {
            result.autostartRewritten = EnsureElevatedStartupTask(paths.exePath);
        } else if (!paths.runSubKey.empty()) {
            result.autostartRewritten =
                WriteRunValue(paths.runSubKey, AutostartRunValueName(), L"\"" + paths.exePath + L"\"");
        }
    }

    return result;
}

bool ShouldMigrateLegacyProfile() {
    // Portable installs are new by definition: nothing to carry over, and no registry work. A
    // package (Microsoft Store) never had a previous product name, and must not touch the Run key
    // or Task Scheduler.
    return !(IsStorageDirOverridden() || IsSettingsPathOverridden() || IsPortableMode() || IsPackagedApp());
}

MigrationResult MigrateLegacyProfileAtStartup() {
    if (!ShouldMigrateLegacyProfile()) {
        return {};
    }

    MigrationPaths paths;
    paths.picturesParentDir = KnownFolderPath(FOLDERID_Pictures);
    if (paths.picturesParentDir.empty()) {
        const std::wstring userProfile = EnvironmentPath(L"USERPROFILE");
        if (!userProfile.empty()) {
            paths.picturesParentDir = JoinPath(userProfile, L"Pictures");
        }
    }
    paths.localAppDataDir = KnownFolderPath(FOLDERID_LocalAppData);
    if (paths.localAppDataDir.empty()) {
        paths.localAppDataDir = EnvironmentPath(L"LOCALAPPDATA");
    }
    // Pass 1: captures folder and settings.ini only (no autostart work yet).
    paths.migrateScheduledTask = false;
    MigrationResult result = MigrateLegacyProfile(paths, false, false);

    // Pass 2: autostart, decided from settings read after the copy so a migrated settings.ini counts.
    const AppSettings settings = LoadSettings();
    MigrationPaths autostartPaths;
    autostartPaths.runSubKey = AutostartRunSubKey();
    autostartPaths.exePath = GetCurrentExecutablePath();
    autostartPaths.migrateScheduledTask = true;
    const MigrationResult autostart =
        MigrateLegacyProfile(autostartPaths, settings.launchAtStartup, settings.captureElevatedApps);
    result.legacyAutostartRemoved = autostart.legacyAutostartRemoved;
    result.autostartRewritten = autostart.autostartRewritten;
    return result;
}

}  // namespace pellic
