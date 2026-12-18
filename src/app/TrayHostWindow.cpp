#include "TrayHostWindow.h"
#include "pikasnip/platform/Clipboard.h"
#include "pikasnip/platform/Dpi.h"
#include "pikasnip/platform/StartupManager.h"

#include <shellapi.h>
#include <shellscalingapi.h>

#include <array>
#include <new>
#include <utility>

namespace pikasnip::app {

namespace {

constexpr wchar_t kTrayHostClassName[] = L"OZLab_PikaSnip_TrayHost";
constexpr UINT kTrayCallbackMsg = WM_APP + 101;
constexpr UINT kPinCleanupMsg = WM_APP + 105;
constexpr UINT kTrayIconId = 1;
constexpr UINT_PTR kDelayCaptureTimerId = 10;
constexpr int kAppIconResourceId = 101;

enum MenuCommandId : UINT {
    IDM_CAPTURE_NOW = 1001,
    IDM_DELAY_3S = 1002,
    IDM_DELAY_5S = 1003,
    IDM_RUN_AT_STARTUP = 1004,
    IDM_EXIT = 1005,
    IDM_QUICK_OCR = 1006,
    IDM_PIN_CLIPBOARD = 1007,
    IDM_CLOSE_ALL_PINS = 1008,
    IDM_SCROLL_CAPTURE = 1009
};

// Non-command owner-draw IDs (header/separators). Never dispatched in WM_COMMAND.
enum TrayDecorId : UINT {
    IDM_TRAY_HEADER = 2001,
    IDM_TRAY_SEP_TOP = 2002,
    IDM_TRAY_SEP_MID = 2003,
    IDM_TRAY_SEP_BOTTOM = 2004
};

struct TrayMenuDrawItem {
    enum class Kind { Header, Item, Separator };
    const wchar_t* text = nullptr;
    Kind kind = Kind::Item;
    bool checked = false;
};

// Dark tray menu palette (matches overlay/toast).
constexpr COLORREF kTrayMenuBg = RGB(0x1E, 0x1E, 0x1E);
constexpr COLORREF kTrayMenuHover = RGB(0x2D, 0x2D, 0x30);
constexpr COLORREF kTrayMenuBorder = RGB(0x3A, 0x3A, 0x3A);
constexpr COLORREF kTrayMenuText = RGB(0xE5, 0xE7, 0xEB);
constexpr COLORREF kTrayMenuHeaderText = RGB(0xF9, 0xFA, 0xFB);
constexpr COLORREF kTrayMenuAccent = RGB(0x38, 0xBD, 0xF8);

UINT MonitorDpiForPoint(POINT pt) noexcept {
    HMONITOR monitor = ::MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    if (monitor != nullptr) {
        UINT dpiX = 0;
        UINT dpiY = 0;
        if (SUCCEEDED(::GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) &&
            dpiX != 0) {
            return dpiX;
        }
    }
    const UINT sysDpi = ::GetDpiForSystem();
    return sysDpi != 0 ? sysDpi : 96U;
}

bool RegisterTrayHostClass(HINSTANCE hInstance, WNDPROC wndProc) noexcept {
    WNDCLASSEXW wc{};
    if (::GetClassInfoExW(hInstance, kTrayHostClassName, &wc)) {
        return true;
    }

    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kTrayHostClassName;
    return ::RegisterClassExW(&wc) != 0;
}

} // namespace

LRESULT CALLBACK TrayHostWindow::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        auto* self = static_cast<TrayHostWindow*>(cs->lpCreateParams);
        if (self != nullptr) {
            self->hwnd_ = hwnd;
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
    }
    auto* self = reinterpret_cast<TrayHostWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

TrayHostWindow::TrayHostWindow(
    HINSTANCE hInstance,
    pikasnip::platform::D2dContext& d2d,
    pikasnip::platform::AppSettings settings)
    : hInstance_(hInstance),
      d2d_(d2d),
      settings_(std::move(settings)),
      overlay_(d2d),
      pinManager_(d2d),
      toast_(d2d) {
    overlay_.SetPinCallback(
        [this](pikasnip::capture::CapturedFrame&& frame, pikasnip::platform::RectI region) {
            PinFrame(std::move(frame), POINT{region.left, region.top});
        });
    overlay_.SetOcrCallback(
        [this](pikasnip::capture::CapturedFrame&& frame) {
            RunOcrOnFrame(std::move(frame));
        });
    overlay_.SetScrollCallback(
        [this](pikasnip::platform::RectI region) {
            StartScrollCapture(region);
        });
}

TrayHostWindow::~TrayHostWindow() {
    Destroy();
}

bool TrayHostWindow::Create() {
    if (hwnd_ != nullptr) {
        return true;
    }
    if (!RegisterTrayHostClass(hInstance_, &TrayHostWindow::WindowProc)) {
        return false;
    }

    taskbarCreatedMsg_ = ::RegisterWindowMessageW(L"TaskbarCreated");

    trayIcon_ = static_cast<HICON>(::LoadImageW(
        hInstance_,
        MAKEINTRESOURCEW(kAppIconResourceId),
        IMAGE_ICON,
        ::GetSystemMetrics(SM_CXSMICON),
        ::GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR));
    ownsTrayIcon_ = (trayIcon_ != nullptr);
    if (trayIcon_ == nullptr) {
        trayIcon_ = ::LoadIconW(nullptr, IDI_APPLICATION);
    }

    hwnd_ = ::CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kTrayHostClassName,
        L"PikaSnip",
        WS_POPUP,
        0,
        0,
        0,
        0,
        nullptr,
        nullptr,
        hInstance_,
        this);
    if (hwnd_ == nullptr) {
        return false;
    }

