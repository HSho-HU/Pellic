#include "core/portable.h"

#include <windows.h>

#include <mutex>

#include "core/package_identity.h"
#include "core/settings.h"

namespace pellic {

namespace {

std::mutex g_portableMutex;
std::wstring g_exeDirOverride;
bool g_resolved = false;
std::wstring g_portableDataDir;

std::wstring ParentOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? std::wstring{} : path.substr(0, pos);
}

std::wstring Join(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) {
        return name;
    }
    if (dir.back() == L'\\' || dir.back() == L'/') {
        return dir + name;
    }
    return dir + L'\\' + name;
}

bool IsRegularFile(const std::wstring& path) {
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

}  // namespace

std::wstring PortableDataDirForExeDir(const std::wstring& exeDir) {
    if (exeDir.empty()) {
        return {};
    }
    if (!IsRegularFile(Join(exeDir, kPortableMarkerFileName))) {
        return {};
    }
    return Join(exeDir, kPortableDataFolderName);
}

std::wstring GetPortableDataDir() {
    std::lock_guard<std::mutex> lock(g_portableMutex);
    if (!g_resolved) {
        const std::wstring exeDir =
            g_exeDirOverride.empty() ? ParentOf(GetCurrentExecutablePath()) : g_exeDirOverride;
        // A package has a read-only install folder and its own per-user data, so a "portable"
        // marker is ignored there.
        g_portableDataDir = IsPackagedApp() ? std::wstring{} : PortableDataDirForExeDir(exeDir);
        g_resolved = true;
    }
    return g_portableDataDir;
}

bool IsPortableMode() {
    return !GetPortableDataDir().empty();
}

void SetPortableExeDirOverrideForTest(const std::wstring& exeDir) {
    std::lock_guard<std::mutex> lock(g_portableMutex);
    g_exeDirOverride = exeDir;
    g_resolved = false;
    g_portableDataDir.clear();
}

}  // namespace pellic
