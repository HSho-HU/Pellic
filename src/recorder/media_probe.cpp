#include "recorder/media_probe.h"

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

#include "core/image_buffer.h"
#include "recorder/mf_scope.h"

namespace {
constexpr DWORD kSrFIRST_VIDEO_STREAM = 0xFFFFFFFCu;
constexpr DWORD kSrFIRST_AUDIO_STREAM = 0xFFFFFFFDu;
constexpr DWORD kSrMEDIASOURCE = 0xFFFFFFFFu;
constexpr DWORD kSrALL_STREAMS = 0xFFFFFFFEu;
}  // namespace

namespace pellic {

namespace {

using Microsoft::WRL::ComPtr;

std::wstring FourCc(const GUID& subtype) {
    // Media subtypes are {FOURCC-DATA1-0000-0010-8000-00AA00389B71}.
    std::wstring name;
    const uint32_t d1 = subtype.Data1;
    for (int i = 0; i < 4; ++i) {
        const wchar_t c = static_cast<wchar_t>((d1 >> (8 * i)) & 0xFF);
        name += (c >= 0x20 && c < 0x7F) ? c : L'?';
    }
    return name;
}

ComPtr<IMFSourceReader> OpenReader(const std::wstring& path, bool videoProcessing) {
    ComPtr<IMFAttributes> attrs;
    if (FAILED(::MFCreateAttributes(&attrs, 2))) {
        return nullptr;
    }
    if (videoProcessing) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    ComPtr<IMFSourceReader> reader;
    if (FAILED(::MFCreateSourceReaderFromURL(path.c_str(), attrs.Get(), &reader))) {
        return nullptr;
    }
    return reader;
}

}  // namespace

VideoProbe ProbeVideoFile(const std::wstring& path) {
    VideoProbe probe;
    MfScope mf;
    if (!mf.ok()) {
        return probe;
    }
    ComPtr<IMFSourceReader> reader = OpenReader(path, false);
    if (!reader) {
        return probe;
    }

    ComPtr<IMFMediaType> type;
    if (FAILED(reader->GetNativeMediaType(kSrFIRST_VIDEO_STREAM, 0, &type))) {
        return probe;
    }
    UINT32 w = 0;
    UINT32 h = 0;
    if (SUCCEEDED(::MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h))) {
        probe.width = static_cast<int>(w);
        probe.height = static_cast<int>(h);
    }
    UINT32 num = 0;
    UINT32 den = 0;
    if (SUCCEEDED(::MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den)) && den != 0) {
        probe.fps = static_cast<double>(num) / static_cast<double>(den);
    }
    GUID subtype{};
    if (SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &subtype))) {
        probe.codec = FourCc(subtype);
    }

    PROPVARIANT duration;
    ::PropVariantInit(&duration);
    if (SUCCEEDED(reader->GetPresentationAttribute(kSrMEDIASOURCE, MF_PD_DURATION, &duration)) &&
        duration.vt == VT_UI8) {
        probe.durationMs = static_cast<LONGLONG>(duration.uhVal.QuadPart / 10000);
    }
    ::PropVariantClear(&duration);

    ComPtr<IMFMediaType> audioType;
    probe.hasAudio = SUCCEEDED(reader->GetNativeMediaType(kSrFIRST_AUDIO_STREAM, 0, &audioType));
    probe.ok = probe.width > 0 && probe.height > 0;
    return probe;
}

