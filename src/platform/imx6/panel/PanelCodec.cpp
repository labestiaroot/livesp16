// The imx6 panel link's frames (see PanelCodec.h). Device-independent: tests/unit/panel compiles this file on the host.
#include "platform/imx6/panel/PanelCodec.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace platform::imx6::panel
{
namespace
{
inline std::uint16_t be16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(p[0] << 8 | p[1]);
}

constexpr auto crcTable = []
{
    std::array<std::uint16_t, 256> t{};
    for (int b = 0; b < 256; ++b)
    {
        std::uint16_t crc = static_cast<std::uint16_t>(b);
        for (int k = 0; k < 8; ++k)
            crc = (crc & 1) ? static_cast<std::uint16_t>((crc >> 1) ^ 0x8408) : static_cast<std::uint16_t>(crc >> 1);
        t[static_cast<std::size_t>(b)] = crc;
    }
    return t;
}();

// Logical lamp → index into kLamps, -1 = no lamp on this panel.
constexpr auto lampIndex = []
{
    std::array<std::int8_t, io::kLampSlots> t{};
    t.fill(-1);
    for (std::size_t i = 0; i < kLamps.size(); ++i)
        t[static_cast<std::size_t>(io::lampSlot(kLamps[i].control))] = static_cast<std::int8_t>(i);
    return t;
}();
} // namespace

std::uint16_t crcX25(const std::uint8_t* data, int n) noexcept
{
    std::uint16_t crc = 0xffff;
    for (int i = 0; i < n; ++i)
        crc = static_cast<std::uint16_t>((crc >> 8) ^ crcTable[(crc ^ data[i]) & 0xff]);
    return static_cast<std::uint16_t>(crc ^ 0xffff);
}

bool rxFrameOk(const std::uint8_t* f) noexcept
{
    const auto stored = static_cast<std::uint16_t>(f[kCrcOffset] | f[kCrcOffset + 1] << 8);
    return f[0] == kRxHeader && crcX25(f, kCrcOffset) == stored;
}

bool isValidTouchCalibration(const TouchCalibration& c) noexcept
{
    auto in10 = [](int v) noexcept { return v >= 0 && v <= kAnalogFullScale; };
    if (! in10(c.rawLeft) || ! in10(c.rawRight) || ! in10(c.rawTop) || ! in10(c.rawBottom))
        return false;
    if (std::abs(c.rawLeft - c.rawRight) < 200 || std::abs(c.rawBottom - c.rawTop) < 200)
        return false;
    if (! in10(c.minX) || ! in10(c.maxX) || ! in10(c.minY) || ! in10(c.maxY))
        return false;
    if (c.minX >= c.maxX || c.minY >= c.maxY || c.spanX <= 0 || c.spanY <= 0)
        return false;
    return true;
}

bool parseTouchCalibration(std::string_view text, TouchCalibration& out) noexcept
{
    if (text.empty() || text.size() > 4096)
        return false;

    TouchCalibration cal;
    auto parseInt = [](std::string_view s, int& v) noexcept -> bool
    {
        if (s.empty())
            return false;
        const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
        return ec == std::errc{} && end == s.data() + s.size();
    };

    auto extractNamed = [&](std::initializer_list<std::string_view> keys, int& dst) noexcept -> bool
    {
        for (const auto key : keys)
        {
            const std::size_t pos = text.find(key);
            if (pos == std::string_view::npos)
                continue;
            std::size_t cur = pos + key.size();
            while (cur < text.size() && (text[cur] == ' ' || text[cur] == '\t' || text[cur] == '=' ||
                                         text[cur] == ':' || text[cur] == '"' || text[cur] == '\'' || text[cur] == '>'))
                ++cur;
            std::size_t end = cur;
            if (end < text.size() && text[end] == '-')
                ++end;
            while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end])))
                ++end;
            if (end > cur && parseInt(text.substr(cur, end - cur), dst))
                return true;
        }
        return false;
    };

    bool found = extractNamed({"rawLeft", "x_left", "left"}, cal.rawLeft) &&
                 extractNamed({"rawRight", "x_right", "right"}, cal.rawRight) &&
                 extractNamed({"rawTop", "y_top", "top"}, cal.rawTop) &&
                 extractNamed({"rawBottom", "y_bottom", "bottom"}, cal.rawBottom);

    if (! found)
    {
        // Plain whitespace / comma-separated integer list: rawLeft rawRight rawTop rawBottom [minX maxX minY maxY]
        std::array<int, 8> nums{};
        std::size_t count = 0;
        std::size_t i = 0;
        while (i < text.size() && count < nums.size())
        {
            while (i < text.size() && ! std::isdigit(static_cast<unsigned char>(text[i])) && text[i] != '-')
                ++i;
            if (i >= text.size())
                break;
            std::size_t j = i + (text[i] == '-' ? 1 : 0);
            while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j])))
                ++j;
            if (j == i || (j == i + 1 && text[i] == '-'))
            {
                i = j + 1;
                continue;
            }
            if (! parseInt(text.substr(i, j - i), nums[count]))
                return false;
            ++count;
            i = j;
        }
        if (count < 4)
            return false;
        cal.rawLeft = nums[0];
        cal.rawRight = nums[1];
        cal.rawTop = nums[2];
        cal.rawBottom = nums[3];
        if (count >= 8)
        {
            cal.minX = nums[4];
            cal.maxX = nums[5];
            cal.minY = nums[6];
            cal.maxY = nums[7];
        }
    }

    if (! isValidTouchCalibration(cal))
        return false;
    out = cal;
    return true;
}

