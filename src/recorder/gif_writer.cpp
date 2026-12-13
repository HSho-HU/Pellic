#include "recorder/gif_writer.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace pellic {

namespace {

using Microsoft::WRL::ComPtr;

}  // namespace

struct GifWriter::Impl {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    int width = 0;
    int height = 0;
    bool open = false;
    std::wstring error;

    bool Fail(const wchar_t* what, HRESULT hr) {
        wchar_t buf[96]{};
        std::swprintf(buf, std::size(buf), L"%ls (0x%08X)", what, static_cast<unsigned>(hr));
        error = buf;
        return false;
    }
};

GifWriter::GifWriter() : impl_(std::make_unique<Impl>()) {}

GifWriter::~GifWriter() {
    if (impl_ && impl_->open) {
        Close();
    }
}

const std::wstring& GifWriter::LastError() const noexcept { return impl_->error; }

bool GifWriter::Open(const std::wstring& path, int width, int height) {
    Impl& s = *impl_;
    s.width = width;
    s.height = height;

    HRESULT hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s.factory));
    if (FAILED(hr)) {
        return s.Fail(L"WIC factory", hr);
    }
    hr = s.factory->CreateStream(&s.stream);
    if (FAILED(hr)) {
        return s.Fail(L"CreateStream", hr);
    }
    hr = s.stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) {
        return s.Fail(L"InitializeFromFilename", hr);
    }
    hr = s.factory->CreateEncoder(GUID_ContainerFormatGif, nullptr, &s.encoder);
    if (FAILED(hr)) {
        return s.Fail(L"CreateEncoder(GIF)", hr);
    }
    hr = s.encoder->Initialize(s.stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        return s.Fail(L"IWICBitmapEncoder::Initialize", hr);
    }

    // Netscape looping extension: repeat forever.
    ComPtr<IWICMetadataQueryWriter> writer;
    if (SUCCEEDED(s.encoder->GetMetadataQueryWriter(&writer)) && writer) {
        PROPVARIANT value;
        ::PropVariantInit(&value);
        static const char kApp[] = "NETSCAPE2.0";
        value.vt = VT_UI1 | VT_VECTOR;
        value.caub.cElems = 11;
        value.caub.pElems = reinterpret_cast<UCHAR*>(const_cast<char*>(kApp));
        writer->SetMetadataByName(L"/appext/application", &value);
        static const UCHAR kData[] = {0x03, 0x01, 0x00, 0x00, 0x00};
        value.caub.cElems = 5;
        value.caub.pElems = const_cast<UCHAR*>(kData);
        writer->SetMetadataByName(L"/appext/data", &value);
    }
    s.open = true;
    return true;
}

bool GifWriter::AddFrame(const uint8_t* bgra, int stride, int delayCentiseconds) {
    Impl& s = *impl_;
    if (!s.open) {
        return false;
    }

    ComPtr<IWICBitmap> bitmap;
    HRESULT hr = s.factory->CreateBitmapFromMemory(
        static_cast<UINT>(s.width),
        static_cast<UINT>(s.height),
        GUID_WICPixelFormat32bppBGR,  // alpha is ignored
        static_cast<UINT>(stride),
        static_cast<UINT>(stride) * static_cast<UINT>(s.height),
        const_cast<BYTE*>(bgra),
        &bitmap);
    if (FAILED(hr)) {
        return s.Fail(L"CreateBitmapFromMemory", hr);
    }

    ComPtr<IWICPalette> palette;
    hr = s.factory->CreatePalette(&palette);
    if (FAILED(hr)) {
        return s.Fail(L"CreatePalette", hr);
    }
    hr = palette->InitializeFromBitmap(bitmap.Get(), 256, FALSE);
    if (FAILED(hr)) {
        return s.Fail(L"InitializeFromBitmap", hr);
    }

    ComPtr<IWICFormatConverter> converter;
    hr = s.factory->CreateFormatConverter(&converter);
    if (FAILED(hr)) {
        return s.Fail(L"CreateFormatConverter", hr);
    }
    hr = converter->Initialize(
        bitmap.Get(),
        GUID_WICPixelFormat8bppIndexed,
        WICBitmapDitherTypeNone,
        palette.Get(),
        0.0,
        WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        return s.Fail(L"IWICFormatConverter::Initialize", hr);
    }

    ComPtr<IWICBitmapFrameEncode> frame;
    hr = s.encoder->CreateNewFrame(&frame, nullptr);
    if (FAILED(hr)) {
        return s.Fail(L"CreateNewFrame", hr);
    }
    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) {
        return s.Fail(L"IWICBitmapFrameEncode::Initialize", hr);
    }
    frame->SetSize(static_cast<UINT>(s.width), static_cast<UINT>(s.height));
    WICPixelFormatGUID format = GUID_WICPixelFormat8bppIndexed;
    frame->SetPixelFormat(&format);
    frame->SetPalette(palette.Get());

    ComPtr<IWICMetadataQueryWriter> meta;
    if (SUCCEEDED(frame->GetMetadataQueryWriter(&meta)) && meta) {
        PROPVARIANT value;
        ::PropVariantInit(&value);
        value.vt = VT_UI2;
        value.uiVal = static_cast<USHORT>((std::max)(2, delayCentiseconds));
        meta->SetMetadataByName(L"/grctlext/Delay", &value);
        value.vt = VT_UI1;
        value.bVal = 1;  // leave the frame in place; every frame is complete
        meta->SetMetadataByName(L"/grctlext/Disposal", &value);
    }

    hr = frame->WriteSource(converter.Get(), nullptr);
    if (FAILED(hr)) {
        return s.Fail(L"WriteSource", hr);
    }
    hr = frame->Commit();
    if (FAILED(hr)) {
        return s.Fail(L"IWICBitmapFrameEncode::Commit", hr);
    }
    return true;
}

bool GifWriter::Close() {
    Impl& s = *impl_;
    if (!s.open) {
        return true;
    }
    s.open = false;
    bool ok = true;
    if (s.encoder) {
        const HRESULT hr = s.encoder->Commit();
        if (FAILED(hr)) {
            s.Fail(L"IWICBitmapEncoder::Commit", hr);
            ok = false;
        }
    }
    if (s.stream) {
        s.stream->Commit(STGC_DEFAULT);
    }
    s.encoder.Reset();
    s.stream.Reset();
    s.factory.Reset();
    return ok;
}

}  // namespace pellic
