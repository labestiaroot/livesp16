// Clean-room, bounded RFC-9639 subset FLAC decoder (FlacDecoder.h).
#include "services/library/FlacDecoder.h"

#include "services/library/Hash.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <vector>

namespace services::library
{
namespace
{
using base::Result;

constexpr int kFlacMagicBytes = 4;
constexpr int kMetaHeaderBytes = 4;
constexpr int kStreamInfoBytes = 34;
constexpr int kMaxMetadataBlocks = 256;
constexpr int kMinFlacBlockSize = 16;
constexpr int kMaxFlacBlockSize = 65535;
constexpr int kMinSampleRate = 1;
constexpr int kMaxSampleRate = 384000;
constexpr int kMaxFlacChannels = 8;
constexpr int kBits8 = 8;
constexpr int kBits16 = 16;
constexpr int kBits24 = 24;
constexpr int kMaxLpcOrder = 32;
constexpr int kMaxFixedOrder = 4;
constexpr int kMaxRicePartitionOrder = 15;
constexpr std::size_t kReadChunkBytes = 64 * 1024;
constexpr std::size_t kMaxFrameBytes = 4 * 1024 * 1024;
constexpr std::uint32_t kMinBytesPerFrame = 8;

constexpr int kChannelAssignLeftSide = 8;
constexpr int kChannelAssignRightSide = 9;
constexpr int kChannelAssignMidSide = 10;

constexpr int kBlockSizeCode192 = 1;
constexpr int kBlockSizeCodeFixed576Base = 2;
constexpr int kBlockSizeCodeFixed576Max = 5;
constexpr int kBlockSizeCode8Bit = 6;
constexpr int kBlockSizeCode16Bit = 7;
constexpr int kBlockSizeCodePow2Base = 8;

constexpr int kSampleRateCode8BitKhz = 12;
constexpr int kSampleRateCode16BitHz = 13;
constexpr int kSampleRateCode16BitTensHz = 14;
constexpr int kSampleRateCodeInvalid = 15;

constexpr int kSubframeConstant = 0;
constexpr int kSubframeVerbatim = 1;
constexpr int kSubframeFixedBase = 8;
constexpr int kSubframeFixedMax = 12;
constexpr int kSubframeLpcBase = 32;

constexpr std::array<std::uint8_t, 256> makeCrc8Table() noexcept
{
    std::array<std::uint8_t, 256> t {};
    for (int i = 0; i < 256; ++i)
    {
        std::uint8_t crc = static_cast<std::uint8_t>(i);
        for (int b = 0; b < 8; ++b)
            crc = (crc & 0x80u) != 0 ? static_cast<std::uint8_t>((crc << 1) ^ 0x07u)
                                      : static_cast<std::uint8_t>(crc << 1);
        t[static_cast<std::size_t>(i)] = crc;
    }
    return t;
}

constexpr std::array<std::uint16_t, 256> makeCrc16Table() noexcept
{
    std::array<std::uint16_t, 256> t {};
    for (int i = 0; i < 256; ++i)
    {
        std::uint16_t crc = static_cast<std::uint16_t>(static_cast<std::uint16_t>(i) << 8);
        for (int b = 0; b < 8; ++b)
            crc = (crc & 0x8000u) != 0 ? static_cast<std::uint16_t>((crc << 1) ^ 0x8005u)
                                        : static_cast<std::uint16_t>(crc << 1);
        t[static_cast<std::size_t>(i)] = crc;
    }
    return t;
}

constexpr std::array<std::uint8_t, 256> kCrc8Table = makeCrc8Table();
constexpr std::array<std::uint16_t, 256> kCrc16Table = makeCrc16Table();

std::uint8_t computeCrc8(const unsigned char* data, std::size_t n) noexcept
{
    std::uint8_t crc = 0;
    for (std::size_t i = 0; i < n; ++i)
        crc = kCrc8Table[crc ^ data[i]];
    return crc;
}

std::uint16_t computeCrc16(const unsigned char* data, std::size_t n) noexcept
{
    std::uint16_t crc = 0;
    for (std::size_t i = 0; i < n; ++i)
        crc = static_cast<std::uint16_t>((crc << 8) ^ kCrc16Table[((crc >> 8) ^ data[i]) & 0xFFu]);
    return crc;
}

std::uint16_t be16(const unsigned char* p) noexcept
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | static_cast<std::uint16_t>(p[1]));
}

std::uint32_t be24(const unsigned char* p) noexcept
{
    return (static_cast<std::uint32_t>(p[0]) << 16) | (static_cast<std::uint32_t>(p[1]) << 8) |
           static_cast<std::uint32_t>(p[2]);
}

bool readAt(ByteSource& s, std::int64_t at, void* dst, std::size_t n) noexcept
{
    return at >= 0 && s.read(at, dst, n) == n;
}

template <typename T>
Result<T> damaged(const char* detail)
{
    return Result<T>::failure("Damaged file", detail);
}

bool isValidBitsPerSample(int bps) noexcept
{
    return bps == kBits8 || bps == kBits16 || bps == kBits24;
}

int sampleRateFromCode(int code, int streamRate) noexcept
{
    static constexpr int kRates[12] = {0,     88200, 176400, 192000, 8000,  16000,
                                       22050, 24000, 32000,  44100,  48000, 96000};
    if (code == 0)
        return streamRate;
    if (code >= 1 && code <= 11)
        return kRates[code];
    return 0;
}

