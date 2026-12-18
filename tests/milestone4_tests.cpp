#include "pikasnip/capture/CapturedFrame.h"
#include "pikasnip/capture/ScrollStitcher.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {

int gM4Failures = 0;

#define M4_EXPECT_TRUE(cond)                                                           \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "] " #cond "\n";  \
            ++gM4Failures;                                                             \
        }                                                                              \
    } while (false)

#define M4_EXPECT_EQ(a, b)                                                             \
    do {                                                                               \
        const auto& _va = (a);                                                         \
        const auto& _vb = (b);                                                         \
        if (!(_va == _vb)) {                                                           \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "] "               \
                      << #a " != " #b << "\n";                                         \
            ++gM4Failures;                                                             \
        }                                                                              \
    } while (false)

uint32_t MixBits(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

void DocPixel(int docRow, int x, uint8_t& b, uint8_t& g, uint8_t& r) {
    const uint32_t v = MixBits(
        static_cast<uint32_t>(docRow) * 0x9E3779B9u ^
        static_cast<uint32_t>(x + 1) * 0x85EBCA6Bu);
    b = static_cast<uint8_t>(v & 0xFFu);
    g = static_cast<uint8_t>((v >> 8) & 0xFFu);
    r = static_cast<uint8_t>((v >> 16) & 0xFFu);
}

pikasnip::capture::CapturedFrame MakeDocFrame(
    int width,
    int height,
    int scrollOffset,
    uint8_t alpha = 255) {
    using pikasnip::platform::RectI;
    pikasnip::capture::CapturedFrame frame;
    frame.virtualBounds = RectI{0, 0, width, height};
    frame.width = width;
    frame.height = height;
    frame.strideBytes = width * 4;
    frame.bgraPixels.resize(static_cast<size_t>(frame.strideBytes) * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y) {
        uint8_t* row = frame.bgraPixels.data() + static_cast<size_t>(y) * frame.strideBytes;
        for (int x = 0; x < width; ++x) {
            uint8_t b = 0;
            uint8_t g = 0;
            uint8_t r = 0;
            DocPixel(scrollOffset + y, x, b, g, r);
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = alpha;
        }
    }
    return frame;
}

pikasnip::capture::CapturedFrame MakeStickyFrame(
    int width,
    int height,
    int headerHeight,
    int footerHeight,
    int scrollOffset) {
    using pikasnip::platform::RectI;
    pikasnip::capture::CapturedFrame frame;
    frame.virtualBounds = RectI{0, 0, width, height};
    frame.width = width;
    frame.height = height;
    frame.strideBytes = width * 4;
    frame.bgraPixels.resize(static_cast<size_t>(frame.strideBytes) * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y) {
        uint8_t* row = frame.bgraPixels.data() + static_cast<size_t>(y) * frame.strideBytes;
        for (int x = 0; x < width; ++x) {
            uint8_t b = 0;
            uint8_t g = 0;
            uint8_t r = 0;
            if (y < headerHeight) {
                b = 16;
                g = 48;
                r = 96;
            } else if (y >= height - footerHeight) {
                b = 224;
                g = 192;
                r = 160;
            } else {
                DocPixel(scrollOffset + (y - headerHeight), x, b, g, r);
            }
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = 255;
        }
    }
    return frame;
}

void CheckCanvasDocPixel(const pikasnip::capture::CapturedFrame& out, int row, int x) {
    const size_t offset =
        static_cast<size_t>(row) * static_cast<size_t>(out.strideBytes) +
        static_cast<size_t>(x) * 4U;
    uint8_t b = 0;
    uint8_t g = 0;
    uint8_t r = 0;
    DocPixel(row, x, b, g, r);
    M4_EXPECT_EQ(out.bgraPixels[offset + 0], b);
    M4_EXPECT_EQ(out.bgraPixels[offset + 1], g);
    M4_EXPECT_EQ(out.bgraPixels[offset + 2], r);
    M4_EXPECT_EQ(out.bgraPixels[offset + 3], static_cast<uint8_t>(255));
}

void CheckCanvasDocPixelAt(const pikasnip::capture::CapturedFrame& out, int canvasRow, int docRow, int x) {
    const size_t offset =
        static_cast<size_t>(canvasRow) * static_cast<size_t>(out.strideBytes) +
        static_cast<size_t>(x) * 4U;
    uint8_t b = 0;
    uint8_t g = 0;
    uint8_t r = 0;
    DocPixel(docRow, x, b, g, r);
    M4_EXPECT_EQ(out.bgraPixels[offset + 0], b);
    M4_EXPECT_EQ(out.bgraPixels[offset + 1], g);
    M4_EXPECT_EQ(out.bgraPixels[offset + 2], r);
    M4_EXPECT_EQ(out.bgraPixels[offset + 3], static_cast<uint8_t>(255));
}

void TestKnownShifts() {
    constexpr int kWidth = 160;
    constexpr int kHeight = 240;
    const int shifts[] = {2, 37, 150};
    for (const int shift : shifts) {
        pikasnip::capture::ScrollStitcher stitcher;
        M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0)));
        M4_EXPECT_TRUE(stitcher.isInitialized());
        M4_EXPECT_EQ(stitcher.width(), kWidth);
        M4_EXPECT_EQ(stitcher.height(), kHeight);
        M4_EXPECT_EQ(stitcher.frameCount(), 1);

        const auto r1 = stitcher.Append(MakeDocFrame(kWidth, kHeight, shift));
        M4_EXPECT_TRUE(r1.matched);
        M4_EXPECT_TRUE(!r1.reachedEnd);
        M4_EXPECT_TRUE(!r1.capped);
        M4_EXPECT_EQ(r1.shiftPx, shift);
        M4_EXPECT_EQ(r1.overlapPx, kHeight - shift);
        M4_EXPECT_EQ(stitcher.height(), kHeight + shift);
        M4_EXPECT_EQ(stitcher.frameCount(), 2);

        const auto r2 = stitcher.Append(MakeDocFrame(kWidth, kHeight, shift * 2));
        M4_EXPECT_TRUE(r2.matched);
        M4_EXPECT_TRUE(!r2.reachedEnd);
        M4_EXPECT_TRUE(!r2.capped);
        M4_EXPECT_EQ(r2.shiftPx, shift);
        M4_EXPECT_EQ(stitcher.height(), kHeight + shift * 2);
        M4_EXPECT_EQ(stitcher.frameCount(), 3);

        const pikasnip::capture::CapturedFrame out =
            stitcher.BuildFrame(pikasnip::platform::RectI{100, 200, 100 + kWidth, 200 + kHeight});
        M4_EXPECT_TRUE(out.isValid());
        M4_EXPECT_EQ(out.width, kWidth);
        M4_EXPECT_EQ(out.height, kHeight + shift * 2);
        M4_EXPECT_EQ(out.virtualBounds.left, 100);
        M4_EXPECT_EQ(out.virtualBounds.top, 200);
        M4_EXPECT_EQ(out.virtualBounds.width(), kWidth);
        M4_EXPECT_EQ(out.virtualBounds.height(), kHeight + shift * 2);

        const int sampleRows[] = {
            0,
            kHeight / 2,
            kHeight - 1,
            kHeight,
            kHeight + shift - 1,
            kHeight + shift,
            kHeight + shift * 2 - 1};
        for (const int row : sampleRows) {
            CheckCanvasDocPixel(out, row, 0);
            CheckCanvasDocPixel(out, row, 1);
            CheckCanvasDocPixel(out, row, kWidth / 2);
            CheckCanvasDocPixel(out, row, kWidth - 1);
        }
    }
}

