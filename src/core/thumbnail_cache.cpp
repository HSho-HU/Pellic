#include "core/thumbnail_cache.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <mutex>
#include <vector>

#include "core/portable.h"
#include "core/settings.h"
#include "core/storage.h"

namespace pellic {

namespace {

constexpr char kMagic[4] = {'P', 'L', 'C', '1'};
constexpr size_t kMaxCachedEdge = 4096;
constexpr ULONGLONG kPruneIntervalMs = 60u * 1000u;

struct CacheFileHeader {
    char magic[4];
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t pixelBytes;
};

std::mutex g_dirOverrideMutex;
std::wstring g_dirOverride;

std::atomic<ULONGLONG> g_lastPruneTick{0};
std::atomic<uint32_t> g_tempCounter{0};

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) {
        return name;
    }
    if (dir.back() == L'\\' || dir.back() == L'/') {
        return dir + name;
    }
    return dir + L'\\' + name;
}

void EnsureDirectory(const std::wstring& dir) {
    if (dir.empty()) {
        return;
    }
    const DWORD attrs = ::GetFileAttributesW(dir.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return;
    }
    ::SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
}

constexpr uint64_t kFnvOffset = 1469598103934665603ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;

uint64_t HashFoldCase(uint64_t hash, const std::wstring& text) {
    for (const wchar_t ch : text) {
        const uint64_t folded = static_cast<uint64_t>(static_cast<uint16_t>(::towlower(ch)));
        hash = (hash ^ folded) * kFnvPrime;
    }
    return hash;
}

uint64_t HashValue(uint64_t hash, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        hash = (hash ^ ((value >> (i * 8)) & 0xFFull)) * kFnvPrime;
    }
    return hash;
}

uint64_t SourcePathHash(const std::wstring& sourcePath) {
    return HashFoldCase(kFnvOffset, sourcePath);
}

uint64_t EntryKeyHash(
    const std::wstring& sourcePath,
    uint64_t modifiedTime,
    uint64_t fileSize,
    int maxWidth,
    int maxHeight) {
    uint64_t hash = SourcePathHash(sourcePath);
    hash = HashValue(hash, modifiedTime);
    hash = HashValue(hash, fileSize);
    hash = HashValue(hash, static_cast<uint64_t>(static_cast<uint32_t>(maxWidth)));
    hash = HashValue(hash, static_cast<uint64_t>(static_cast<uint32_t>(maxHeight)));
    return hash;
}

std::wstring Hex16(uint64_t value) {
    wchar_t buf[32]{};
    ::swprintf(buf, std::size(buf), L"%016llx", static_cast<unsigned long long>(value));
    return buf;
}

std::wstring EntryFileName(uint64_t sourceHash, uint64_t keyHash) {
    return Hex16(sourceHash) + L"-" + Hex16(keyHash) + L".bin";
}

bool EndsWithInsensitive(const std::wstring& text, const wchar_t* suffix) {
    const size_t suffixLen = ::wcslen(suffix);
    if (text.size() < suffixLen) {
        return false;
    }
    return ::_wcsicmp(text.c_str() + (text.size() - suffixLen), suffix) == 0;
}

struct CacheFileEntry {
    std::wstring path;
    uint64_t writeTime = 0;
};

std::vector<CacheFileEntry> EnumerateCacheFiles(const std::wstring& dir, const std::wstring& pattern) {
    std::vector<CacheFileEntry> files;
    if (dir.empty()) {
        return files;
    }

    const std::wstring search = JoinPath(dir, pattern);
    WIN32_FIND_DATAW ffd{};
    HANDLE find = ::FindFirstFileW(search.c_str(), &ffd);
    if (find == INVALID_HANDLE_VALUE) {
        return files;
    }
    do {
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        CacheFileEntry entry;
        entry.path = JoinPath(dir, ffd.cFileName);
        entry.writeTime =
            (static_cast<uint64_t>(ffd.ftLastWriteTime.dwHighDateTime) << 32) |
            static_cast<uint64_t>(ffd.ftLastWriteTime.dwLowDateTime);
        files.push_back(std::move(entry));
    } while (::FindNextFileW(find, &ffd));
    ::FindClose(find);
    return files;
}

}  // namespace

