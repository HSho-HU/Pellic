// Test-only stand-in for `Pellic.exe --element-probe`, pointed at by
// SetElementProbeHelperExeForTest in the timeout/prefetch tests. It speaks the same
// fixed binary wire format on stdin/stdout (tagged reply frames; a prefetch batch is
// a flagged request header + count + work items). Behaviour is selected by the
// inherited environment variable PELLIC_FAKE_PROBE_HELPER_MODE:
//   sleep           read one request, then sleep 30 s without replying (a hung helper)
//   reply           answer every request immediately with one Pane element around the point
//   prefetch-slow  real requests answered immediately; a prefetch batch sleeps 700 ms
//                   per window, checks PeekNamedPipe between windows for a preempting
//                   real request (aborts the batch then), and otherwise sends one
//                   prefetch frame per window plus the terminator
//   prefetch-hang  like prefetch-slow, but the first window sleeps 30 s (a hung app):
//                   the tray's no-progress watchdog abandons the batch wait, and a
//                   real request issued meanwhile hits the reply deadline because
//                   this single-threaded stand-in never reads it in time
// Anything else acts as reply. This binary is never shipped.
#include <windows.h>

#include <cstdint>
#include <cwchar>
#include <cstring>
#include <string>

namespace {

constexpr uint32_t kWireMagic = 0x31454C50;  // "PLE1", same as element_probe.cpp
constexpr uint32_t kWireRequestPrefetchBatch = 2;
constexpr uint32_t kWireReplyReal = 0;
constexpr uint32_t kWireReplyPrefetch = 1;
constexpr uint32_t kWireReplyPrefetchEnd = 2;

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
    uint64_t hwnd = 0;
};
struct WireSnapshotElement {
    RECT rc{};
    int32_t kind = 0;
    int32_t parent = -1;
};
struct WirePrefetchWindow {
    uint64_t hwnd = 0;
    RECT rc{};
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

bool WriteFrame(HANDLE out, uint32_t tag, uint64_t hwnd, const WireElement* chain, uint32_t chainCount,
                const WireSnapshotElement* snap, uint32_t snapCount) {
    WireReplyHeader header;
    header.chainCount = chainCount;
    header.snapshotCount = snapCount;
    header.anchorIndex = -1;
    header.reserved = tag;
    header.hwnd = hwnd;
    return WriteExact(out, &header, sizeof(header)) &&
           (chainCount == 0 || WriteExact(out, chain, chainCount * sizeof(WireElement))) &&
           (snapCount == 0 || WriteExact(out, snap, snapCount * sizeof(WireSnapshotElement)));
}

// One prefetched window: the window itself (kind Window=1) plus an inset pane
// (kind Pane=2) so a cached chain resolves points inside the pane.
bool WritePrefetchFrame(HANDLE out, const WirePrefetchWindow& w) {
    WireSnapshotElement entries[2];
    entries[0].rc = w.rc;
    entries[0].kind = 1;
    entries[0].parent = -1;
    entries[1].rc = RECT{w.rc.left + 10, w.rc.top + 10, w.rc.right - 10, w.rc.bottom - 10};
    if (entries[1].rc.right <= entries[1].rc.left || entries[1].rc.bottom <= entries[1].rc.top) {
        entries[1].rc = w.rc;
    }
    entries[1].kind = 2;
    entries[1].parent = 0;
    return WriteFrame(out, kWireReplyPrefetch, w.hwnd, nullptr, 0, entries, 2);
}

bool RequestPending(HANDLE in) {
    DWORD avail = 0;
    return ::PeekNamedPipe(in, nullptr, 0, nullptr, &avail, nullptr) && avail >= sizeof(WireRequest);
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
    const std::wstring modeStr = modeLen > 0 ? std::wstring(mode, modeLen) : L"reply";
    const bool sleepFirst = modeStr == L"sleep";
    const bool prefetchSlow = modeStr == L"prefetch-slow" || modeStr == L"prefetch-hang";
    const bool prefetchHang = modeStr == L"prefetch-hang";
    bool slept = false;
    for (;;) {
        WireRequest req;
        if (!ReadExact(in, &req, sizeof(req)) || req.magic != kWireMagic) {
            break;
        }
        if ((req.reserved & kWireRequestPrefetchBatch) != 0) {
            uint32_t count = 0;
            if (!ReadExact(in, &count, sizeof(count)) || count > 64) {
                break;
            }
            WirePrefetchWindow jobs[64];
            if (count > 0 && !ReadExact(in, jobs, count * sizeof(WirePrefetchWindow))) {
                break;
            }
            bool ok = true;
            for (uint32_t i = 0; ok && i < count; ++i) {
                // Slow collection: one window at a time, preemptible between windows.
                ::Sleep((prefetchHang && i == 0) ? 30000 : 700);
                ok = WritePrefetchFrame(out, jobs[i]);
                if (ok && RequestPending(in)) {
                    break;  // a real request preempts: abandon the rest of the batch
                }
            }
            if (!ok || !WriteFrame(out, kWireReplyPrefetchEnd, 0, nullptr, 0, nullptr, 0)) {
                break;
            }
            continue;
        }
        (void)prefetchSlow;
        if (sleepFirst && !slept) {
            slept = true;
            // Long enough that only the tray's reply deadline (not this sleep ending)
            // can release the worker; the tray then terminates this process.
            ::Sleep(30000);
        }
        WireElement el;
        el.rc = RECT{req.x - 5, req.y - 5, req.x + 5, req.y + 5};
        el.kind = 2;  // ElementKind::Pane
        if (!WriteFrame(out, kWireReplyReal, req.hwnd, &el, 1, nullptr, 0)) {
            break;
        }
    }
    return 0;
}