int bitsPerSampleFromCode(int code, int streamBps) noexcept
{
    switch (code)
    {
    case 0:
        return streamBps;
    case 1:
        return kBits8;
    case 4:
        return kBits16;
    case 6: // lint-ok: RFC-9639 sample size code 6 = 24 bits per sample
        return kBits24;
    default:
        return 0;
    }
}

class FlacByteBitReader
{
public:
    FlacByteBitReader(ByteSource& source, std::int64_t startOffset, std::int64_t fileSize)
        : source_(source), fileOffset_(startOffset), fileSize_(fileSize)
    {
        buf_.reserve(kReadChunkBytes);
    }

    std::int64_t streamOffset() const noexcept
    {
        return fileOffset_ - static_cast<std::int64_t>(buf_.size()) + static_cast<std::int64_t>(byteCursor_);
    }

    bool ensureBytes(std::size_t needTotalInBuf)
    {
        if (needTotalInBuf > kMaxFrameBytes)
            return false;
        while (buf_.size() < needTotalInBuf)
        {
            const std::int64_t rem = fileSize_ - fileOffset_;
            if (rem <= 0)
                return false;
            const std::size_t want = std::min<std::size_t>(
                std::max<std::size_t>(kReadChunkBytes, needTotalInBuf - buf_.size()),
                static_cast<std::size_t>(std::min<std::int64_t>(rem, static_cast<std::int64_t>(kMaxFrameBytes - buf_.size()))));
            if (want == 0)
                return false;
            const std::size_t oldSize = buf_.size();
            buf_.resize(oldSize + want);
            const std::size_t got = source_.read(fileOffset_, buf_.data() + oldSize, want);
            buf_.resize(oldSize + got);
            fileOffset_ += static_cast<std::int64_t>(got);
            if (got == 0)
                return false;
        }
        return true;
    }

    const unsigned char* data() const noexcept { return buf_.data(); }
    std::size_t buffered() const noexcept { return buf_.size(); }

    void startBitMode(std::size_t cursor) noexcept
    {
        byteCursor_ = cursor;
        bitCache_ = 0;
        bitsLeft_ = 0;
    }

    bool refillBits()
    {
        while (bitsLeft_ <= 55)
        {
            if (byteCursor_ >= buf_.size() && ! ensureBytes(byteCursor_ + 1))
                break;
            bitCache_ |= static_cast<std::uint64_t>(buf_[byteCursor_++]) << (56 - bitsLeft_);
            bitsLeft_ += 8;
        }
        return bitsLeft_ > 0;
    }

    bool readBits(int n, std::uint32_t& out)
    {
        if (n == 0)
        {
            out = 0;
            return true;
        }
        if (n < 0 || n > 32)
            return false;
        if (bitsLeft_ < n)
        {
            if (! refillBits() || bitsLeft_ < n)
                return false;
        }
        out = static_cast<std::uint32_t>(bitCache_ >> (64 - n));
        bitCache_ <<= n;
        bitsLeft_ -= n;
        return true;
    }

    bool readSignedBits(int n, std::int32_t& out)
    {
        if (n < 1 || n > 32)
            return false;
        std::uint32_t u = 0;
        if (! readBits(n, u))
            return false;
        if (n < 32)
        {
            const std::uint32_t signBit = 1u << (n - 1);
            u = (u ^ signBit) - signBit;
        }
        out = static_cast<std::int32_t>(u);
        return true;
    }

    bool readUnary(std::uint32_t maxZeros, std::uint32_t& zerosOut)
    {
        std::uint32_t zeros = 0;
        for (;;)
        {
            if (bitsLeft_ == 0 && ! refillBits())
                return false;
            const int lz = std::countl_zero(bitCache_);
            if (lz < bitsLeft_)
            {
                if (static_cast<std::uint32_t>(lz) > maxZeros - zeros)
                    return false;
                zeros += static_cast<std::uint32_t>(lz);
                bitCache_ <<= (lz + 1);
                bitsLeft_ -= (lz + 1);
                zerosOut = zeros;
                return true;
            }
            if (static_cast<std::uint32_t>(bitsLeft_) > maxZeros - zeros)
                return false;
            zeros += static_cast<std::uint32_t>(bitsLeft_);
            bitCache_ = 0;
            bitsLeft_ = 0;
        }
    }

    bool alignZeroAndGetByteCursor(std::size_t& bytePosOut) noexcept
    {
        const int padBits = bitsLeft_ % 8;
        if (padBits > 0)
        {
            const std::uint32_t padVal = static_cast<std::uint32_t>(bitCache_ >> (64 - padBits));
            if (padVal != 0)
                return false;
            bitCache_ <<= padBits;
            bitsLeft_ -= padBits;
        }
        const std::size_t unusedWholeBytes = static_cast<std::size_t>(bitsLeft_ / 8);
        if (unusedWholeBytes > byteCursor_)
            return false;
        byteCursor_ -= unusedWholeBytes;
        bitCache_ = 0;
        bitsLeft_ = 0;
        bytePosOut = byteCursor_;
        return true;
    }

    void consumeFrame(std::size_t frameBytes) noexcept
    {
        if (frameBytes >= buf_.size())
            buf_.clear();
        else if (frameBytes > 0)
        {
            const std::size_t rem = buf_.size() - frameBytes;
            std::memmove(buf_.data(), buf_.data() + frameBytes, rem);
            buf_.resize(rem);
        }
        byteCursor_ = 0;
        bitCache_ = 0;
        bitsLeft_ = 0;
    }

private:
    ByteSource& source_;
    std::int64_t fileOffset_ = 0;
    std::int64_t fileSize_ = 0;
    std::vector<unsigned char> buf_;
    std::size_t byteCursor_ = 0;
    std::uint64_t bitCache_ = 0;
    int bitsLeft_ = 0;
};