// ---- RX ----

PanelDecoder::PanelDecoder(const DecoderConfig& c)
{
    configure(c);
}

void PanelDecoder::configure(const DecoderConfig& c)
{
    config_ = c;
    curve_.configure(c.pads, c.response);
}

void PanelDecoder::setPads(const io::PadCalibration& c, const io::PadResponse& r)
{
    config_.pads = c;
    config_.response = r;
    curve_.configure(c, r);
}

bool PanelDecoder::setTouchCalibration(const TouchCalibration& cal) noexcept
{
    if (! isValidTouchCalibration(cal))
        return false;
    config_.touch = cal;
    touchDown_ = false;
    touchCandidate_ = 0;
    touchOut_ = 0;
    return true;
}

void PanelDecoder::setTouchDebounceFrames(int frames) noexcept
{
    config_.touchStableFrames = std::clamp(frames, 3, 4);
}

void PanelDecoder::reset() noexcept
{
    haveFrame_ = false;
    buttons_ = {};
    powerLevel_ = -1;
    powerSinceMs_ = 0;
    powerUpSeen_ = powerRequest_ = false;
    usbStopDown_ = false;
    usbStopEdge_ = 0;
    padDown_ = {};
    padPressure_ = {};
    padRawPressure_.fill(-1);
    analog_ = {-1, -1, -1};
    potRaw_ = {-1, -1, -1};
    touchDown_ = false;
    touchCandidate_ = touchOut_ = 0;
}

void PanelDecoder::touchToScreen(const TouchCalibration& c, int rawX, int rawY, int& x, int& y) noexcept
{
    const int dx = c.rawLeft - c.rawRight;
    const int dy = c.rawBottom - c.rawTop;
    if (dx == 0 || dy == 0)
    {
        x = 400;
        y = 240;
        return;
    }
    const double sx = (c.rawLeft - rawX) * static_cast<double>(c.spanX) / dx + c.offsetX;
    const double sy = (rawY - c.rawTop) * static_cast<double>(c.spanY) / dy + c.offsetY;
    x = std::clamp(static_cast<int>(std::lround(sx)), 0, 799);
    y = std::clamp(static_cast<int>(std::lround(sy)), 0, 479);
}

