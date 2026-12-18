#pragma once

#include "pikasnip/capture/CapturedFrame.h"
#include "pikasnip/platform/Dpi.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pikasnip::capture {

struct ScrollAppendResult {
    bool matched = false;      // valid overlap found (shift 0 identical is also matched)
    int shiftPx = 0;           // rows appended / vertical shift from previous frame
    int overlapPx = 0;         // overlapping rows between previous and next frame
    bool reachedEnd = false;   // identical / no movement
    bool capped = false;       // max height or frame count reached
};

class ScrollStitcher {
public:
    static constexpr int kMaxHeightPx = 16000;
    static constexpr int kMaxFrames = 30;
    static constexpr std::size_t kMaxCanvasBytes = 64U * 1024U * 1024U;

    /// Starts a stitched capture from the initial region frame. Returns false for
    /// invalid frames or a region taller than kMaxHeightPx / kMaxCanvasBytes (stitcher
    /// stays uninitialized).
    bool Initialize(const CapturedFrame& region);

    /// Finds the downward scroll shift relative to the previous frame and appends
    /// only the newly revealed bottom rows. Invalid/mismatched frames are rejected
    /// without mutating stitcher state.
    ScrollAppendResult Append(const CapturedFrame& next);

    [[nodiscard]] bool isInitialized() const noexcept { return initialized_; }
    [[nodiscard]] bool isCapped() const noexcept { return capped_; }
    [[nodiscard]] int width() const noexcept { return width_; }
    [[nodiscard]] int height() const noexcept { return height_; }
    [[nodiscard]] int frameCount() const noexcept { return frameCount_; }

    /// Builds a packed BGRA frame (alpha 255) for the stitched image. origin.left and
    /// origin.top are used as the top-left virtual-screen position; output bounds
    /// extend by width() x height().
    [[nodiscard]] CapturedFrame BuildFrame(pikasnip::platform::RectI origin) const;

    /// Moves the stitched canvas into the returned frame (no full canvas copy) and
    /// resets the stitcher to the uninitialized state. Returns an empty frame if not
    /// initialized or if the output bounds overflow.
    [[nodiscard]] CapturedFrame TakeFrame(pikasnip::platform::RectI origin);

private:
    int width_ = 0;
    int regionHeight_ = 0;
    int sourceStride_ = 0;
    int height_ = 0;
    int frameCount_ = 0;
    int sigBuckets_ = 0;
    int stickyHeaderRows_ = 0;
    int stickyFooterRows_ = 0;
    int maxCanvasRows_ = 0;
    bool initialized_ = false;
    bool capped_ = false;
    std::vector<uint8_t> canvas_;
    std::vector<uint8_t> prevSignature_;
    std::vector<MonitorInfo> monitors_;
};

} // namespace pikasnip::capture
