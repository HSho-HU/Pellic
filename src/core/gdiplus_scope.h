#pragma once

#include <cstddef>

namespace pellic {

class GdiplusScope {
public:
    GdiplusScope() noexcept;
    ~GdiplusScope();

    GdiplusScope(const GdiplusScope&) = delete;
    GdiplusScope& operator=(const GdiplusScope&) = delete;

    GdiplusScope(GdiplusScope&& other) noexcept;
    GdiplusScope& operator=(GdiplusScope&& other) noexcept;

    bool IsActive() const noexcept { return active_; }
    static size_t ActiveRefCount() noexcept;

private:
    void Release() noexcept;
    bool active_ = false;
};

}  // namespace pellic