    (void)AddTrayIcon();
    hotkeys_.RegisterConfiguredHotkeys(hwnd_, settings_);
    return true;
}

void TrayHostWindow::Destroy() noexcept {
    scrollCapture_.Shutdown();
    overlay_.Close(false);
    toast_.Close();
    pinManager_.CloseAll();
    hotkeys_.UnregisterAll();
    RemoveTrayIcon();

    if (hwnd_ != nullptr) {
        ::KillTimer(hwnd_, kDelayCaptureTimerId);
        ::DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }

    if (trayIcon_ != nullptr) {
        if (ownsTrayIcon_) {
            ::DestroyIcon(trayIcon_);
        }
        trayIcon_ = nullptr;
        ownsTrayIcon_ = false;
    }

    if (trayMenuFont_ != nullptr) {
        ::DeleteObject(trayMenuFont_);
        trayMenuFont_ = nullptr;
    }
    trayMenuFontDpi_ = 0;
}

bool TrayHostWindow::AddTrayIcon() noexcept {
    if (hwnd_ == nullptr) {
        return false;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = kTrayCallbackMsg;
    nid.hIcon = trayIcon_;
    ::lstrcpynW(nid.szTip, L"PikaSnip", static_cast<int>(std::size(nid.szTip)));

    trayIconAdded_ = ::Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    trayVersion4_ = false;
    if (trayIconAdded_) {
        nid.uVersion = NOTIFYICON_VERSION_4;
        trayVersion4_ = ::Shell_NotifyIconW(NIM_SETVERSION, &nid) != FALSE;
    }
    return trayIconAdded_;
}

void TrayHostWindow::RemoveTrayIcon() noexcept {
    if (!trayIconAdded_ || hwnd_ == nullptr) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    ::Shell_NotifyIconW(NIM_DELETE, &nid);
    trayIconAdded_ = false;
}

void TrayHostWindow::EnsureTrayMenuFont(UINT dpi) noexcept {
    if (trayMenuFont_ != nullptr && trayMenuFontDpi_ == dpi) {
        return;
    }
    if (trayMenuFont_ != nullptr) {
        ::DeleteObject(trayMenuFont_);
        trayMenuFont_ = nullptr;
    }
    const int pxHeight = -::MulDiv(9, static_cast<int>(dpi != 0 ? dpi : 96U), 72);
    trayMenuFont_ = ::CreateFontW(
        pxHeight,
        0,
        0,
        0,
        FW_NORMAL,
        FALSE,
        FALSE,
        FALSE,
        DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        L"Segoe UI");
    trayMenuFontDpi_ = dpi;
}

void TrayHostWindow::MeasureTrayMenuItem(HWND hwnd, LPMEASUREITEMSTRUCT mis) noexcept {
    using pikasnip::platform::ScaleForDpi;
    const auto* draw = reinterpret_cast<const TrayMenuDrawItem*>(mis->itemData);
    const UINT dpi = trayMenuFontDpi_ != 0 ? trayMenuFontDpi_ : 96U;

    if (draw == nullptr || draw->kind == TrayMenuDrawItem::Kind::Separator) {
        mis->itemWidth = 0;
        mis->itemHeight = static_cast<UINT>(ScaleForDpi(9, dpi));
        return;
    }
    if (draw->kind == TrayMenuDrawItem::Kind::Header) {
        mis->itemWidth = static_cast<UINT>(ScaleForDpi(220, dpi));
        mis->itemHeight = static_cast<UINT>(ScaleForDpi(30, dpi));
        return;
    }

    int textW = 0;
    int textH = 0;
    HDC hdc = ::GetDC(hwnd);
    if (hdc != nullptr) {
        HGDIOBJ old = nullptr;
        if (trayMenuFont_ != nullptr) {
            old = ::SelectObject(hdc, trayMenuFont_);
        }
        SIZE sz{};
        if (draw->text != nullptr &&
            ::GetTextExtentPoint32W(hdc, draw->text, static_cast<int>(::lstrlenW(draw->text)), &sz)) {
            textW = sz.cx;
            textH = sz.cy;
        }
        if (old != nullptr) {
            ::SelectObject(hdc, old);
        }
        ::ReleaseDC(hwnd, hdc);
    }

    const int32_t minH = ScaleForDpi(26, dpi);
    const int32_t paddedH = textH + ScaleForDpi(8, dpi);
    const int32_t width =
        textW + ScaleForDpi(28, dpi) + ScaleForDpi(16, dpi);
    const int32_t minW = ScaleForDpi(220, dpi);
    mis->itemWidth = static_cast<UINT>(width > minW ? width : minW);
    mis->itemHeight = static_cast<UINT>(paddedH > minH ? paddedH : minH);
}

void TrayHostWindow::DrawTrayMenuItem(LPDRAWITEMSTRUCT dis) noexcept {
    using pikasnip::platform::ScaleForDpi;
    const auto* draw = reinterpret_cast<const TrayMenuDrawItem*>(dis->itemData);
    if (draw == nullptr) {
        return;
    }
    const UINT dpi = trayMenuFontDpi_ != 0 ? trayMenuFontDpi_ : 96U;
    const RECT& rc = dis->rcItem;

    HBRUSH bg = ::CreateSolidBrush(
        (draw->kind == TrayMenuDrawItem::Kind::Item &&
         (dis->itemState & ODS_SELECTED) != 0 &&
         (dis->itemState & ODS_DISABLED) == 0)
            ? kTrayMenuHover
            : kTrayMenuBg);
    if (bg != nullptr) {
        ::FillRect(dis->hDC, &rc, bg);
        ::DeleteObject(bg);
    }

    if (draw->kind == TrayMenuDrawItem::Kind::Separator) {
        const int insetL = ScaleForDpi(28, dpi);
        const int insetR = ScaleForDpi(16, dpi);
        const int y = (rc.top + rc.bottom) / 2;
        HPEN pen = ::CreatePen(PS_SOLID, 1, kTrayMenuBorder);
        if (pen != nullptr) {
            HGDIOBJ old = ::SelectObject(dis->hDC, pen);
            ::MoveToEx(dis->hDC, rc.left + insetL, y, nullptr);
            ::LineTo(dis->hDC, rc.right - insetR, y);
            ::SelectObject(dis->hDC, old);
            ::DeleteObject(pen);
        }
        return;
    }

    const int oldBk = ::SetBkMode(dis->hDC, TRANSPARENT);
    const COLORREF oldFg = ::GetTextColor(dis->hDC);
    HGDIOBJ oldFont = nullptr;
    if (trayMenuFont_ != nullptr) {
        oldFont = ::SelectObject(dis->hDC, trayMenuFont_);
    }

    if (draw->kind == TrayMenuDrawItem::Kind::Header) {
        // Accent bar on the left.
        const int barW = ScaleForDpi(3, dpi);
        const int barH = (rc.bottom - rc.top) - ScaleForDpi(12, dpi);
        const int barX = rc.left + ScaleForDpi(12, dpi);
        const int barY = rc.top + ((rc.bottom - rc.top) - barH) / 2;
        HBRUSH accent = ::CreateSolidBrush(kTrayMenuAccent);
        if (accent != nullptr) {
            RECT bar{barX, barY, barX + barW, barY + barH};
            ::FillRect(dis->hDC, &bar, accent);
            ::DeleteObject(accent);
        }
        ::SetTextColor(dis->hDC, kTrayMenuHeaderText);
        RECT textRc{barX + barW + ScaleForDpi(10, dpi), rc.top, rc.right - ScaleForDpi(8, dpi), rc.bottom};
        ::DrawTextW(
            dis->hDC,
            draw->text,
            -1,
            &textRc,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    } else {
        const int gutter = ScaleForDpi(28, dpi);
        if (draw->checked) {
            // Accent check mark in the left gutter.
            HPEN pen = ::CreatePen(PS_SOLID, ScaleForDpi(2, dpi) < 2 ? 2 : ScaleForDpi(2, dpi), kTrayMenuAccent);
            if (pen != nullptr) {
                HGDIOBJ old = ::SelectObject(dis->hDC, pen);
                const int cx = rc.left + gutter / 2;
                const int cy = (rc.top + rc.bottom) / 2;
                const int s = ScaleForDpi(5, dpi);
                ::MoveToEx(dis->hDC, cx - s, cy, nullptr);
                ::LineTo(dis->hDC, cx - s / 3, cy + s / 2);
                ::LineTo(dis->hDC, cx + s, cy - s);
                ::SelectObject(dis->hDC, old);
                ::DeleteObject(pen);
            }
        }
        ::SetTextColor(dis->hDC, kTrayMenuText);
        RECT textRc{rc.left + gutter, rc.top, rc.right - ScaleForDpi(16, dpi), rc.bottom};
        ::DrawTextW(
            dis->hDC,
            draw->text,
            -1,
            &textRc,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    }

    if (oldFont != nullptr) {
        ::SelectObject(dis->hDC, oldFont);
    }
    ::SetTextColor(dis->hDC, oldFg);
    ::SetBkMode(dis->hDC, oldBk);
}

void TrayHostWindow::ShowContextMenu() {
    POINT pt{};
    if (!::GetCursorPos(&pt)) {
        pt = POINT{0, 0};
    }
    const UINT dpi = MonitorDpiForPoint(pt);
    EnsureTrayMenuFont(dpi);

    // Draw data lives on this stack frame; TrackPopupMenu blocks until the
    // menu dismisses, so every pointer stays valid until DestroyMenu returns.
    std::array<TrayMenuDrawItem, 13> draw{};
    size_t count = 0;
    bool appendOk = true;
    auto push = [&](UINT id, UINT flags, TrayMenuDrawItem item, HMENU menu) {
        if (!appendOk || count >= draw.size()) {
            appendOk = false;
            return;
        }
        draw[count] = item;
        if (::AppendMenuW(
                menu,
                flags | MF_OWNERDRAW,
                id,
                reinterpret_cast<LPCWSTR>(&draw[count])) == FALSE) {
            appendOk = false;
            return;
        }
        ++count;
    };

    const bool startupEnabled = pikasnip::platform::IsStartupEnabled();
    const bool hasPins = pinManager_.count() > 0U;
    const size_t expected =
        hasPins ? draw.size() : draw.size() - 1U;

    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    push(IDM_TRAY_HEADER, MF_DISABLED, TrayMenuDrawItem{L"PikaSnip", TrayMenuDrawItem::Kind::Header, false}, menu);
    push(IDM_TRAY_SEP_TOP, MF_DISABLED, TrayMenuDrawItem{nullptr, TrayMenuDrawItem::Kind::Separator, false}, menu);
    push(IDM_CAPTURE_NOW, 0, TrayMenuDrawItem{L"Capture Now (PrtSc / Alt+A)", TrayMenuDrawItem::Kind::Item, false}, menu);
    push(IDM_SCROLL_CAPTURE, 0, TrayMenuDrawItem{L"Scrolling Capture...", TrayMenuDrawItem::Kind::Item, false}, menu);
    push(IDM_QUICK_OCR, 0, TrayMenuDrawItem{L"Quick OCR (Alt+T)", TrayMenuDrawItem::Kind::Item, false}, menu);
    push(IDM_PIN_CLIPBOARD, 0, TrayMenuDrawItem{L"Pin Clipboard (Alt+P)", TrayMenuDrawItem::Kind::Item, false}, menu);
    push(IDM_DELAY_3S, 0, TrayMenuDrawItem{L"Delayed Capture (3s)", TrayMenuDrawItem::Kind::Item, false}, menu);
    push(IDM_DELAY_5S, 0, TrayMenuDrawItem{L"Delayed Capture (5s)", TrayMenuDrawItem::Kind::Item, false}, menu);
    if (hasPins) {
        push(IDM_CLOSE_ALL_PINS, 0, TrayMenuDrawItem{L"Close All Pins", TrayMenuDrawItem::Kind::Item, false}, menu);
    }
    push(IDM_TRAY_SEP_MID, MF_DISABLED, TrayMenuDrawItem{nullptr, TrayMenuDrawItem::Kind::Separator, false}, menu);
    push(IDM_RUN_AT_STARTUP, startupEnabled ? MF_CHECKED : MF_UNCHECKED, TrayMenuDrawItem{L"Run at Startup", TrayMenuDrawItem::Kind::Item, startupEnabled}, menu);
    push(IDM_TRAY_SEP_BOTTOM, MF_DISABLED, TrayMenuDrawItem{nullptr, TrayMenuDrawItem::Kind::Separator, false}, menu);
    push(IDM_EXIT, 0, TrayMenuDrawItem{L"Exit", TrayMenuDrawItem::Kind::Item, false}, menu);

    if (!appendOk || count != expected) {
        ::DestroyMenu(menu);
        return;
    }

    const HBRUSH bgBrush = ::CreateSolidBrush(kTrayMenuBg);
    if (bgBrush != nullptr) {
        MENUINFO mi{};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIM_BACKGROUND;
        mi.hbrBack = bgBrush;
        (void)::SetMenuInfo(menu, &mi);
    }

    ::SetForegroundWindow(hwnd_);
    ::TrackPopupMenu(
        menu,
        TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
        pt.x,
        pt.y,
        0,
        hwnd_,
        nullptr);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    ::DestroyMenu(menu);
    if (bgBrush != nullptr) {
        ::DeleteObject(bgBrush);
    }
}

void TrayHostWindow::ScheduleCapture(int delaySeconds) {
    if (hwnd_ == nullptr) {
        return;
    }
    if (scrollCapture_.IsActive()) {
        return;
    }
    ::KillTimer(hwnd_, kDelayCaptureTimerId);
    if (delaySeconds <= 0) {
        StartCaptureNow();
        return;
    }
    ::SetTimer(hwnd_, kDelayCaptureTimerId, static_cast<UINT>(delaySeconds * 1000), nullptr);
}

void TrayHostWindow::StartCaptureNow(pikasnip::overlay::OverlayMode mode) {
    if (overlay_.isOpen() || scrollCapture_.IsActive()) {
        return;
    }

    pikasnip::capture::WindowDetector detector;
    detector.Refresh(hwnd_);

    pikasnip::capture::CapturedFrame frame;
    if (!captureEngine_.CaptureAll(frame)) {
        return;
    }

    (void)overlay_.Show(
        hInstance_,
        std::move(frame),
        std::move(detector),
        [this](bool /*copied*/) {
            // Release cached DXGI/D3D11 resources and trim working set so standby RAM stays < 15 MB.
            captureEngine_.TrimStandbyResources();
            if (pinManager_.count() == 0U) {
                ::SetProcessWorkingSetSize(
                    ::GetCurrentProcess(),
                    static_cast<SIZE_T>(-1),
                    static_cast<SIZE_T>(-1));
            }
        },
        mode);
}

void TrayHostWindow::PinFromClipboard() {
    if (overlay_.isOpen() || scrollCapture_.IsActive()) {
        return;
    }
    if (!d2d_.isInitialized()) {
        (void)d2d_.Initialize();
    }

    pikasnip::platform::ClipboardImage clipImg;
    if (!pikasnip::platform::ReadImageFromClipboard(hwnd_, d2d_.wicFactory(), clipImg) ||
        !clipImg.isValid()) {
        (void)toast_.Show(hInstance_, L"No image in clipboard", true);
        return;
    }

    pikasnip::capture::CapturedFrame frame;
    frame.virtualBounds = pikasnip::platform::RectI{0, 0, clipImg.width, clipImg.height};
    frame.width = clipImg.width;
    frame.height = clipImg.height;
    frame.strideBytes = clipImg.strideBytes;
    frame.bgraPixels = std::move(clipImg.bgraPixels);
    PinFrame(std::move(frame), std::nullopt);
}

void TrayHostWindow::StartScrollCapture(pikasnip::platform::RectI region) {
    if (scrollCapture_.IsActive()) {
        return;
    }
    if (!d2d_.isInitialized()) {
        (void)d2d_.Initialize();
    }

    (void)scrollCapture_.Start(
        hInstance_,
        hwnd_,
        region,
        captureEngine_,
        [this](pikasnip::capture::CapturedFrame&& frame, pikasnip::platform::RectI doneRegion) {
            try {
                bool copied = false;
                if (frame.isValid() && d2d_.wicFactory() != nullptr) {
                    copied = pikasnip::platform::CopyImageToClipboard(
                        hwnd_,
                        d2d_.wicFactory(),
                        frame.bgraPixels.data(),
                        frame.width,
                        frame.height,
                        frame.strideBytes);
                }
                PinFrame(std::move(frame), POINT{doneRegion.left, doneRegion.top}, true);
                if (!copied) {
                    (void)toast_.Show(
                        hInstance_,
                        L"Scrolling capture pinned, but clipboard copy failed",
                        true);
                }
            } catch (const std::bad_alloc&) {
                (void)toast_.Show(
                    hInstance_,
                    L"Scrolling capture failed: out of memory.",
                    true);
                captureEngine_.TrimStandbyResources();
                if (pinManager_.count() == 0U) {
                    ::SetProcessWorkingSetSize(
                        ::GetCurrentProcess(),
                        static_cast<SIZE_T>(-1),
                        static_cast<SIZE_T>(-1));
                }
            }
        },
        [this](std::wstring_view message, bool isError) {
            const bool manualPrompt =
                message.find(L"Scroll manually") != std::wstring_view::npos;
            scrollPromptActive_ = manualPrompt;
            (void)toast_.Show(
                hInstance_,
                message,
                isError,
                manualPrompt ? 60000U : 2000U);
        },
        [this]() {
            if (scrollPromptActive_) {
                scrollPromptActive_ = false;
                toast_.Close();
            }
            captureEngine_.TrimStandbyResources();
            if (pinManager_.count() == 0U) {
                ::SetProcessWorkingSetSize(
                    ::GetCurrentProcess(),
                    static_cast<SIZE_T>(-1),
                    static_cast<SIZE_T>(-1));
            }
        });
}

void TrayHostWindow::PinFrame(
    pikasnip::capture::CapturedFrame&& frame,
    std::optional<POINT> initialPos,
    bool fitToWorkArea) {
    pikasnip::pin::PinOptions options;
    options.alwaysOnTop = true;
    options.initialPosition = initialPos;
    options.fitToWorkArea = fitToWorkArea;

    const bool ok = pinManager_.CreatePin(
        hInstance_,
        hwnd_,
        kPinCleanupMsg,
        frame,
        options,
        [this](const std::wstring& message, bool isError) {
            (void)toast_.Show(hInstance_, message, isError);
        },
        [this](pikasnip::capture::CapturedFrame&& ocrFrame) {
            RunOcrOnFrame(std::move(ocrFrame));
        });
    if (ok) {
        (void)toast_.Show(hInstance_, L"Pinned (Right-click / E: Edit, Middle-click / Esc: Close)", false);
    } else {
        (void)toast_.Show(hInstance_, L"Failed to create pin window", true);
    }
}

void TrayHostWindow::RunOcrOnFrame(pikasnip::capture::CapturedFrame&& frame) {
    const pikasnip::ocr::OcrResult res = ocrEngine_.RecognizeFrame(frame);
    if (!res.succeeded) {
        (void)toast_.Show(
            hInstance_,
            res.errorMessage.empty() ? L"OCR failed" : res.errorMessage,
            true);
    } else if (res.text.empty()) {
        (void)toast_.Show(hInstance_, L"No text detected", false);
    } else if (pikasnip::platform::CopyUnicodeTextToClipboard(hwnd_, res.text)) {
        (void)toast_.Show(
            hInstance_,
            L"Copied OCR text (" + std::to_wstring(res.text.size()) + L" chars)",
            false);
    } else {
        (void)toast_.Show(hInstance_, L"Failed to copy OCR text", true);
    }

    captureEngine_.TrimStandbyResources();
    if (pinManager_.count() == 0U) {
        ::SetProcessWorkingSetSize(
            ::GetCurrentProcess(),
            static_cast<SIZE_T>(-1),
            static_cast<SIZE_T>(-1));
    }
}

LRESULT TrayHostWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        (void)AddTrayIcon();
        return 0;
    }

    if (msg == kPinCleanupMsg) {
        pinManager_.PruneClosed();
        if (pinManager_.count() == 0U) {
            ::SetProcessWorkingSetSize(
                ::GetCurrentProcess(),
                static_cast<SIZE_T>(-1),
                static_cast<SIZE_T>(-1));
        }
        return 0;
    }

    switch (msg) {
        case kTrayCallbackMsg: {
            const UINT eventMsg = LOWORD(lParam);
            if (trayVersion4_) {
                if (eventMsg == NIN_SELECT || eventMsg == NIN_KEYSELECT) {
                    StartCaptureNow();
                    return 0;
                }
                if (eventMsg == WM_CONTEXTMENU) {
                    ShowContextMenu();
                    return 0;
                }
            } else {
                if (eventMsg == WM_LBUTTONUP) {
                    StartCaptureNow();
                    return 0;
                }
                if (eventMsg == WM_RBUTTONUP) {
                    ShowContextMenu();
                    return 0;
                }
            }
            break;
        }

        case WM_HOTKEY: {
            if (scrollCapture_.HandleHotkey(wParam)) {
                return 0;
            }
            const int id = static_cast<int>(wParam);
            if (id == kHotkeyDefaultCapture || id == kHotkeyAltCapture) {
                ScheduleCapture(settings_.delaySeconds);
            } else if (id == kHotkeyOcr) {
                StartCaptureNow(pikasnip::overlay::OverlayMode::QuickOcr);
            } else if (id == kHotkeyPin) {
                PinFromClipboard();
            }
            return 0;
        }

        case WM_TIMER: {
            if (scrollCapture_.HandleTimer(wParam)) {
                return 0;
            }
            if (wParam == kDelayCaptureTimerId) {
                ::KillTimer(hwnd, kDelayCaptureTimerId);
                StartCaptureNow();
                return 0;
            }
            break;
        }

        case WM_MEASUREITEM: {
            auto* mis = reinterpret_cast<LPMEASUREITEMSTRUCT>(lParam);
            if (mis != nullptr && mis->CtlType == ODT_MENU) {
                MeasureTrayMenuItem(hwnd, mis);
                return TRUE;
            }
            break;
        }

        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<LPDRAWITEMSTRUCT>(lParam);
            if (dis != nullptr && dis->CtlType == ODT_MENU) {
                DrawTrayMenuItem(dis);
                return TRUE;
            }
            break;
        }

        case WM_COMMAND: {
            switch (LOWORD(wParam)) {
                case IDM_CAPTURE_NOW:
                    StartCaptureNow();
                    return 0;
                case IDM_SCROLL_CAPTURE:
                    StartCaptureNow(pikasnip::overlay::OverlayMode::ScrollCapture);
                    return 0;
                case IDM_QUICK_OCR:
                    StartCaptureNow(pikasnip::overlay::OverlayMode::QuickOcr);
                    return 0;
                case IDM_PIN_CLIPBOARD:
                    PinFromClipboard();
                    return 0;
                case IDM_DELAY_3S:
                    ScheduleCapture(3);
                    return 0;
                case IDM_DELAY_5S:
                    ScheduleCapture(5);
                    return 0;
                case IDM_CLOSE_ALL_PINS:
                    pinManager_.CloseAll();
                    ::SetProcessWorkingSetSize(
                        ::GetCurrentProcess(),
                        static_cast<SIZE_T>(-1),
                        static_cast<SIZE_T>(-1));
                    return 0;
                case IDM_RUN_AT_STARTUP: {
                    const bool current = pikasnip::platform::IsStartupEnabled();
                    if (pikasnip::platform::SetStartupEnabled(!current)) {
                        settings_.runAtStartup = !current;
                        (void)pikasnip::platform::SaveSettings(settings_);
                    }
                    return 0;
                }
                case IDM_EXIT:
                    ::PostQuitMessage(0);
                    return 0;
                default:
                    break;
            }
            break;
        }

        case WM_DESTROY:
            hotkeys_.UnregisterAll();
            RemoveTrayIcon();
            break;

        case WM_NCDESTROY:
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            break;

        default:
            break;
    }

    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace pikasnip::app