void TestStickyHeaderFooter() {
    constexpr int kWidth = 160;
    constexpr int kHeight = 240;
    constexpr int kHeader = 10;
    constexpr int kFooter = 10;
    constexpr int kShift = 50;

    pikasnip::capture::ScrollStitcher stitcher;
    M4_EXPECT_TRUE(stitcher.Initialize(MakeStickyFrame(kWidth, kHeight, kHeader, kFooter, 0)));
    const auto result =
        stitcher.Append(MakeStickyFrame(kWidth, kHeight, kHeader, kFooter, kShift));
    M4_EXPECT_TRUE(result.matched);
    M4_EXPECT_TRUE(!result.reachedEnd);
    M4_EXPECT_TRUE(!result.capped);
    M4_EXPECT_EQ(result.shiftPx, kShift);
    M4_EXPECT_EQ(result.overlapPx, kHeight - kShift);
    M4_EXPECT_EQ(stitcher.height(), kHeight + kShift);
    M4_EXPECT_EQ(stitcher.frameCount(), 2);

    const pikasnip::capture::CapturedFrame out =
        stitcher.BuildFrame(pikasnip::platform::RectI{0, 0, kWidth, kHeight});
    M4_EXPECT_TRUE(out.isValid());
    M4_EXPECT_EQ(out.height, kHeight + kShift);
    // Top header rows are preserved at the top of the stitched frame.
    for (int y = 0; y < kHeader; ++y) {
        const size_t offset = static_cast<size_t>(y) * out.strideBytes;
        M4_EXPECT_EQ(out.bgraPixels[offset + 0], static_cast<uint8_t>(16));
        M4_EXPECT_EQ(out.bgraPixels[offset + 1], static_cast<uint8_t>(48));
        M4_EXPECT_EQ(out.bgraPixels[offset + 2], static_cast<uint8_t>(96));
        M4_EXPECT_EQ(out.bgraPixels[offset + 3], static_cast<uint8_t>(255));
    }
    // Appended rows are the new bottom kShift rows of the next frame.
    const auto next = MakeStickyFrame(kWidth, kHeight, kHeader, kFooter, kShift);
    for (int i = 0; i < kShift; ++i) {
        const size_t dstOffset =
            static_cast<size_t>(kHeight + i) * static_cast<size_t>(out.strideBytes);
        const size_t srcOffset =
            static_cast<size_t>(kHeight - kShift + i) * static_cast<size_t>(next.strideBytes);
        M4_EXPECT_EQ(out.bgraPixels[dstOffset + 1], next.bgraPixels[srcOffset + 1]);
        M4_EXPECT_EQ(out.bgraPixels[dstOffset + 2], next.bgraPixels[srcOffset + 2]);
    }
}

void TestScrollbarColumnIgnored() {
    constexpr int kWidth = 200;
    constexpr int kHeight = 150;
    constexpr int kShift = 30;
    // Width 200 -> rightmost 6 columns are ignored.
    constexpr int kScrollbarCols = 6;
    constexpr int kContentWidth = kWidth - kScrollbarCols;

    pikasnip::capture::ScrollStitcher stitcher;
    M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0)));

    pikasnip::capture::CapturedFrame next = MakeDocFrame(kWidth, kHeight, kShift);
    for (int y = 0; y < kHeight; ++y) {
        uint8_t* row = next.bgraPixels.data() + static_cast<size_t>(y) * next.strideBytes;
        for (int x = kContentWidth; x < kWidth; ++x) {
            row[x * 4 + 0] = static_cast<uint8_t>(200 + (y % 40));
            row[x * 4 + 1] = static_cast<uint8_t>(30 + (y % 20));
            row[x * 4 + 2] = static_cast<uint8_t>(90 + (x % 10));
            row[x * 4 + 3] = 255;
        }
    }

    const auto result = stitcher.Append(next);
    M4_EXPECT_TRUE(result.matched);
    M4_EXPECT_TRUE(!result.reachedEnd);
    M4_EXPECT_EQ(result.shiftPx, kShift);
    M4_EXPECT_EQ(result.overlapPx, kHeight - kShift);
    M4_EXPECT_EQ(stitcher.height(), kHeight + kShift);

    const pikasnip::capture::CapturedFrame out =
        stitcher.BuildFrame(pikasnip::platform::RectI{0, 0, kWidth, kHeight});
    M4_EXPECT_TRUE(out.isValid());
    for (int i = 0; i < kShift; ++i) {
        const int canvasRow = kHeight + i;
        const int srcRow = kHeight - kShift + i;
        const uint8_t* dstRow =
            out.bgraPixels.data() + static_cast<size_t>(canvasRow) * out.strideBytes;
        const uint8_t* srcRowData =
            next.bgraPixels.data() + static_cast<size_t>(srcRow) * next.strideBytes;
        for (int x = 0; x < kContentWidth; ++x) {
            uint8_t b = 0;
            uint8_t g = 0;
            uint8_t r = 0;
            DocPixel(kShift + srcRow, x, b, g, r);
            M4_EXPECT_EQ(dstRow[x * 4 + 0], b);
            M4_EXPECT_EQ(dstRow[x * 4 + 1], g);
            M4_EXPECT_EQ(dstRow[x * 4 + 2], r);
            M4_EXPECT_EQ(dstRow[x * 4 + 0], srcRowData[x * 4 + 0]);
        }
    }
}

void TestIdenticalIsReachedEnd() {
    constexpr int kWidth = 120;
    constexpr int kHeight = 90;
    pikasnip::capture::ScrollStitcher stitcher;
    const auto initial = MakeDocFrame(kWidth, kHeight, 0);
    M4_EXPECT_TRUE(stitcher.Initialize(initial));

    const auto r1 = stitcher.Append(MakeDocFrame(kWidth, kHeight, 0));
    M4_EXPECT_TRUE(r1.reachedEnd);
    M4_EXPECT_EQ(r1.shiftPx, 0);
    M4_EXPECT_EQ(r1.overlapPx, kHeight);
    M4_EXPECT_TRUE(!r1.capped);
    M4_EXPECT_EQ(stitcher.height(), kHeight);
    M4_EXPECT_EQ(stitcher.frameCount(), 1);

    // Only ignored scrollbar columns change -> still identical content.
    pikasnip::capture::CapturedFrame sameWithScrollbar = MakeDocFrame(kWidth, kHeight, 0);
    for (int y = 0; y < kHeight; ++y) {
        uint8_t* row =
            sameWithScrollbar.bgraPixels.data() + static_cast<size_t>(y) * sameWithScrollbar.strideBytes;
        for (int x = kWidth - 4; x < kWidth; ++x) {
            row[x * 4 + 0] = static_cast<uint8_t>(y * 3 + 7);
            row[x * 4 + 1] = static_cast<uint8_t>(y * 5 + 11);
            row[x * 4 + 2] = static_cast<uint8_t>(x * 7);
        }
    }
    const auto r2 = stitcher.Append(sameWithScrollbar);
    M4_EXPECT_TRUE(r2.reachedEnd);
    M4_EXPECT_EQ(r2.shiftPx, 0);
    M4_EXPECT_EQ(stitcher.height(), kHeight);
    M4_EXPECT_EQ(stitcher.frameCount(), 1);
}

