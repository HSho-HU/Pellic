#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pellic {

struct CaptureItem {
    std::wstring path;
    std::wstring fileName;
    uint64_t modifiedTime = 0;
    uint64_t fileSize = 0;
};

void SetStorageDirOverrideForTest(const std::wstring& dir);
// True while a storage-dir override is active, so per-profile state (thumbnail cache) can follow
// the override instead of the real profile.
bool IsStorageDirOverridden();
// Name of the capture folder inside Pictures (also used by the legacy-name migration).
const wchar_t* PicturesFolderName();
std::wstring GetPicturesPellicDir();
std::wstring GenerateNewCapturePath(const std::wstring& suffix = L"");
// Every supported image in the capture folder is listed, which keeps captures saved under the
// previous product name visible in the gallery after the migration.
std::vector<CaptureItem> ListCaptures();
bool MoveFilesToRecycleBin(const std::vector<std::wstring>& paths);
void OpenFolderInExplorer(const std::wstring& dir, const std::wstring& selectFile = L"");

}  // namespace pellic
