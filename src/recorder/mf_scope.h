#pragma once

#include <windows.h>
#include <mfapi.h>

namespace pellic {

// Reference-counted Media Foundation startup for the recorder process. Media Foundation and the
// D3D/DXGI libraries are delay-loaded, so nothing here is loaded until the first scope exists.
class MfScope {
public:
    MfScope() noexcept : hr_(::MFStartup(MF_VERSION, MFSTARTUP_FULL)) {}
    ~MfScope() {
        if (SUCCEEDED(hr_)) {
            ::MFShutdown();
        }
    }

    MfScope(const MfScope&) = delete;
    MfScope& operator=(const MfScope&) = delete;

    bool ok() const noexcept { return SUCCEEDED(hr_); }

private:
    HRESULT hr_;
};

// COM for a worker thread (MTA); the UI thread already runs OleInitialize.
class ComScope {
public:
    ComScope() noexcept : hr_(::CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope() {
        if (SUCCEEDED(hr_)) {
            ::CoUninitialize();
        }
    }

    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    HRESULT hr_;
};

}  // namespace pellic
