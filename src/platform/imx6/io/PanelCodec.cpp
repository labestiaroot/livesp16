// The panel link's frames (see PanelCodec.h). Device-independent.
#include "platform/imx6/io/PanelCodec.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>

namespace platform::imx6::io
{
namespace
{
inline std::uint16_t be16(const std::uint8_t* p) noexcept { return static_cast<std::uint16_t>(p[0] << 8 | p[1]); }

constexpr auto kCrcTable = [] {
    std::array<std::uint16_t, 256> t {};
    for (int b = 0; b < 256; ++b)
    {
        auto crc = static_cast<std::uint16_t>(b);
        for (int k = 0; k < 8; ++k)
            crc = (crc & 1) ? static_cast<std::uint16_t>((crc >> 1) ^ 0x8408) : static_cast<std::uint16_t>(crc >> 1);
        t[static_cast<std::size_t>(b)] = crc;
    }
    return t;
}();
} // namespace

std::uint16_t crcX25(const std::uint8_t* data, int n) noexcept
{
    std::uint16_t crc = 0xffff;
    for (int i = 0; i < n; ++i)
        crc = static_cast<std::uint16_t>((crc >> 8) ^ kCrcTable[(crc ^ data[i]) & 0xff]);
    return static_cast<std::uint16_t>(crc ^ 0xffff);
}

bool rxFrameOk(const std::uint8_t* f) noexcept
{
    const auto stored = static_cast<std::uint16_t>(f[kCrcOffset] | f[kCrcOffset + 1] << 8);
    return f[0] == kRxHeader && crcX25(f, kCrcOffset) == stored;
}

void sealFrame(std::uint8_t* f) noexcept
{
    const auto crc = crcX25(f, kCrcOffset);
    f[kCrcOffset] = static_cast<std::uint8_t>(crc & 0xff);
    f[kCrcOffset + 1] = static_cast<std::uint8_t>(crc >> 8);
}

// ---- pads ----

namespace
{
constexpr std::string_view kCalibKeyPrefix = "CALIB_VALUE_PAD";
constexpr int kCalibMin = 48;
constexpr int kCalibMax = 504;

bool isWordBoundaryBefore(std::string_view text, std::size_t pos) noexcept
{
    if (pos == 0)
        return true;
    const unsigned char prev = static_cast<unsigned char>(text[pos - 1]);
    if (prev == '/')
        return false; // closing XML tag </CALIB_VALUE_PADn>
    return ! std::isalnum(prev) && prev != '_';
}

bool isValueEndChar(char ch) noexcept
{
    const unsigned char uc = static_cast<unsigned char>(ch);
    return std::isspace(uc) || ch == '<' || ch == '"' || ch == '\'' || ch == '/' || ch == '>' || ch == ',' ||
           ch == ';' || ch == '#';
}
} // namespace

std::optional<std::array<std::uint16_t, base::kPads>> parseStockPadCalibrationText(std::string_view text) noexcept
{
    if (text.empty())
        return std::nullopt;
    std::array<std::uint16_t, base::kPads> thresholds {};
    thresholds.fill(PadCalibration {}.threshold);
    int validCount = 0;

    std::size_t pos = 0;
    while ((pos = text.find(kCalibKeyPrefix, pos)) != std::string_view::npos)
    {
        if (! isWordBoundaryBefore(text, pos))
        {
            pos += kCalibKeyPrefix.size();
            continue;
        }
        std::size_t q = pos + kCalibKeyPrefix.size();
        if (q >= text.size() || ! std::isdigit(static_cast<unsigned char>(text[q])))
        {
            pos = q;
            continue;
        }
        int padNum = 0;
        const auto padRes = std::from_chars(text.data() + q, text.data() + text.size(), padNum);
        if (padRes.ec != std::errc {} || padNum < 1 || padNum > base::kPads)
        {
            pos = q;
            continue;
        }
        q = static_cast<std::size_t>(padRes.ptr - text.data());
        if (q < text.size())
        {
            const unsigned char after = static_cast<unsigned char>(text[q]);
            if (std::isalnum(after) || after == '_')
            {
                pos = q;
                continue;
            }
        }

        while (q < text.size() && (text[q] == ' ' || text[q] == '\t'))
            ++q;
        bool xmlTag = false;
        if (q < text.size() && text[q] == '>')
        {
            xmlTag = true;
            ++q;
            while (q < text.size() && std::isspace(static_cast<unsigned char>(text[q])))
                ++q;
        }
        else
        {
            if (q < text.size() && text.substr(q).starts_with("value"))
            {
                const std::size_t afterAttr = q + 5;
                if (afterAttr == text.size() || text[afterAttr] == '=' || text[afterAttr] == ' ' ||
                    text[afterAttr] == '\t')
                {
                    q = afterAttr;
                    while (q < text.size() && (text[q] == ' ' || text[q] == '\t'))
                        ++q;
                }
            }
            if (q < text.size() && (text[q] == '=' || text[q] == ':'))
                ++q;
            while (q < text.size() && (text[q] == ' ' || text[q] == '\t' || text[q] == '"' || text[q] == '\''))
                ++q;
        }

        int value = 0;
        const auto valRes = std::from_chars(text.data() + q, text.data() + text.size(), value);
        if (valRes.ec == std::errc {})
        {
            const std::size_t endIdx = static_cast<std::size_t>(valRes.ptr - text.data());
            const bool cleanEnd = endIdx == text.size() || (xmlTag ? (text[endIdx] == '<' || std::isspace(static_cast<unsigned char>(text[endIdx])))
                                                                   : isValueEndChar(text[endIdx]));
            if (cleanEnd && value >= kCalibMin && value <= kCalibMax)
            {
                thresholds[static_cast<std::size_t>(padNum - 1)] = static_cast<std::uint16_t>(value);
                ++validCount;
            }
            pos = endIdx;
        }
        else
            pos = q;
    }

    return validCount > 0 ? std::optional<std::array<std::uint16_t, base::kPads>>(thresholds) : std::nullopt;
}

std::optional<std::array<std::uint16_t, base::kPads>> readPadCalibrationFile(const char* path) noexcept
{
    if (path == nullptr || path[0] == '\0')
        return std::nullopt;
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return std::nullopt;
    char buf[4096];
    std::size_t total = 0;
    while (total < sizeof(buf))
    {
        const ssize_t n = ::read(fd, buf + total, sizeof(buf) - total);
        if (n > 0)
            total += static_cast<std::size_t>(n);
        else if (n < 0 && errno == EINTR)
            continue;
        else
            break;
    }
    ::close(fd);
    if (total == 0)
        return std::nullopt;
    return parseStockPadCalibrationText(std::string_view(buf, total));
}

int PadCurve::emulatorWord(int velocity, const PadCalibration& c) noexcept
{
    if (velocity <= 0)
        return 0;
    velocity = std::min(127, velocity);
    return c.floor + static_cast<int>(std::lround((velocity - 1) * static_cast<double>(c.ceiling - c.floor) / 126.0));
}

void PadCurve::configure(const PadCalibration& c) noexcept
{
    const int threshold = std::clamp<int>(c.threshold + (std::clamp(c.thresholdStep, 1, 16) - 1) * 8, 1, kWordMax);
    const int pct = std::clamp(c.releaseHysteresisPct, 1, 99);
    release_ = std::max(1, threshold * pct / 100);
    const double span = std::max(1, static_cast<int>(c.ceiling) - static_cast<int>(c.floor));
    const double gain = std::clamp(c.sensitivity, 1, 16) / 8.0;
    for (int w = 0; w <= kWordMax; ++w)
    {
        const auto i = static_cast<std::size_t>(w);
        if (w < threshold)
        {
            velocity_[i] = 0;
            pressure_[i] = 0;
            continue;
        }
        const double above = std::max(0.0, (w - static_cast<double>(c.floor)) * gain);
        const double x = std::min(1.0, above / span);
        velocity_[i] = static_cast<std::uint8_t>(std::clamp(1 + static_cast<int>(std::lround(x * 126.0)), 1, 127));
        const double p = (w - threshold) / std::max(1.0, static_cast<double>(c.ceiling) - threshold);
        pressure_[i] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(p * 127.0)), 0, 127));
    }
}