struct FrameHeader
{
    int blockSize = 0;
    int sampleRate = 0;
    int channels = 0;
    int channelAssign = 0;
    int bitsPerSample = 0;
    std::size_t headerBytes = 0;
};

bool parseFrameHeader(FlacByteBitReader& reader, const FlacStreamMeta& meta, FrameHeader& out)
{
    if (! reader.ensureBytes(6)) // lint-ok: minimum FLAC frame header is 6 bytes
        return false;

    const unsigned char* b = reader.data();
    // 14-bit sync 0b11111111111110 + 1-bit reserved 0
    if (b[0] != 0xFFu || (b[1] & 0xFEu) != 0xF8u)
        return false;

    constexpr unsigned int kNibbleMask = 0x0Fu;
    const int blockingStrategy = b[1] & 0x01;
    const int bsCode = static_cast<int>((b[2] >> 4) & kNibbleMask);
    const int srCode = static_cast<int>(b[2] & kNibbleMask);
    const int chAssign = static_cast<int>((b[3] >> 4) & kNibbleMask);
    const int ssCode = (b[3] >> 1) & 0x07;
    const int reservedBit = b[3] & 0x01;

    if (bsCode == 0 || srCode == kSampleRateCodeInvalid || reservedBit != 0 || chAssign > kChannelAssignMidSide ||
        ssCode == 3)
        return false;

    const int frameChannels = chAssign < kChannelAssignLeftSide ? (chAssign + 1) : 2;
    if (frameChannels != meta.info.channels)
        return false;

    const int frameBps = bitsPerSampleFromCode(ssCode, meta.info.bitsPerSample);
    if (! isValidBitsPerSample(frameBps) || frameBps != meta.info.bitsPerSample)
        return false;

    // UTF-8 coded frame or sample number starting at byte 4.
    std::size_t pos = 4;
    const unsigned char lead = b[pos++];
    int extra = 0;
    if ((lead & 0x80u) == 0)
        extra = 0;
    else if ((lead & 0xE0u) == 0xC0u)
        extra = 1;
    else if ((lead & 0xF0u) == 0xE0u)
        extra = 2;
    else if ((lead & 0xF8u) == 0xF0u)
        extra = 3;
    else if ((lead & 0xFCu) == 0xF8u)
        extra = 4;
    else if ((lead & 0xFEu) == 0xFCu)
        extra = 5;
    else if (lead == 0xFEu)
        extra = 6; // lint-ok: RFC-9639 7-byte UTF-8 coded 36-bit sample number
    else
        return false;

    if (blockingStrategy == 0 && extra > 5)
        return false;

    if (! reader.ensureBytes(pos + static_cast<std::size_t>(extra) + 1))
        return false;
    b = reader.data();
    for (int i = 0; i < extra; ++i)
    {
        if ((b[pos + static_cast<std::size_t>(i)] & 0xC0u) != 0x80u)
            return false;
    }
    pos += static_cast<std::size_t>(extra);

    int blockSize = 0;
    if (bsCode == kBlockSizeCode192)
        blockSize = 192;
    else if (bsCode >= kBlockSizeCodeFixed576Base && bsCode <= kBlockSizeCodeFixed576Max)
        blockSize = 576 << (bsCode - kBlockSizeCodeFixed576Base);
    else if (bsCode == kBlockSizeCode8Bit)
    {
        if (! reader.ensureBytes(pos + 2))
            return false;
        b = reader.data();
        blockSize = static_cast<int>(b[pos++]) + 1;
    }
    else if (bsCode == kBlockSizeCode16Bit)
    {
        if (! reader.ensureBytes(pos + 3))
            return false;
        b = reader.data();
        blockSize = static_cast<int>(be16(b + pos)) + 1;
        pos += 2;
    }
    else if (bsCode >= kBlockSizeCodePow2Base)
        blockSize = 256 << (bsCode - kBlockSizeCodePow2Base);

    if (blockSize < 1 || blockSize > kMaxFlacBlockSize || blockSize > meta.maxBlockSize)
        return false;

    int sampleRate = sampleRateFromCode(srCode, static_cast<int>(meta.info.sampleRate));
    if (srCode == kSampleRateCode8BitKhz)
    {
        if (! reader.ensureBytes(pos + 2))
            return false;
        b = reader.data();
        sampleRate = static_cast<int>(b[pos++]) * 1000;
    }
    else if (srCode == kSampleRateCode16BitHz)
    {
        if (! reader.ensureBytes(pos + 3))
            return false;
        b = reader.data();
        sampleRate = static_cast<int>(be16(b + pos));
        pos += 2;
    }
    else if (srCode == kSampleRateCode16BitTensHz)
    {
        if (! reader.ensureBytes(pos + 3))
            return false;
        b = reader.data();
        sampleRate = static_cast<int>(be16(b + pos)) * 10;
        pos += 2;
    }

    if (sampleRate < kMinSampleRate || sampleRate > kMaxSampleRate ||
        sampleRate != static_cast<int>(meta.info.sampleRate))
        return false;

    if (! reader.ensureBytes(pos + 1))
        return false;
    b = reader.data();
    const std::uint8_t expectedCrc8 = computeCrc8(b, pos);
    if (b[pos] != expectedCrc8)
        return false;

    out.blockSize = blockSize;
    out.sampleRate = sampleRate;
    out.channels = frameChannels;
    out.channelAssign = chAssign;
    out.bitsPerSample = frameBps;
    out.headerBytes = pos + 1;
    return true;
}