void TestNoOverlapReturnsNotMatched() {
    constexpr int kWidth = 160;
    constexpr int kHeight = 120;
    pikasnip::capture::ScrollStitcher stitcher;
    M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0)));

    const auto result = stitcher.Append(MakeDocFrame(kWidth, kHeight, 100000));
    M4_EXPECT_TRUE(!result.matched);
    M4_EXPECT_TRUE(!result.reachedEnd);
    M4_EXPECT_TRUE(!result.capped);
    M4_EXPECT_EQ(result.shiftPx, 0);
    M4_EXPECT_EQ(result.overlapPx, 0);
    M4_EXPECT_EQ(stitcher.height(), kHeight);
    M4_EXPECT_EQ(stitcher.frameCount(), 1);
}

void TestMaxFrameCap() {
    constexpr int kWidth = 32;
    constexpr int kHeight = 40;
    constexpr int kShift = 5;
    pikasnip::capture::ScrollStitcher stitcher;
    M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0)));

    pikasnip::capture::ScrollAppendResult last;
    int appends = 0;
    for (int i = 1; i <= pikasnip::capture::ScrollStitcher::kMaxFrames + 2; ++i) {
        last = stitcher.Append(MakeDocFrame(kWidth, kHeight, i * kShift));
        ++appends;
        if (last.capped) {
            break;
        }
        M4_EXPECT_TRUE(last.matched);
        M4_EXPECT_TRUE(!last.reachedEnd);
    }
    M4_EXPECT_EQ(appends, pikasnip::capture::ScrollStitcher::kMaxFrames - 1);
    M4_EXPECT_TRUE(last.matched);
    M4_EXPECT_TRUE(last.capped);
    M4_EXPECT_EQ(stitcher.frameCount(), pikasnip::capture::ScrollStitcher::kMaxFrames);
    M4_EXPECT_EQ(stitcher.height(), kHeight + (pikasnip::capture::ScrollStitcher::kMaxFrames - 1) * kShift);

    const int heightAtCap = stitcher.height();
    const auto afterCap = stitcher.Append(MakeDocFrame(kWidth, kHeight, 999 * kShift));
    M4_EXPECT_TRUE(!afterCap.matched);
    M4_EXPECT_TRUE(afterCap.capped);
    M4_EXPECT_TRUE(!afterCap.reachedEnd);
    M4_EXPECT_EQ(stitcher.frameCount(), pikasnip::capture::ScrollStitcher::kMaxFrames);
    M4_EXPECT_EQ(stitcher.height(), heightAtCap);
}

void TestMaxHeightCap() {
    constexpr int kWidth = 16;
    constexpr int kHeight = 1000;
    constexpr int kShift = 800; // overlap 200 rows = 20% of height
    pikasnip::capture::ScrollStitcher stitcher;
    M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0)));
    M4_EXPECT_TRUE(stitcher.height() == kHeight);

    pikasnip::capture::ScrollAppendResult last;
    int appends = 0;
    for (int i = 1; i <= pikasnip::capture::ScrollStitcher::kMaxFrames + 5; ++i) {
        last = stitcher.Append(MakeDocFrame(kWidth, kHeight, i * kShift));
        ++appends;
        if (last.capped) {
            break;
        }
        M4_EXPECT_TRUE(last.matched);
        M4_EXPECT_TRUE(!last.reachedEnd);
    }
    M4_EXPECT_EQ(appends, 19);
    M4_EXPECT_TRUE(last.matched);
    M4_EXPECT_TRUE(last.capped);
    M4_EXPECT_EQ(last.shiftPx, 600);
    M4_EXPECT_EQ(stitcher.height(), pikasnip::capture::ScrollStitcher::kMaxHeightPx);
    M4_EXPECT_EQ(stitcher.frameCount(), 20);
    M4_EXPECT_TRUE(stitcher.frameCount() < pikasnip::capture::ScrollStitcher::kMaxFrames);

    const pikasnip::capture::CapturedFrame out =
        stitcher.BuildFrame(pikasnip::platform::RectI{0, 0, kWidth, kHeight});
    M4_EXPECT_TRUE(out.isValid());
    M4_EXPECT_EQ(out.height, pikasnip::capture::ScrollStitcher::kMaxHeightPx);
    M4_EXPECT_EQ(static_cast<int>(out.bgraPixels.size()), kWidth * 4 * 16000);
    CheckCanvasDocPixel(out, 0, 0);
    CheckCanvasDocPixel(out, 15999, 0);
    CheckCanvasDocPixel(out, 15999, kWidth - 1);

    const auto afterCap = stitcher.Append(MakeDocFrame(kWidth, kHeight, 900 * kShift));
    M4_EXPECT_TRUE(!afterCap.matched);
    M4_EXPECT_TRUE(afterCap.capped);
    M4_EXPECT_EQ(stitcher.height(), pikasnip::capture::ScrollStitcher::kMaxHeightPx);
    M4_EXPECT_EQ(stitcher.frameCount(), 20);
}

