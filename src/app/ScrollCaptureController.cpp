#include "ScrollCaptureController.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <utility>

namespace pikasnip::app {
namespace {

constexpr UINT kInitialDelayMs = 150;
constexpr UINT kAutoSettleDelayMs = 180;
constexpr UINT kAutoPollMs = 80;
constexpr ULONGLONG kAutoSettleTimeoutMs = 1500;
constexpr UINT kAutoNextDelayMs = 120;
constexpr UINT kManualPollMs = 250;
constexpr ULONGLONG kManualIdleTimeoutMs = 5000;

constexpr int kInitialNotches = 3;
constexpr int kMinNotches = 1;
constexpr int kMaxNotches = 10;
constexpr int kTargetShiftPercent = 35;
constexpr int kMaxNoMoveAttempts = 2;

constexpr wchar_t kStatusAlreadyActive[] = L"Scroll capture is already active.";
constexpr wchar_t kStatusInvalidRegion[] = L"Scroll capture region is invalid or exceeds the maximum height.";
constexpr wchar_t kStatusNoTarget[] = L"No target window was found under the scroll capture region.";
constexpr wchar_t kStatusOwnProcess[] = L"Scroll capture cannot target a PikaSnip window.";
constexpr wchar_t kStatusCursorRead[] = L"Could not read the cursor position.";
constexpr wchar_t kStatusCursorMove[] = L"Could not move the cursor for scroll capture.";
constexpr wchar_t kStatusForeground[] = L"Could not focus the target window for scroll capture.";
constexpr wchar_t kStatusTimerStart[] = L"Could not start the scroll capture timer.";
constexpr wchar_t kStatusTimerContinue[] = L"Could not continue the scroll capture timer.";
constexpr wchar_t kStatusInitialCapture[] = L"Could not capture the scroll region.";
constexpr wchar_t kStatusInitFailed[] = L"Could not initialize scrolling capture for this region.";
constexpr wchar_t kStatusCapped[] = L"Scroll capture stopped at the maximum stitched image size.";
constexpr wchar_t kStatusNoOverlap[] = L"Scroll content changed too much to match; using the last good stitched image.";
constexpr wchar_t kStatusManualHotkeys[] =
    L"Auto-scroll stopped. Scroll manually; press Enter to finish or Esc to cancel (auto-finishes after 5 seconds without new rows).";
constexpr wchar_t kStatusManualIdle[] =
    L"Auto-scroll stopped. Scroll manually; capture auto-finishes after 5 seconds without new rows.";
constexpr wchar_t kStatusCancelled[] = L"Scroll capture cancelled.";
constexpr wchar_t kStatusAllocFailed[] = L"Scrolling capture failed: out of memory.";
constexpr wchar_t kStatusFinishFailed[] = L"Could not finalize the scrolling capture image.";

bool FramesEqual(
    const pikasnip::capture::CapturedFrame& a,
    const pikasnip::capture::CapturedFrame& b) noexcept {
    if (!a.isValid() || !b.isValid()) {
        return false;
    }
    if (a.width != b.width || a.height != b.height || a.strideBytes != b.strideBytes) {
        return false;
    }
    const size_t bytes =
        static_cast<size_t>(a.strideBytes) * static_cast<size_t>(a.height);
    return ::memcmp(a.bgraPixels.data(), b.bgraPixels.data(), bytes) == 0;
}

HWND RootWindowFromPoint(POINT pt) noexcept {
    HWND hwnd = ::WindowFromPoint(pt);
    if (hwnd == nullptr) {
        return nullptr;
    }
    return ::GetAncestor(hwnd, GA_ROOT);
}

bool IsOwnProcessWindow(HWND hwnd) noexcept {
    if (hwnd == nullptr) {
        return false;
    }
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    return pid != 0 && pid == ::GetCurrentProcessId();
}

void RunStopped(ScrollCaptureController::StoppedCallback& cb) noexcept {
    if (cb) {
        try {
            cb();
        } catch (...) {
        }
        cb = nullptr;
    }
}

bool SendWheelNotches(int notches) noexcept {
    const int clamped = std::clamp(notches, kMinNotches, kMaxNotches);
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(static_cast<LONG>(-WHEEL_DELTA * clamped));
    return ::SendInput(1, &input, sizeof(input)) == 1;
}

} // namespace

ScrollCaptureController::~ScrollCaptureController() {
    Shutdown();
}

bool ScrollCaptureController::Start(
    HINSTANCE hInstance,
    HWND owner,
    pikasnip::platform::RectI region,
    pikasnip::capture::CaptureEngine& capture,
    FinishedCallback onFinished,
    StatusCallback onStatus,
    StoppedCallback onStopped) {
    // Kept for API symmetry with the app; RegisterHotKey needs no HINSTANCE.
    (void)hInstance;

    auto fail = [&onStatus](std::wstring_view message) {
        if (onStatus) {
            onStatus(message, true);
        }
        return false;
    };

    try {
        if (state_ != State::Idle) {
            return fail(kStatusAlreadyActive);
        }
        if (owner == nullptr) {
            return fail(kStatusNoTarget);
        }
        if (region.isEmpty() ||
            region.height() > pikasnip::capture::ScrollStitcher::kMaxHeightPx) {
            return fail(kStatusInvalidRegion);
        }

        const POINT center{
            region.left + region.width() / 2,
            region.top + region.height() / 2};
        HWND target = ::WindowFromPoint(center);
        if (target != nullptr) {
            target = ::GetAncestor(target, GA_ROOT);
        }
        if (target == nullptr) {
            return fail(kStatusNoTarget);
        }
        DWORD targetPid = 0;
        ::GetWindowThreadProcessId(target, &targetPid);
        if (targetPid == 0 || targetPid == ::GetCurrentProcessId()) {
            return fail(kStatusOwnProcess);
        }

        POINT savedCursor{};
        if (!::GetCursorPos(&savedCursor)) {
            return fail(kStatusCursorRead);
        }
        if (!::SetCursorPos(center.x, center.y)) {
            ::SetCursorPos(savedCursor.x, savedCursor.y);
            return fail(kStatusCursorMove);
        }
        if (!::SetForegroundWindow(target)) {
            ::SetCursorPos(savedCursor.x, savedCursor.y);
            return fail(kStatusForeground);
        }

        owner_ = owner;
        targetRoot_ = target;
        capture_ = &capture;
        region_ = region;
        savedCursor_ = savedCursor;
        cursorSaved_ = true;
        state_ = State::InitialWait;
        onFinished_ = std::move(onFinished);
        onStatus_ = std::move(onStatus);
        onStopped_ = std::move(onStopped);
        stitcher_ = pikasnip::capture::ScrollStitcher{};
        settlePrevFrame_ = {};
        settleHavePrevFrame_ = false;
        settleStartTick_ = 0;
        manualPrevFrame_ = {};
        manualHavePrevFrame_ = false;
        manualHotkeysAvailable_ = false;
        manualLastActivityTick_ = 0;
        hotkeyEscRegistered_ = false;
        hotkeyEnterRegistered_ = false;
        notches_ = kInitialNotches;
        noMoveAttempts_ = 0;

        if (!ArmTimer(kInitialDelayMs)) {
            StoppedCallback stopped = std::move(onStopped_);
            StatusCallback status = std::move(onStatus_);
            CleanupResources();
            RunStopped(stopped);
            if (status) {
                status(kStatusTimerStart, true);
            }
            return false;
        }
        return true;
    } catch (const std::bad_alloc&) {
        if (state_ != State::Idle) {
            FailSession(kStatusAllocFailed, true);
        } else if (onStatus) {
            onStatus(kStatusAllocFailed, true);
        }
        return false;
    }
}

void ScrollCaptureController::Cancel() {
    if (state_ == State::Idle) {
        return;
    }
    StoppedCallback stopped = std::move(onStopped_);
    StatusCallback status = std::move(onStatus_);
    CleanupResources();
    RunStopped(stopped);
    if (status) {
        status(kStatusCancelled, false);
    }
}

void ScrollCaptureController::Shutdown() noexcept {
    CleanupResources();
}

bool ScrollCaptureController::IsActive() const noexcept {
    return state_ != State::Idle;
}

bool ScrollCaptureController::HandleTimer(WPARAM wParam) {
    if (state_ == State::Idle || wParam != static_cast<WPARAM>(kTimerId)) {
        return false;
    }
    try {
        switch (state_) {
            case State::InitialWait:
                OnInitialTimer();
                return true;
            case State::AutoScroll:
                OnAutoTimer();
                return true;
            case State::Settle:
                OnSettleTimer();
                return true;
            case State::Manual:
                OnManualTimer();
                return true;
            case State::Idle:
            default:
                return false;
        }
    } catch (const std::bad_alloc&) {
        FailSession(kStatusAllocFailed, true);
        return true;
    }
}

bool ScrollCaptureController::HandleHotkey(WPARAM wParam) {
    if (state_ != State::Manual) {
        return false;
    }
    try {
        if (wParam == static_cast<WPARAM>(kHotkeyEnter)) {
            FinishManualCapture();
            return true;
        }
        if (wParam == static_cast<WPARAM>(kHotkeyEsc)) {
            Cancel();
            return true;
        }
    } catch (const std::bad_alloc&) {
        FailSession(kStatusAllocFailed, true);
        return true;
    }
    return false;
}

bool ScrollCaptureController::CaptureRegion(pikasnip::capture::CapturedFrame& out) const {
    if (capture_ == nullptr) {
        return false;
    }
    pikasnip::capture::CapturedFrame full;
    if (!capture_->CaptureAll(full)) {
        return false;
    }
    pikasnip::capture::CapturedFrame cropped = full.CropBgra(region_);
    if (!cropped.isValid()) {
        return false;
    }
    if (cropped.width != region_.width() || cropped.height != region_.height()) {
        return false;
    }
    out = std::move(cropped);
    return true;
}

bool ScrollCaptureController::ValidateWheelTarget() const noexcept {
    if (targetRoot_ == nullptr || !::IsWindow(targetRoot_)) {
        return false;
    }
    DWORD targetPid = 0;
    ::GetWindowThreadProcessId(targetRoot_, &targetPid);
    if (targetPid == 0 || targetPid == ::GetCurrentProcessId()) {
        return false;
    }

    POINT cursor{};
    if (!::GetCursorPos(&cursor)) {
        return false;
    }
    if (!region_.contains(cursor.x, cursor.y)) {
        return false;
    }
    const POINT center{
        region_.left + region_.width() / 2,
        region_.top + region_.height() / 2};
    const HWND underCursor = RootWindowFromPoint(cursor);
    const HWND underCenter = RootWindowFromPoint(center);
    if (underCursor != targetRoot_ || underCenter != targetRoot_) {
        return false;
    }
    if (IsOwnProcessWindow(underCursor) || IsOwnProcessWindow(underCenter)) {
        return false;
    }

    const HWND foreground = ::GetForegroundWindow();
    if (foreground == nullptr) {
        return false;
    }
    const HWND foregroundRoot = ::GetAncestor(foreground, GA_ROOT);
    if (foregroundRoot != targetRoot_ || IsOwnProcessWindow(foregroundRoot)) {
        return false;
    }
    return true;
}

bool ScrollCaptureController::ArmTimer(UINT delayMs) noexcept {
    if (owner_ == nullptr) {
        return false;
    }
    return ::SetTimer(owner_, kTimerId, delayMs, nullptr) != 0;
}

void ScrollCaptureController::RestoreCursor() noexcept {
    if (cursorSaved_) {
        ::SetCursorPos(savedCursor_.x, savedCursor_.y);
        cursorSaved_ = false;
    }
    savedCursor_ = POINT{};
}

void ScrollCaptureController::UnregisterHotkeys() noexcept {
    if (owner_ != nullptr) {
        if (hotkeyEscRegistered_) {
            ::UnregisterHotKey(owner_, kHotkeyEsc);
        }
        if (hotkeyEnterRegistered_) {
            ::UnregisterHotKey(owner_, kHotkeyEnter);
        }
    }
    hotkeyEscRegistered_ = false;
    hotkeyEnterRegistered_ = false;
}

void ScrollCaptureController::CleanupResources() noexcept {
    if (owner_ != nullptr) {
        ::KillTimer(owner_, kTimerId);
    }
    UnregisterHotkeys();
    RestoreCursor();

    stitcher_ = pikasnip::capture::ScrollStitcher{};
    settlePrevFrame_ = {};
    manualPrevFrame_ = {};
    settleHavePrevFrame_ = false;
    manualHavePrevFrame_ = false;
    manualHotkeysAvailable_ = false;
    manualLastActivityTick_ = 0;
    settleStartTick_ = 0;
    notches_ = kInitialNotches;
    noMoveAttempts_ = 0;

    owner_ = nullptr;
    targetRoot_ = nullptr;
    capture_ = nullptr;
    region_ = {};
    state_ = State::Idle;
    onFinished_ = nullptr;
    onStatus_ = nullptr;
    onStopped_ = nullptr;
}

void ScrollCaptureController::FailSession(std::wstring_view message, bool isError) {
    if (state_ == State::Idle) {
        return;
    }
    StoppedCallback stopped = std::move(onStopped_);
    StatusCallback status = std::move(onStatus_);
    CleanupResources();
    RunStopped(stopped);
    if (status) {
        status(message, isError);
    }
}

void ScrollCaptureController::FinishCapture(std::wstring_view message, bool isError) {
    if (state_ == State::Idle) {
        return;
    }
    try {
        const pikasnip::platform::RectI region = region_;
        pikasnip::capture::CapturedFrame frame = stitcher_.TakeFrame(region);
        if (!frame.isValid()) {
            FailSession(kStatusFinishFailed, true);
            return;
        }

        StoppedCallback stopped = std::move(onStopped_);
        FinishedCallback finished = std::move(onFinished_);
        StatusCallback status = std::move(onStatus_);
        CleanupResources();
        RunStopped(stopped);

        if (!message.empty() && status) {
            status(message, isError);
        }
        if (finished) {
            finished(std::move(frame), region);
        }
    } catch (const std::bad_alloc&) {
        FailSession(kStatusAllocFailed, true);
    }
}

void ScrollCaptureController::FinishManualCapture() {
    if (state_ != State::Manual) {
        return;
    }
    pikasnip::capture::CapturedFrame frame;
    if (CaptureRegion(frame) && stitcher_.isInitialized()) {
        const pikasnip::capture::ScrollAppendResult result = stitcher_.Append(frame);
        if (result.capped || stitcher_.isCapped()) {
            FinishCapture(kStatusCapped, false);
            return;
        }
        // Whether the final frame matched or not, finish with the last good canvas.
    }
    FinishCapture();
}

void ScrollCaptureController::OnInitialTimer() {
    if (state_ != State::InitialWait || capture_ == nullptr) {
        return;
    }
    pikasnip::capture::CapturedFrame initial;
    if (!CaptureRegion(initial)) {
        FailSession(kStatusInitialCapture, true);
        return;
    }
    if (!stitcher_.Initialize(initial)) {
        FailSession(kStatusInitFailed, true);
        return;
    }
    if (stitcher_.isCapped() ||
        stitcher_.height() >= pikasnip::capture::ScrollStitcher::kMaxHeightPx) {
        FinishCapture(kStatusCapped, false);
        return;
    }
    state_ = State::AutoScroll;
    StartAutoAttempt();
}

void ScrollCaptureController::OnAutoTimer() {
    if (state_ != State::AutoScroll) {
        return;
    }
    StartAutoAttempt();
}

void ScrollCaptureController::StartAutoAttempt() {
    if (state_ != State::AutoScroll || capture_ == nullptr ||
        !stitcher_.isInitialized()) {
        return;
    }
    if (stitcher_.isCapped() ||
        stitcher_.height() >= pikasnip::capture::ScrollStitcher::kMaxHeightPx ||
        stitcher_.frameCount() >= pikasnip::capture::ScrollStitcher::kMaxFrames) {
        FinishCapture(kStatusCapped, false);
        return;
    }
    if (!ValidateWheelTarget()) {
        EnterManualFallback();
        return;
    }
    if (!SendWheelNotches(notches_)) {
        EnterManualFallback();
        return;
    }

    state_ = State::Settle;
    settleStartTick_ = ::GetTickCount64();
    settlePrevFrame_ = {};
    settleHavePrevFrame_ = false;
    if (!ArmTimer(kAutoSettleDelayMs)) {
        FinishCapture(kStatusTimerContinue, true);
    }
}

void ScrollCaptureController::OnSettleTimer() {
    if (state_ != State::Settle) {
        return;
    }
    const ULONGLONG now = ::GetTickCount64();
    const ULONGLONG elapsed = now >= settleStartTick_ ? now - settleStartTick_ : 0;

    bool stable = false;
    pikasnip::capture::CapturedFrame frame;
    if (CaptureRegion(frame)) {
        if (!settleHavePrevFrame_) {
            settlePrevFrame_ = std::move(frame);
            settleHavePrevFrame_ = true;
        } else if (FramesEqual(settlePrevFrame_, frame)) {
            settlePrevFrame_ = std::move(frame);
            stable = true;
        } else {
            settlePrevFrame_ = std::move(frame);
        }
    }

    if (stable ||
        (elapsed >= kAutoSettleTimeoutMs && settleHavePrevFrame_ &&
         settlePrevFrame_.isValid())) {
        pikasnip::capture::CapturedFrame ready = std::move(settlePrevFrame_);
        settlePrevFrame_ = {};
        settleHavePrevFrame_ = false;
        HandleAutoResult(std::move(ready));
        return;
    }
    if (elapsed >= kAutoSettleTimeoutMs) {
        HandleNoMovementAttempt();
        return;
    }
    if (!ArmTimer(kAutoPollMs)) {
        FinishCapture(kStatusTimerContinue, true);
    }
}

void ScrollCaptureController::HandleAutoResult(pikasnip::capture::CapturedFrame frame) {
    if (state_ == State::Idle || !stitcher_.isInitialized()) {
        return;
    }

    const pikasnip::capture::ScrollAppendResult result = stitcher_.Append(frame);
    if (result.capped || stitcher_.isCapped()) {
        FinishCapture(kStatusCapped, false);
        return;
    }
    if (!result.matched) {
        // Frame changed without a valid overlap: keep the last good canvas.
        FinishCapture(kStatusNoOverlap, false);
        return;
    }
    if (result.reachedEnd) {
        if (stitcher_.frameCount() > 1) {
            FinishCapture();
            return;
        }
        HandleNoMovementAttempt();
        return;
    }
    if (result.shiftPx <= 0) {
        HandleNoMovementAttempt();
        return;
    }

    noMoveAttempts_ = 0;
    UpdateAdaptiveNotches(result.shiftPx);

    if (stitcher_.isCapped() ||
        stitcher_.height() >= pikasnip::capture::ScrollStitcher::kMaxHeightPx ||
        stitcher_.frameCount() >= pikasnip::capture::ScrollStitcher::kMaxFrames) {
        FinishCapture(kStatusCapped, false);
        return;
    }

    state_ = State::AutoScroll;
    if (!ArmTimer(kAutoNextDelayMs)) {
        EnterManualFallback();
    }
}

void ScrollCaptureController::HandleNoMovementAttempt() {
    if (state_ == State::Idle) {
        return;
    }
    ++noMoveAttempts_;
    if (noMoveAttempts_ >= kMaxNoMoveAttempts) {
        EnterManualFallback();
        return;
    }
    state_ = State::AutoScroll;
    if (!ArmTimer(kAutoNextDelayMs)) {
        EnterManualFallback();
    }
}

void ScrollCaptureController::UpdateAdaptiveNotches(int shiftPx) noexcept {
    if (shiftPx <= 0 || region_.height() <= 0) {
        return;
    }
    const int targetPx = std::max(
        1,
        (region_.height() * kTargetShiftPercent + 50) / 100);
    const int current = std::clamp(notches_, kMinNotches, kMaxNotches);
    long long desired =
        (static_cast<long long>(current) * static_cast<long long>(targetPx) +
         shiftPx / 2) /
        shiftPx;
    desired = std::clamp<long long>(desired, kMinNotches, kMaxNotches);
    notches_ = static_cast<int>(desired);
}

void ScrollCaptureController::EnterManualFallback() {
    if (state_ == State::Idle || owner_ == nullptr) {
        return;
    }
    state_ = State::Manual;
    manualLastActivityTick_ = ::GetTickCount64();
    manualPrevFrame_ = {};
    manualHavePrevFrame_ = false;
    manualHotkeysAvailable_ = false;
    UnregisterHotkeys();

    const bool enterOk =
        ::RegisterHotKey(owner_, kHotkeyEnter, MOD_NOREPEAT, VK_RETURN) != FALSE;
    if (enterOk) {
        hotkeyEnterRegistered_ = true;
    }
    const bool escOk =
        ::RegisterHotKey(owner_, kHotkeyEsc, MOD_NOREPEAT, VK_ESCAPE) != FALSE;
    if (escOk) {
        hotkeyEscRegistered_ = true;
    }
    if (enterOk && escOk) {
        manualHotkeysAvailable_ = true;
    } else {
        UnregisterHotkeys();
    }

    if (onStatus_) {
        onStatus_(
            manualHotkeysAvailable_ ? kStatusManualHotkeys : kStatusManualIdle,
            false);
    }
    if (state_ != State::Manual) {
        return;
    }
    if (!ArmTimer(kManualPollMs)) {
        FinishCapture(kStatusTimerContinue, true);
    }
}

void ScrollCaptureController::OnManualTimer() {
    if (state_ != State::Manual || owner_ == nullptr) {
        return;
    }
    const ULONGLONG now = ::GetTickCount64();
    if (now >= manualLastActivityTick_ &&
        now - manualLastActivityTick_ >= kManualIdleTimeoutMs) {
        FinishCapture();
        return;
    }

    pikasnip::capture::CapturedFrame frame;
    if (CaptureRegion(frame)) {
        if (!manualHavePrevFrame_ || !FramesEqual(manualPrevFrame_, frame)) {
            manualPrevFrame_ = std::move(frame);
            manualHavePrevFrame_ = true;
            if (stitcher_.isInitialized()) {
                const pikasnip::capture::ScrollAppendResult result =
                    stitcher_.Append(manualPrevFrame_);
                if (result.capped || stitcher_.isCapped()) {
                    FinishCapture(kStatusCapped, false);
                    return;
                }
                if (result.matched && result.shiftPx > 0) {
                    manualLastActivityTick_ = now;
                    if (stitcher_.isCapped() ||
                        stitcher_.height() >=
                            pikasnip::capture::ScrollStitcher::kMaxHeightPx ||
                        stitcher_.frameCount() >=
                            pikasnip::capture::ScrollStitcher::kMaxFrames) {
                        FinishCapture(kStatusCapped, false);
                        return;
                    }
                }
            }
        }
    }

    if (state_ != State::Manual) {
        return;
    }
    if (!ArmTimer(kManualPollMs)) {
        FinishCapture(kStatusTimerContinue, true);
    }
}

} // namespace pikasnip::app
