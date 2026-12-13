#include "ui/settings_window.h"

#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <utility>

#include "core/gdiplus_scope.h"
#include "core/image_buffer.h"
#include "ui/theme.h"
#include "util/win_utils.h"

namespace pellic {

namespace {

constexpr wchar_t kSettingsWindowClass[] = L"Pellic_Settings_Wnd";
constexpr wchar_t kSettingsWindowTitle[] = L"Pellic 設定";
constexpr DWORD kWindowStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;

constexpr int kClientWidthDip = 440;
constexpr int kClientHeightDip = 290;

constexpr int kOuterPadXDip = 16;
constexpr int kOuterPadTopDip = 18;
constexpr int kCardHeightDip = 76;
constexpr int kCardGapDip = 12;
constexpr int kCardPadXDip = 16;
constexpr int kCardRadiusDip = 10;

constexpr int kToggleWidthDip = 44;
constexpr int kToggleHeightDip = 24;
constexpr int kToggleKnobInsetDip = 3;

constexpr int kPillWidthDip = 52;
constexpr int kPillHeightDip = 22;
constexpr int kPillGapDip = 10;

constexpr int kSegmentCount = 4;
constexpr int kSegmentItemWidthDip = 42;
constexpr int kSegmentHeightDip = 26;
constexpr int kSegmentInsetDip = 3;
constexpr int kSegmentGapDip = 2;

constexpr std::array<uint32_t, kSegmentCount> kAutoHideValuesMs = {5000u, 7000u, 10000u, 0u};
constexpr std::array<const wchar_t*, kSegmentCount> kAutoHideLabels = {
    L"5秒",
    L"7秒",
    L"10秒",
    L"オフ",
};

enum class HitControl {
    None = 0,
    ElevationToggle,
    AutoHideSeg0,
    AutoHideSeg1,
    AutoHideSeg2,
    AutoHideSeg3,
    StartupToggle,
};

bool IsSegmentControl(HitControl ctrl) noexcept {
    return ctrl >= HitControl::AutoHideSeg0 && ctrl <= HitControl::AutoHideSeg3;
}

int SegmentIndexFromControl(HitControl ctrl) noexcept {
    return static_cast<int>(ctrl) - static_cast<int>(HitControl::AutoHideSeg0);
}

HitControl ControlFromSegmentIndex(int idx) noexcept {
    return static_cast<HitControl>(static_cast<int>(HitControl::AutoHideSeg0) + idx);
}

void ComputeWindowSizeForClient(int clientW, int clientH, UINT dpi, int& outWinW, int& outWinH) noexcept {
    RECT rc{0, 0, clientW, clientH};
    if (::AdjustWindowRectExForDpi(&rc, kWindowStyle, FALSE, 0, dpi)) {
        outWinW = rc.right - rc.left;
        outWinH = rc.bottom - rc.top;
    } else {
        outWinW = clientW;
        outWinH = clientH;
    }
}

void DrawToggleSwitch(
    Gdiplus::Graphics& g,
    const Gdiplus::RectF& rect,
    bool checked,
    bool hovered,
    bool pressed,
    float dpiScale) {
    const float radius = rect.Height * 0.5f;
    Gdiplus::GraphicsPath trackPath;
    theme::AddRoundedRect(trackPath, rect, radius);

    Gdiplus::Color trackFill;
    Gdiplus::Color trackBorder;
    if (checked) {
        if (pressed) {
            trackFill = theme::ToGdiplusColor(theme::RgbHex(0x25, 0x63, 0xEB));
        } else if (hovered) {
            trackFill = theme::ToGdiplusColor(theme::kAccentHover);
        } else {
            trackFill = theme::ToGdiplusColor(theme::kAccent);
        }
        trackBorder = trackFill;
    } else {
        if (pressed) {
            trackFill = theme::ToGdiplusColor(theme::RgbHex(0x36, 0x3F, 0x52));
        } else if (hovered) {
            trackFill = theme::ToGdiplusColor(theme::RgbHex(0x30, 0x38, 0x48));
        } else {
            trackFill = theme::ToGdiplusColor(theme::RgbHex(0x26, 0x2C, 0x38));
        }
        trackBorder = theme::ToGdiplusColor(theme::RgbHex(0x3D, 0x46, 0x58));
    }

    Gdiplus::SolidBrush fillBrush(trackFill);
    g.FillPath(&fillBrush, &trackPath);

    if (!checked) {
        Gdiplus::Pen borderPen(trackBorder, 1.0f * dpiScale);
        g.DrawPath(&borderPen, &trackPath);
    }

    const float inset = static_cast<float>(kToggleKnobInsetDip) * dpiScale;
    const float knobSize = rect.Height - inset * 2.0f;
    const float knobX = checked ? (rect.X + rect.Width - inset - knobSize) : (rect.X + inset);
    const float knobY = rect.Y + inset;

    Gdiplus::SolidBrush shadowBrush(Gdiplus::Color(48, 0, 0, 0));
    g.FillEllipse(&shadowBrush, knobX, knobY + 1.0f * dpiScale, knobSize, knobSize);

    Gdiplus::SolidBrush knobBrush(theme::ToGdiplusColor(theme::RgbHex(0xF8, 0xFA, 0xFC)));
    g.FillEllipse(&knobBrush, knobX, knobY, knobSize, knobSize);
}

}  // namespace

struct SettingsWindow::Impl {
    SettingsWindow* owner = nullptr;
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    SettingsCallbacks callbacks;
    AppSettings settings;
    bool isCurrentlyElevated = false;

