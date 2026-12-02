// The panel link's frames (see PanelCodec.h). Device-independent.
#include "platform/imx6/io/PanelCodec.h"

#include <algorithm>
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
    release_ = std::max(1, threshold / 2);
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
    curve_.configure(c.pads);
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
    analog_.fill(-1);
}

void PanelDecoder::decode(const std::uint8_t* f, std::int64_t t, EventBatch& out) noexcept
{
    using Kind = hal::ControlEvent::Kind;
    const auto src = hal::kSourcePanel;
    auto event = [&](Kind k, Control c, int v) { out.push({k, c, static_cast<std::int16_t>(v), src, t}); };

    // Pads first: their hits are the latency-critical part.
    const auto& cal = config_.pads;
    for (int i = 0; i < base::kPads; ++i)
    {
        const auto ui = static_cast<std::size_t>(i);
        const int pressure = be16(f + kPadPressureOffset + 2 * i), contact = be16(f + kPadContactOffset + 2 * i);
        const auto pad = base::PadIndex {i};
        if (! padDown_[ui])
        {
            const int velocity = contact >= cal.contactMin ? curve_.velocity(pressure) : 0;
            if (velocity == 0)
                continue;
            padDown_[ui] = true;
            padPressure_[ui] = curve_.pressure(pressure);
            if (triggers_ != nullptr)
                triggers_->padHit(pad, velocity, t);
            event(Kind::Press, hal::pad(i + 1), velocity);
        }
        else if (contact < cal.contactMin || pressure < curve_.releaseWord())
        {
            padDown_[ui] = false;
            if (triggers_ != nullptr)
                triggers_->padRelease(pad, t);
            event(Kind::Release, hal::pad(i + 1), 0);
        }
        else if (const auto p = curve_.pressure(pressure); p != padPressure_[ui])
        {
            padPressure_[ui] = p;
            event(Kind::Pressure, hal::pad(i + 1), p);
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
