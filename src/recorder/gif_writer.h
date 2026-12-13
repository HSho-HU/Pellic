#pragma once

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>

namespace pellic {

// Animated GIF through the WIC GIF encoder: every frame gets its own adaptive 256-colour
// palette and its own delay; the animation loops forever.
class GifWriter {
public:
    GifWriter();
    ~GifWriter();

    GifWriter(const GifWriter&) = delete;
    GifWriter& operator=(const GifWriter&) = delete;

    bool Open(const std::wstring& path, int width, int height);
    // `bgra` is top-down 32bpp (alpha ignored); delay in 1/100 s (at least 2).
    bool AddFrame(const uint8_t* bgra, int stride, int delayCentiseconds);
    bool Close();

    const std::wstring& LastError() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pellic