bool decodeResidual(FlacByteBitReader& reader, int blockSize, int predictorOrder, std::int32_t* outResidual)
{
    std::uint32_t codingMethod = 0;
    std::uint32_t partOrder = 0;
    if (! reader.readBits(2, codingMethod) || ! reader.readBits(4, partOrder))
        return false;
    if (codingMethod > 1 || partOrder > static_cast<std::uint32_t>(kMaxRicePartitionOrder))
        return false;

    const int paramBits = codingMethod == 0 ? 4 : 5;
    const std::uint32_t escapeParam = codingMethod == 0 ? 15u : 31u;
    const int numPartitions = 1 << static_cast<int>(partOrder);
    if (numPartitions > blockSize || (blockSize % numPartitions) != 0)
        return false;

    const int partSamples = blockSize / numPartitions;
    if (partSamples < predictorOrder)
        return false;

    int outIdx = 0;
    for (int p = 0; p < numPartitions; ++p)
    {
        const int count = (p == 0) ? (partSamples - predictorOrder) : partSamples;
        std::uint32_t riceParam = 0;
        if (! reader.readBits(paramBits, riceParam))
            return false;

        if (riceParam == escapeParam)
        {
            std::uint32_t rawBits = 0;
            if (! reader.readBits(5, rawBits))
                return false;
            if (rawBits == 0)
            {
                for (int i = 0; i < count; ++i)
                    outResidual[outIdx++] = 0;
            }
            else
            {
                for (int i = 0; i < count; ++i)
                {
                    std::int32_t v = 0;
                    if (! reader.readSignedBits(static_cast<int>(rawBits), v))
                        return false;
                    outResidual[outIdx++] = v;
                }
            }
        }
        else
        {
            const std::uint32_t maxQ = std::numeric_limits<std::uint32_t>::max() >> riceParam;
            for (int i = 0; i < count; ++i)
            {
                std::uint32_t q = 0;
                if (! reader.readUnary(maxQ, q))
                    return false;
                std::uint32_t r = 0;
                if (riceParam > 0 && ! reader.readBits(static_cast<int>(riceParam), r))
                    return false;
                const std::uint32_t u = (q << riceParam) | r;
                const std::int32_t v = static_cast<std::int32_t>((u >> 1) ^ (~(u & 1u) + 1u));
                outResidual[outIdx++] = v;
            }
        }
    }
    return true;
}

bool decodeSubframe(FlacByteBitReader& reader, int blockSize, int subframeBps, std::int32_t* outSamples)
{
    std::uint32_t hdr = 0;
    if (! reader.readBits(8, hdr))
        return false;
    if ((hdr & 0x80u) != 0)
        return false; // mandatory zero padding bit

    const int type = static_cast<int>((hdr >> 1) & 0x3Fu);
    const bool hasWasted = (hdr & 0x01u) != 0;
    int wastedBits = 0;
    if (hasWasted)
    {
        if (subframeBps < 2)
            return false;
        std::uint32_t zeros = 0;
        if (! reader.readUnary(static_cast<std::uint32_t>(subframeBps - 2), zeros))
            return false;
        wastedBits = static_cast<int>(zeros) + 1;
    }

    const int bps = subframeBps - wastedBits;
    if (bps < 1 || bps > 25)
        return false;

    if (type == kSubframeConstant)
    {
        std::int32_t v = 0;
        if (! reader.readSignedBits(bps, v))
            return false;
        for (int i = 0; i < blockSize; ++i)
            outSamples[i] = v;
    }
    else if (type == kSubframeVerbatim)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            if (! reader.readSignedBits(bps, outSamples[i]))
                return false;
        }
    }
    else if (type >= kSubframeFixedBase && type <= kSubframeFixedMax)
    {
        const int order = type - kSubframeFixedBase;
        if (order > kMaxFixedOrder || blockSize < order)
            return false;
        for (int i = 0; i < order; ++i)
        {
            if (! reader.readSignedBits(bps, outSamples[i]))
                return false;
        }
        if (! decodeResidual(reader, blockSize, order, outSamples + order))
            return false;

        for (int i = order; i < blockSize; ++i)
        {
            std::int64_t pred = 0;
            switch (order)
            {
            case 0:
                pred = 0;
                break;
            case 1:
                pred = outSamples[i - 1];
                break;
            case 2:
                pred = 2LL * outSamples[i - 1] - outSamples[i - 2];
                break;
            case 3:
                pred = 3LL * (static_cast<std::int64_t>(outSamples[i - 1]) - outSamples[i - 2]) + outSamples[i - 3];
                break;
            case 4:
                pred = 4LL * outSamples[i - 1] - 6LL * outSamples[i - 2] + 4LL * outSamples[i - 3] - outSamples[i - 4];
                break;
            default:
                return false;
            }
            const std::int64_t s = pred + static_cast<std::int64_t>(outSamples[i]);
            if (s < std::numeric_limits<std::int32_t>::min() || s > std::numeric_limits<std::int32_t>::max())
                return false;
            outSamples[i] = static_cast<std::int32_t>(s);
        }
    }
    else if (type >= kSubframeLpcBase)
    {
        const int order = type - kSubframeLpcBase + 1;
        if (order < 1 || order > kMaxLpcOrder || blockSize < order)
            return false;
        for (int i = 0; i < order; ++i)
        {
            if (! reader.readSignedBits(bps, outSamples[i]))
                return false;
        }
        std::uint32_t precMinus1 = 0;
        std::int32_t shift = 0;
        if (! reader.readBits(4, precMinus1) || ! reader.readSignedBits(5, shift))
            return false;
        if (precMinus1 == 15 || shift < 0)
            return false;
        const int precision = static_cast<int>(precMinus1) + 1;

        std::array<std::int32_t, kMaxLpcOrder> coeffs {};
        for (int j = 0; j < order; ++j)
        {
            if (! reader.readSignedBits(precision, coeffs[static_cast<std::size_t>(j)]))
                return false;
        }

        if (! decodeResidual(reader, blockSize, order, outSamples + order))
            return false;

        for (int i = order; i < blockSize; ++i)
        {
            std::int64_t sum = 0;
            for (int j = 0; j < order; ++j)
                sum += static_cast<std::int64_t>(coeffs[static_cast<std::size_t>(j)]) *
                       static_cast<std::int64_t>(outSamples[i - 1 - j]);
            const std::int64_t s = (sum >> shift) + static_cast<std::int64_t>(outSamples[i]);
            if (s < std::numeric_limits<std::int32_t>::min() || s > std::numeric_limits<std::int32_t>::max())
                return false;
            outSamples[i] = static_cast<std::int32_t>(s);
        }
    }
    else
        return false;

    if (wastedBits > 0)
    {
        for (int i = 0; i < blockSize; ++i)
        {
            const std::int64_t shifted = static_cast<std::int64_t>(outSamples[i]) * (1LL << wastedBits);
            if (shifted < std::numeric_limits<std::int32_t>::min() ||
                shifted > std::numeric_limits<std::int32_t>::max())
                return false;
            outSamples[i] = static_cast<std::int32_t>(shifted);
        }
    }
    return true;
}

