#pragma once

#include <string>
#include <string_view>

namespace pellic {

// Still-image file format for new captures (settings.ini `image_format`).
enum class ImageFormat {
    Jpeg,
    Png,
};

const char* ImageFormatIniValue(ImageFormat format) noexcept;
bool ParseImageFormat(std::string_view text, ImageFormat& out) noexcept;
// File extension (with dot) for a format: L".jpg" or L".png".
const wchar_t* ImageFormatExtension(ImageFormat format) noexcept;
// Format implied by a file path's extension: .png is Png, everything else (including
// .jpg/.jpeg) is Jpeg, so an existing file is never rewritten with mismatched data.
ImageFormat ImageFormatForPath(const std::wstring& path) noexcept;

}  // namespace pellic
