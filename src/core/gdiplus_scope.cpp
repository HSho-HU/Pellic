#include "core/gdiplus_scope.h"

#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>

#include <mutex>
#include <utility>

namespace pellic {

namespace {
std::mutex g_gdiplusMutex;
size_t g_gdiplusRefCount = 0;
ULONG_PTR g_gdiplusToken = 0;
}  // namespace

GdiplusScope::GdiplusScope() noexcept {
    std::lock_guard<std::mutex> lock(g_gdiplusMutex);
    if (g_gdiplusRefCount == 0) {
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&g_gdiplusToken, &input, nullptr) != Gdiplus::Ok) {
            g_gdiplusToken = 0;
            return;
        }
    }
    ++g_gdiplusRefCount;
    active_ = true;
}

GdiplusScope::~GdiplusScope() {
    Release();
}

GdiplusScope::GdiplusScope(GdiplusScope&& other) noexcept
    : active_(std::exchange(other.active_, false)) {}

GdiplusScope& GdiplusScope::operator=(GdiplusScope&& other) noexcept {
    if (this != &other) {
        Release();
        active_ = std::exchange(other.active_, false);
    }
    return *this;
}

void GdiplusScope::Release() noexcept {
    if (!active_) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_gdiplusMutex);
    active_ = false;
    if (g_gdiplusRefCount > 0) {
        --g_gdiplusRefCount;
        if (g_gdiplusRefCount == 0 && g_gdiplusToken != 0) {
            Gdiplus::GdiplusShutdown(g_gdiplusToken);
            g_gdiplusToken = 0;
        }
    }
}

size_t GdiplusScope::ActiveRefCount() noexcept {
    std::lock_guard<std::mutex> lock(g_gdiplusMutex);
    return g_gdiplusRefCount;
}

}  // namespace pellic