template <typename BlockSink>
Result<FlacDecodeOutput> decodeFlacLoop(ByteSource& source, const FlacStreamMeta& meta, std::int64_t maxFrames,
                                        std::uint64_t hashSeed, const std::atomic<bool>* cancel,
                                        std::atomic<float>* progress, double progressScale, BlockSink&& sink)
{
    FlacDecodeOutput out;
    Xxh64 hash(hashSeed);

    if (meta.info.dataBytes == 0)
    {
        out.truncated = meta.info.truncated || maxFrames > 0;
        out.pcmHash = hash.digest();
        return out;
    }

    const std::int64_t fileSize = source.size();
    FlacByteBitReader reader(source, meta.info.dataOffset, fileSize);
    std::vector<std::int32_t> scratch(static_cast<std::size_t>(meta.info.channels) *
                                      static_cast<std::size_t>(meta.maxBlockSize));
    std::array<std::int32_t*, kMaxFlacChannels> chPtrs {};
    for (int c = 0; c < meta.info.channels; ++c)
        chPtrs[static_cast<std::size_t>(c)] =
            scratch.data() + static_cast<std::size_t>(c) * static_cast<std::size_t>(meta.maxBlockSize);

    while (maxFrames < 0 || out.decodedFrames < maxFrames)
    {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed))
            return Result<FlacDecodeOutput>::failure("Cancelled");

        if (! reader.ensureBytes(1))
        {
            // Clean EOF at frame boundary.
            if (maxFrames > 0 && out.decodedFrames < maxFrames)
                out.truncated = true;
            break;
        }

        FrameHeader hdr;
        if (! parseFrameHeader(reader, meta, hdr))
            return damaged<FlacDecodeOutput>("corrupted FLAC frame header");

        reader.startBitMode(hdr.headerBytes);
        for (int c = 0; c < hdr.channels; ++c)
        {
            const bool isSide = (hdr.channelAssign == kChannelAssignLeftSide && c == 1) ||
                                (hdr.channelAssign == kChannelAssignRightSide && c == 0) ||
                                (hdr.channelAssign == kChannelAssignMidSide && c == 1);
            const int subBps = hdr.bitsPerSample + (isSide ? 1 : 0);
            if (! decodeSubframe(reader, hdr.blockSize, subBps, chPtrs[static_cast<std::size_t>(c)]))
                return damaged<FlacDecodeOutput>("corrupted FLAC subframe");
        }

        std::size_t footerPos = 0;
        if (! reader.alignZeroAndGetByteCursor(footerPos))
            return damaged<FlacDecodeOutput>("invalid FLAC frame padding");
        if (! reader.ensureBytes(footerPos + 2))
            return damaged<FlacDecodeOutput>("truncated FLAC frame footer");

        const unsigned char* fb = reader.data();
        const std::uint16_t actualCrc16 = computeCrc16(fb, footerPos);
        const std::uint16_t expectedCrc16 = be16(fb + footerPos);
        if (actualCrc16 != expectedCrc16)
            return damaged<FlacDecodeOutput>("FLAC frame CRC-16 mismatch");

        // Channel decorrelation in place (exact signed reconstruction).
        if (hdr.channelAssign == kChannelAssignLeftSide)
        {
            std::int32_t* l = chPtrs[0];
            std::int32_t* s = chPtrs[1];
            for (int i = 0; i < hdr.blockSize; ++i)
            {
                const std::int64_t r = static_cast<std::int64_t>(l[i]) - static_cast<std::int64_t>(s[i]);
                if (r < std::numeric_limits<std::int32_t>::min() || r > std::numeric_limits<std::int32_t>::max())
                    return damaged<FlacDecodeOutput>("FLAC left-side overflow");
                s[i] = static_cast<std::int32_t>(r);
            }
        }
        else if (hdr.channelAssign == kChannelAssignRightSide)
        {
            std::int32_t* s = chPtrs[0];
            std::int32_t* r = chPtrs[1];
            for (int i = 0; i < hdr.blockSize; ++i)
            {
                const std::int64_t l = static_cast<std::int64_t>(s[i]) + static_cast<std::int64_t>(r[i]);
                if (l < std::numeric_limits<std::int32_t>::min() || l > std::numeric_limits<std::int32_t>::max())
                    return damaged<FlacDecodeOutput>("FLAC right-side overflow");
                s[i] = static_cast<std::int32_t>(l);
            }
        }
        else if (hdr.channelAssign == kChannelAssignMidSide)
        {
            std::int32_t* m = chPtrs[0];
            std::int32_t* s = chPtrs[1];
            for (int i = 0; i < hdr.blockSize; ++i)
            {
                const std::int64_t side = s[i];
                const std::int64_t mid = (static_cast<std::int64_t>(m[i]) * 2LL) + (side & 1LL);
                const std::int64_t l = (mid + side) / 2LL;
                const std::int64_t r = (mid - side) / 2LL;
                if (l < std::numeric_limits<std::int32_t>::min() || l > std::numeric_limits<std::int32_t>::max() ||
                    r < std::numeric_limits<std::int32_t>::min() || r > std::numeric_limits<std::int32_t>::max())
                    return damaged<FlacDecodeOutput>("FLAC mid-side overflow");
                m[i] = static_cast<std::int32_t>(l);
                s[i] = static_cast<std::int32_t>(r);
            }
        }

        const int take = maxFrames >= 0
                             ? static_cast<int>(std::min<std::int64_t>(hdr.blockSize, maxFrames - out.decodedFrames))
                             : hdr.blockSize;
        if (! sink(chPtrs.data(), hdr.channels, hdr.bitsPerSample, take, out, hash))
            return Result<FlacDecodeOutput>::failure("Not enough memory for this sample", "FLAC output limit exceeded");

        out.decodedFrames += take;
        reader.consumeFrame(footerPos + 2);

        if (progress != nullptr)
        {
            double frac = 0.0;
            if (maxFrames > 0)
                frac = static_cast<double>(out.decodedFrames) / static_cast<double>(maxFrames);
            else if (meta.info.dataBytes > 0)
                frac = static_cast<double>(reader.streamOffset() - meta.info.dataOffset) /
                       static_cast<double>(meta.info.dataBytes);
            progress->store(static_cast<float>(std::clamp(frac, 0.0, 1.0) * progressScale), std::memory_order_relaxed);
        }
    }

    out.pcmHash = hash.digest();
    return out;
}

