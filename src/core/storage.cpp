#include "core/storage.h"

#include <windows.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <mutex>

namespace pellic {

namespace {

std::mutex g_storageOverrideMutex;
std::wstring g_storageDirOverride;

bool EnsureDirectoryRecursive(const std::wstring& dir) {
    if (dir.empty()) {
        return false;
    }
    // SHCreateDirectoryExW requires an absolute path or normal path; convert if relative.
    wchar_t fullPath[MAX_PATH * 4]{};
    const DWORD len = ::GetFullPathNameW(dir.c_str(), static_cast<DWORD>(std::size(fullPath)), fullPath, nullptr);
    const wchar_t* target = (len > 0 && len < std::size(fullPath)) ? fullPath : dir.c_str();
    const int res = ::SHCreateDirectoryExW(nullptr, target, nullptr);
    return res == ERROR_SUCCESS || res == ERROR_ALREADY_EXISTS || res == ERROR_FILE_EXISTS;
}

bool HasSupportedImageExtension(const wchar_t* fileName) {
    if (!fileName) {
        return false;
    }
    const wchar_t* dot = ::wcsrchr(fileName, L'.');
    if (!dot) {
        return false;
    }
    return ::_wcsicmp(dot, L".jpg") == 0 ||
           ::_wcsicmp(dot, L".jpeg") == 0 ||
           ::_wcsicmp(dot, L".png") == 0;
}

bool HasSupportedVideoExtension(const wchar_t* fileName) {
    if (!fileName) {
        return false;
    }
    const wchar_t* dot = ::wcsrchr(fileName, L'.');
    if (!dot) {
        return false;
    }
    return ::_wcsicmp(dot, L".mp4") == 0 || ::_wcsicmp(dot, L".gif") == 0;
}

bool FileExists(const std::wstring& path) {
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) {
        return name;
    }
    if (dir.back() == L'\\' || dir.back() == L'/') {
        return dir + name;
    }
    return dir + L'\\' + name;
}

}  // namespace

void SetStorageDirOverrideForTest(const std::wstring& dir) {
    std::lock_guard<std::mutex> lock(g_storageOverrideMutex);
    g_storageDirOverride = dir;
}

bool IsStorageDirOverridden() {
    std::lock_guard<std::mutex> lock(g_storageOverrideMutex);
    return !g_storageDirOverride.empty();
}

const wchar_t* PicturesFolderName() {
    return L"Pellic";
}

std::wstring GetPicturesPellicDir() {
    {
        std::lock_guard<std::mutex> lock(g_storageOverrideMutex);
        if (!g_storageDirOverride.empty()) {
            EnsureDirectoryRecursive(g_storageDirOverride);
            return g_storageDirOverride;
        }
    }

    PWSTR picturesPath = nullptr;
    const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_Pictures, KF_FLAG_CREATE, nullptr, &picturesPath);
    std::wstring baseDir;
    if (SUCCEEDED(hr) && picturesPath != nullptr) {
        baseDir = picturesPath;
    }
    if (picturesPath != nullptr) {
        ::CoTaskMemFree(picturesPath);
    }

    if (baseDir.empty()) {
        wchar_t userProfile[MAX_PATH]{};
        if (::GetEnvironmentVariableW(L"USERPROFILE", userProfile, static_cast<DWORD>(std::size(userProfile))) > 0) {
            baseDir = JoinPath(userProfile, L"Pictures");
        }
    }

    std::wstring pellicDir = JoinPath(baseDir, PicturesFolderName());
    EnsureDirectoryRecursive(pellicDir);
    return pellicDir;
}

std::wstring GetVideosPellicDir() {
    {
        std::lock_guard<std::mutex> lock(g_storageOverrideMutex);
        if (!g_storageDirOverride.empty()) {
            EnsureDirectoryRecursive(g_storageDirOverride);
            return g_storageDirOverride;
        }
    }

    PWSTR videosPath = nullptr;
    const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_Videos, KF_FLAG_CREATE, nullptr, &videosPath);
    std::wstring baseDir;
    if (SUCCEEDED(hr) && videosPath != nullptr) {
        baseDir = videosPath;
    }
    if (videosPath != nullptr) {
        ::CoTaskMemFree(videosPath);
    }

    if (baseDir.empty()) {
        wchar_t userProfile[MAX_PATH]{};
        if (::GetEnvironmentVariableW(L"USERPROFILE", userProfile, static_cast<DWORD>(std::size(userProfile))) > 0) {
            baseDir = JoinPath(userProfile, L"Videos");
        }
    }

    std::wstring pellicDir = JoinPath(baseDir, PicturesFolderName());
    EnsureDirectoryRecursive(pellicDir);
    return pellicDir;
}

bool IsVideoPath(const std::wstring& path) {
    return HasSupportedVideoExtension(path.c_str());
}

std::wstring GenerateNewVideoPath(const std::wstring& extension) {
    const std::wstring dir = GetVideosPellicDir();

    SYSTEMTIME st{};
    ::GetLocalTime(&st);

    wchar_t timestamp[32]{};
    std::swprintf(
        timestamp,
        std::size(timestamp),
        L"Pellic_%04u%02u%02u_%02u%02u%02u",
        static_cast<unsigned>(st.wYear),
        static_cast<unsigned>(st.wMonth),
        static_cast<unsigned>(st.wDay),
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond));

    const std::wstring stem = timestamp;
    std::wstring candidate = JoinPath(dir, stem + extension);
    for (int i = 1; FileExists(candidate) && i <= 999; ++i) {
        wchar_t seq[16]{};
        std::swprintf(seq, std::size(seq), L"_%02d", i);
        candidate = JoinPath(dir, stem + seq + extension);
    }
    return candidate;
}

