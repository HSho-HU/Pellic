#include "core/window_snap.h"

#include <dwmapi.h>

#include <cwchar>

namespace pellic {

namespace {

struct EnumContext {
    DWORD currentPid = 0;
    HWND excludeOwner = nullptr;
    std::vector<WindowSnapRect> results;
};

bool IsDesktopOrShellClass(HWND hwnd) {
    wchar_t className[128]{};
    const int len = ::GetClassNameW(hwnd, className, static_cast<int>(std::size(className)));
    if (len <= 0) {
        return false;
    }
    return ::wcscmp(className, L"Shell_TrayWnd") == 0 ||
           ::wcscmp(className, L"Progman") == 0 ||
           ::wcscmp(className, L"WorkerW") == 0;
}

BOOL CALLBACK EnumWindowProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumContext*>(lParam);
    if (!ctx) {
        return FALSE;
    }

    if (!::IsWindowVisible(hwnd) || ::IsIconic(hwnd)) {
        return TRUE;
    }

    if (ctx->excludeOwner != nullptr) {
        if (hwnd == ctx->excludeOwner || ::GetAncestor(hwnd, GA_ROOTOWNER) == ctx->excludeOwner) {
            return TRUE;
        }
    }

    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->currentPid) {
        return TRUE;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    if (IsDesktopOrShellClass(hwnd)) {
        return TRUE;
    }

    RECT rc{};
    if (FAILED(::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
        if (!::GetWindowRect(hwnd, &rc)) {
            return TRUE;
        }
    }

    if (rc.right <= rc.left || rc.bottom <= rc.top) {
        return TRUE;
    }

    ctx->results.push_back(WindowSnapRect{hwnd, rc});
    return TRUE;
}

}  // namespace

std::vector<WindowSnapRect> CaptureVisibleWindowRects(HWND excludeOwner) {
    EnumContext ctx;
    ctx.currentPid = ::GetCurrentProcessId();
    ctx.excludeOwner = excludeOwner;
    ::EnumWindows(EnumWindowProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.results;
}

const WindowSnapRect* FindWindowSnapAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt) {
    for (const auto& item : rects) {
        if (::PtInRect(&item.rect, pt)) {
            return &item;
        }
    }
    return nullptr;
}

bool FindWindowAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt, RECT& outRect) {
    const WindowSnapRect* item = FindWindowSnapAtPoint(rects, pt);
    if (!item) {
        return false;
    }
    outRect = item->rect;
    return true;
}

}  // namespace pellic