void PanelDecoder::decode(const std::uint8_t* f, double t, EventBatch& out) noexcept
{
    using Kind = io::ControlEvent::Kind;
    const auto src = io::kSourcePanel;

    // Pads first: their hits are the latency-critical part (UI-118).
    const auto& cal = config_.pads;
    for (int i = 0; i < 16; ++i)
    {
        const int pressure = be16(f + kPadPressureOffset + 2 * i), contact = be16(f + kPadContactOffset + 2 * i);
        padRawPressure_[static_cast<std::size_t>(i)] = pressure;
        auto& down = padDown_[static_cast<std::size_t>(i)];
        if (! down)
        {
            const int velocity = contact >= cal.contactMin ? curve_.velocity(pressure) : 0;
            if (velocity == 0)
                continue;
            down = true;
            padPressure_[static_cast<std::size_t>(i)] = curve_.pressure(pressure);
            if (triggers_ != nullptr)
                triggers_->push({static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(velocity), 60,
                                 static_cast<std::int8_t>(i)});
            out.push({Kind::Press, io::pad(i + 1), static_cast<std::int16_t>(velocity), src, t});
        }
        else if (contact < cal.contactMin || pressure < curve_.releaseWord())
        {
            down = false;
            out.push({Kind::Release, io::pad(i + 1), 0, src, t});
        }
        else if (const auto p = curve_.pressure(pressure); p != padPressure_[static_cast<std::size_t>(i)])
        {
            padPressure_[static_cast<std::size_t>(i)] = p;
            out.push({Kind::Pressure, io::pad(i + 1), static_cast<std::int16_t>(p), src, t});
        }
    }

    // Buttons: only the changed bits.
    for (int b = 1; b <= 5; ++b)
    {
        unsigned changed = static_cast<unsigned>(f[b] ^ buttons_[static_cast<std::size_t>(b)]);
        while (changed != 0)
        {
            const int bit = __builtin_ctz(changed);
            changed &= changed - 1;
            const auto c = kButtonGrid.at[static_cast<std::size_t>(b)][static_cast<std::size_t>(bit)];
            if (c != io::Control::Count)
                out.push({(f[b] >> bit) & 1 ? Kind::Press : Kind::Release, c, 0, src, t});
        }
        buttons_[static_cast<std::size_t>(b)] = f[b];
    }

    // The USB STOP system key (RX[5] bit 6): tracked separately from EventBatch for PanelLink dispatch (PNL-06).
    if (const bool usbStopDown = ((f[5] >> 6) & 1) != 0; usbStopDown != usbStopDown_)
    {
        usbStopDown_ = usbStopDown;
        usbStopEdge_ = usbStopDown ? 1 : -1;
    }

    // The power key (debounced): a level counts once it held kPowerDebounceMs; a press fires once, after the key was
    // seen up.
    if (const int level = (f[kPowerKeyByte] >> kPowerKeyBit) & 1; level != powerLevel_)
    {
        powerLevel_ = level;
        powerSinceMs_ = t;
    }
    else if (t - powerSinceMs_ >= kPowerDebounceMs)
    {
        if ((level == 0) == config_.powerActiveLow) // down
        {
            powerRequest_ = powerRequest_ || powerUpSeen_;
            powerUpSeen_ = false; // once per press
        }
        else
            powerUpSeen_ = true;
    }

    // Encoders and selector: cumulative int16 counters, the first frame is the reference (E2).
    for (std::size_t i = 0; i < std::size(kCounters); ++i)
    {
        const auto& k = kCounters[i];
        const auto v = be16(f + k.offset);
        if (haveFrame_)
            if (const auto d = static_cast<std::int16_t>(static_cast<std::uint16_t>(v - counters_[i])); d != 0)
                out.push({Kind::Turn, k.control, static_cast<std::int16_t>(d * k.sign), src, t});
        counters_[i] = v;
    }

    // Analog pots (E11): absolute 0…1023, clockwise = more.
    for (std::size_t i = 0; i < std::size(kAnalog); ++i)
    {
        const auto& a = kAnalog[i];
        const int raw = std::min<int>(be16(f + a.offset), kAnalogFullScale);
        int v = a.inverted ? kAnalogFullScale - raw : raw;
        if (v <= config_.analogEndZone)
            v = 0;
        else if (v >= kAnalogFullScale - config_.analogEndZone)
            v = kAnalogFullScale;
        potRaw_[i] = v;
        const int last = analog_[i];
        if (last < 0 ||
            (v != last && (std::abs(v - last) >= config_.analogDeadband || v == 0 || v == kAnalogFullScale)))
        {
            analog_[i] = v;
            out.push({Kind::Value, a.control, static_cast<std::int16_t>(v), src, t});
        }
    }

    decodeTouch(f, t, out);
    haveFrame_ = true;
}

