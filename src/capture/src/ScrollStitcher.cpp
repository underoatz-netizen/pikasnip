#include "pikasnip/capture/ScrollStitcher.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace pikasnip::capture {
namespace {

constexpr int kSignatureBuckets = 64;
constexpr int kRowMeanAbsTolerance = 6;
constexpr int kMinOverlapPercent = 15;
constexpr int kMatchPercent = 85;
constexpr int kEndMatchPercent = 98;
constexpr int kSampleRows = 24;
constexpr int kSampleMatchPercent = 50;
constexpr int kMinFeaturePercent = 10;
constexpr int kFeatureChannelDelta = 8;
constexpr int kAmbiguityDistantPx = 3;
constexpr int kAmbiguityScorePercent = 98;

struct Candidate {
    int shift = 0;
    int matchCount = 0;
    int overlap = 0;
};

int ComputeCompareWidth(int width) {
    if (width <= 1) {
        return width;
    }
    // Ignore the rightmost ~3% of columns (scrollbar).
    long long ignore = (static_cast<long long>(width) * 3 + 99) / 100;
    if (ignore < 1) {
        ignore = 1;
    }
    if (ignore > static_cast<long long>(width) - 1) {
        ignore = static_cast<long long>(width) - 1;
    }
    return width - static_cast<int>(ignore);
}

bool IsValidFrameChecked(const CapturedFrame& frame) noexcept {
    if (frame.width <= 0 || frame.height <= 0 || frame.strideBytes < 0) {
        return false;
    }
    if (static_cast<uint64_t>(frame.width) >
        static_cast<uint64_t>(ScrollStitcher::kMaxCanvasBytes / 4U)) {
        return false;
    }
    const uint64_t rowBytes = static_cast<uint64_t>(frame.width) * 4ULL;
    if (static_cast<uint64_t>(frame.strideBytes) < rowBytes) {
        return false;
    }
    const uint64_t required =
        static_cast<uint64_t>(frame.strideBytes) * static_cast<uint64_t>(frame.height);
    if (required > static_cast<uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return false;
    }
    return frame.bgraPixels.size() >= static_cast<std::size_t>(required);
}

int MaxCanvasRowsForStride(int internalStride) {
    if (internalStride <= 0) {
        return 0;
    }
    const uint64_t bytesPerRow = static_cast<uint64_t>(internalStride);
    const uint64_t byBytes =
        static_cast<uint64_t>(ScrollStitcher::kMaxCanvasBytes) / bytesPerRow;
    const uint64_t limit =
        std::min<uint64_t>(static_cast<uint64_t>(ScrollStitcher::kMaxHeightPx), byBytes);
    return static_cast<int>(limit);
}

bool RowMatches(const uint8_t* a, const uint8_t* b, int byteCount, int budget) {
    int sum = 0;
    for (int i = 0; i < byteCount; ++i) {
        int diff = static_cast<int>(a[i]) - static_cast<int>(b[i]);
        if (diff < 0) {
            diff = -diff;
        }
        sum += diff;
        if (sum > budget) {
            return false;
        }
    }
    return true;
}

bool IsFeatureRow(const uint8_t* row, int buckets) {
    if (buckets <= 1) {
        return false;
    }
    uint8_t minB = 255;
    uint8_t maxB = 0;
    uint8_t minG = 255;
    uint8_t maxG = 0;
    uint8_t minR = 255;
    uint8_t maxR = 0;
    for (int bucket = 0; bucket < buckets; ++bucket) {
        const uint8_t* px = row + static_cast<std::size_t>(bucket) * 3U;
        minB = std::min(minB, px[0]);
        maxB = std::max(maxB, px[0]);
        minG = std::min(minG, px[1]);
        maxG = std::max(maxG, px[1]);
        minR = std::min(minR, px[2]);
        maxR = std::max(maxR, px[2]);
    }
    return (maxB - minB) >= kFeatureChannelDelta ||
           (maxG - minG) >= kFeatureChannelDelta ||
           (maxR - minR) >= kFeatureChannelDelta;
}

std::vector<uint8_t> BuildSignature(
    const CapturedFrame& frame,
    int compareWidth,
    int buckets) {
    const int height = frame.height;
    const int stride = frame.strideBytes;
    std::vector<uint8_t> signature(
        static_cast<std::size_t>(height) * static_cast<std::size_t>(buckets) * 3U);
    for (int y = 0; y < height; ++y) {
        const uint8_t* row =
            frame.bgraPixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
        uint8_t* outRow =
            signature.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(buckets) * 3U;
        for (int bucket = 0; bucket < buckets; ++bucket) {
            const int x0 = static_cast<int>(
                (static_cast<long long>(bucket) * compareWidth) / buckets);
            int x1 = static_cast<int>(
                (static_cast<long long>(bucket + 1) * compareWidth) / buckets);
            if (x1 <= x0) {
                x1 = x0 + 1;
            }
            if (x1 > compareWidth) {
                x1 = compareWidth;
            }
            const int count = x1 - x0;
            uint32_t sumB = 0;
            uint32_t sumG = 0;
            uint32_t sumR = 0;
            for (int x = x0; x < x1; ++x) {
                const uint8_t* px = row + static_cast<std::size_t>(x) * 4U;
                sumB += px[0];
                sumG += px[1];
                sumR += px[2];
            }
            uint8_t* out = outRow + static_cast<std::size_t>(bucket) * 3U;
            const uint32_t divisor = static_cast<uint32_t>(count);
            out[0] = static_cast<uint8_t>(sumB / divisor);
            out[1] = static_cast<uint8_t>(sumG / divisor);
            out[2] = static_cast<uint8_t>(sumR / divisor);
        }
    }
    return signature;
}

void CopyRowToCanvas(
    uint8_t* dstRow,
    const uint8_t* srcRow,
    int width) noexcept {
    for (int x = 0; x < width; ++x) {
        dstRow[x * 4 + 0] = srcRow[x * 4 + 0];
        dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
        dstRow[x * 4 + 2] = srcRow[x * 4 + 2];
        dstRow[x * 4 + 3] = 255;
    }
}

bool ComputeOutputBounds(
    pikasnip::platform::RectI origin,
    int width,
    int height,
    pikasnip::platform::RectI& outBounds) noexcept {
    const int64_t left = static_cast<int64_t>(origin.left);
    const int64_t top = static_cast<int64_t>(origin.top);
    const int64_t right = left + static_cast<int64_t>(width);
    const int64_t bottom = top + static_cast<int64_t>(height);
    if (right < static_cast<int64_t>(std::numeric_limits<int32_t>::min()) ||
        right > static_cast<int64_t>(std::numeric_limits<int32_t>::max()) ||
        bottom < static_cast<int64_t>(std::numeric_limits<int32_t>::min()) ||
        bottom > static_cast<int64_t>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    outBounds = pikasnip::platform::RectI{
        origin.left,
        origin.top,
        static_cast<int32_t>(right),
        static_cast<int32_t>(bottom)};
    return true;
}

} // namespace

bool ScrollStitcher::Initialize(const CapturedFrame& region) {
    *this = ScrollStitcher{};
    try {
        if (!IsValidFrameChecked(region)) {
            return false;
        }
        if (region.height > kMaxHeightPx) {
            return false;
        }

        const int internalStride = region.width * 4;
        const int maxRows = MaxCanvasRowsForStride(internalStride);
        if (maxRows <= 0 || region.height > maxRows) {
            return false;
        }
        const size_t totalBytes =
            static_cast<size_t>(internalStride) * static_cast<size_t>(region.height);
        if (totalBytes > kMaxCanvasBytes) {
            return false;
        }

        width_ = region.width;
        regionHeight_ = region.height;
        sourceStride_ = region.strideBytes;
        height_ = region.height;
        frameCount_ = 1;
        maxCanvasRows_ = maxRows;

        const int compareWidth = ComputeCompareWidth(width_);
        sigBuckets_ = std::max(1, std::min(compareWidth, kSignatureBuckets));

        canvas_.resize(totalBytes);
        for (int y = 0; y < regionHeight_; ++y) {
            const uint8_t* srcRow =
                region.bgraPixels.data() + static_cast<size_t>(y) * static_cast<size_t>(sourceStride_);
            uint8_t* dstRow =
                canvas_.data() + static_cast<size_t>(y) * static_cast<size_t>(internalStride);
            CopyRowToCanvas(dstRow, srcRow, width_);
        }
        prevSignature_ = BuildSignature(region, compareWidth, sigBuckets_);
        monitors_ = region.monitors;
        initialized_ = true;
        if (height_ >= maxCanvasRows_) {
            capped_ = true;
        }
        return true;
    } catch (const std::bad_alloc&) {
        *this = ScrollStitcher{};
        return false;
    }
}

ScrollAppendResult ScrollStitcher::Append(const CapturedFrame& next) {
    ScrollAppendResult result;
    if (!initialized_) {
        return result;
    }
    if (capped_) {
        result.capped = true;
        return result;
    }
    try {
        if (!IsValidFrameChecked(next) || next.width != width_ ||
            next.height != regionHeight_ || next.strideBytes != sourceStride_) {
            return result;
        }

        const int compareWidth = ComputeCompareWidth(width_);
        const int rowBytes = sigBuckets_ * 3;
        std::vector<uint8_t> nextSignature = BuildSignature(next, compareWidth, sigBuckets_);
        const int budget = kRowMeanAbsTolerance * rowBytes;
        const int regionH = regionHeight_;

        // Identical frame / s == 0 -> reached end.
        int sameCount = 0;
        for (int y = 0; y < regionH; ++y) {
            const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(rowBytes);
            if (RowMatches(
                    prevSignature_.data() + offset,
                    nextSignature.data() + offset,
                    rowBytes,
                    budget)) {
                ++sameCount;
            }
        }
        const size_t rowBytesSize = static_cast<size_t>(rowBytes);
        if (sameCount * 100 >= regionH * kEndMatchPercent) {
            // Guard: near-blank pages have almost all rows identical, so the
            // >=98% check alone cannot distinguish "end of page" from "a couple
            // of new content rows". Require enough non-uniform feature rows.
            int featureRows = 0;
            for (int y = 0; y < regionH; ++y) {
                const uint8_t* row =
                    prevSignature_.data() + static_cast<size_t>(y) * rowBytesSize;
                if (IsFeatureRow(row, sigBuckets_)) {
                    ++featureRows;
                }
            }
            const int minFeatureRows =
                std::max(1, (regionH * kMinFeaturePercent + 99) / 100);
            if (featureRows < minFeatureRows) {
                return result;
            }
            result.matched = true;
            result.shiftPx = 0;
            result.overlapPx = regionH;
            result.reachedEnd = true;
            return result;
        }

        // Sticky header/footer: identical leading/trailing rows at the same
        // positions in prev and next. Cap each at 25% and combined at 50%.
        const int maxEach = regionH / 4;
        int headerRows = 0;
        while (headerRows < maxEach) {
            const size_t offset = static_cast<size_t>(headerRows) * rowBytesSize;
            if (std::memcmp(
                    prevSignature_.data() + offset,
                    nextSignature.data() + offset,
                    rowBytesSize) != 0) {
                break;
            }
            ++headerRows;
        }
        int footerRows = 0;
        while (footerRows < maxEach) {
            const int y = regionH - 1 - footerRows;
            const size_t offset = static_cast<size_t>(y) * rowBytesSize;
            if (std::memcmp(
                    prevSignature_.data() + offset,
                    nextSignature.data() + offset,
                    rowBytesSize) != 0) {
                break;
            }
            ++footerRows;
        }
        if (headerRows + footerRows > regionH / 2) {
            footerRows = std::max(0, regionH / 2 - headerRows);
        }
        if (frameCount_ > 1) {
            // After the first append, keep the stored header/footer row counts
            // for detection, removal and re-append so extra identical blank
            // rows above the footer cannot make the canvas height drift.
            headerRows = stickyHeaderRows_;
            footerRows = stickyFooterRows_;
        }
        const int contentH = regionH - headerRows - footerRows;
        if (contentH <= 0) {
            return result;
        }

        const uint8_t* prevContent =
            prevSignature_.data() + static_cast<size_t>(headerRows) * rowBytesSize;
        const uint8_t* nextContent =
            nextSignature.data() + static_cast<size_t>(headerRows) * rowBytesSize;

        const int minOverlap = std::max(1, (contentH * kMinOverlapPercent + 99) / 100);
        const int maxShift = contentH - minOverlap;
        int bestShift = 0;
        int bestMatchCount = 0;
        int bestOverlap = 0;
        std::vector<Candidate> qualified;
        for (int shift = 1; shift <= maxShift; ++shift) {
            const int overlap = contentH - shift;
            if (overlap <= 0) {
                continue;
            }

            // Sample-first pruning: reject clearly bad shifts using evenly
            // sampled rows before the full O(overlap) comparison.
            const int sampleCount = std::min(overlap, kSampleRows);
            int sampleMatches = 0;
            for (int i = 0; i < sampleCount; ++i) {
                const int y = static_cast<int>(
                    (static_cast<long long>(i) * static_cast<long long>(overlap)) /
                    static_cast<long long>(sampleCount));
                const uint8_t* prevRow =
                    prevContent +
                    static_cast<size_t>(y + shift) * rowBytesSize;
                const uint8_t* nextRow =
                    nextContent + static_cast<size_t>(y) * rowBytesSize;
                if (RowMatches(prevRow, nextRow, rowBytes, budget)) {
                    ++sampleMatches;
                }
            }
            if (sampleMatches * 100 < sampleCount * kSampleMatchPercent) {
                continue;
            }

            int matchCount = 0;
            for (int y = 0; y < overlap; ++y) {
                const uint8_t* prevRow =
                    prevContent + static_cast<size_t>(y + shift) * rowBytesSize;
                const uint8_t* nextRow =
                    nextContent + static_cast<size_t>(y) * rowBytesSize;
                if (RowMatches(prevRow, nextRow, rowBytes, budget)) {
                    ++matchCount;
                }
            }
            if (matchCount * 100 < overlap * kMatchPercent) {
                continue;
            }
            qualified.push_back(Candidate{shift, matchCount, overlap});
            bool better = false;
            if (bestShift == 0) {
                better = true;
            } else {
                const long long lhs =
                    static_cast<long long>(matchCount) * static_cast<long long>(bestOverlap);
                const long long rhs =
                    static_cast<long long>(bestMatchCount) * static_cast<long long>(overlap);
                if (lhs > rhs) {
                    better = true;
                } else if (lhs == rhs && overlap > bestOverlap) {
                    better = true;
                }
            }
            if (better) {
                bestShift = shift;
                bestMatchCount = matchCount;
                bestOverlap = overlap;
            }
        }

        if (bestShift <= 0) {
            return result;
        }

        // Ambiguity guard: the best overlap must contain enough non-uniform
        // feature rows, and no distant shift may score comparably.
        int featureRows = 0;
        for (int y = 0; y < bestOverlap; ++y) {
            const uint8_t* nextRow =
                nextContent + static_cast<size_t>(y) * rowBytesSize;
            if (IsFeatureRow(nextRow, sigBuckets_)) {
                ++featureRows;
            }
        }
        const int minFeatureRows =
            std::max(1, (bestOverlap * kMinFeaturePercent + 99) / 100);
        if (featureRows < minFeatureRows) {
            return result;
        }
        for (const Candidate& candidate : qualified) {
            if (candidate.shift == bestShift) {
                continue;
            }
            const int distance =
                candidate.shift > bestShift ? candidate.shift - bestShift
                                            : bestShift - candidate.shift;
            if (distance <= kAmbiguityDistantPx) {
                continue;
            }
            const long long lhs = static_cast<long long>(candidate.matchCount) *
                                  static_cast<long long>(bestOverlap) * 100LL;
            const long long rhs = static_cast<long long>(bestMatchCount) *
                                  static_cast<long long>(candidate.overlap) *
                                  static_cast<long long>(kAmbiguityScorePercent);
            if (lhs >= rhs) {
                return result;
            }
        }

        const int previousFooterRows =
            (frameCount_ == 1) ? footerRows : stickyFooterRows_;
        const int internalStride = width_ * 4;

        int rowsToAppend = bestShift;
        const int allowedRows =
            maxCanvasRows_ - height_ + previousFooterRows - footerRows;
        if (allowedRows <= 0) {
            capped_ = true;
            result.capped = true;
            return result;
        }
        bool capped = false;
        if (rowsToAppend > allowedRows) {
            rowsToAppend = allowedRows;
            capped = true;
        }

        const int startY = contentH - bestShift + headerRows;
        const int keepRows = height_ - previousFooterRows;
        const int finalHeight = keepRows + rowsToAppend + footerRows;
        if (startY < 0 || rowsToAppend <= 0 || startY + rowsToAppend > regionH - footerRows ||
            keepRows < 0 || footerRows < 0 || finalHeight > maxCanvasRows_) {
            return result;
        }
        const size_t finalBytes =
            static_cast<size_t>(finalHeight) * static_cast<size_t>(internalStride);
        if (finalBytes > kMaxCanvasBytes) {
            return result;
        }

        // Resize once so a bad_alloc leaves the existing canvas untouched.
        canvas_.resize(finalBytes);
        const size_t baseRow = static_cast<size_t>(keepRows);
        for (int i = 0; i < rowsToAppend; ++i) {
            const uint8_t* srcRow =
                next.bgraPixels.data() +
                static_cast<size_t>(startY + i) * static_cast<size_t>(sourceStride_);
            uint8_t* dstRow =
                canvas_.data() +
                (baseRow + static_cast<size_t>(i)) * static_cast<size_t>(internalStride);
            CopyRowToCanvas(dstRow, srcRow, width_);
        }
        for (int i = 0; i < footerRows; ++i) {
            const int srcY = regionH - footerRows + i;
            const uint8_t* srcRow =
                next.bgraPixels.data() +
                static_cast<size_t>(srcY) * static_cast<size_t>(sourceStride_);
            uint8_t* dstRow =
                canvas_.data() +
                (baseRow + static_cast<size_t>(rowsToAppend) + static_cast<size_t>(i)) *
                    static_cast<size_t>(internalStride);
            CopyRowToCanvas(dstRow, srcRow, width_);
        }

        height_ = finalHeight;
        stickyHeaderRows_ = headerRows;
        stickyFooterRows_ = footerRows;
        ++frameCount_;
        prevSignature_ = std::move(nextSignature);
        if (height_ >= maxCanvasRows_ || frameCount_ >= kMaxFrames) {
            capped = true;
        }
        if (capped) {
            capped_ = true;
        }

        result.matched = true;
        result.shiftPx = rowsToAppend;
        result.overlapPx = regionH - bestShift;
        result.reachedEnd = false;
        result.capped = capped;
        return result;
    } catch (const std::bad_alloc&) {
        return result;
    }
}

CapturedFrame ScrollStitcher::BuildFrame(pikasnip::platform::RectI origin) const {
    CapturedFrame out;
    if (!initialized_ || width_ <= 0 || height_ <= 0) {
        return out;
    }
    try {
        const int internalStride = width_ * 4;
        const size_t required =
            static_cast<size_t>(internalStride) * static_cast<size_t>(height_);
        if (required > kMaxCanvasBytes || canvas_.size() < required) {
            return out;
        }
        pikasnip::platform::RectI bounds{};
        if (!ComputeOutputBounds(origin, width_, height_, bounds)) {
            return out;
        }

        out.virtualBounds = bounds;
        out.width = width_;
        out.height = height_;
        out.strideBytes = internalStride;
        out.bgraPixels.assign(
            canvas_.begin(), canvas_.begin() + static_cast<std::ptrdiff_t>(required));
        out.monitors = monitors_;
        return out;
    } catch (const std::bad_alloc&) {
        return CapturedFrame{};
    }
}

CapturedFrame ScrollStitcher::TakeFrame(pikasnip::platform::RectI origin) {
    CapturedFrame out;
    if (!initialized_ || width_ <= 0 || height_ <= 0) {
        return out;
    }
    try {
        const int internalStride = width_ * 4;
        const size_t required =
            static_cast<size_t>(internalStride) * static_cast<size_t>(height_);
        if (required > kMaxCanvasBytes || canvas_.size() < required) {
            return out;
        }
        pikasnip::platform::RectI bounds{};
        if (!ComputeOutputBounds(origin, width_, height_, bounds)) {
            return out;
        }
        if (canvas_.size() != required) {
            canvas_.resize(required);
        }

        out.virtualBounds = bounds;
        out.width = width_;
        out.height = height_;
        out.strideBytes = internalStride;
        out.bgraPixels = std::move(canvas_);
        out.monitors = std::move(monitors_);

        width_ = 0;
        regionHeight_ = 0;
        sourceStride_ = 0;
        height_ = 0;
        frameCount_ = 0;
        sigBuckets_ = 0;
        stickyHeaderRows_ = 0;
        stickyFooterRows_ = 0;
        maxCanvasRows_ = 0;
        initialized_ = false;
        capped_ = false;
        canvas_.clear();
        prevSignature_.clear();
        monitors_.clear();
        return out;
    } catch (const std::bad_alloc&) {
        return CapturedFrame{};
    }
}

} // namespace pikasnip::capture
