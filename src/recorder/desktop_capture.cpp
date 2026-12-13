#include "recorder/desktop_capture.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace pellic {

namespace {

using Microsoft::WRL::ComPtr;

constexpr ULONGLONG kRetryDuplicationMs = 400;

struct OutputDup {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> dup;
    ComPtr<ID3D11Texture2D> staging;
    RECT desktopRect{};   // the output in virtual-screen coordinates
    RECT overlap{};       // overlap with the region, virtual-screen coordinates
};

}  // namespace

struct RegionCapturer::Impl {
    RECT region{};
    ImageBuffer composite;
    UniqueHDC memDc;
    HGDIOBJ oldBitmap = nullptr;
    bool allowDuplication = true;
    std::vector<OutputDup> outputs;
    ULONGLONG nextDuplicationAttempt = 0;
    int resets = 0;
    bool everDuplicated = false;

    ~Impl() {
        ReleaseOutputs();
        if (memDc) {
            if (oldBitmap) {
                ::SelectObject(memDc.get(), oldBitmap);
            }
            memDc.reset();
        }
    }

    void ReleaseOutputs() {
        outputs.clear();
    }

    int Width() const noexcept { return static_cast<int>(region.right - region.left); }
    int Height() const noexcept { return static_cast<int>(region.bottom - region.top); }

    void BitBltRegion() {
        HDC screen = ::GetDC(nullptr);
        if (!screen) {
            return;
        }
        ::BitBlt(memDc.get(), 0, 0, Width(), Height(), screen, region.left, region.top, SRCCOPY | CAPTUREBLT);
        ::ReleaseDC(nullptr, screen);
    }

    bool CreateDuplication() {
        ReleaseOutputs();

        ComPtr<IDXGIFactory1> factory;
        if (FAILED(::CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
            return false;
        }

        for (UINT a = 0;; ++a) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;

            for (UINT o = 0;; ++o) {
                ComPtr<IDXGIOutput> output;
                if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) {
                    break;
                }
                DXGI_OUTPUT_DESC desc{};
                if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) {
                    continue;
                }
                RECT overlap{};
                if (!::IntersectRect(&overlap, &desc.DesktopCoordinates, &region)) {
                    continue;
                }
                if (desc.Rotation != DXGI_MODE_ROTATION_IDENTITY && desc.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED) {
                    return false;  // rotated output: let GDI compose the whole region
                }

                if (!device) {
                    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
                    D3D_FEATURE_LEVEL got{};
                    if (FAILED(::D3D11CreateDevice(
                            adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                            levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device, &got, &context))) {
                        return false;
                    }
                }

                ComPtr<IDXGIOutput1> output1;
                if (FAILED(output.As(&output1))) {
                    return false;
                }
                OutputDup od;
                od.device = device;
                od.context = context;
                od.desktopRect = desc.DesktopCoordinates;
                od.overlap = overlap;
                if (FAILED(output1->DuplicateOutput(device.Get(), &od.dup))) {
                    return false;
                }
                DXGI_OUTDUPL_DESC dd{};
                od.dup->GetDesc(&dd);
                if (dd.ModeDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
                    return false;  // HDR / wide-gamut surface formats are left to GDI
                }

                D3D11_TEXTURE2D_DESC td{};
                td.Width = static_cast<UINT>(overlap.right - overlap.left);
                td.Height = static_cast<UINT>(overlap.bottom - overlap.top);
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_STAGING;
                td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(device->CreateTexture2D(&td, nullptr, &od.staging))) {
                    return false;
                }
                outputs.push_back(std::move(od));
            }
        }
        return !outputs.empty();
    }

    // Copies new desktop content of every output into the composite. Returns false when a
    // duplication was lost (the caller falls back to GDI and retries later).
    bool UpdateFromDuplication() {
        for (OutputDup& od : outputs) {
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> resource;
            const HRESULT hr = od.dup->AcquireNextFrame(0, &info, &resource);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                continue;
            }
            if (FAILED(hr)) {
                return false;  // ACCESS_LOST (mode change, secure desktop, ...) or a driver error
            }

            if (info.LastPresentTime.QuadPart != 0 && resource) {
                ComPtr<ID3D11Texture2D> texture;
                if (SUCCEEDED(resource.As(&texture))) {
                    D3D11_BOX box{};
                    box.left = static_cast<UINT>(od.overlap.left - od.desktopRect.left);
                    box.top = static_cast<UINT>(od.overlap.top - od.desktopRect.top);
                    box.right = static_cast<UINT>(od.overlap.right - od.desktopRect.left);
                    box.bottom = static_cast<UINT>(od.overlap.bottom - od.desktopRect.top);
                    box.front = 0;
                    box.back = 1;
                    od.context->CopySubresourceRegion(od.staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);

                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (SUCCEEDED(od.context->Map(od.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                        const int w = static_cast<int>(od.overlap.right - od.overlap.left);
                        const int h = static_cast<int>(od.overlap.bottom - od.overlap.top);
                        const int dstX = static_cast<int>(od.overlap.left - region.left);
                        const int dstY = static_cast<int>(od.overlap.top - region.top);
                        for (int y = 0; y < h; ++y) {
                            uint8_t* dst = composite.Pixels() +
                                static_cast<size_t>(dstY + y) * static_cast<size_t>(composite.Stride()) +
                                static_cast<size_t>(dstX) * 4;
                            const uint8_t* src = static_cast<const uint8_t*>(mapped.pData) +
                                static_cast<size_t>(y) * mapped.RowPitch;
                            std::memcpy(dst, src, static_cast<size_t>(w) * 4);
                        }
                        od.context->Unmap(od.staging.Get(), 0);
                    }
                }
            }
            od.dup->ReleaseFrame();
        }
        return true;
    }
};