// ---- RX ----

void PanelDecoder::configure(const DecoderConfig& c) noexcept
{
    config_ = c;
    const int baseThreshold = static_cast<int>(c.pads.threshold);
    for (int i = 0; i < base::kPads; ++i)
    {
        const auto ui = static_cast<std::size_t>(i);
        PadCalibration cal = c.pads;
        if (const std::uint16_t pt = c.padThresholds[ui]; pt > 0)
        {
            cal.threshold = std::clamp<std::uint16_t>(pt, 1, PadCurve::kWordMax);
            const int shiftedFloor = static_cast<int>(c.pads.floor) + (static_cast<int>(cal.threshold) - baseThreshold);
            cal.floor = static_cast<std::uint16_t>(std::clamp(shiftedFloor, 1, PadCurve::kWordMax));
        }
        curves_[ui].configure(cal);
    }
}

void PanelDecoder::reset() noexcept
{
    haveFrame_ = false;
    buttons_ = {};
    powerLevel_ = -1;
    powerSinceNs_ = 0;
    powerUpSeen_ = powerDown_ = false;
    padDown_ = {};
    padPressure_ = {};
    peakFrames_ = {};
    peakVelocity_ = {};
    peakWord_ = {};
    padReleaseFrames_ = {};
    padReleased_ = {};
    padReleaseNs_ = {};
    analog_.fill(-1);
}