    float dpiScale = 1.0f;
    int clientW = 0;
    int clientH = 0;

    std::optional<GdiplusScope> gdipScope;
    ImageBuffer backBuffer;

    UniqueHFont fontLabel;
    UniqueHFont fontPill;
    UniqueHFont fontSegment;

    HitControl hoveredControl = HitControl::None;
    HitControl pressedControl = HitControl::None;
    bool trackingMouseLeave = false;
    bool releasing = false;

    int Scale(int dip) const noexcept {
        return ScaleDip(dip, dpiScale);
    }

    float ScaleF(int dip) const noexcept {
        return static_cast<float>(dip) * dpiScale;
    }

    static bool RegisterWindowClass(HINSTANCE inst) noexcept {
        WNDCLASSEXW existing{};
        existing.cbSize = sizeof(existing);
        if (::GetClassInfoExW(inst, kSettingsWindowClass, &existing)) {
            return true;
        }

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &Impl::StaticWndProc;
        wc.hInstance = inst;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kSettingsWindowClass;

        if (::RegisterClassExW(&wc) != 0) {
            return true;
        }
        return ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }

    static LRESULT CALLBACK StaticWndProc(HWND window, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            auto* self = static_cast<Impl*>(cs->lpCreateParams);
            if (self) {
                self->hwnd = window;
                ::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            }
            return TRUE;
        }

        auto* self = reinterpret_cast<Impl*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) {
            return ::DefWindowProcW(window, msg, wParam, lParam);
        }

        if (msg == WM_NCDESTROY) {
            ::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            self->hwnd = nullptr;
            return ::DefWindowProcW(window, msg, wParam, lParam);
        }

