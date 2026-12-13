#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "core/image_buffer.h"

namespace pellic {

// Small on-disk thumbnail cache: %LOCALAPPDATA%\Pellic\thumbs.
// Entries are keyed by source path + last-write time + file size + target size, so a modified
// capture automatically misses its old entry without any invalidation bookkeeping.
void SetThumbnailCacheDirOverrideForTest(const std::wstring& dir);
std::wstring GetThumbnailCacheDir();

std::wstring GetThumbnailCacheFilePath(
    const std::wstring& sourcePath,
    uint64_t modifiedTime,
    uint64_t fileSize,
    int maxWidth,
    int maxHeight);

// Returns an empty buffer on a cache miss or when the stored entry is corrupt.
ImageBuffer LoadCachedThumbnail(
    const std::wstring& sourcePath,
    uint64_t modifiedTime,
    uint64_t fileSize,
    int maxWidth,
    int maxHeight);

// Stores the thumbnail atomically (temp file + rename). Returns false on any I/O failure.
bool StoreCachedThumbnail(
    const std::wstring& sourcePath,
    uint64_t modifiedTime,
    uint64_t fileSize,
    const ImageBuffer& thumbnail,
    int maxWidth,
    int maxHeight);

// Drops every cached size for one capture; used when the capture is deleted from the gallery.
void RemoveCachedThumbnailsForSource(const std::wstring& sourcePath);

// Deletes the oldest entries above maxFiles. Throttled internally, so it is cheap to call
// when the background loader goes idle instead of on a UI hot path.
void PruneThumbnailCache(size_t maxFiles = 500);

}  // namespace pellic
