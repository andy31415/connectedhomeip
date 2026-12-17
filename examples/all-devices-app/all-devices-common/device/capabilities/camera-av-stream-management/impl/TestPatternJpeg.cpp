/*
 *
 *    Copyright (c) 2026 Project CHIP Authors
 *    All rights reserved.
 *
 *    Licensed under the Apache License, Version 2.0 (the "License");
 *    you may not use this file except in compliance with the License.
 *    You may obtain a copy of the License at
 *
 *        http://www.apache.org/licenses/LICENSE-2.0
 *
 *    Unless required by applicable law or agreed to in writing, software
 *    distributed under the License is distributed on an "AS IS" BASIS,
 *    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *    See the License for the specific language governing permissions and
 *    limitations under the License.
 */
#include <device/capabilities/camera-av-stream-management/impl/TestPatternJpeg.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>

using chip::app::Clusters::CameraAvStreamManagement::VideoResolutionStruct;

namespace chip {
namespace app {

namespace {

constexpr uint16_t kDefaultWidth  = 320;
constexpr uint16_t kDefaultHeight = 240;
constexpr uint16_t kMinDimension  = 64;
constexpr uint16_t kMaxWidth      = 1280;
constexpr uint16_t kMaxHeight     = 720;

struct Rgb
{
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

struct YCbCr
{
    int16_t y;
    int16_t cb;
    int16_t cr;
};

constexpr std::array<Rgb, 8> kColorBars = { {
    { 235, 235, 235 }, // white
    { 235, 235, 16 },  // yellow
    { 16, 235, 235 },  // cyan
    { 16, 235, 16 },   // green
    { 235, 16, 235 },  // magenta
    { 235, 16, 16 },   // red
    { 16, 16, 235 },   // blue
    { 24, 24, 24 },    // dark gray
} };

// Valid ITU-T T.81 canonical DC Huffman table (categories 0..9) giving category 0 a 1-bit code
// so 320x240 4:2:0 test-pattern snapshots stay compact (~700-900 bytes, fitting inside a single
// UDP Matter response as well as TCP).
constexpr std::array<uint8_t, 16> kDcHuffBits = { 1, 0, 2, 2, 2, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
constexpr std::array<uint8_t, 10> kDcHuffVals = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };

struct HuffCode
{
    uint16_t bits;
    uint8_t len;
};

constexpr std::array<HuffCode, 10> kDcHuffCodes = { {
    { 0b0, 1 },       // category 0
    { 0b100, 3 },     // category 1
    { 0b101, 3 },     // category 2
    { 0b1100, 4 },    // category 3
    { 0b1101, 4 },    // category 4
    { 0b11100, 5 },   // category 5
    { 0b11101, 5 },   // category 6
    { 0b111100, 6 },  // category 7
    { 0b111101, 6 },  // category 8
    { 0b1111100, 7 }, // category 9
} };

// Minimal AC Huffman table containing only EOB (0x00) -> 1-bit code 0.
constexpr std::array<uint8_t, 16> kAcHuffBits = { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
constexpr std::array<uint8_t, 1> kAcHuffVals  = { 0x00 };

YCbCr RgbToYCbCr(Rgb c)
{
    // Integer BT.601 full-range JPEG conversion (scaled by 10000).
    const int32_t y  = (2990 * c.r + 5870 * c.g + 1140 * c.b + 5000) / 10000;
    const int32_t cb = 128 + (-1687 * c.r - 3313 * c.g + 5000 * c.b) / 10000;
    const int32_t cr = 128 + (5000 * c.r - 4187 * c.g - 813 * c.b) / 10000;
    return {
        static_cast<int16_t>(std::clamp<int32_t>(y, 0, 255)),
        static_cast<int16_t>(std::clamp<int32_t>(cb, 0, 255)),
        static_cast<int16_t>(std::clamp<int32_t>(cr, 0, 255)),
    };
}

class JpegBitWriter
{
public:
    explicit JpegBitWriter(std::vector<uint8_t> & out) : mOut(out) {}

    void WriteBits(uint32_t value, uint8_t bitCount)
    {
        for (int8_t i = static_cast<int8_t>(bitCount - 1); i >= 0; --i)
        {
            mCurrentByte = static_cast<uint8_t>((mCurrentByte << 1) | ((value >> i) & 1U));
            ++mBitPos;
            if (mBitPos == 8)
            {
                EmitStuffedByte(mCurrentByte);
                mCurrentByte = 0;
                mBitPos      = 0;
            }
        }
    }

    void Flush()
    {
        if (mBitPos > 0)
        {
            const uint8_t padBits = static_cast<uint8_t>(8 - mBitPos);
            mCurrentByte          = static_cast<uint8_t>((mCurrentByte << padBits) | ((1U << padBits) - 1U));
            EmitStuffedByte(mCurrentByte);
            mCurrentByte = 0;
            mBitPos      = 0;
        }
    }

private:
    void EmitStuffedByte(uint8_t byte)
    {
        mOut.push_back(byte);
        if (byte == 0xFF)
        {
            mOut.push_back(0x00);
        }
    }

    std::vector<uint8_t> & mOut;
    uint8_t mCurrentByte = 0;
    uint8_t mBitPos      = 0;
};

void WriteBe16(std::vector<uint8_t> & out, uint16_t value)
{
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value & 0xFF));
}

void EncodeDcOnlyBlock(JpegBitWriter & writer, int16_t dcValue, int16_t & prevDc)
{
    const int16_t diff = static_cast<int16_t>(dcValue - prevDc);
    prevDc             = dcValue;

    if (diff == 0)
    {
        writer.WriteBits(kDcHuffCodes[0].bits, kDcHuffCodes[0].len);
    }
    else
    {
        const uint16_t absDiff = static_cast<uint16_t>(std::abs(diff));
        uint8_t category       = 0;
        uint16_t tmp           = absDiff;
        while (tmp > 0)
        {
            ++category;
            tmp >>= 1;
        }
        writer.WriteBits(kDcHuffCodes[category].bits, kDcHuffCodes[category].len);
        const uint32_t extraBits =
            diff > 0 ? static_cast<uint32_t>(diff) : static_cast<uint32_t>(diff + ((1 << category) - 1));
        writer.WriteBits(extraBits, category);
    }

    // All AC coefficients are zero for a constant 8x8 block: emit EOB (0x00 -> single 0 bit).
    writer.WriteBits(0, 1);
}

struct PatternLayout
{
    uint16_t mcusX        = 0;
    uint16_t markerX      = 0;
    uint16_t markerXEnd   = 0;
    uint16_t markerY      = 0;
    uint16_t markerYEnd   = 0;
    uint16_t barBottom    = 0;
    uint16_t gradRows     = 1;
    uint8_t gradientShift = 0;
    bool privacyBlack     = false;
};

PatternLayout ComputePatternLayout(uint16_t mcusX, uint16_t mcusY, uint32_t frameIndex, bool privacyBlack)
{
    PatternLayout layout;
    layout.mcusX        = mcusX;
    layout.privacyBlack = privacyBlack;
    if (privacyBlack)
    {
        return layout;
    }

    const uint16_t markerWidth  = std::max<uint16_t>(2, static_cast<uint16_t>(mcusX / 8));
    const uint16_t markerHeight = std::max<uint16_t>(2, static_cast<uint16_t>(mcusY / 6));
    const uint16_t travelSpan   = mcusX > markerWidth ? static_cast<uint16_t>(mcusX - markerWidth) : 1;
    const uint32_t phase        = frameIndex % (2U * travelSpan);
    layout.markerX              = static_cast<uint16_t>(phase < travelSpan ? phase : (2U * travelSpan - phase));
    layout.markerXEnd           = static_cast<uint16_t>(layout.markerX + markerWidth);
    layout.markerY              = static_cast<uint16_t>((mcusY * 3U) / 4U);
    layout.markerYEnd           = static_cast<uint16_t>(layout.markerY + markerHeight);
    layout.barBottom            = static_cast<uint16_t>((mcusY * 3U) / 5U);
    layout.gradRows             = static_cast<uint16_t>(std::max<uint16_t>(1, static_cast<uint16_t>(mcusY - layout.barBottom)));
    layout.gradientShift        = static_cast<uint8_t>((frameIndex & 0x0FU) << 4U);
    return layout;
}

Rgb SampleTestPatternMcu(uint16_t mx, uint16_t my, const PatternLayout & layout)
{
    if (layout.privacyBlack)
    {
        return { 16, 16, 16 };
    }

    if (mx >= layout.markerX && mx < layout.markerXEnd && my >= layout.markerY && my < layout.markerYEnd)
    {
        return { 250, 250, 250 };
    }

    // Top 60%: 8 vertical SMPTE-style color bars.
    if (my < layout.barBottom)
    {
        const size_t barIdx =
            std::min<size_t>((static_cast<size_t>(mx) * kColorBars.size()) / layout.mcusX, kColorBars.size() - 1);
        return kColorBars[barIdx];
    }

    // Bottom 40%: horizontal/vertical RGB gradient shifted per frame.
    const uint32_t xNorm = layout.mcusX > 1 ? (static_cast<uint32_t>(mx) * 255U) / static_cast<uint32_t>(layout.mcusX - 1U) : 0U;
    const uint32_t yNorm = layout.gradRows > 1
        ? (static_cast<uint32_t>(my - layout.barBottom) * 255U) / static_cast<uint32_t>(layout.gradRows - 1U)
        : 0U;
    return {
        static_cast<uint8_t>(xNorm),
        static_cast<uint8_t>(255U - yNorm),
        static_cast<uint8_t>((xNorm / 2U + yNorm / 2U + layout.gradientShift) & 0xFFU),
    };
}

} // namespace

VideoResolutionStruct GenerateTestPatternJpeg(uint16_t requestedWidth, uint16_t requestedHeight, uint32_t frameIndex,
                                              std::vector<uint8_t> & outJpeg, bool privacyBlack)
{
    uint16_t width  = requestedWidth == 0 ? kDefaultWidth : requestedWidth;
    uint16_t height = requestedHeight == 0 ? kDefaultHeight : requestedHeight;

    // 4:2:0 MCUs are 16x16 pixels.
    width  = static_cast<uint16_t>(std::clamp<uint16_t>(width, kMinDimension, kMaxWidth) & static_cast<uint16_t>(~15U));
    height = static_cast<uint16_t>(std::clamp<uint16_t>(height, kMinDimension, kMaxHeight) & static_cast<uint16_t>(~15U));

    const uint16_t mcusX = static_cast<uint16_t>(width / 16U);
    const uint16_t mcusY = static_cast<uint16_t>(height / 16U);

    outJpeg.clear();
    outJpeg.reserve(256U + static_cast<size_t>(mcusX) * mcusY * 2U);

    // SOI
    outJpeg.push_back(0xFF);
    outJpeg.push_back(0xD8);

    // APP0 (JFIF 1.01)
    static constexpr uint8_t kApp0[] = {
        0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
    };
    outJpeg.insert(outJpeg.end(), std::begin(kApp0), std::end(kApp0));

    // DQT: table 0 with Q[0] = 8 so a constant 8x8 block's quantized DC equals (pixel - 128) exactly.
    outJpeg.push_back(0xFF);
    outJpeg.push_back(0xDB);
    WriteBe16(outJpeg, 67);
    outJpeg.push_back(0x00); // 8-bit precision, table ID 0
    outJpeg.push_back(8);
    for (size_t i = 1; i < 64; ++i)
    {
        outJpeg.push_back(16);
    }

    // SOF0 (Baseline DCT, 8-bit, 3 components, 4:2:0 sampling: Y 2x2, Cb 1x1, Cr 1x1)
    outJpeg.push_back(0xFF);
    outJpeg.push_back(0xC0);
    WriteBe16(outJpeg, 17);
    outJpeg.push_back(8);
    WriteBe16(outJpeg, height);
    WriteBe16(outJpeg, width);
    outJpeg.push_back(3);
    outJpeg.push_back(1);
    outJpeg.push_back(0x22); // Y: H=2, V=2
    outJpeg.push_back(0x00);
    outJpeg.push_back(2);
    outJpeg.push_back(0x11); // Cb: H=1, V=1
    outJpeg.push_back(0x00);
    outJpeg.push_back(3);
    outJpeg.push_back(0x11); // Cr: H=1, V=1
    outJpeg.push_back(0x00);

    // DHT: DC table 0
    outJpeg.push_back(0xFF);
    outJpeg.push_back(0xC4);
    WriteBe16(outJpeg, static_cast<uint16_t>(2 + 1 + kDcHuffBits.size() + kDcHuffVals.size()));
    outJpeg.push_back(0x00); // DC class, table ID 0
    outJpeg.insert(outJpeg.end(), kDcHuffBits.begin(), kDcHuffBits.end());
    outJpeg.insert(outJpeg.end(), kDcHuffVals.begin(), kDcHuffVals.end());

    // DHT: AC table 0 (EOB only)
    outJpeg.push_back(0xFF);
    outJpeg.push_back(0xC4);
    WriteBe16(outJpeg, static_cast<uint16_t>(2 + 1 + kAcHuffBits.size() + kAcHuffVals.size()));
    outJpeg.push_back(0x10); // AC class, table ID 0
    outJpeg.insert(outJpeg.end(), kAcHuffBits.begin(), kAcHuffBits.end());
    outJpeg.insert(outJpeg.end(), kAcHuffVals.begin(), kAcHuffVals.end());

    // SOS
    outJpeg.push_back(0xFF);
    outJpeg.push_back(0xDA);
    WriteBe16(outJpeg, 12);
    outJpeg.push_back(3);
    for (uint8_t compId = 1; compId <= 3; ++compId)
    {
        outJpeg.push_back(compId);
        outJpeg.push_back(0x00); // DC table 0, AC table 0
    }
    outJpeg.push_back(0x00); // Ss = 0
    outJpeg.push_back(0x3F); // Se = 63
    outJpeg.push_back(0x00); // Ah/Al = 0

    // Entropy-coded 4:2:0 MCU scan (4 uniform Y blocks + 1 Cb + 1 Cr per 16x16 MCU)
    JpegBitWriter writer(outJpeg);
    int16_t prevY  = 0;
    int16_t prevCb = 0;
    int16_t prevCr = 0;

    const PatternLayout layout = ComputePatternLayout(mcusX, mcusY, frameIndex, privacyBlack);
    for (uint16_t my = 0; my < mcusY; ++my)
    {
        for (uint16_t mx = 0; mx < mcusX; ++mx)
        {
            const YCbCr ycc  = RgbToYCbCr(SampleTestPatternMcu(mx, my, layout));
            const int16_t y  = static_cast<int16_t>(ycc.y - 128);
            const int16_t cb = static_cast<int16_t>(ycc.cb - 128);
            const int16_t cr = static_cast<int16_t>(ycc.cr - 128);
            EncodeDcOnlyBlock(writer, y, prevY);
            EncodeDcOnlyBlock(writer, y, prevY);
            EncodeDcOnlyBlock(writer, y, prevY);
            EncodeDcOnlyBlock(writer, y, prevY);
            EncodeDcOnlyBlock(writer, cb, prevCb);
            EncodeDcOnlyBlock(writer, cr, prevCr);
        }
    }
    writer.Flush();

    // EOI
    outJpeg.push_back(0xFF);
    outJpeg.push_back(0xD9);

    return { width, height };
}

} // namespace app
} // namespace chip