namespace {

// Converts a decoded NV12 frame (BT.601 below 720 lines, BT.709 from there, limited range) into
// a top-down BGRA ImageBuffer. `data`/`len` is the contiguous buffer; the UV plane starts after
// the (possibly padded) luma rows, which is derived from the buffer length.
ImageBuffer Nv12ToBgra(const BYTE* data, DWORD len, UINT32 w, UINT32 h, LONG pitch) {
    ImageBuffer out;
    if (pitch <= 0 || static_cast<UINT32>(pitch) < w) {
        return out;
    }
    size_t lumaRows = static_cast<size_t>(len) * 2 / (3 * static_cast<size_t>(pitch));
    if (lumaRows < h) {
        lumaRows = h;
    }
    if (static_cast<size_t>(pitch) * (lumaRows + lumaRows / 2) > len && lumaRows > h) {
        lumaRows = h;
    }
    const size_t uvOffset = static_cast<size_t>(pitch) * lumaRows;
    if (uvOffset + static_cast<size_t>(pitch) * ((h + 1) / 2) > len) {
        return out;
    }
    out = ImageBuffer::Create(static_cast<int>(w), static_cast<int>(h));
    if (out.Empty()) {
        return out;
    }
    const bool hd = h >= 720;
    const int rv = hd ? 459 : 409;   // 1.793 / 1.596 in 8.8 fixed point (scaled by 256)
    const int gu = hd ? 55 : 100;    // 0.213 / 0.391
    const int gv = hd ? 136 : 208;   // 0.533 / 0.813
    const int bu = hd ? 541 : 516;   // 2.112 / 2.018
    auto clamp = [](int v) -> BYTE { return static_cast<BYTE>(v < 0 ? 0 : (v > 255 ? 255 : v)); };
    for (UINT32 y = 0; y < h; ++y) {
        const BYTE* yRow = data + static_cast<size_t>(y) * pitch;
        const BYTE* uvRow = data + uvOffset + static_cast<size_t>(y / 2) * pitch;
        BYTE* dst = out.Pixels() + static_cast<size_t>(y) * static_cast<size_t>(out.Stride());
        for (UINT32 x = 0; x < w; ++x) {
            const int c = (static_cast<int>(yRow[x]) - 16) * 298;
            const int u = static_cast<int>(uvRow[(x & ~1u)]) - 128;
            const int v = static_cast<int>(uvRow[(x & ~1u) + 1]) - 128;
            dst[x * 4 + 0] = clamp((c + bu * u + 128) >> 8);
            dst[x * 4 + 1] = clamp((c - gu * u - gv * v + 128) >> 8);
            dst[x * 4 + 2] = clamp((c + rv * v + 128) >> 8);
            dst[x * 4 + 3] = 255;
        }
    }
    return out;
}

}  // namespace