RegionCapturer::RegionCapturer() : impl_(std::make_unique<Impl>()) {}
RegionCapturer::~RegionCapturer() = default;

bool RegionCapturer::Open(const RECT& region, bool allowDuplication) {
    Close();
    const int w = static_cast<int>(region.right - region.left);
    const int h = static_cast<int>(region.bottom - region.top);
    if (w <= 0 || h <= 0) {
        return false;
    }

    impl_->region = region;
    impl_->allowDuplication = allowDuplication;
    impl_->composite = ImageBuffer::Create(w, h);
    if (impl_->composite.Empty()) {
        return false;
    }

    HDC screen = ::GetDC(nullptr);
    impl_->memDc.reset(::CreateCompatibleDC(screen));
    ::ReleaseDC(nullptr, screen);
    if (!impl_->memDc) {
        return false;
    }
    impl_->oldBitmap = ::SelectObject(impl_->memDc.get(), impl_->composite.Bitmap());

    // The first picture always comes from GDI, so no part of the region starts out black.
    impl_->BitBltRegion();
    if (allowDuplication && impl_->CreateDuplication()) {
        impl_->everDuplicated = true;
    } else {
        impl_->ReleaseOutputs();
        impl_->nextDuplicationAttempt = ::GetTickCount64() + kRetryDuplicationMs;
    }
    return true;
}

void RegionCapturer::Close() {
    impl_->ReleaseOutputs();
    if (impl_->memDc) {
        if (impl_->oldBitmap) {
            ::SelectObject(impl_->memDc.get(), impl_->oldBitmap);
            impl_->oldBitmap = nullptr;
        }
        impl_->memDc.reset();
    }
    impl_->composite.Reset();
}