std::int16_t scaleToInt16(std::int32_t v, int bps, bool& clipped) noexcept
{
    if (bps == kBits8)
    {
        if (v < -128 || v > 127)
            clipped = true;
        const std::int64_t clamped = std::clamp<std::int64_t>(v, -128, 127);
        return static_cast<std::int16_t>(clamped * 256);
    }
    if (v < -32768 || v > 32767)
        clipped = true;
    return static_cast<std::int16_t>(std::clamp<std::int32_t>(v, -32768, 32767));
}

float scaleToFloat(std::int32_t v, int bps, bool& clipped) noexcept
{
    if (bps == kBits8)
    {
        if (v < -128 || v > 127)
            clipped = true;
        return static_cast<float>(std::clamp<std::int32_t>(v, -128, 127)) * (1.0f / 128.0f);
    }
    if (bps == kBits16)
    {
        if (v < -32768 || v > 32767)
            clipped = true;
        return static_cast<float>(std::clamp<std::int32_t>(v, -32768, 32767)) * (1.0f / 32768.0f);
    }
    constexpr std::int32_t kMin24 = -(1 << 23);
    constexpr std::int32_t kMax24 = (1 << 23) - 1;
    if (v < kMin24 || v > kMax24)
        clipped = true;
    return static_cast<float>(std::clamp<std::int32_t>(v, kMin24, kMax24)) * (1.0f / 8388608.0f);
}

void hashBlockCanonical(Xxh64& hash, const std::int32_t* const* ch, int srcChannels, int take) noexcept
{
    for (int i = 0; i < take; ++i)
    {
        for (int c = 0; c < srcChannels; ++c)
        {
            const std::uint32_t u = static_cast<std::uint32_t>(ch[c][i]);
            const unsigned char bytes[4] = {
                static_cast<unsigned char>(u & 0xFFu),
                static_cast<unsigned char>((u >> 8) & 0xFFu),
                static_cast<unsigned char>((u >> 16) & 0xFFu),
                static_cast<unsigned char>((u >> 24) & 0xFFu),
            };
            hash.update(bytes, 4);
        }
    }
}
void writeInt16Block(const std::int32_t* const* ch, int srcChannels, int bps, int take, std::int16_t* dstL,
                     std::int16_t* dstR, int outChannels, bool& clipped) noexcept
{
    if (srcChannels <= 2)
    {
        for (int c = 0; c < outChannels; ++c)
        {
            std::int16_t* dst = c == 0 ? dstL : dstR;
            const std::int32_t* src = ch[c < srcChannels ? c : 0];
            for (int i = 0; i < take; ++i)
                dst[i] = scaleToInt16(src[i], bps, clipped);
        }
        return;
    }

    const int evens = (srcChannels + 1) / 2;
    const int odds = srcChannels / 2;
    for (int i = 0; i < take; ++i)
    {
        std::int64_t l = 0;
        std::int64_t r = 0;
        for (int c = 0; c < srcChannels; ++c)
        {
            const std::int64_t sample = scaleToInt16(ch[c][i], bps, clipped);
            (c % 2 == 0 ? l : r) += sample;
        }
        dstL[i] = static_cast<std::int16_t>(std::clamp<std::int64_t>(l / evens, -32768, 32767));
        if (dstR != nullptr)
            dstR[i] = static_cast<std::int16_t>(std::clamp<std::int64_t>(r / odds, -32768, 32767));
    }
}