bool ExtractVideoPoster(const std::wstring& videoPath, const std::wstring& outJpegPath, int maxWidth, int maxHeight) {
    MfScope mf;
    if (!mf.ok() || maxWidth <= 0 || maxHeight <= 0) {
        return false;
    }
    // The decoder's native NV12 output is read without the source reader's video processor:
    // asking for RGB32 makes Media Foundation build a D3D11 video-processing topology (and
    // load the GPU decoder), which cost ~1 s even for a 320x180 clip. NV12 is converted here.
    // RGB32 through the video processor stays as the fallback for decoders that refuse NV12.
    bool nv12 = true;
    ComPtr<IMFSourceReader> reader = OpenReader(videoPath, false);
    if (!reader) {
        return false;
    }
    ComPtr<IMFMediaType> want;
    ::MFCreateMediaType(&want);
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (FAILED(reader->SetCurrentMediaType(kSrFIRST_VIDEO_STREAM, nullptr, want.Get()))) {
        nv12 = false;
        reader = OpenReader(videoPath, true);
        if (!reader) {
            return false;
        }
        want.Reset();
        ::MFCreateMediaType(&want);
        want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        if (FAILED(reader->SetCurrentMediaType(kSrFIRST_VIDEO_STREAM, nullptr, want.Get()))) {
            return false;
        }
    }
    reader->SetStreamSelection(kSrALL_STREAMS, FALSE);
    reader->SetStreamSelection(kSrFIRST_VIDEO_STREAM, TRUE);

    ComPtr<IMFMediaType> current;
    if (FAILED(reader->GetCurrentMediaType(kSrFIRST_VIDEO_STREAM, &current))) {
        return false;
    }
    UINT32 w = 0;
    UINT32 h = 0;
    if (FAILED(::MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w == 0 || h == 0) {
        return false;
    }
    LONG stride = static_cast<LONG>(static_cast<INT32>(::MFGetAttributeUINT32(current.Get(), MF_MT_DEFAULT_STRIDE, 0)));
    if (stride == 0) {
        ::MFGetStrideForBitmapInfoHeader(nv12 ? MFVideoFormat_NV12.Data1 : MFVideoFormat_RGB32.Data1, w, &stride);
    }

    // Seek a little into the clip so the poster is not the very first (often blank) frame.
    PROPVARIANT duration;
    ::PropVariantInit(&duration);
    LONGLONG seek = 0;
    if (SUCCEEDED(reader->GetPresentationAttribute(kSrMEDIASOURCE, MF_PD_DURATION, &duration)) &&
        duration.vt == VT_UI8) {
        seek = (std::min)(static_cast<LONGLONG>(duration.uhVal.QuadPart / 3), 10000000LL);
    }
    ::PropVariantClear(&duration);
    if (seek > 0) {
        PROPVARIANT pos;
        ::PropVariantInit(&pos);
        pos.vt = VT_I8;
        pos.hVal.QuadPart = seek;
        reader->SetCurrentPosition(GUID_NULL, pos);
        ::PropVariantClear(&pos);
    }

    ComPtr<IMFSample> sample;
    for (int attempt = 0; attempt < 120 && !sample; ++attempt) {
        DWORD flags = 0;
        ComPtr<IMFSample> got;
        if (FAILED(reader->ReadSample(kSrFIRST_VIDEO_STREAM, 0, nullptr, &flags, nullptr, &got))) {
            return false;
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0 && !got) {
            return false;
        }
        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
            // A format change (for example a new stride) is reflected in the current type.
            ComPtr<IMFMediaType> changed;
            if (SUCCEEDED(reader->GetCurrentMediaType(kSrFIRST_VIDEO_STREAM, &changed))) {
                const UINT32 s = ::MFGetAttributeUINT32(changed.Get(), MF_MT_DEFAULT_STRIDE, 0);
                if (s != 0) {
                    stride = static_cast<LONG>(static_cast<INT32>(s));
                }
            }
        }
        sample = got;
    }
    if (!sample) {
        return false;
    }

    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) {
        return false;
    }
    BYTE* data = nullptr;
    DWORD maxLen = 0;
    DWORD curLen = 0;
    if (FAILED(buffer->Lock(&data, &maxLen, &curLen))) {
        return false;
    }

    ImageBuffer full;
    if (nv12) {
        full = Nv12ToBgra(data, curLen, w, h, stride);
    } else {
        full = ImageBuffer::Create(static_cast<int>(w), static_cast<int>(h));
        if (!full.Empty()) {
            const LONG absStride = stride < 0 ? -stride : stride;
            for (UINT32 y = 0; y < h; ++y) {
                const UINT32 srcRow = (stride < 0) ? (h - 1 - y) : y;
                if (static_cast<size_t>(srcRow + 1) * static_cast<size_t>(absStride) > curLen) {
                    break;
                }
                std::memcpy(
                    full.Pixels() + static_cast<size_t>(y) * static_cast<size_t>(full.Stride()),
                    data + static_cast<size_t>(srcRow) * static_cast<size_t>(absStride),
                    static_cast<size_t>(w) * 4);
            }
        }
    }
    buffer->Unlock();
    if (full.Empty()) {
        return false;
    }

    // Fit inside the requested box (never upscale).
    const double scale = (std::min)(
        1.0, (std::min)(static_cast<double>(maxWidth) / static_cast<double>(w), static_cast<double>(maxHeight) / static_cast<double>(h)));
    const int outW = (std::max)(1, static_cast<int>(w * scale));
    const int outH = (std::max)(1, static_cast<int>(h * scale));
    ImageBuffer scaled = ImageBuffer::Create(outW, outH);
    if (scaled.Empty()) {
        return false;
    }
    {
        HDC screen = ::GetDC(nullptr);
        UniqueHDC srcDc(::CreateCompatibleDC(screen));
        UniqueHDC dstDc(::CreateCompatibleDC(screen));
        ::ReleaseDC(nullptr, screen);
        HGDIOBJ oldSrc = ::SelectObject(srcDc.get(), full.Bitmap());
        HGDIOBJ oldDst = ::SelectObject(dstDc.get(), scaled.Bitmap());
        ::SetStretchBltMode(dstDc.get(), HALFTONE);
        ::SetBrushOrgEx(dstDc.get(), 0, 0, nullptr);
        ::StretchBlt(dstDc.get(), 0, 0, outW, outH, srcDc.get(), 0, 0, static_cast<int>(w), static_cast<int>(h), SRCCOPY);
        ::SelectObject(srcDc.get(), oldSrc);
        ::SelectObject(dstDc.get(), oldDst);
    }
    return scaled.SaveAsJpeg(outJpegPath, 85);
}

}  // namespace pellic