void TestInvalidAndMismatchedInputs() {
    using pikasnip::platform::RectI;
    constexpr int kWidth = 40;
    constexpr int kHeight = 30;

    // Uninitialized stitcher is inert and safe.
    {
        pikasnip::capture::ScrollStitcher stitcher;
        M4_EXPECT_TRUE(!stitcher.isInitialized());
        M4_EXPECT_EQ(stitcher.width(), 0);
        M4_EXPECT_EQ(stitcher.height(), 0);
        M4_EXPECT_EQ(stitcher.frameCount(), 0);
        const auto result = stitcher.Append(MakeDocFrame(kWidth, kHeight, 0));
        M4_EXPECT_TRUE(!result.matched);
        M4_EXPECT_TRUE(!result.reachedEnd);
        M4_EXPECT_TRUE(!result.capped);
        const pikasnip::capture::CapturedFrame out = stitcher.BuildFrame(RectI{0, 0, 10, 10});
        M4_EXPECT_TRUE(!out.isValid());
    }

    // Invalid initial frames are rejected.
    {
        pikasnip::capture::ScrollStitcher stitcher;
        const pikasnip::capture::CapturedFrame empty;
        M4_EXPECT_TRUE(!stitcher.Initialize(empty));
        M4_EXPECT_TRUE(!stitcher.isInitialized());

        pikasnip::capture::CapturedFrame badStride = MakeDocFrame(kWidth, kHeight, 0);
        badStride.strideBytes = kWidth * 4 - 4;
        M4_EXPECT_TRUE(!stitcher.Initialize(badStride));
        M4_EXPECT_TRUE(!stitcher.isInitialized());

        pikasnip::capture::CapturedFrame truncated = MakeDocFrame(kWidth, kHeight, 0);
        truncated.bgraPixels.resize(16);
        M4_EXPECT_TRUE(!stitcher.Initialize(truncated));
        M4_EXPECT_TRUE(!stitcher.isInitialized());

        pikasnip::capture::CapturedFrame tooTall =
            MakeDocFrame(4, pikasnip::capture::ScrollStitcher::kMaxHeightPx + 1, 0);
        M4_EXPECT_TRUE(!stitcher.Initialize(tooTall));
        M4_EXPECT_TRUE(!stitcher.isInitialized());
    }

    // Mismatched/invalid next frames are rejected without mutating state.
    {
        pikasnip::capture::ScrollStitcher stitcher;
        M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0)));

        const pikasnip::capture::CapturedFrame wider = MakeDocFrame(kWidth + 1, kHeight, 0);
        const auto rWide = stitcher.Append(wider);
        M4_EXPECT_TRUE(!rWide.matched);
        M4_EXPECT_TRUE(!rWide.capped);

        const pikasnip::capture::CapturedFrame taller = MakeDocFrame(kWidth, kHeight + 1, 0);
        const auto rTall = stitcher.Append(taller);
        M4_EXPECT_TRUE(!rTall.matched);

        pikasnip::capture::CapturedFrame paddedStride = MakeDocFrame(kWidth, kHeight, 0);
        paddedStride.strideBytes = kWidth * 4 + 4;
        paddedStride.bgraPixels.assign(
            static_cast<size_t>(paddedStride.strideBytes) * kHeight, 0U);
        const auto rStride = stitcher.Append(paddedStride);
        M4_EXPECT_TRUE(!rStride.matched);

        pikasnip::capture::CapturedFrame truncated = MakeDocFrame(kWidth, kHeight, 0);
        truncated.bgraPixels.resize(64);
        const auto rTrunc = stitcher.Append(truncated);
        M4_EXPECT_TRUE(!rTrunc.matched);

        const pikasnip::capture::CapturedFrame empty;
        const auto rEmpty = stitcher.Append(empty);
        M4_EXPECT_TRUE(!rEmpty.matched);

        M4_EXPECT_TRUE(stitcher.isInitialized());
        M4_EXPECT_EQ(stitcher.width(), kWidth);
        M4_EXPECT_EQ(stitcher.height(), kHeight);
        M4_EXPECT_EQ(stitcher.frameCount(), 1);

        // A valid frame still works after rejected frames.
        const auto ok = stitcher.Append(MakeDocFrame(kWidth, kHeight, 10));
        M4_EXPECT_TRUE(ok.matched);
        M4_EXPECT_EQ(ok.shiftPx, 10);
        M4_EXPECT_EQ(stitcher.height(), kHeight + 10);
        M4_EXPECT_EQ(stitcher.frameCount(), 2);
    }
}

void TestBuildFrameContentAndAlpha() {
    using pikasnip::platform::RectI;
    constexpr int kWidth = 40;
    constexpr int kHeight = 30;
    constexpr int kShift = 10;

    pikasnip::capture::ScrollStitcher stitcher;
    // Source frames have non-opaque alpha; output must force alpha 255.
    M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0, 0)));
    const auto appendResult = stitcher.Append(MakeDocFrame(kWidth, kHeight, kShift, 64));
    M4_EXPECT_TRUE(appendResult.matched);
    M4_EXPECT_EQ(appendResult.shiftPx, kShift);

    const pikasnip::capture::CapturedFrame out =
        stitcher.BuildFrame(RectI{500, 700, 500 + kWidth, 700 + kHeight});
    M4_EXPECT_TRUE(out.isValid());
    M4_EXPECT_EQ(out.width, kWidth);
    M4_EXPECT_EQ(out.height, kHeight + kShift);
    M4_EXPECT_EQ(out.strideBytes, kWidth * 4);
    M4_EXPECT_EQ(static_cast<int>(out.bgraPixels.size()), kWidth * 4 * (kHeight + kShift));
    M4_EXPECT_EQ(out.virtualBounds.left, 500);
    M4_EXPECT_EQ(out.virtualBounds.top, 700);
    M4_EXPECT_EQ(out.virtualBounds.right, 500 + kWidth);
    M4_EXPECT_EQ(out.virtualBounds.bottom, 700 + kHeight + kShift);

    for (int y = 0; y < kHeight + kShift; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            CheckCanvasDocPixel(out, y, x);
        }
    }
}

pikasnip::capture::CapturedFrame MakeSolidFrame(
    int width,
    int height,
    uint8_t b,
    uint8_t g,
    uint8_t r) {
    using pikasnip::platform::RectI;
    pikasnip::capture::CapturedFrame frame;
    frame.virtualBounds = RectI{0, 0, width, height};
    frame.width = width;
    frame.height = height;
    frame.strideBytes = width * 4;
    frame.bgraPixels.resize(static_cast<size_t>(frame.strideBytes) * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y) {
        uint8_t* row = frame.bgraPixels.data() + static_cast<size_t>(y) * frame.strideBytes;
        for (int x = 0; x < width; ++x) {
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = 255;
        }
    }
    return frame;
}

pikasnip::capture::CapturedFrame MakeRepeatedFrame(
    int width,
    int height,
    int scrollOffset,
    int period) {
    using pikasnip::platform::RectI;
    pikasnip::capture::CapturedFrame frame;
    frame.virtualBounds = RectI{0, 0, width, height};
    frame.width = width;
    frame.height = height;
    frame.strideBytes = width * 4;
    frame.bgraPixels.resize(static_cast<size_t>(frame.strideBytes) * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y) {
        uint8_t* row = frame.bgraPixels.data() + static_cast<size_t>(y) * frame.strideBytes;
        const int docRow = (scrollOffset + y) % period;
        for (int x = 0; x < width; ++x) {
            uint8_t b = 0;
            uint8_t g = 0;
            uint8_t r = 0;
            DocPixel(docRow, x, b, g, r);
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = 255;
        }
    }
    return frame;
}

bool RowIsSolid(
    const pikasnip::capture::CapturedFrame& frame,
    int row,
    uint8_t b,
    uint8_t g,
    uint8_t r) {
    if (row < 0 || row >= frame.height) {
        return false;
    }
    const uint8_t* rowData =
        frame.bgraPixels.data() + static_cast<size_t>(row) * frame.strideBytes;
    for (int x = 0; x < frame.width; ++x) {
        if (rowData[x * 4 + 0] != b || rowData[x * 4 + 1] != g ||
            rowData[x * 4 + 2] != r || rowData[x * 4 + 3] != 255) {
            return false;
        }
    }
    return true;
}