void SetThumbnailCacheDirOverrideForTest(const std::wstring& dir) {
    std::lock_guard<std::mutex> lock(g_dirOverrideMutex);
    g_dirOverride = dir;
}

std::wstring GetThumbnailCacheDir() {
    {
        std::lock_guard<std::mutex> lock(g_dirOverrideMutex);
        if (!g_dirOverride.empty()) {
            EnsureDirectory(g_dirOverride);
            return g_dirOverride;
        }
    }

    // Follow an active storage-dir override so tests and --storage-dir runs never write cache
    // entries into the real user profile.
    if (IsStorageDirOverridden()) {
        const std::wstring dir = JoinPath(GetPicturesPellicDir(), L"thumbs");
        EnsureDirectory(dir);
        return dir;
    }

    const std::wstring portableDir = GetPortableDataDir();
    if (!portableDir.empty()) {
        const std::wstring dir = JoinPath(portableDir, L"thumbs");
        EnsureDirectory(dir);
        return dir;
    }

    PWSTR localAppData = nullptr;
    const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData);
    std::wstring baseDir;
    if (SUCCEEDED(hr) && localAppData != nullptr) {
        baseDir = localAppData;
    }
    if (localAppData != nullptr) {
        ::CoTaskMemFree(localAppData);
    }

    if (baseDir.empty()) {
        wchar_t envBuf[MAX_PATH * 2]{};
        const DWORD len = ::GetEnvironmentVariableW(
            L"LOCALAPPDATA",
            envBuf,
            static_cast<DWORD>(std::size(envBuf)));
        if (len > 0 && len < std::size(envBuf)) {
            baseDir = envBuf;
        }
    }
    if (baseDir.empty()) {
        return {};
    }

    const std::wstring dir = JoinPath(JoinPath(baseDir, ProfileFolderName()), L"thumbs");
    EnsureDirectory(dir);
    return dir;
}

std::wstring GetThumbnailCacheFilePath(
    const std::wstring& sourcePath,
    uint64_t modifiedTime,
    uint64_t fileSize,
    int maxWidth,
    int maxHeight) {
    if (sourcePath.empty()) {
        return {};
    }
    const std::wstring dir = GetThumbnailCacheDir();
    if (dir.empty()) {
        return {};
    }
    return JoinPath(
        dir,
        EntryFileName(
            SourcePathHash(sourcePath),
            EntryKeyHash(sourcePath, modifiedTime, fileSize, maxWidth, maxHeight)));
}

ImageBuffer LoadCachedThumbnail(
    const std::wstring& sourcePath,
    uint64_t modifiedTime,
    uint64_t fileSize,
    int maxWidth,
    int maxHeight) {
    const std::wstring path =
        GetThumbnailCacheFilePath(sourcePath, modifiedTime, fileSize, maxWidth, maxHeight);
    if (path.empty()) {
        return {};
    }

    HANDLE file = ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }

    LARGE_INTEGER size{};
    CacheFileHeader header{};
    std::vector<uint8_t> pixels;
    bool ok = false;

    if (::GetFileSizeEx(file, &size) &&
        size.QuadPart >= static_cast<LONGLONG>(sizeof(CacheFileHeader)) &&
        size.QuadPart <= static_cast<LONGLONG>(64LL * 1024LL * 1024LL)) {
        DWORD read = 0;
        if (::ReadFile(file, &header, static_cast<DWORD>(sizeof(header)), &read, nullptr) &&
            read == sizeof(header) &&
            std::memcmp(header.magic, kMagic, sizeof(kMagic)) == 0) {
            const uint64_t expectedPixels =
                static_cast<uint64_t>(header.stride) * static_cast<uint64_t>(header.height);
            if (header.width > 0 && header.height > 0 &&
                header.width <= kMaxCachedEdge && header.height <= kMaxCachedEdge &&
                header.stride >= header.width * 4u &&
                header.pixelBytes == expectedPixels &&
                static_cast<uint64_t>(size.QuadPart) == sizeof(header) + expectedPixels) {
                pixels.resize(header.pixelBytes);
                read = 0;
                if (::ReadFile(file, pixels.data(), header.pixelBytes, &read, nullptr) &&
                    read == header.pixelBytes) {
                    ok = true;
                }
            }
        }
    }

    ::CloseHandle(file);
    if (!ok) {
        return {};
    }

    ImageBuffer out = ImageBuffer::Create(static_cast<int>(header.width), static_cast<int>(header.height));
    if (out.Empty()) {
        return {};
    }

    const size_t rowBytes = static_cast<size_t>(header.width) * 4u;
    for (uint32_t y = 0; y < header.height; ++y) {
        std::memcpy(
            out.Pixels() + static_cast<size_t>(y) * static_cast<size_t>(out.Stride()),
            pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(header.stride),
            rowBytes);
    }
    return out;
}