// LCD touch (panel_map.py, research 03-lcd-touch.md as the emulator cites it): raw X/Y words, no contact bit; contact
// is a stable point inside the contact rectangle. Events: Kind::Touch on Control::Screen, value 1 = down, 2 = drag,
// 0 = up, x/y the logical 800 × 480 point (the Shell's convention, ui/shell/Popup.h).
void PanelDecoder::decodeTouch(const std::uint8_t* f, double t, EventBatch& out) noexcept
{
    const auto& c = config_.touch;
    const int rx = be16(f + kTouchXOffset), ry = be16(f + kTouchYOffset);
    const bool inside = rx >= c.minX && rx <= c.maxX && ry >= c.minY && ry <= c.maxY;
    const int jump = std::max(std::abs(rx - lastRawX_), std::abs(ry - lastRawY_));
    const bool steady = jump <= config_.touchJumpMax;
    lastRawX_ = rx;
    lastRawY_ = ry;
    auto touch = [&](std::int16_t phase)
    {
        io::ControlEvent e{io::ControlEvent::Kind::Touch, io::Control::Screen, phase, io::kSourcePanel, t};
        e.x = touchX_;
        e.y = touchY_;
        out.push(e);
    };
    if (! touchDown_)
    {
        touchCandidate_ = inside ? (touchCandidate_ > 0 && steady ? touchCandidate_ + 1 : 1) : 0;
        if (touchCandidate_ < config_.touchStableFrames)
            return;
        int x, y;
        touchToScreen(c, rx, ry, x, y);
        touchX_ = static_cast<std::int16_t>(x);
        touchY_ = static_cast<std::int16_t>(y);
        touchDown_ = true;
        touchOut_ = 0;
        touch(1);
        return;
    }
    if (! inside)
    {
        if (++touchOut_ >= config_.touchReleaseFrames)
        {
            touchDown_ = false;
            touchCandidate_ = 0;
            touch(0);
        }
        return;
    }
    touchOut_ = 0;
    int x, y;
    touchToScreen(c, rx, ry, x, y);
    if (x != touchX_ || y != touchY_)
    {
        touchX_ = static_cast<std::int16_t>(x);
        touchY_ = static_cast<std::int16_t>(y);
        touch(2);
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
    if (channel < 0 || channel >= 32)
        return;
    auto* p = bytes_.data() + rgbOffset(channel);
    p[0] = std::min<std::uint8_t>(r, static_cast<std::uint8_t>(kRgbFullScale));
    p[1] = std::min<std::uint8_t>(g, static_cast<std::uint8_t>(kRgbFullScale));
    p[2] = std::min<std::uint8_t>(b, static_cast<std::uint8_t>(kRgbFullScale));
}

void TxFrame::setMono(int channel, bool lit, bool dim) noexcept
{
    if (channel < 0 || channel >= static_cast<int>(std::size(kMono)))
        return;
    const auto& m = kMono[channel];
    const auto mask = static_cast<std::uint8_t>(1u << m.bit);
    bytes_[m.byte] = static_cast<std::uint8_t>(lit ? bytes_[m.byte] | mask : bytes_[m.byte] & ~mask);
    if (m.flagByte != 0)
        bytes_[m.flagByte] =
            static_cast<std::uint8_t>(lit && dim ? bytes_[m.flagByte] | mask : bytes_[m.flagByte] & ~mask);
}

bool TxFrame::setLamp(io::Control c, std::uint32_t rgb, std::uint8_t level) noexcept
{
    const int slot = io::lampSlot(c);
    if (slot < 0 || slot >= io::kLampSlots || lampIndex[static_cast<std::size_t>(slot)] < 0)
        return false;
    const auto& role = kLamps[static_cast<std::size_t>(lampIndex[static_cast<std::size_t>(slot)])];
    if (role.rgb)
    {
        // colour × level, scaled to the panel's full scale (0x4a): integer, rounded.
        auto chan = [&](int shift)
        {
            const unsigned v = (rgb >> shift) & 0xFF;
            const unsigned out = (v * level * kRgbFullScale + 255u * 255u / 2) / (255u * 255u);
            return static_cast<std::uint8_t>(out == 0 && v != 0 && level != 0 ? 1u : out); // a lit channel stays lit
        };
        setRgb(role.channel, chan(16), chan(8), chan(0));
    }
    else
        setMono(role.channel, level > 0 && (rgb & 0xFFFFFF) != 0, level < kMonoDimBelow);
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

void TxFrame::finish() noexcept
{
    bytes_[0] = kTxHeader;
    bytes_[kTxBrightnessOffset] = 4; // NORMAL; the lamp levels carry the brightness preference (UI-159)
    bytes_[kTxMarkerOffset] = kTxMarker;
    const auto crc = crcX25(bytes_.data(), kCrcOffset);
    bytes_[kCrcOffset] = static_cast<std::uint8_t>(crc & 0xff);
    bytes_[kCrcOffset + 1] = static_cast<std::uint8_t>(crc >> 8);
}
} // namespace platform::imx6::panel