std::wstring GenerateNewCapturePath(const std::wstring& suffix, ImageFormat format) {
    const std::wstring dir = GetPicturesPellicDir();

    SYSTEMTIME st{};
    ::GetLocalTime(&st);

    wchar_t timestamp[32]{};
    std::swprintf(
        timestamp,
        std::size(timestamp),
        L"Pellic_%04u%02u%02u_%02u%02u%02u",
        static_cast<unsigned>(st.wYear),
        static_cast<unsigned>(st.wMonth),
        static_cast<unsigned>(st.wDay),
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond));

    const std::wstring stem = std::wstring(timestamp) + suffix;
    const wchar_t* extension = ImageFormatExtension(format);
    std::wstring candidate = JoinPath(dir, stem + extension);
    if (!FileExists(candidate)) {
        return candidate;
    }

    for (int i = 1; i <= 999; ++i) {
        wchar_t seq[16]{};
        std::swprintf(seq, std::size(seq), L"_%02d", i);
        candidate = JoinPath(dir, stem + seq + extension);
        if (!FileExists(candidate)) {
            return candidate;
        }
    }

    return candidate;
}

namespace {

// Appends the supported files of one folder. Videos are only taken from the videos folder and
// images from the pictures folder, except when both are the same (storage override).
void AppendFolderItems(const std::wstring& dir, bool includeImages, bool includeVideos, std::vector<CaptureItem>& items) {
    if (dir.empty()) {
        return;
    }

    const std::wstring pattern = JoinPath(dir, L"*");
    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = ::FindFirstFileW(pattern.c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return;
    }

    do {
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        const bool isImage = includeImages && HasSupportedImageExtension(ffd.cFileName);
        const bool isVideo = includeVideos && HasSupportedVideoExtension(ffd.cFileName);
        if (!isImage && !isVideo) {
            continue;
        }

        CaptureItem item;
        item.fileName = ffd.cFileName;
        item.path = JoinPath(dir, item.fileName);
        item.isVideo = isVideo;
        item.edited = isImage && IsEditedCaptureName(item.fileName);
        item.modifiedTime =
            (static_cast<uint64_t>(ffd.ftLastWriteTime.dwHighDateTime) << 32) |
            static_cast<uint64_t>(ffd.ftLastWriteTime.dwLowDateTime);
        item.fileSize =
            (static_cast<uint64_t>(ffd.nFileSizeHigh) << 32) |
            static_cast<uint64_t>(ffd.nFileSizeLow);
        items.push_back(std::move(item));
    } while (::FindNextFileW(hFind, &ffd));

    ::FindClose(hFind);
}

}  // namespace

bool IsEditedCaptureName(const std::wstring& fileName) {
    std::wstring stem = fileName;
    const size_t slash = stem.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        stem = stem.substr(slash + 1);
    }
    const size_t dot = stem.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) {
        stem.resize(dot);
    }
    for (auto& ch : stem) {
        ch = static_cast<wchar_t>(::towlower(ch));
    }
    return stem.find(L"edit") != std::wstring::npos;
}

std::wstring EditedOverwritePath(const std::wstring& path) {
    if (path.empty() || IsEditedCaptureName(path)) {
        return path;
    }
    const size_t slash = path.find_last_of(L"\\/");
    const size_t nameStart = (slash == std::wstring::npos) ? 0 : slash + 1;
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || dot <= nameStart) {
        dot = path.size();
    }
    const std::wstring base = path.substr(0, dot) + L"_edit";
    const std::wstring extension = path.substr(dot);
    std::wstring candidate = base + extension;
    for (int i = 1; FileExists(candidate) && i <= 999; ++i) {
        wchar_t seq[16]{};
        std::swprintf(seq, std::size(seq), L"_%02d", i);
        candidate = base + seq + extension;
    }
    return candidate;
}

std::vector<CaptureItem> ListCaptures() {
    std::vector<CaptureItem> items;
    const std::wstring pictures = GetPicturesPellicDir();
    const std::wstring videos = GetVideosPellicDir();
    if (pictures.empty() && videos.empty()) {
        return items;
    }

    if (::_wcsicmp(pictures.c_str(), videos.c_str()) == 0) {
        AppendFolderItems(pictures, true, true, items);
    } else {
        AppendFolderItems(pictures, true, false, items);
        AppendFolderItems(videos, false, true, items);
    }

    std::sort(items.begin(), items.end(), [](const CaptureItem& a, const CaptureItem& b) {
        if (a.modifiedTime != b.modifiedTime) {
            return a.modifiedTime > b.modifiedTime;
        }
        return ::_wcsicmp(a.fileName.c_str(), b.fileName.c_str()) > 0;
    });

    return items;
}

bool MoveFilesToRecycleBin(const std::vector<std::wstring>& paths) {
    if (paths.empty()) {
        return true;
    }

    std::wstring doubleNull;
    for (const auto& p : paths) {
        if (!p.empty()) {
            doubleNull.append(p);
            doubleNull.push_back(L'\0');
        }
    }
    if (doubleNull.empty()) {
        return true;
    }
    doubleNull.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = doubleNull.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;

    const int res = ::SHFileOperationW(&op);
    return res == 0 && !op.fAnyOperationsAborted;
}

void OpenFolderInExplorer(const std::wstring& dir, const std::wstring& selectFile) {
    if (!selectFile.empty()) {
        const std::wstring params = L"/select,\"" + selectFile + L"\"";
        ::ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
        return;
    }
    if (!dir.empty()) {
        ::ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

}  // namespace pellic