        return self->HandleMessage(msg, wParam, lParam);
    }

    void RecreateFonts() noexcept {
        fontLabel = theme::CreateUiFont(dpiScale, 13, FW_MEDIUM);
        fontPill = theme::CreateUiFont(dpiScale, 11, FW_SEMIBOLD);
        fontSegment = theme::CreateUiFont(dpiScale, 12, FW_MEDIUM);
    }

    void Invalidate() noexcept {
        if (hwnd && ::IsWindow(hwnd)) {
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
    }

    void ArmMouseLeaveTracking() noexcept {
        if (trackingMouseLeave || !hwnd) {
            return;
        }
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hwnd;
        if (::TrackMouseEvent(&tme)) {
            trackingMouseLeave = true;
        }
    }

    RECT GetCardRect(int rowIndex) const noexcept {
        const int padX = Scale(kOuterPadXDip);
        const int padTop = Scale(kOuterPadTopDip);
        const int cardH = Scale(kCardHeightDip);
        const int gap = Scale(kCardGapDip);
        const int top = padTop + rowIndex * (cardH + gap);
        return RECT{padX, top, (std::max)(padX + 1, clientW - padX), top + cardH};
    }

    RECT GetToggleRectForRow(int rowIndex) const noexcept {
        const RECT card = GetCardRect(rowIndex);
        const int toggleW = Scale(kToggleWidthDip);
        const int toggleH = Scale(kToggleHeightDip);
        const int right = card.right - Scale(kCardPadXDip);
        const int left = right - toggleW;
        const int top = card.top + ((card.bottom - card.top) - toggleH) / 2;
        return RECT{left, top, right, top + toggleH};
    }

    RECT GetStatusPillRect() const noexcept {
        const RECT card = GetCardRect(0);
        const RECT toggle = GetToggleRectForRow(0);
        const int pillW = Scale(kPillWidthDip);
        const int pillH = Scale(kPillHeightDip);
        const int right = toggle.left - Scale(kPillGapDip);
        const int left = right - pillW;
        const int top = card.top + ((card.bottom - card.top) - pillH) / 2;
        return RECT{left, top, right, top + pillH};
    }

    RECT GetSegmentedTrackRect() const noexcept {
        const RECT card = GetCardRect(1);
        const int inset = Scale(kSegmentInsetDip);
        const int segW = Scale(kSegmentItemWidthDip);
        const int segH = Scale(kSegmentHeightDip);
        const int segGap = Scale(kSegmentGapDip);
        const int trackW = inset * 2 + kSegmentCount * segW + (kSegmentCount - 1) * segGap;
        const int trackH = inset * 2 + segH;
        const int right = card.right - Scale(kCardPadXDip);
        const int left = right - trackW;
        const int top = card.top + ((card.bottom - card.top) - trackH) / 2;
        return RECT{left, top, right, top + trackH};
    }

    RECT GetSegmentItemRect(int index) const noexcept {
        const RECT track = GetSegmentedTrackRect();
        const int inset = Scale(kSegmentInsetDip);
        const int segW = Scale(kSegmentItemWidthDip);
        const int segH = Scale(kSegmentHeightDip);
        const int segGap = Scale(kSegmentGapDip);
        const int left = track.left + inset + index * (segW + segGap);
        const int top = track.top + inset;
        return RECT{left, top, left + segW, top + segH};
    }

    HitControl HitTestControl(int x, int y) const noexcept {
        const POINT pt{x, y};

        const RECT elevToggle = GetToggleRectForRow(0);
        if (::PtInRect(&elevToggle, pt)) {
            return HitControl::ElevationToggle;
        }

        for (int i = 0; i < kSegmentCount; ++i) {
            const RECT segRc = GetSegmentItemRect(i);
            if (::PtInRect(&segRc, pt)) {
                return ControlFromSegmentIndex(i);
            }
        }

        const RECT startupToggle = GetToggleRectForRow(2);
        if (::PtInRect(&startupToggle, pt)) {
            return HitControl::StartupToggle;
        }

        return HitControl::None;
    }

    void ActivateControl(HitControl ctrl) {
        const HWND selfHwnd = hwnd;
        if (!selfHwnd || !::IsWindow(selfHwnd)) {
            return;
        }

        if (ctrl == HitControl::ElevationToggle) {
            const bool targetElevated = !settings.captureElevatedApps;
            auto elevCb = callbacks.onRequestElevationChange;
            if (elevCb) {
                const bool accepted = elevCb(targetElevated);
                if (!::IsWindow(selfHwnd) || ::GetWindowLongPtrW(selfHwnd, GWLP_USERDATA) == 0) {
                    return;
                }
                if (accepted) {
                    settings.captureElevatedApps = targetElevated;
                    isCurrentlyElevated = targetElevated;
                    Invalidate();
                }
                return;
            }

            settings.captureElevatedApps = targetElevated;
            Invalidate();
            auto changedCb = callbacks.onSettingsChanged;
            if (changedCb) {
                const AppSettings updated = settings;
                changedCb(updated);
            }
            return;
        }

        if (IsSegmentControl(ctrl)) {
            const int idx = SegmentIndexFromControl(ctrl);
            if (idx < 0 || idx >= kSegmentCount) {
                return;
            }
            const uint32_t newMs = kAutoHideValuesMs[static_cast<size_t>(idx)];
            if (settings.galleryAutoHideMs == newMs) {
                return;
            }
            settings.galleryAutoHideMs = newMs;
            Invalidate();
            auto changedCb = callbacks.onSettingsChanged;
            if (changedCb) {
                const AppSettings updated = settings;
                changedCb(updated);
            }
            return;
        }

        if (ctrl == HitControl::StartupToggle) {
            settings.launchAtStartup = !settings.launchAtStartup;
            Invalidate();
            auto changedCb = callbacks.onSettingsChanged;
            if (changedCb) {
                const AppSettings updated = settings;
                changedCb(updated);
            }
        }
    }

    void DrawRowCard(
        Gdiplus::Graphics& g,
        HDC memDC,
        int rowIndex,
        const wchar_t* label,
        float rightContentLeft,
        bool rowHovered) {
        const RECT cardRc = GetCardRect(rowIndex);
        const Gdiplus::RectF cardRf = theme::ToGdiplusRectF(cardRc);
        const float radius = ScaleF(kCardRadiusDip);

        Gdiplus::GraphicsPath cardPath;
        theme::AddRoundedRect(cardPath, cardRf, radius);

        const Gdiplus::Color cardBg = theme::ToGdiplusColor(theme::kBgSurface);
        Gdiplus::SolidBrush cardBrush(cardBg);
        g.FillPath(&cardBrush, &cardPath);

        const Gdiplus::Color borderColor = rowHovered
            ? theme::ToGdiplusColor(theme::RgbHex(0x36, 0x3E, 0x4E))
            : theme::ToGdiplusColor(theme::kBorderSubtle);
        Gdiplus::Pen borderPen(borderColor, 1.0f);
        g.DrawPath(&borderPen, &cardPath);

        const float padLeft = ScaleF(kCardPadXDip);
        const float labelRight = (std::max)(cardRf.X + padLeft + 20.0f, rightContentLeft - ScaleF(10));
        const Gdiplus::RectF labelRf(
            cardRf.X + padLeft,
            cardRf.Y,
            labelRight - (cardRf.X + padLeft),
            cardRf.Height);

        Gdiplus::Font labelFont(memDC, fontLabel.get());
        Gdiplus::SolidBrush labelBrush(theme::ToGdiplusColor(theme::kTextPrimary));
        Gdiplus::StringFormat sf;
        sf.SetAlignment(Gdiplus::StringAlignmentNear);
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        g.DrawString(label, -1, &labelFont, labelRf, &sf, &labelBrush);
    }

    void RenderToBackBuffer(HDC referenceDC) {
        if (clientW <= 0 || clientH <= 0 || !gdipScope || !gdipScope->IsActive()) {
            return;
        }
        if (backBuffer.Empty() || backBuffer.Width() != clientW || backBuffer.Height() != clientH) {
            backBuffer = ImageBuffer::Create(clientW, clientH);
            if (backBuffer.Empty()) {
                return;
            }
        }

        UniqueHDC memDC(::CreateCompatibleDC(referenceDC));
        if (!memDC) {
            return;
        }
        HGDIOBJ oldBmp = ::SelectObject(memDC.get(), backBuffer.Bitmap());

        {
            Gdiplus::Bitmap canvasBmp(
                clientW,
                clientH,
                backBuffer.Stride(),
                PixelFormat32bppARGB,
                backBuffer.Pixels());
            Gdiplus::Graphics g(&canvasBmp);
            g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

            g.Clear(theme::ToGdiplusColor(theme::kBgWindow));

            // Row 1: Capture elevated apps
            {
                const RECT pillRc = GetStatusPillRect();
                const RECT toggleRc = GetToggleRectForRow(0);
                const bool hoverToggle = (hoveredControl == HitControl::ElevationToggle);
                const bool pressToggle = (pressedControl == HitControl::ElevationToggle) && hoverToggle;

                DrawRowCard(
                    g,
                    memDC.get(),
                    0,
                    L"管理者権限アプリ上でも撮影",
                    static_cast<float>(pillRc.left),
                    hoverToggle);

                const Gdiplus::RectF pillRf = theme::ToGdiplusRectF(pillRc);
                Gdiplus::GraphicsPath pillPath;
                theme::AddRoundedRect(pillPath, pillRf, pillRf.Height * 0.5f);

                const Gdiplus::Color pillBg = isCurrentlyElevated
                    ? Gdiplus::Color(36, 34, 197, 94)
                    : Gdiplus::Color(255, 34, 40, 50);
                const Gdiplus::Color pillBorder = isCurrentlyElevated
                    ? Gdiplus::Color(115, 34, 197, 94)
                    : theme::ToGdiplusColor(theme::kBorderSubtle);
                const Gdiplus::Color pillTextColor = isCurrentlyElevated
                    ? theme::ToGdiplusColor(theme::RgbHex(0x4A, 0xDE, 0x80))
                    : theme::ToGdiplusColor(theme::kTextSecondary);

                Gdiplus::SolidBrush pillBrush(pillBg);
                g.FillPath(&pillBrush, &pillPath);
                Gdiplus::Pen pillPen(pillBorder, 1.0f);
                g.DrawPath(&pillPen, &pillPath);

                Gdiplus::Font pillFont(memDC.get(), fontPill.get());
                Gdiplus::SolidBrush pillTextBrush(pillTextColor);
                Gdiplus::StringFormat sf;
                sf.SetAlignment(Gdiplus::StringAlignmentCenter);
                sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
                sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
                g.DrawString(
                    isCurrentlyElevated ? L"管理者" : L"通常",
                    -1,
                    &pillFont,
                    pillRf,
                    &sf,
                    &pillTextBrush);

                DrawToggleSwitch(
                    g,
                    theme::ToGdiplusRectF(toggleRc),
                    settings.captureElevatedApps,
                    hoverToggle,
                    pressToggle,
                    dpiScale);
            }

            // Row 2: Gallery auto-hide segmented control
            {
                const RECT trackRc = GetSegmentedTrackRect();
                const bool hoverAnySeg = IsSegmentControl(hoveredControl);

                DrawRowCard(
                    g,
                    memDC.get(),
                    1,
                    L"ギャラリー自動非表示",
                    static_cast<float>(trackRc.left),
                    hoverAnySeg);

                const Gdiplus::RectF trackRf = theme::ToGdiplusRectF(trackRc);
                Gdiplus::GraphicsPath trackPath;
                theme::AddRoundedRect(trackPath, trackRf, ScaleF(theme::kRadiusMedium));

                Gdiplus::SolidBrush trackBg(theme::ToGdiplusColor(theme::kBgWindow));
                g.FillPath(&trackBg, &trackPath);
                Gdiplus::Pen trackBorder(theme::ToGdiplusColor(theme::kBorderSubtle), 1.0f);
                g.DrawPath(&trackBorder, &trackPath);

                Gdiplus::Font segFont(memDC.get(), fontSegment.get());
                Gdiplus::StringFormat sf;
                sf.SetAlignment(Gdiplus::StringAlignmentCenter);
                sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
                sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

                for (int i = 0; i < kSegmentCount; ++i) {
                    const RECT segRc = GetSegmentItemRect(i);
                    const Gdiplus::RectF segRf = theme::ToGdiplusRectF(segRc);
                    const HitControl segCtrl = ControlFromSegmentIndex(i);
                    const bool active = (settings.galleryAutoHideMs == kAutoHideValuesMs[static_cast<size_t>(i)]);
                    const bool hovered = (hoveredControl == segCtrl);
                    const bool pressed = (pressedControl == segCtrl) && hovered;

                    if (active || hovered || pressed) {
                        Gdiplus::Color segFill;
                        if (active) {
                            if (pressed) {
                                segFill = theme::ToGdiplusColor(theme::RgbHex(0x25, 0x63, 0xEB));
                            } else if (hovered) {
                                segFill = theme::ToGdiplusColor(theme::kAccentHover);
                            } else {
                                segFill = theme::ToGdiplusColor(theme::kAccent);
                            }
                        } else if (pressed) {
                            segFill = theme::ToGdiplusColor(theme::kBgSurfaceActive);
                        } else {
                            segFill = theme::ToGdiplusColor(theme::kBgSurfaceHover);
                        }

                        Gdiplus::GraphicsPath segPath;
                        theme::AddRoundedRect(segPath, segRf, ScaleF(theme::kRadiusSmall));
                        Gdiplus::SolidBrush segBrush(segFill);
                        g.FillPath(&segBrush, &segPath);
                    }

                    const Gdiplus::Color textColor = (active || hovered)
                        ? theme::ToGdiplusColor(theme::kTextPrimary)
                        : theme::ToGdiplusColor(theme::kTextSecondary);
                    Gdiplus::SolidBrush textBrush(textColor);
                    g.DrawString(
                        kAutoHideLabels[static_cast<size_t>(i)],
                        -1,
                        &segFont,
                        segRf,
                        &sf,
                        &textBrush);
                }
            }

            // Row 3: Launch at Windows startup
            {
                const RECT toggleRc = GetToggleRectForRow(2);
                const bool hoverToggle = (hoveredControl == HitControl::StartupToggle);
                const bool pressToggle = (pressedControl == HitControl::StartupToggle) && hoverToggle;

                DrawRowCard(
                    g,
                    memDC.get(),
                    2,
                    L"Windows 起動時に自動起動",
                    static_cast<float>(toggleRc.left),
                    hoverToggle);

                DrawToggleSwitch(
                    g,
                    theme::ToGdiplusRectF(toggleRc),
                    settings.launchAtStartup,
                    hoverToggle,
                    pressToggle,
                    dpiScale);
            }
        }

        ::SelectObject(memDC.get(), oldBmp);
    }

    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = ::BeginPaint(hwnd, &ps);
                RenderToBackBuffer(hdc);
                if (!backBuffer.Empty()) {
                    UniqueHDC memDC(::CreateCompatibleDC(hdc));
                    if (memDC) {
                        HGDIOBJ old = ::SelectObject(memDC.get(), backBuffer.Bitmap());
                        ::BitBlt(hdc, 0, 0, clientW, clientH, memDC.get(), 0, 0, SRCCOPY);
                        ::SelectObject(memDC.get(), old);
                    }
                }
                ::EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_SIZE: {
                clientW = LOWORD(lParam);
                clientH = HIWORD(lParam);
                backBuffer.Reset();
                Invalidate();
                return 0;
            }

            case WM_DPICHANGED: {
                const UINT newDpi = HIWORD(wParam);
                dpiScale = (newDpi > 0) ? (static_cast<float>(newDpi) / 96.0f) : GetWindowDpiScale(hwnd);
                RecreateFonts();

                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                if (suggested) {
                    ::SetWindowPos(
                        hwnd,
                        nullptr,
                        suggested->left,
                        suggested->top,
                        suggested->right - suggested->left,
                        suggested->bottom - suggested->top,
                        SWP_NOZORDER | SWP_NOACTIVATE);
                }
                Invalidate();
                return 0;
            }

            case WM_SETCURSOR: {
                if (LOWORD(lParam) == HTCLIENT) {
                    const wchar_t* cursorId = (hoveredControl != HitControl::None || pressedControl != HitControl::None)
                        ? IDC_HAND
                        : IDC_ARROW;
                    ::SetCursor(::LoadCursorW(nullptr, cursorId));
                    return TRUE;
                }
                break;
            }

            case WM_MOUSEMOVE: {
                const int x = GET_X_LPARAM(lParam);
                const int y = GET_Y_LPARAM(lParam);
                ArmMouseLeaveTracking();

                const HitControl hit = HitTestControl(x, y);
                if (hit != hoveredControl) {
                    hoveredControl = hit;
                    Invalidate();
                }
                return 0;
            }

            case WM_MOUSELEAVE: {
                trackingMouseLeave = false;
                if (hoveredControl != HitControl::None) {
                    hoveredControl = HitControl::None;
                    Invalidate();
                }
                return 0;
            }

            case WM_LBUTTONDOWN: {
                ::SetFocus(hwnd);
                const int x = GET_X_LPARAM(lParam);
                const int y = GET_Y_LPARAM(lParam);
                const HitControl hit = HitTestControl(x, y);
                if (hit != HitControl::None) {
                    pressedControl = hit;
                    ::SetCapture(hwnd);
                    Invalidate();
                }
                return 0;
            }

            case WM_LBUTTONUP: {
                const int x = GET_X_LPARAM(lParam);
                const int y = GET_Y_LPARAM(lParam);

                // Copy pressed state and clear member BEFORE ReleaseCapture() so WM_CAPTURECHANGED never swallows clicks.
                const HitControl releasedControl = pressedControl;
                pressedControl = HitControl::None;

                if (::GetCapture() == hwnd) {
                    ::ReleaseCapture();
                }

                Invalidate();
                if (releasedControl != HitControl::None && HitTestControl(x, y) == releasedControl) {
                    ActivateControl(releasedControl);
                }
                return 0;
            }

            case WM_CAPTURECHANGED: {
                if (pressedControl != HitControl::None) {
                    pressedControl = HitControl::None;
                    Invalidate();
                }
                return 0;
            }

            case WM_KEYDOWN: {
                if (wParam == VK_ESCAPE) {
                    if (owner) {
                        owner->CloseAndRelease();
                    }
                    return 0;
                }
                break;
            }

            case WM_CLOSE: {
                if (owner) {
                    owner->CloseAndRelease();
                }
                return 0;
            }

            default:
                break;
        }
        return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }
};

