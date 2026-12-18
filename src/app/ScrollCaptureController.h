#pragma once

#include "pikasnip/capture/CaptureEngine.h"
#include "pikasnip/capture/CapturedFrame.h"
#include "pikasnip/capture/ScrollStitcher.h"
#include "pikasnip/platform/Dpi.h"

#include <windows.h>

#include <functional>
#include <string_view>

namespace pikasnip::app {

/// Orchestrates automatic wheel scrolling and manual fallback on top of
/// ScrollStitcher using owner-window timer/hotkey messages. No UI or clipboard
/// work happens here; callers supply finished/status/stopped callbacks.
class ScrollCaptureController {
public:
    using FinishedCallback = std::function<void(pikasnip::capture::CapturedFrame&&, pikasnip::platform::RectI)>;
    using StatusCallback = std::function<void(std::wstring_view, bool isError)>;
    using StoppedCallback = std::function<void()>;
    static constexpr UINT kTimerId = 0x5110;
    static constexpr int kHotkeyEsc = 0x5101;
    static constexpr int kHotkeyEnter = 0x5102;

    ScrollCaptureController() = default;
    ~ScrollCaptureController();

    ScrollCaptureController(const ScrollCaptureController&) = delete;
    ScrollCaptureController& operator=(const ScrollCaptureController&) = delete;

    bool Start(HINSTANCE hInstance, HWND owner, pikasnip::platform::RectI region,
               pikasnip::capture::CaptureEngine& capture,
               FinishedCallback onFinished, StatusCallback onStatus,
               StoppedCallback onStopped = {});
    void Cancel();
    void Shutdown() noexcept;
    [[nodiscard]] bool IsActive() const noexcept;
    bool HandleTimer(WPARAM wParam);
    bool HandleHotkey(WPARAM wParam);

private:
    enum class State {
        Idle,
        InitialWait,
        AutoScroll,
        Settle,
        Manual
    };

    [[nodiscard]] bool CaptureRegion(pikasnip::capture::CapturedFrame& out) const;
    [[nodiscard]] bool ValidateWheelTarget() const noexcept;
    bool ArmTimer(UINT delayMs) noexcept;
    void RestoreCursor() noexcept;
    void UnregisterHotkeys() noexcept;
    void CleanupResources() noexcept;

    void FailSession(std::wstring_view message, bool isError);
    void FinishCapture(std::wstring_view message = {}, bool isError = false);
    void FinishManualCapture();
    void OnInitialTimer();
    void OnAutoTimer();
    void StartAutoAttempt();
    void OnSettleTimer();
    void HandleAutoResult(pikasnip::capture::CapturedFrame frame);
    void HandleNoMovementAttempt();
    void UpdateAdaptiveNotches(int shiftPx) noexcept;
    void EnterManualFallback();
    void OnManualTimer();

    HWND owner_ = nullptr;
    HWND targetRoot_ = nullptr;
    pikasnip::capture::CaptureEngine* capture_ = nullptr;
    pikasnip::platform::RectI region_{};
    FinishedCallback onFinished_;
    StatusCallback onStatus_;
    StoppedCallback onStopped_;
    State state_ = State::Idle;

    POINT savedCursor_{};
    bool cursorSaved_ = false;

    pikasnip::capture::ScrollStitcher stitcher_;

    pikasnip::capture::CapturedFrame settlePrevFrame_{};
    bool settleHavePrevFrame_ = false;
    ULONGLONG settleStartTick_ = 0;

    pikasnip::capture::CapturedFrame manualPrevFrame_{};
    bool manualHavePrevFrame_ = false;
    bool manualHotkeysAvailable_ = false;
    ULONGLONG manualLastActivityTick_ = 0;

    bool hotkeyEscRegistered_ = false;
    bool hotkeyEnterRegistered_ = false;
    int notches_ = 3;
    int noMoveAttempts_ = 0;
};

} // namespace pikasnip::app