bool StoreCachedThumbnail(
    const std::wstring& sourcePath,
    uint64_t modifiedTime,
    uint64_t fileSize,
    const ImageBuffer& thumbnail,
    int maxWidth,
    int maxHeight) {
    if (thumbnail.Empty()) {
        return false;
    }
    const std::wstring path =
        GetThumbnailCacheFilePath(sourcePath, modifiedTime, fileSize, maxWidth, maxHeight);
    if (path.empty()) {
        return false;
    }

    CacheFileHeader header{};
    std::memcpy(header.magic, kMagic, sizeof(kMagic));
    header.width = static_cast<uint32_t>(thumbnail.Width());
    header.height = static_cast<uint32_t>(thumbnail.Height());
    header.stride = static_cast<uint32_t>(thumbnail.Stride());
    header.pixelBytes = header.stride * header.height;

    const std::wstring tmpPath =
        path + L".tmp" + std::to_wstring(::GetCurrentProcessId()) + L"_" +
        std::to_wstring(g_tempCounter.fetch_add(1));

    HANDLE file = ::CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD written = 0;
    const bool wrote =
        ::WriteFile(file, &header, static_cast<DWORD>(sizeof(header)), &written, nullptr) &&
        written == static_cast<DWORD>(sizeof(header)) &&
        ::WriteFile(file, thumbnail.Pixels(), header.pixelBytes, &written, nullptr) &&
        written == header.pixelBytes;
    ::CloseHandle(file);

    if (!wrote) {
        ::DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (!::MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

void RemoveCachedThumbnailsForSource(const std::wstring& sourcePath) {
    if (sourcePath.empty()) {
        return;
    }
    const std::wstring dir = GetThumbnailCacheDir();
    if (dir.empty()) {
        return;
    }

    const std::wstring prefix = Hex16(SourcePathHash(sourcePath)) + L"-";
    const std::vector<CacheFileEntry> entries = EnumerateCacheFiles(dir, prefix + L"*.bin");
    for (const auto& entry : entries) {
        ::DeleteFileW(entry.path.c_str());
    }
}

void PruneThumbnailCache(size_t maxFiles) {
    const ULONGLONG now = ::GetTickCount64();
    const ULONGLONG last = g_lastPruneTick.load(std::memory_order_relaxed);
    if (last != 0 && now - last < kPruneIntervalMs) {
        return;
    }
    g_lastPruneTick.store(now, std::memory_order_relaxed);

    const std::wstring dir = GetThumbnailCacheDir();
    if (dir.empty()) {
        return;
    }

    std::vector<CacheFileEntry> entries = EnumerateCacheFiles(dir, L"*.bin");
    // Leftover temp files from a writer that was killed mid-store.
    const std::vector<CacheFileEntry> staleTemps = EnumerateCacheFiles(dir, L"*.bin.tmp*");
    for (const auto& entry : staleTemps) {
        ::DeleteFileW(entry.path.c_str());
    }

    if (entries.size() <= maxFiles) {
        return;
    }

    std::sort(entries.begin(), entries.end(), [](const CacheFileEntry& a, const CacheFileEntry& b) {
        return a.writeTime < b.writeTime;
    });

    size_t excess = entries.size() - maxFiles;
    for (const auto& entry : entries) {
        if (excess == 0) {
            break;
        }
        if (::DeleteFileW(entry.path.c_str())) {
            --excess;
        }
    }
}

}  // namespace pellic