void TestStickyFooterContentContinuity() {
    using pikasnip::platform::RectI;
    constexpr int kWidth = 160;
    constexpr int kHeight = 240;
    constexpr int kHeader = 10;
    constexpr int kFooter = 10;
    constexpr int kContent = kHeight - kHeader - kFooter;

    pikasnip::capture::ScrollStitcher stitcher;
    M4_EXPECT_TRUE(
        stitcher.Initialize(MakeStickyFrame(kWidth, kHeight, kHeader, kFooter, 0)));
    const auto r1 =
        stitcher.Append(MakeStickyFrame(kWidth, kHeight, kHeader, kFooter, 50));
    M4_EXPECT_TRUE(r1.matched);
    M4_EXPECT_TRUE(!r1.reachedEnd);
    M4_EXPECT_EQ(r1.shiftPx, 50);
    M4_EXPECT_EQ(stitcher.height(), kHeight + 50);

    const auto r2 =
        stitcher.Append(MakeStickyFrame(kWidth, kHeight, kHeader, kFooter, 120));
    M4_EXPECT_TRUE(r2.matched);
    M4_EXPECT_TRUE(!r2.reachedEnd);
    M4_EXPECT_TRUE(!r2.capped);
    M4_EXPECT_EQ(r2.shiftPx, 70);
    M4_EXPECT_EQ(r2.overlapPx, kHeight - 70);
    M4_EXPECT_EQ(stitcher.height(), kHeight + 120);
    M4_EXPECT_EQ(stitcher.frameCount(), 3);

    const pikasnip::capture::CapturedFrame out =
        stitcher.BuildFrame(RectI{10, 20, 10 + kWidth, 20 + kHeight});
    M4_EXPECT_TRUE(out.isValid());
    M4_EXPECT_EQ(out.height, kHeight + 120);

    // Header appears exactly once at the top; footer appears exactly once at the bottom.
    int headerSolidRows = 0;
    int footerSolidRows = 0;
    for (int y = 0; y < out.height; ++y) {
        if (RowIsSolid(out, y, 16, 48, 96)) {
            ++headerSolidRows;
            M4_EXPECT_TRUE(y < kHeader);
        }
        if (RowIsSolid(out, y, 224, 192, 160)) {
            ++footerSolidRows;
        }
    }
    M4_EXPECT_EQ(headerSolidRows, kHeader);
    M4_EXPECT_EQ(footerSolidRows, kFooter);
    for (int y = 0; y < kHeader; ++y) {
        M4_EXPECT_TRUE(RowIsSolid(out, y, 16, 48, 96));
    }
    for (int y = out.height - kFooter; y < out.height; ++y) {
        M4_EXPECT_TRUE(RowIsSolid(out, y, 224, 192, 160));
    }

    // Content rows are continuous from document row 0 through kContent + 120 - 1.
    const int contentRows = kContent + 120;
    for (int docRow = 0; docRow < contentRows; ++docRow) {
        const int canvasRow = kHeader + docRow;
        CheckCanvasDocPixelAt(out, canvasRow, docRow, 0);
        CheckCanvasDocPixelAt(out, canvasRow, docRow, 1);
        CheckCanvasDocPixelAt(out, canvasRow, docRow, kWidth / 2);
        CheckCanvasDocPixelAt(out, canvasRow, docRow, kWidth - 1);
    }
}

void BlankStickyFrameDocRows(
    pikasnip::capture::CapturedFrame& frame,
    int headerHeight,
    int footerHeight,
    int scrollOffset,
    int docRowBegin,
    int docRowEnd) {
    for (int y = headerHeight; y < frame.height - footerHeight; ++y) {
        const int docRow = scrollOffset + (y - headerHeight);
        if (docRow < docRowBegin || docRow >= docRowEnd) {
            continue;
        }
        uint8_t* row =
            frame.bgraPixels.data() + static_cast<size_t>(y) * frame.strideBytes;
        for (int x = 0; x < frame.width; ++x) {
            row[x * 4 + 0] = 120;
            row[x * 4 + 1] = 120;
            row[x * 4 + 2] = 120;
            row[x * 4 + 3] = 255;
        }
    }
}

void TestStickyFooterCountStability() {
    using pikasnip::platform::RectI;
    constexpr int kWidth = 160;
    constexpr int kHeight = 240;
    constexpr int kHeader = 10;
    constexpr int kFooter = 10;
    constexpr int kContent = kHeight - kHeader - kFooter;

    // Document rows 265..269 and 335..339 are blank (solid gray). After the
    // frame at offset 50, those blank rows sit directly above the footer in
    // both frame 2 (y 225..229) and frame 3 (offset 120, y 225..229), so fresh
    // footer detection on frame 3 sees 15 identical bottom rows instead of 10.
    auto makeFrame = [&](int scrollOffset) {
        auto frame = MakeStickyFrame(kWidth, kHeight, kHeader, kFooter, scrollOffset);
        BlankStickyFrameDocRows(frame, kHeader, kFooter, scrollOffset, 265, 270);
        BlankStickyFrameDocRows(frame, kHeader, kFooter, scrollOffset, 335, 340);
        return frame;
    };

    pikasnip::capture::ScrollStitcher stitcher;
    M4_EXPECT_TRUE(stitcher.Initialize(MakeStickyFrame(kWidth, kHeight, kHeader, kFooter, 0)));

    const auto frame2 = makeFrame(50);
    const auto r1 = stitcher.Append(frame2);
    M4_EXPECT_TRUE(r1.matched);
    M4_EXPECT_TRUE(!r1.reachedEnd);
    M4_EXPECT_EQ(r1.shiftPx, 50);
    M4_EXPECT_EQ(stitcher.height(), kHeight + 50);

    const auto frame3 = makeFrame(120);
    // Precondition: the bottom 5 content rows match between frame 2 and frame 3.
    for (int y = kHeight - kFooter - 5; y < kHeight - kFooter; ++y) {
        M4_EXPECT_TRUE(RowIsSolid(frame2, y, 120, 120, 120));
        M4_EXPECT_TRUE(RowIsSolid(frame3, y, 120, 120, 120));
    }
    M4_EXPECT_TRUE(!RowIsSolid(frame2, kHeight - kFooter - 6, 120, 120, 120) &&
                   !RowIsSolid(frame3, kHeight - kFooter - 6, 120, 120, 120));

    const auto r2 = stitcher.Append(frame3);
    M4_EXPECT_TRUE(r2.matched);
    M4_EXPECT_TRUE(!r2.reachedEnd);
    M4_EXPECT_TRUE(!r2.capped);
    M4_EXPECT_EQ(r2.shiftPx, 70);
    // Height grows by shift only: 240 + 50 + 70 = 360, not +5 footer drift.
    M4_EXPECT_EQ(stitcher.height(), kHeight + 120);
    M4_EXPECT_EQ(stitcher.frameCount(), 3);

    const pikasnip::capture::CapturedFrame out =
        stitcher.BuildFrame(RectI{0, 0, kWidth, kHeight});
    M4_EXPECT_TRUE(out.isValid());
    M4_EXPECT_EQ(out.height, kHeight + 120);

    int headerSolidRows = 0;
    int footerSolidRows = 0;
    for (int y = 0; y < out.height; ++y) {
        if (RowIsSolid(out, y, 16, 48, 96)) {
            ++headerSolidRows;
            M4_EXPECT_TRUE(y < kHeader);
        }
        if (RowIsSolid(out, y, 224, 192, 160)) {
            ++footerSolidRows;
        }
    }
    M4_EXPECT_EQ(headerSolidRows, kHeader);
    M4_EXPECT_EQ(footerSolidRows, kFooter);
    for (int y = out.height - kFooter; y < out.height; ++y) {
        M4_EXPECT_TRUE(RowIsSolid(out, y, 224, 192, 160));
    }

    const int contentRows = kContent + 120;
    for (int docRow = 0; docRow < contentRows; ++docRow) {
        const int canvasRow = kHeader + docRow;
        if ((docRow >= 265 && docRow < 270) || (docRow >= 335 && docRow < 340)) {
            M4_EXPECT_TRUE(RowIsSolid(out, canvasRow, 120, 120, 120));
            continue;
        }
        CheckCanvasDocPixelAt(out, canvasRow, docRow, 0);
        CheckCanvasDocPixelAt(out, canvasRow, docRow, 1);
        CheckCanvasDocPixelAt(out, canvasRow, docRow, kWidth / 2);
        CheckCanvasDocPixelAt(out, canvasRow, docRow, kWidth - 1);
    }
}

