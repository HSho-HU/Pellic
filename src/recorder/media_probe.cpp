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

bool ExtractVideoPoster(const std::wstring& videoPath, const std::wstring& outJpegPath, int maxWidth, int maxHeight) {
    MfScope mf;
    if (!mf.ok() || maxWidth <= 0 || maxHeight <= 0) {
        return false;
    }
    ComPtr<IMFSourceReader> reader = OpenReader(videoPath, true);
    if (!reader) {
        return false;
    }

    ComPtr<IMFMediaType> want;
    ::MFCreateMediaType(&want);
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (FAILED(reader->SetCurrentMediaType(kSrFIRST_VIDEO_STREAM, nullptr, want.Get()))) {
        return false;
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
        ::MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, w, &stride);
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

    ImageBuffer full = ImageBuffer::Create(static_cast<int>(w), static_cast<int>(h));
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
