#pragma once

#include <windows.h>

#include <memory>

#include "core/image_buffer.h"

namespace pellic {

// Keeps an up-to-date copy of a screen region (virtual-screen pixels, 32bpp top-down BGRA).
// DXGI Desktop Duplication is used per output (a region spanning monitors is composed from
// each output's part); when duplication is unavailable, fails (UAC desktop, rotated output,
// HDR, too many duplicating apps) or is lost, GDI BitBlt takes over until duplication can be
// re-created. The mouse cursor is not part of the pixels (see DrawCursor).
class RegionCapturer {
public:
    RegionCapturer();
    ~RegionCapturer();

    RegionCapturer(const RegionCapturer&) = delete;
    RegionCapturer& operator=(const RegionCapturer&) = delete;

    // `allowDuplication` false forces the GDI path (used by tests and as a manual fallback).
    bool Open(const RECT& region, bool allowDuplication = true);
    void Close();

    // Refreshes the pixels. Returns false only when no capture method produced anything.
    bool Update();

    const ImageBuffer& Frame() const noexcept;
    // Copies the current picture into `dst` (scaled with HALFTONE when the size differs).
    void Blit(HDC dst, int dstX, int dstY, int dstWidth, int dstHeight) const;
    const RECT& Region() const noexcept;
    // True while at least one output is being duplicated.
    bool UsingDuplication() const noexcept;
    // Number of times duplication had to be re-created (access lost, mode change).
    int DuplicationResets() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Draws the current mouse cursor onto `dc`, which holds the region scaled by `scale`
// (output pixels per source pixel). `regionOrigin` is the region's top-left in screen pixels.
void DrawCursor(HDC dc, POINT regionOrigin, double scale);

}  // namespace pellic