void TestStickyHeaderOnly() {
    using pikasnip::platform::RectI;
    constexpr int kWidth = 140;
    constexpr int kHeight = 220;
    constexpr int kHeader = 12;
    constexpr int kContent = kHeight - kHeader;

    pikasnip::capture::ScrollStitcher stitcher;
    M4_EXPECT_TRUE(stitcher.Initialize(MakeStickyFrame(kWidth, kHeight, kHeader, 0, 0)));
    const auto r1 = stitcher.Append(MakeStickyFrame(kWidth, kHeight, kHeader, 0, 40));
    M4_EXPECT_TRUE(r1.matched);
    M4_EXPECT_EQ(r1.shiftPx, 40);
    const auto r2 = stitcher.Append(MakeStickyFrame(kWidth, kHeight, kHeader, 0, 115));
    M4_EXPECT_TRUE(r2.matched);
    M4_EXPECT_EQ(r2.shiftPx, 75);
    M4_EXPECT_EQ(stitcher.height(), kHeight + 115);

    const pikasnip::capture::CapturedFrame out =
        stitcher.BuildFrame(RectI{0, 0, kWidth, kHeight});
    M4_EXPECT_TRUE(out.isValid());
    int headerSolidRows = 0;
    for (int y = 0; y < out.height; ++y) {
        if (RowIsSolid(out, y, 16, 48, 96)) {
            ++headerSolidRows;
            M4_EXPECT_TRUE(y < kHeader);
        }
    }
    M4_EXPECT_EQ(headerSolidRows, kHeader);
    const int contentRows = kContent + 115;
    for (int docRow = 0; docRow < contentRows; ++docRow) {
        const int canvasRow = kHeader + docRow;
        CheckCanvasDocPixelAt(out, canvasRow, docRow, 0);
        CheckCanvasDocPixelAt(out, canvasRow, docRow, kWidth - 1);
    }
}

void TestBlankAndRepetitiveAmbiguity() {
    constexpr int kWidth = 160;

    // Identical blank frames have no feature rows, so the reachedEnd guard
    // rejects them as unmatched instead of treating them as end-of-page.
    {
        constexpr int kHeight = 100;
        pikasnip::capture::ScrollStitcher stitcher;
        M4_EXPECT_TRUE(stitcher.Initialize(MakeSolidFrame(kWidth, kHeight, 200, 200, 200)));
        const auto result = stitcher.Append(MakeSolidFrame(kWidth, kHeight, 200, 200, 200));
        M4_EXPECT_TRUE(!result.matched);
        M4_EXPECT_TRUE(!result.reachedEnd);
        M4_EXPECT_TRUE(!result.capped);
        M4_EXPECT_EQ(result.shiftPx, 0);
        M4_EXPECT_EQ(result.overlapPx, 0);
        M4_EXPECT_EQ(stitcher.height(), kHeight);
        M4_EXPECT_EQ(stitcher.frameCount(), 1);
    }

    // Near-blank page with exactly 2% new content rows (4 of 200): >=98% of
    // rows are identical, but too few feature rows exist -> must NOT be
    // reported as reachedEnd.
    {
        constexpr int kHeight = 200;
        constexpr int kNewRows = 4;
        pikasnip::capture::ScrollStitcher stitcher;
        M4_EXPECT_TRUE(stitcher.Initialize(MakeSolidFrame(kWidth, kHeight, 200, 200, 200)));
        pikasnip::capture::CapturedFrame next =
            MakeSolidFrame(kWidth, kHeight, 200, 200, 200);
        for (int y = kHeight - kNewRows; y < kHeight; ++y) {
            uint8_t* row = next.bgraPixels.data() + static_cast<size_t>(y) * next.strideBytes;
            for (int x = 0; x < kWidth; ++x) {
                row[x * 4 + 0] = 10;
                row[x * 4 + 1] = 20;
                row[x * 4 + 2] = 30;
            }
        }
        const auto result = stitcher.Append(next);
        M4_EXPECT_TRUE(!result.matched);
        M4_EXPECT_TRUE(!result.reachedEnd);
        M4_EXPECT_TRUE(!result.capped);
        M4_EXPECT_EQ(result.shiftPx, 0);
        M4_EXPECT_EQ(result.overlapPx, 0);
        M4_EXPECT_EQ(stitcher.height(), kHeight);
        M4_EXPECT_EQ(stitcher.frameCount(), 1);
    }

    // Near-blank frames: no non-uniform feature rows in the overlap -> reject.
    {
        constexpr int kHeight = 200;
        pikasnip::capture::ScrollStitcher stitcher;
        M4_EXPECT_TRUE(stitcher.Initialize(MakeSolidFrame(kWidth, kHeight, 200, 200, 200)));
        pikasnip::capture::CapturedFrame next =
            MakeSolidFrame(kWidth, kHeight, 200, 200, 200);
        for (int y = kHeight - 12; y < kHeight; ++y) {
            uint8_t* row = next.bgraPixels.data() + static_cast<size_t>(y) * next.strideBytes;
            for (int x = 0; x < kWidth; ++x) {
                row[x * 4 + 0] = 10;
                row[x * 4 + 1] = 20;
                row[x * 4 + 2] = 30;
            }
        }
        const auto result = stitcher.Append(next);
        M4_EXPECT_TRUE(!result.matched);
        M4_EXPECT_TRUE(!result.reachedEnd);
        M4_EXPECT_TRUE(!result.capped);
        M4_EXPECT_EQ(result.shiftPx, 0);
        M4_EXPECT_EQ(result.overlapPx, 0);
        M4_EXPECT_EQ(stitcher.height(), kHeight);
        M4_EXPECT_EQ(stitcher.frameCount(), 1);
    }

    // Repetitive textured content: multiple distant shifts match equally well.
    {
        constexpr int kHeight = 240;
        constexpr int kPeriod = 40;
        pikasnip::capture::ScrollStitcher stitcher;
        M4_EXPECT_TRUE(
            stitcher.Initialize(MakeRepeatedFrame(kWidth, kHeight, 0, kPeriod)));
        const auto result =
            stitcher.Append(MakeRepeatedFrame(kWidth, kHeight, 10, kPeriod));
        M4_EXPECT_TRUE(!result.matched);
        M4_EXPECT_TRUE(!result.reachedEnd);
        M4_EXPECT_TRUE(!result.capped);
        M4_EXPECT_EQ(result.shiftPx, 0);
        M4_EXPECT_EQ(stitcher.height(), kHeight);
        M4_EXPECT_EQ(stitcher.frameCount(), 1);
    }
}