bool RegionCapturer::Update() {
    if (impl_->composite.Empty() || !impl_->memDc) {
        return false;
    }

    if (!impl_->outputs.empty()) {
        if (impl_->UpdateFromDuplication()) {
            return true;
        }
        // Duplication lost: drop it, refresh through GDI now and try to re-create it shortly.
        impl_->ReleaseOutputs();
        ++impl_->resets;
        impl_->nextDuplicationAttempt = ::GetTickCount64() + kRetryDuplicationMs;
    }

    impl_->BitBltRegion();

    if (impl_->allowDuplication && ::GetTickCount64() >= impl_->nextDuplicationAttempt) {
        if (impl_->CreateDuplication()) {
            impl_->everDuplicated = true;
        } else {
            impl_->ReleaseOutputs();
            impl_->nextDuplicationAttempt = ::GetTickCount64() + kRetryDuplicationMs;
        }
    }
    return true;
}

const ImageBuffer& RegionCapturer::Frame() const noexcept {
    return impl_->composite;
}

void RegionCapturer::Blit(HDC dst, int dstX, int dstY, int dstWidth, int dstHeight) const {
    if (!impl_->memDc || impl_->composite.Empty()) {
        return;
    }
    const int srcW = impl_->Width();
    const int srcH = impl_->Height();
    if (dstWidth == srcW && dstHeight == srcH) {
        ::BitBlt(dst, dstX, dstY, dstWidth, dstHeight, impl_->memDc.get(), 0, 0, SRCCOPY);
        return;
    }
    ::SetStretchBltMode(dst, HALFTONE);
    ::SetBrushOrgEx(dst, 0, 0, nullptr);
    ::StretchBlt(dst, dstX, dstY, dstWidth, dstHeight, impl_->memDc.get(), 0, 0, srcW, srcH, SRCCOPY);
}

const RECT& RegionCapturer::Region() const noexcept {
    return impl_->region;
}

bool RegionCapturer::UsingDuplication() const noexcept {
    return !impl_->outputs.empty();
}

int RegionCapturer::DuplicationResets() const noexcept {
    return impl_->resets;
}

void DrawCursor(HDC dc, POINT regionOrigin, double scale) {
    struct CursorCache {
        HCURSOR handle = nullptr;
        int hotX = 0;
        int hotY = 0;
        int width = 0;
        int height = 0;
    };
    static thread_local CursorCache cache;

    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!::GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0 || ci.hCursor == nullptr) {
        return;
    }

    if (cache.handle != ci.hCursor) {
        cache = CursorCache{};
        cache.handle = ci.hCursor;
        ICONINFO ii{};
        if (::GetIconInfo(ci.hCursor, &ii)) {
            cache.hotX = static_cast<int>(ii.xHotspot);
            cache.hotY = static_cast<int>(ii.yHotspot);
            BITMAP bm{};
            if (ii.hbmColor != nullptr && ::GetObjectW(ii.hbmColor, sizeof(bm), &bm)) {
                cache.width = bm.bmWidth;
                cache.height = bm.bmHeight;
            } else if (ii.hbmMask != nullptr && ::GetObjectW(ii.hbmMask, sizeof(bm), &bm)) {
                cache.width = bm.bmWidth;
                cache.height = bm.bmHeight / 2;  // monochrome cursors stack AND and XOR masks
            }
            if (ii.hbmColor) ::DeleteObject(ii.hbmColor);
            if (ii.hbmMask) ::DeleteObject(ii.hbmMask);
        }
        if (cache.width <= 0 || cache.height <= 0) {
            cache.width = ::GetSystemMetrics(SM_CXCURSOR);
            cache.height = ::GetSystemMetrics(SM_CYCURSOR);
        }
    }

    const int x = static_cast<int>(std::lround((ci.ptScreenPos.x - regionOrigin.x - cache.hotX) * scale));
    const int y = static_cast<int>(std::lround((ci.ptScreenPos.y - regionOrigin.y - cache.hotY) * scale));
    const int w = (std::max)(1, static_cast<int>(std::lround(cache.width * scale)));
    const int h = (std::max)(1, static_cast<int>(std::lround(cache.height * scale)));
    ::DrawIconEx(dc, x, y, ci.hCursor, w, h, 0, nullptr, DI_NORMAL);
}

}  // namespace pellic