void writeFloatBlock(const std::int32_t* const* ch, int srcChannels, int bps, int take, float* dstL, float* dstR,
                     int outChannels, bool& clipped) noexcept
{
    if (srcChannels <= 2)
    {
        for (int c = 0; c < outChannels; ++c)
        {
            float* dst = c == 0 ? dstL : dstR;
            const std::int32_t* src = ch[c < srcChannels ? c : 0];
            for (int i = 0; i < take; ++i)
                dst[i] = scaleToFloat(src[i], bps, clipped);
        }
        return;
    }

    const int evens = (srcChannels + 1) / 2;
    const int odds = srcChannels / 2;
    const float ge = 1.0f / static_cast<float>(evens);
    const float go = 1.0f / static_cast<float>(odds);
    for (int i = 0; i < take; ++i)
    {
        float l = 0.0f;
        float r = 0.0f;
        for (int c = 0; c < srcChannels; ++c)
        {
            const float sample = scaleToFloat(ch[c][i], bps, clipped);
            (c % 2 == 0 ? l : r) += sample;
        }
        dstL[i] = l * ge;
        if (dstR != nullptr)
            dstR[i] = r * go;
    }
}
} // namespace

Result<FlacStreamMeta> probeFlacMeta(ByteSource& source)
{
    const std::int64_t fileSize = source.size();
    unsigned char magic[kFlacMagicBytes] {};
    if (fileSize < kFlacMagicBytes + kMetaHeaderBytes + kStreamInfoBytes ||
        ! readAt(source, 0, magic, kFlacMagicBytes) || std::memcmp(magic, "fLaC", kFlacMagicBytes) != 0)
        return damaged<FlacStreamMeta>("not a FLAC file");

    FlacStreamMeta meta;
    bool haveStreamInfo = false;
    std::int64_t pos = kFlacMagicBytes;
    bool isLast = false;

    for (int block = 0; block < kMaxMetadataBlocks && ! isLast; ++block)
    {
        unsigned char mh[kMetaHeaderBytes] {};
        if (pos + kMetaHeaderBytes > fileSize || ! readAt(source, pos, mh, kMetaHeaderBytes))
            return damaged<FlacStreamMeta>("truncated FLAC metadata header");

        isLast = (mh[0] & 0x80u) != 0;
        const int blockType = mh[0] & 0x7Fu;
        const std::int64_t blockLen = static_cast<std::int64_t>(be24(mh + 1));
        pos += kMetaHeaderBytes;

        if (blockType == 127 || blockLen > fileSize - pos)
            return damaged<FlacStreamMeta>("invalid or truncated FLAC metadata block");

        if (block == 0)
        {
            if (blockType != 0 || blockLen != kStreamInfoBytes)
                return damaged<FlacStreamMeta>("FLAC must start with 34-byte STREAMINFO");
            unsigned char si[kStreamInfoBytes] {};
            if (! readAt(source, pos, si, kStreamInfoBytes))
                return damaged<FlacStreamMeta>("truncated FLAC STREAMINFO");

            const int minBs = be16(si);
            const int maxBs = be16(si + 2);
            if (minBs < kMinFlacBlockSize || maxBs < minBs || maxBs > kMaxFlacBlockSize)
                return damaged<FlacStreamMeta>("invalid FLAC block size bounds");

            std::uint64_t packed = 0;
            for (int i = 0; i < 8; ++i)
                packed = (packed << 8) | si[10 + i];

            const int sampleRate = static_cast<int>((packed >> 44) & 0xFFFFFu);
            const int channels = static_cast<int>((packed >> 41) & 0x7u) + 1;
            const int bps = static_cast<int>((packed >> 36) & 0x1Fu) + 1;
            const std::int64_t totalSamples = static_cast<std::int64_t>(packed & 0xFFFFFFFFFULL);

            if (sampleRate < kMinSampleRate || sampleRate > kMaxSampleRate)
                return damaged<FlacStreamMeta>("FLAC sample rate out of range");
            if (channels < 1 || channels > kMaxFlacChannels)
                return damaged<FlacStreamMeta>("FLAC channel count out of range");
            if (! isValidBitsPerSample(bps))
                return Result<FlacStreamMeta>::failure("Unsupported format (or copy-protected)",
                                                       "FLAC bit depth must be 8, 16, or 24");

            meta.minBlockSize = minBs;
            meta.maxBlockSize = maxBs;
            meta.info.container = AudioContainer::Flac;
            meta.info.encoding = bps == kBits8 ? PcmEncoding::S8 : (bps == kBits16 ? PcmEncoding::S16 : PcmEncoding::S24);
            meta.info.bigEndian = false;
            meta.info.channels = channels;
            meta.info.sampleRate = static_cast<double>(sampleRate);
            meta.info.bitsPerSample = bps;
            meta.info.bytesPerFrame = (bps / 8) * channels;
            meta.info.frames = totalSamples;
            haveStreamInfo = true;
        }
        else if (blockType == 0)
        {
            return damaged<FlacStreamMeta>("duplicate FLAC STREAMINFO");
        }

        pos += blockLen;
    }

    if (! isLast || ! haveStreamInfo)
        return damaged<FlacStreamMeta>("unterminated FLAC metadata");

    meta.info.dataOffset = pos;
    meta.info.dataBytes = std::max<std::int64_t>(0, fileSize - pos);

    if (meta.info.frames > 0)
    {
        if (meta.info.dataBytes == 0)
        {
            meta.info.frames = 0;
            meta.info.truncated = true;
        }
        else
        {
            const std::int64_t maxFrameCount = (meta.info.dataBytes / kMinBytesPerFrame) + 1;
            const std::int64_t maxPossibleFrames =
                maxFrameCount > std::numeric_limits<std::int64_t>::max() / meta.maxBlockSize
                    ? std::numeric_limits<std::int64_t>::max()
                    : maxFrameCount * meta.maxBlockSize;
            if (meta.info.frames > maxPossibleFrames)
            {
                meta.info.frames = maxPossibleFrames;
                meta.info.truncated = true;
            }
        }
    }
    return meta;
}