SettingsWindow::SettingsWindow() = default;

SettingsWindow::~SettingsWindow() {
    if (!impl_) {
        return;
    }
    impl_->releasing = true;
    if (impl_->hwnd && ::IsWindow(impl_->hwnd)) {
        ::DestroyWindow(impl_->hwnd);
        impl_->hwnd = nullptr;
    }
    impl_->backBuffer.Reset();
    impl_->fontLabel.reset();
    impl_->fontPill.reset();
    impl_->fontSegment.reset();
    impl_->gdipScope.reset();
    impl_.reset();
}

bool SettingsWindow::Open(
    HINSTANCE hInst,
    HWND ownerHwnd,
    const AppSettings& currentSettings,
    bool isCurrentlyElevated,
    const SettingsCallbacks& callbacks) {
    if (impl_ && impl_->hwnd && ::IsWindow(impl_->hwnd)) {
        impl_->settings = currentSettings;
        impl_->isCurrentlyElevated = isCurrentlyElevated;
        impl_->callbacks = callbacks;
        impl_->hoveredControl = HitControl::None;
        impl_->pressedControl = HitControl::None;
        impl_->Invalidate();
        ::ShowWindow(impl_->hwnd, SW_SHOW);
        ::SetForegroundWindow(impl_->hwnd);
        ::UpdateWindow(impl_->hwnd);
        return true;
    }

    if (!hInst) {
        hInst = ::GetModuleHandleW(nullptr);
    }
    if (!Impl::RegisterWindowClass(hInst)) {
        return false;
    }

    auto state = std::make_unique<Impl>();
    state->owner = this;
    state->hInst = hInst;
    state->settings = currentSettings;
    state->isCurrentlyElevated = isCurrentlyElevated;
    state->callbacks = callbacks;
    state->gdipScope.emplace();
    if (!state->gdipScope->IsActive()) {
        return false;
    }

    HMONITOR monitor = nullptr;
    if (ownerHwnd && ::IsWindow(ownerHwnd) && ::IsWindowVisible(ownerHwnd)) {
        monitor = ::MonitorFromWindow(ownerHwnd, MONITOR_DEFAULTTOPRIMARY);
    }
    if (!monitor) {
        POINT cursorPt{};
        if (::GetCursorPos(&cursorPt)) {
            monitor = ::MonitorFromPoint(cursorPt, MONITOR_DEFAULTTOPRIMARY);
        }
    }
    if (!monitor) {
        monitor = ::MonitorFromWindow(::GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(monitor, &mi)) {
        mi.rcWork = RECT{0, 0, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN)};
    }

    const int probeX = static_cast<int>((mi.rcWork.left + mi.rcWork.right) / 2);
    const int probeY = static_cast<int>((mi.rcWork.top + mi.rcWork.bottom) / 2);

    HWND created = ::CreateWindowExW(
        0,
        kSettingsWindowClass,
        kSettingsWindowTitle,
        kWindowStyle,
        probeX,
        probeY,
        100,
        100,
        ownerHwnd,
        nullptr,
        hInst,
        state.get());
    if (!created) {
        return false;
    }

    EnableDarkRoundedWindow(created, true);

    const UINT dpi = ::GetDpiForWindow(created);
    state->dpiScale = GetWindowDpiScale(created);
    state->RecreateFonts();

    const int desiredClientW = ScaleDip(kClientWidthDip, state->dpiScale);
    const int desiredClientH = ScaleDip(kClientHeightDip, state->dpiScale);
    int winW = desiredClientW;
    int winH = desiredClientH;
    ComputeWindowSizeForClient(desiredClientW, desiredClientH, dpi > 0 ? dpi : 96u, winW, winH);

    const int workW = static_cast<int>(mi.rcWork.right - mi.rcWork.left);
    const int workH = static_cast<int>(mi.rcWork.bottom - mi.rcWork.top);
    const int finalW = (std::min)(winW, (std::max)(240, workW));
    const int finalH = (std::min)(winH, (std::max)(200, workH));
    const int finalX = static_cast<int>(mi.rcWork.left) + (workW - finalW) / 2;
    const int finalY = static_cast<int>(mi.rcWork.top) + (workH - finalH) / 2;

    ::SetWindowPos(
        created,
        nullptr,
        finalX,
        finalY,
        finalW,
        finalH,
        SWP_NOZORDER | SWP_NOACTIVATE);

    RECT clientRc{};
    ::GetClientRect(created, &clientRc);
    state->clientW = clientRc.right - clientRc.left;
    state->clientH = clientRc.bottom - clientRc.top;

    impl_ = std::move(state);

    ::ShowWindow(impl_->hwnd, SW_SHOW);
    ::SetForegroundWindow(impl_->hwnd);
    ::UpdateWindow(impl_->hwnd);
    return true;
}

void SettingsWindow::CloseAndRelease() {
    if (!impl_ || impl_->releasing) {
        return;
    }
    impl_->releasing = true;

    std::unique_ptr<Impl> doomed = std::move(impl_);
    auto onClosed = std::move(doomed->callbacks.onClosed);

    if (doomed->hwnd && ::IsWindow(doomed->hwnd)) {
        ::DestroyWindow(doomed->hwnd);
        doomed->hwnd = nullptr;
    }

    doomed->backBuffer.Reset();
    doomed->fontLabel.reset();
    doomed->fontPill.reset();
    doomed->fontSegment.reset();
    doomed->gdipScope.reset();
    doomed.reset();

    if (onClosed) {
        onClosed();
    }
}

bool SettingsWindow::IsOpen() const noexcept {
    return impl_ != nullptr && impl_->hwnd != nullptr && ::IsWindow(impl_->hwnd) != FALSE;
}

HWND SettingsWindow::Handle() const noexcept {
    return IsOpen() ? impl_->hwnd : nullptr;
}

}  // namespace pellic
