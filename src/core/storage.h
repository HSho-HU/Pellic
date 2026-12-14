#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/image_format.h"

namespace pellic {

struct CaptureItem {
    std::wstring path;
    std::wstring fileName;
    uint64_t modifiedTime = 0;
    uint64_t fileSize = 0;
    bool isVideo = false;  // .mp4 / .gif recordings from Videos\Pellic
    bool edited = false;   // image whose name contains "edit" (saved by the editor)
};

void SetStorageDirOverrideForTest(const std::wstring& dir);
// True while a storage-dir override is active, so per-profile state (thumbnail cache) can follow
// the override instead of the real profile.
bool IsStorageDirOverridden();
// Name of the capture folder inside Pictures (also used by the legacy-name migration).
const wchar_t* PicturesFolderName();
std::wstring GetPicturesPellicDir();
// Recordings go to Videos\Pellic; an active storage-dir override keeps them in the override
// directory (next to the captures) so tests never touch the real Videos folder.
std::wstring GetVideosPellicDir();
// Pellic_YYYYMMDD_HHMMSS<ext> in the videos folder, collision-safe (`_01`, `_02`, ...).
std::wstring GenerateNewVideoPath(const std::wstring& extension);
bool IsVideoPath(const std::wstring& path);
// Pellic_YYYYMMDD_HHMMSS<suffix><ext> in the pictures folder, collision-safe (`_01`, `_02`, ...).
// The extension follows `format` (.jpg for Jpeg, .png for Png) so the saved data always matches it.
std::wstring GenerateNewCapturePath(const std::wstring& suffix = L"", ImageFormat format = ImageFormat::Jpeg);
// Every supported image in the capture folder plus every recording (.mp4, .gif) in the videos
// folder is listed, newest first. Listing every image keeps captures saved under the previous
// product name visible in the gallery after the migration.
std::vector<CaptureItem> ListCaptures();
// An image saved by the editor: its file name (without extension) contains "edit", any case.
bool IsEditedCaptureName(const std::wstring& fileName);
// Where an overwrite save writes: the same path when the name already marks an edit, otherwise
// the same folder and extension with "_edit" appended to the name (collision-safe `_01`, ...).
std::wstring EditedOverwritePath(const std::wstring& path);
bool MoveFilesToRecycleBin(const std::vector<std::wstring>& paths);
void OpenFolderInExplorer(const std::wstring& dir, const std::wstring& selectFile = L"");

}  // namespace pellic