Result<AudioFileInfo> probeFlac(ByteSource& source)
{
    auto r = probeFlacMeta(source);
    if (! r)
        return r.error();
    return r.value().info;
}

Result<FlacDecodeOutput> decodeFlac(ByteSource& source, const FlacStreamMeta& meta, std::int64_t maxFrames,
                                    std::int16_t* const* out16, float* const* outF, int outChannels,
                                    std::uint64_t hashSeed, const std::atomic<bool>* cancel,
                                    std::atomic<float>* progress, double progressScale)
{
    if (maxFrames < 0 || outChannels < 1 || outChannels > 2 || (out16 == nullptr && outF == nullptr))
        return damaged<FlacDecodeOutput>("invalid FLAC decode target");

    return decodeFlacLoop(
        source, meta, maxFrames, hashSeed, cancel, progress, progressScale,
        [&](const std::int32_t* const* ch, int srcChannels, int bps, int take, FlacDecodeOutput& out,
            Xxh64& hash) -> bool
        {
            hashBlockCanonical(hash, ch, srcChannels, take);
            const std::int64_t base = out.decodedFrames;
            if (out16 != nullptr)
            {
                std::int16_t* dstL = out16[0] + base;
                std::int16_t* dstR = outChannels > 1 ? (out16[1] + base) : nullptr;
                writeInt16Block(ch, srcChannels, bps, take, dstL, dstR, outChannels, out.clipped);
                return true;
            }

            float* dstL = outF[0] + base;
            float* dstR = outChannels > 1 ? (outF[1] + base) : nullptr;
            writeFloatBlock(ch, srcChannels, bps, take, dstL, dstR, outChannels, out.clipped);
            return true;
        });
}

Result<FlacDecodeOutput> decodeFlacDynamic(ByteSource& source, const FlacStreamMeta& meta, std::int64_t maxFramesLimit,
                                           std::int64_t maxMemoryBytes, int outChannels, bool wantInt16,
                                           std::vector<std::int16_t> out16[2], std::vector<float> outF[2],
                                           std::uint64_t hashSeed, const std::atomic<bool>* cancel,
                                           std::atomic<float>* progress, double progressScale)
{
    if (outChannels < 1 || outChannels > 2)
        return damaged<FlacDecodeOutput>("invalid FLAC decode target");

    return decodeFlacLoop(
        source, meta, maxFramesLimit > 0 ? maxFramesLimit : -1, hashSeed, cancel, progress, progressScale,
        [&](const std::int32_t* const* ch, int srcChannels, int bps, int take, FlacDecodeOutput& out,
            Xxh64& hash) -> bool
        {
            if (take < 0 || out.decodedFrames > std::numeric_limits<std::int64_t>::max() - take)
                return false;
            const std::int64_t nextFrames = out.decodedFrames + take;
            if (maxMemoryBytes > 0)
            {
                const std::uint64_t elemSize = wantInt16 ? sizeof(std::int16_t) : sizeof(float);
                const std::uint64_t bytesPerFrame = static_cast<std::uint64_t>(outChannels) * elemSize;
                if (static_cast<std::uint64_t>(nextFrames) > static_cast<std::uint64_t>(maxMemoryBytes) / bytesPerFrame)
                    return false;
            }
            hashBlockCanonical(hash, ch, srcChannels, take);

            if (wantInt16)
            {
                for (int c = 0; c < outChannels; ++c)
                    out16[c].resize(out16[c].size() + static_cast<std::size_t>(take));
                const std::size_t base = out16[0].size() - static_cast<std::size_t>(take);
                std::int16_t* dstL = out16[0].data() + base;
                std::int16_t* dstR = outChannels > 1 ? (out16[1].data() + base) : nullptr;
                writeInt16Block(ch, srcChannels, bps, take, dstL, dstR, outChannels, out.clipped);
                return true;
            }

            for (int c = 0; c < outChannels; ++c)
                outF[c].resize(outF[c].size() + static_cast<std::size_t>(take));
            const std::size_t base = outF[0].size() - static_cast<std::size_t>(take);
            float* dstL = outF[0].data() + base;
            float* dstR = outChannels > 1 ? (outF[1].data() + base) : nullptr;
            writeFloatBlock(ch, srcChannels, bps, take, dstL, dstR, outChannels, out.clipped);
            return true;
        });
}
} // namespace services::library
