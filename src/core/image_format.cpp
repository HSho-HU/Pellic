#include "core/image_format.h"

#include <cwchar>

namespace pellic {

namespace {

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

}  // namespace

const char* ImageFormatIniValue(ImageFormat format) noexcept {
    return format == ImageFormat::Png ? "png" : "jpeg";
}

bool ParseImageFormat(std::string_view text, ImageFormat& out) noexcept {
    if (EqualsIgnoreCaseAscii(text, "png")) {
        out = ImageFormat::Png;
        return true;
    }
    if (EqualsIgnoreCaseAscii(text, "jpeg") || EqualsIgnoreCaseAscii(text, "jpg")) {
        out = ImageFormat::Jpeg;
        return true;
    }
    return false;
}

const wchar_t* ImageFormatExtension(ImageFormat format) noexcept {
    return format == ImageFormat::Png ? L".png" : L".jpg";
}

ImageFormat ImageFormatForPath(const std::wstring& path) noexcept {
    const wchar_t* dot = ::wcsrchr(path.c_str(), L'.');
    if (dot != nullptr && ::_wcsicmp(dot, L".png") == 0) {
        return ImageFormat::Png;
    }
    return ImageFormat::Jpeg;
}

}  // namespace pellic