void TestByteCapAndOversizedRejection() {
    using pikasnip::capture::ScrollStitcher;
    using pikasnip::platform::RectI;

    // Huge metadata without pixels is rejected before any allocation.
    {
        pikasnip::capture::CapturedFrame huge;
        huge.width = std::numeric_limits<int32_t>::max();
        huge.height = 100;
        huge.strideBytes = std::numeric_limits<int32_t>::max();
        ScrollStitcher stitcher;
        M4_EXPECT_TRUE(!stitcher.Initialize(huge));
        M4_EXPECT_TRUE(!stitcher.isInitialized());
    }

    // Valid pixels, within kMaxHeightPx, but exceeds kMaxCanvasBytes.
    {
        constexpr int kWidth = 1049;
        constexpr int kHeight = 16000;
        constexpr int kStride = kWidth * 4;
        const size_t bytes = static_cast<size_t>(kStride) * static_cast<size_t>(kHeight);
        M4_EXPECT_TRUE(bytes > ScrollStitcher::kMaxCanvasBytes);
        pikasnip::capture::CapturedFrame oversized;
        oversized.virtualBounds = RectI{0, 0, kWidth, kHeight};
        oversized.width = kWidth;
        oversized.height = kHeight;
        oversized.strideBytes = kStride;
        oversized.bgraPixels.assign(bytes, 200U);
        ScrollStitcher stitcher;
        M4_EXPECT_TRUE(!stitcher.Initialize(oversized));
        M4_EXPECT_TRUE(!stitcher.isInitialized());
    }

    // Effective max rows is capped by bytes; Append respects the byte cap.
    {
        constexpr int kWidth = 1049;
        constexpr int kHeight = 1000;
        constexpr int kShift = 850; // overlap 150 rows = 15%
        const int expectedMaxRows = std::min(
            ScrollStitcher::kMaxHeightPx,
            static_cast<int>(ScrollStitcher::kMaxCanvasBytes /
                             (static_cast<size_t>(kWidth) * 4U)));
        M4_EXPECT_TRUE(expectedMaxRows < ScrollStitcher::kMaxHeightPx);
        ScrollStitcher stitcher;
        M4_EXPECT_TRUE(!stitcher.isCapped());
        M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0)));
        M4_EXPECT_TRUE(!stitcher.isCapped());
        pikasnip::capture::ScrollAppendResult last;
        int appends = 0;
        for (int i = 1; i <= ScrollStitcher::kMaxFrames + 2; ++i) {
            last = stitcher.Append(MakeDocFrame(kWidth, kHeight, i * kShift));
            ++appends;
            if (last.capped) {
                break;
            }
            M4_EXPECT_TRUE(last.matched);
            M4_EXPECT_TRUE(!last.reachedEnd);
            M4_EXPECT_TRUE(!stitcher.isCapped());
        }
        const int beforeLast = kHeight + (appends - 1) * kShift;
        M4_EXPECT_TRUE(last.matched);
        M4_EXPECT_TRUE(last.capped);
        M4_EXPECT_TRUE(stitcher.isCapped());
        M4_EXPECT_EQ(last.shiftPx, expectedMaxRows - beforeLast);
        M4_EXPECT_EQ(stitcher.height(), expectedMaxRows);
        M4_EXPECT_TRUE(stitcher.height() * static_cast<int>(kWidth) * 4 <=
                       static_cast<int>(ScrollStitcher::kMaxCanvasBytes));
        M4_EXPECT_EQ(stitcher.frameCount(), appends + 1);
        M4_EXPECT_TRUE(stitcher.frameCount() <= ScrollStitcher::kMaxFrames);
        const auto afterCap = stitcher.Append(MakeDocFrame(kWidth, kHeight, 999 * kShift));
        M4_EXPECT_TRUE(!afterCap.matched);
        M4_EXPECT_TRUE(afterCap.capped);
        M4_EXPECT_TRUE(stitcher.isCapped());
        M4_EXPECT_EQ(stitcher.height(), expectedMaxRows);
    }

    // Initial frame filling the byte-capped row limit marks isCapped().
    {
        constexpr int kWidth = 1049;
        const int maxRows = std::min(
            ScrollStitcher::kMaxHeightPx,
            static_cast<int>(ScrollStitcher::kMaxCanvasBytes /
                             (static_cast<size_t>(kWidth) * 4U)));
        M4_EXPECT_TRUE(maxRows < ScrollStitcher::kMaxHeightPx);
        ScrollStitcher stitcher;
        M4_EXPECT_TRUE(!stitcher.isCapped());
        M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, maxRows, 0)));
        M4_EXPECT_TRUE(stitcher.isInitialized());
        M4_EXPECT_TRUE(stitcher.isCapped());
        M4_EXPECT_EQ(stitcher.height(), maxRows);
        // This height fills the byte cap: one more row would exceed 64 MiB.
        M4_EXPECT_TRUE(static_cast<size_t>(maxRows) * static_cast<size_t>(kWidth) * 4U <=
                       ScrollStitcher::kMaxCanvasBytes);
        M4_EXPECT_TRUE(static_cast<size_t>(maxRows + 1) * static_cast<size_t>(kWidth) * 4U >
                       ScrollStitcher::kMaxCanvasBytes);
        const auto cappedAppend = stitcher.Append(MakeDocFrame(kWidth, 1000, 10));
        M4_EXPECT_TRUE(!cappedAppend.matched);
        M4_EXPECT_TRUE(cappedAppend.capped);
        M4_EXPECT_TRUE(stitcher.isCapped());
        M4_EXPECT_EQ(stitcher.height(), maxRows);
        M4_EXPECT_EQ(stitcher.frameCount(), 1);
    }
}