void PanelDecoder::decode(const std::uint8_t* f, std::int64_t t, EventBatch& out) noexcept
{
    using Kind = hal::ControlEvent::Kind;
    const auto src = hal::kSourcePanel;
    auto event = [&](Kind k, Control c, int v) { out.push({k, c, static_cast<std::int16_t>(v), src, t}); };

    // Pads first: their hits are the latency-critical part.
    const auto& cal = config_.pads;
    const int holdTarget = config_.fixedVelocity ? 1 : std::max(1, config_.peakHoldFrames);
    const int releaseTarget = std::max(1, config_.releaseHoldFrames);
    for (int i = 0; i < base::kPads; ++i)
    {
        const auto ui = static_cast<std::size_t>(i);
        const int pressure = be16(f + kPadPressureOffset + 2 * i), contact = be16(f + kPadContactOffset + 2 * i);
        const auto pad = base::PadIndex {i};
        const auto& curve = curves_[ui];
        const auto emitHit = [&](std::uint8_t hitVel) noexcept {
            peakFrames_[ui] = 0;
            padDown_[ui] = true;
            padReleaseFrames_[ui] = 0;
            padPressure_[ui] = curve.pressure(pressure);
            if (triggers_ != nullptr)
                triggers_->padHit(pad, hitVel, t);
            event(Kind::Press, hal::pad(i + 1), hitVel);
        };
        const auto emitRelease = [&]() noexcept {
            padDown_[ui] = false;
            padReleaseFrames_[ui] = 0;
            padPressure_[ui] = 0;
            padReleased_[ui] = true;
            padReleaseNs_[ui] = t;
            if (triggers_ != nullptr)
                triggers_->padRelease(pad, t);
            event(Kind::Release, hal::pad(i + 1), 0);
        };

        if (! padDown_[ui])
        {
            if (peakFrames_[ui] == 0 && padReleased_[ui] && config_.antiRetriggerNs > 0 &&
                t - padReleaseNs_[ui] < config_.antiRetriggerNs)
                continue;

            const bool active = contact >= cal.contactMin;
            const std::uint8_t velocity = active ? curve.velocity(pressure) : 0;
            if (peakFrames_[ui] == 0)
            {
                if (velocity == 0)
                    continue;
                peakFrames_[ui] = 1;
                peakVelocity_[ui] = velocity;
                peakWord_[ui] = pressure;
            }
            else if (velocity > 0)
            {
                if (pressure > peakWord_[ui])
                {
                    peakWord_[ui] = pressure;
                    peakVelocity_[ui] = velocity;
                }
                ++peakFrames_[ui];
            }
            else
            {
                // Pad dropped below hit threshold before peak-hold expired: emit captured peak immediately.
                emitHit(peakVelocity_[ui]);
                if (! active || pressure < curve.releaseWord())
                {
                    if (releaseTarget <= 1)
                        emitRelease();
                    else
                        padReleaseFrames_[ui] = 1;
                }
                continue;
            }

            if (static_cast<int>(peakFrames_[ui]) >= holdTarget)
                emitHit(peakVelocity_[ui]);
        }
        else if (contact < cal.contactMin || pressure < curve.releaseWord())
        {
            if (static_cast<int>(++padReleaseFrames_[ui]) >= releaseTarget)
                emitRelease();
        }
        else
        {
            padReleaseFrames_[ui] = 0;
            if (const auto p = curve.pressure(pressure); p != padPressure_[ui])
            {
                padPressure_[ui] = p;
                event(Kind::Pressure, hal::pad(i + 1), p);
            }
        }
    }

    // Buttons: only the changed bits.
    for (std::size_t b = 1; b <= 5; ++b)
    {
        unsigned changed = static_cast<unsigned>(f[b] ^ buttons_[b]);
        while (changed != 0)
        {
            const auto bit = static_cast<std::size_t>(__builtin_ctz(changed));
            changed &= changed - 1;
            if (const auto c = kButtonGrid.at[b][bit]; c != Control::Count)
                event((f[b] >> bit) & 1 ? Kind::Press : Kind::Release, c, 0);
        }
        buttons_[b] = f[b];
    }

    decodePower(f, t, out);

    // Encoders and selector: cumulative int16 counters, the first frame is the reference.
    for (std::size_t i = 0; i < std::size(kCounters); ++i)
    {
        const auto& k = kCounters[i];
        const auto v = be16(f + k.offset);
        if (haveFrame_)
            if (const auto d = static_cast<std::int16_t>(static_cast<std::uint16_t>(v - counters_[i])); d != 0)
                event(Kind::Turn, k.control, d * k.sign);
        counters_[i] = v;
    }

    // Analog pots: absolute 0…1023, clockwise = more.
    for (std::size_t i = 0; i < std::size(kAnalog); ++i)
    {
        const auto& a = kAnalog[i];
        const int raw = std::min<int>(be16(f + a.offset), kAnalogFullScale);
        int v = a.inverted ? kAnalogFullScale - raw : raw;
        if (v <= config_.analogEndZone)
            v = 0;
        else if (v >= kAnalogFullScale - config_.analogEndZone)
            v = kAnalogFullScale;
        const int last = analog_[i];
        if (last < 0 || (v != last && (std::abs(v - last) >= config_.analogDeadband || v == 0 || v == kAnalogFullScale)))
        {
            analog_[i] = v;
            event(Kind::Value, a.control, v);
        }
    }
    haveFrame_ = true;
}

