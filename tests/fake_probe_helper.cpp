// Test-only stand-in for `Pellic.exe --element-probe`, pointed at by
// SetElementProbeHelperExeForTest in the timeout test. It speaks the same fixed binary
// wire format on stdin/stdout. Behaviour is selected by the inherited environment
// variable PELLIC_FAKE_PROBE_HELPER_MODE:
//   sleep  read one request, then sleep 30 s without replying (a hung helper)
//   reply  answer every request immediately with one Pane element around the point
// Anything else acts as reply. This binary is never shipped.
#include <windows.h>

#include <cstdint>
#include <cwchar>
#include <cstring>

namespace {

constexpr uint32_t kWireMagic = 0x31454C50;  // "PLE1", same as element_probe.cpp

#pragma pack(push, 1)
struct WireRequest {
    uint32_t magic = kWireMagic;
    uint32_t reserved = 0;
    uint64_t hwnd = 0;
    int32_t x = 0;
    int32_t y = 0;
};
struct WireElement {
    RECT rc{};
    int32_t kind = 0;
};
struct WireReplyHeader {
    uint32_t chainCount = 0;
    uint32_t snapshotCount = 0;
    int32_t anchorIndex = -1;
    uint32_t reserved = 0;
};
#pragma pack(pop)

bool ReadExact(HANDLE h, void* buf, DWORD size) {
    auto* p = static_cast<uint8_t*>(buf);
    while (size > 0) {
        DWORD got = 0;
        if (!::ReadFile(h, p, size, &got, nullptr) || got == 0) {
            return false;
        }
        p += got;
        size -= got;
    }
    return true;
}

bool WriteExact(HANDLE h, const void* buf, DWORD size) {
    const auto* p = static_cast<const uint8_t*>(buf);
    while (size > 0) {
        DWORD put = 0;
        if (!::WriteFile(h, p, size, &put, nullptr) || put == 0) {
            return false;
        }
        p += put;
        size -= put;
    }
    return true;
}

}  // namespace

int wmain() {
    HANDLE in = ::GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE || !out || out == INVALID_HANDLE_VALUE) {
        return 1;
    }
    wchar_t mode[32]{};
    const DWORD modeLen = ::GetEnvironmentVariableW(L"PELLIC_FAKE_PROBE_HELPER_MODE", mode, 32);
    const bool sleepFirst = modeLen > 0 && ::wcscmp(mode, L"sleep") == 0;
    bool slept = false;
    for (;;) {
        WireRequest req;
        if (!ReadExact(in, &req, sizeof(req)) || req.magic != kWireMagic) {
            break;
        }
        if (sleepFirst && !slept) {
            slept = true;
            // Long enough that only the tray's reply deadline (not this sleep ending)
            // can release the worker; the tray then terminates this process.
            ::Sleep(30000);
        }
        WireReplyHeader header;
        header.chainCount = 1;
        WireElement el;
        el.rc = RECT{req.x - 5, req.y - 5, req.x + 5, req.y + 5};
        el.kind = 2;  // ElementKind::Pane
        if (!WriteExact(out, &header, sizeof(header)) ||
            !WriteExact(out, &el, sizeof(el))) {
            break;
        }
    }
    return 0;
}