void TestTakeFrameMoveAndBounds() {
    using pikasnip::capture::ScrollStitcher;
    using pikasnip::platform::RectI;
    constexpr int kWidth = 40;
    constexpr int kHeight = 30;
    constexpr int kShift = 10;

    ScrollStitcher stitcher;
    M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(kWidth, kHeight, 0, 0)));
    const auto appendResult = stitcher.Append(MakeDocFrame(kWidth, kHeight, kShift, 64));
    M4_EXPECT_TRUE(appendResult.matched);
    M4_EXPECT_EQ(appendResult.shiftPx, kShift);

    const pikasnip::capture::CapturedFrame out =
        stitcher.TakeFrame(RectI{500, 700, 0, 0});
    M4_EXPECT_TRUE(out.isValid());
    M4_EXPECT_EQ(out.width, kWidth);
    M4_EXPECT_EQ(out.height, kHeight + kShift);
    M4_EXPECT_EQ(out.strideBytes, kWidth * 4);
    M4_EXPECT_EQ(static_cast<int>(out.bgraPixels.size()),
                 kWidth * 4 * (kHeight + kShift));
    M4_EXPECT_EQ(out.virtualBounds.left, 500);
    M4_EXPECT_EQ(out.virtualBounds.top, 700);
    M4_EXPECT_EQ(out.virtualBounds.right, 500 + kWidth);
    M4_EXPECT_EQ(out.virtualBounds.bottom, 700 + kHeight + kShift);
    for (int y = 0; y < kHeight + kShift; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            CheckCanvasDocPixel(out, y, x);
            const size_t alphaOffset =
                static_cast<size_t>(y) * out.strideBytes + static_cast<size_t>(x) * 4U + 3U;
            M4_EXPECT_EQ(out.bgraPixels[alphaOffset], static_cast<uint8_t>(255));
        }
    }

    // Stitcher is reset and no longer owns the canvas.
    M4_EXPECT_TRUE(!stitcher.isInitialized());
    M4_EXPECT_EQ(stitcher.width(), 0);
    M4_EXPECT_EQ(stitcher.height(), 0);
    M4_EXPECT_EQ(stitcher.frameCount(), 0);
    const pikasnip::capture::CapturedFrame again = stitcher.TakeFrame(RectI{0, 0, 0, 0});
    M4_EXPECT_TRUE(!again.isValid());
    const pikasnip::capture::CapturedFrame rebuilt = stitcher.BuildFrame(RectI{0, 0, 0, 0});
    M4_EXPECT_TRUE(!rebuilt.isValid());
    const auto afterTake = stitcher.Append(MakeDocFrame(kWidth, kHeight, kShift));
    M4_EXPECT_TRUE(!afterTake.matched);

    // Origin overflow is rejected safely without moving the canvas.
    ScrollStitcher stitcher2;
    M4_EXPECT_TRUE(stitcher2.Initialize(MakeDocFrame(kWidth, kHeight, 0, 0)));
    const pikasnip::capture::CapturedFrame overflowTake = stitcher2.TakeFrame(
        RectI{std::numeric_limits<int32_t>::max() - 5, 0, 0, 0});
    M4_EXPECT_TRUE(!overflowTake.isValid());
    M4_EXPECT_TRUE(stitcher2.isInitialized());
    M4_EXPECT_EQ(stitcher2.height(), kHeight);
    const pikasnip::capture::CapturedFrame overflowBuild = stitcher2.BuildFrame(
        RectI{0, std::numeric_limits<int32_t>::max() - 5, 0, 0});
    M4_EXPECT_TRUE(!overflowBuild.isValid());
    M4_EXPECT_TRUE(stitcher2.isInitialized());
    const pikasnip::capture::CapturedFrame okTake =
        stitcher2.TakeFrame(RectI{10, 20, 0, 0});
    M4_EXPECT_TRUE(okTake.isValid());
    M4_EXPECT_EQ(okTake.height, kHeight);
}

void TestOverflowAndInvalidInputs() {
    using pikasnip::capture::ScrollStitcher;

    // Extreme dimensions / negative stride must be rejected without overflow UB.
    {
        ScrollStitcher stitcher;
        pikasnip::capture::CapturedFrame frame;
        frame.width = std::numeric_limits<int32_t>::max();
        frame.height = 1;
        frame.strideBytes = 4;
        M4_EXPECT_TRUE(!stitcher.Initialize(frame));
        M4_EXPECT_TRUE(!stitcher.isInitialized());

        frame.width = 16;
        frame.height = 16;
        frame.strideBytes = -4;
        frame.bgraPixels.assign(16 * 16 * 4, 0U);
        M4_EXPECT_TRUE(!stitcher.Initialize(frame));

        frame.strideBytes = 16 * 4;
        frame.width = 0;
        M4_EXPECT_TRUE(!stitcher.Initialize(frame));

        frame.width = 16;
        frame.height = -1;
        M4_EXPECT_TRUE(!stitcher.Initialize(frame));

        frame.width = 0x40000000;
        frame.height = 0x40000000;
        frame.strideBytes = std::numeric_limits<int32_t>::max();
        frame.bgraPixels.clear();
        M4_EXPECT_TRUE(!stitcher.Initialize(frame));
    }

    // Overflowing next frame is rejected without mutating state.
    {
        ScrollStitcher stitcher;
        M4_EXPECT_TRUE(stitcher.Initialize(MakeDocFrame(40, 30, 0)));
        pikasnip::capture::CapturedFrame bad;
        bad.width = std::numeric_limits<int32_t>::max();
        bad.height = std::numeric_limits<int32_t>::max();
        bad.strideBytes = std::numeric_limits<int32_t>::max();
        const auto result = stitcher.Append(bad);
        M4_EXPECT_TRUE(!result.matched);
        M4_EXPECT_TRUE(!result.capped);
        M4_EXPECT_TRUE(stitcher.isInitialized());
        M4_EXPECT_EQ(stitcher.height(), 30);
        M4_EXPECT_EQ(stitcher.frameCount(), 1);
        const auto ok = stitcher.Append(MakeDocFrame(40, 30, 10));
        M4_EXPECT_TRUE(ok.matched);
        M4_EXPECT_EQ(ok.shiftPx, 10);
    }
}

} // namespace

int RunMilestone4Tests() {
    gM4Failures = 0;
    TestKnownShifts();
    TestStickyHeaderFooter();
    TestStickyFooterContentContinuity();
    TestStickyFooterCountStability();
    TestStickyHeaderOnly();
    TestScrollbarColumnIgnored();
    TestIdenticalIsReachedEnd();
    TestNoOverlapReturnsNotMatched();
    TestBlankAndRepetitiveAmbiguity();
    TestMaxFrameCap();
    TestMaxHeightCap();
    TestInvalidAndMismatchedInputs();
    TestOverflowAndInvalidInputs();
    TestBuildFrameContentAndAlpha();
    TestTakeFrameMoveAndBounds();
    TestByteCapAndOversizedRejection();
    return gM4Failures;
}