void PanelDecoder::decodePower(const std::uint8_t* f, std::int64_t t, EventBatch& out) noexcept
{
    const int level = (f[kPowerKeyByte] >> kPowerKeyBit) & 1;
    if (level != powerLevel_)
    {
        powerLevel_ = level;
        powerSinceNs_ = t;
        return;
    }
    if (t - powerSinceNs_ < kPowerDebounceNs)
        return;
    const bool down = (level == 0) == config_.powerActiveLow;
    if (down && powerUpSeen_ && ! powerDown_)
    {
        powerDown_ = true;
        powerUpSeen_ = false; // once per press
        out.push({hal::ControlEvent::Kind::Press, Control::Power, 0, hal::kSourcePanel, t});
    }
    else if (! down)
    {
        powerUpSeen_ = true;
        if (powerDown_)
        {
            powerDown_ = false;
            out.push({hal::ControlEvent::Kind::Release, Control::Power, 0, hal::kSourcePanel, t});
        }
    }
}

// ---- TX ----

void TxFrame::clear() noexcept
{
    bytes_.fill(0);
    bytes_[0] = kTxHeader;
}

void TxFrame::setRgb(int channel, std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept
{
    if (channel < 0 || channel >= kRgbChannels)
        return;
    auto* p = bytes_.data() + rgbOffset(channel);
    p[0] = static_cast<std::uint8_t>(std::min<int>(r, kRgbFullScale));
    p[1] = static_cast<std::uint8_t>(std::min<int>(g, kRgbFullScale));
    p[2] = static_cast<std::uint8_t>(std::min<int>(b, kRgbFullScale));
}

void TxFrame::setMono(int channel, bool lit, bool dim) noexcept
{
    if (channel < 0 || channel >= kMonoChannels)
        return;
    const auto& m = kMono[static_cast<std::size_t>(channel)];
    const auto mask = static_cast<std::uint8_t>(1u << m.bit);
    bytes_[m.byte] = static_cast<std::uint8_t>(lit ? bytes_[m.byte] | mask : bytes_[m.byte] & ~mask);
    if (m.flagByte != 0)
        bytes_[m.flagByte] = static_cast<std::uint8_t>(lit && dim ? bytes_[m.flagByte] | mask : bytes_[m.flagByte] & ~mask);
}

bool TxFrame::setLamp(Control c, hal::Rgb rgb, std::uint8_t level) noexcept
{
    const auto ci = static_cast<std::size_t>(c);
    if (ci >= hal::kControlCount || kLampIndex[ci] < 0)
        return false;
    const auto& role = kLamps[static_cast<std::size_t>(kLampIndex[ci])];
    if (role.rgb)
    {
        // colour × level, scaled to the panel's full scale (0x4a): integer, rounded; a lit channel stays lit.
        auto chan = [&](unsigned v) {
            const unsigned o = (v * level * kRgbFullScale + 255u * 255u / 2) / (255u * 255u);
            return static_cast<std::uint8_t>(o == 0 && v != 0 && level != 0 ? 1u : o);
        };
        setRgb(role.channel, chan(rgb.r), chan(rgb.g), chan(rgb.b));
    }
    else
        setMono(role.channel, level > 0 && (rgb.r | rgb.g | rgb.b) != 0, level < kMonoDimBelow);
    return true;
}

void TxFrame::setStandby(bool on) noexcept
{
    auto& b = bytes_[kTxStandbyOffset];
    b = static_cast<std::uint8_t>(on ? b | 1u : b & ~1u);
}

void TxFrame::setHardMute(bool on) noexcept
{
    auto& b = bytes_[kTxHardMuteOffset];
    b = static_cast<std::uint8_t>(on ? b | 1u : b & ~1u);
}

void TxFrame::setBrightness(std::uint8_t level1to4) noexcept
{
    brightness_ = static_cast<std::uint8_t>(std::clamp<int>(level1to4, 1, 4));
}

void TxFrame::finish() noexcept
{
    bytes_[0] = kTxHeader;
    bytes_[kTxBrightnessOffset] = static_cast<std::uint8_t>(std::clamp<int>(brightness_, 1, 4));
    bytes_[kTxMarkerOffset] = kTxMarker;
    sealFrame(bytes_.data());
}
} // namespace platform::imx6::io
