#include "app/ControllerProfiles.h"

#include <algorithm>
#include <cmath>

namespace app::controllers
{
namespace
{
using hal::Control;
constexpr int kGenericChannel = 10;

std::vector<Profile> makeProfiles()
{
    const auto b = [](Source s, int number, Control c, Encoding e = Encoding::Absolute, int count = 1, int scale = 1) {
        Binding x;
        x.source = s;
        x.number = number;
        x.count = count;
        x.control = c;
        x.encoding = e;
        x.scale = scale;
        return x;
    };
    using enum Source;
    std::vector<Profile> p;
    p.push_back({"generic-16-8", "Generic 16 + 8", kGenericChannel,
                 {b(Note, 36, Control::Pad1, Encoding::Absolute, base::kPads),
                  b(Cc, 70, Control::Knob1, Encoding::TwosComplement, base::kKnobs),
                  b(Cc, 76, Control::Selector, Encoding::TwosComplement),
                  b(Cc, 77, Control::MainVolume, Encoding::TwosComplement, 1, 8),
                  b(Note, 52, Control::SelectorPush), b(Note, 53, Control::Back), b(Note, 54, Control::Home),
                  b(Cc, 115, Control::Play), b(Cc, 116, Control::Stop), b(Cc, 117, Control::Rec),
                  b(Cc, 118, Control::Shift), b(PitchBend, 0, Control::Strip),
                  b(Cc, 119, Control::Strip, Encoding::Contact)}});
    p.push_back({"reference-sampler-midi-out", "Reference sampler MIDI OUT", 0,
                 {b(Note, 60, Control::Pad1, Encoding::Absolute, base::kPads), b(PitchBend, 0, hal::knob(1)),
                  b(Pressure, 0, hal::knob(2)), b(Cc, 7, hal::knob(3)), b(Cc, 1, hal::knob(4)), b(Cc, 2, hal::knob(5)),
                  b(Cc, 10, hal::knob(base::kKnobs)), b(Cc, 71, Control::Knob1, Encoding::Absolute, base::kKnobs),
                  b(Realtime, 0xFA, Control::Play), b(Realtime, 0xFB, Control::Play),
                  b(Realtime, 0xFC, Control::Stop)}});
    return p;
}

const std::vector<Profile>& profiles()
{
    static const std::vector<Profile> p = makeProfiles(); // built once, on first use (message thread)
    return p;
}

Control offset(Control c, int index) noexcept
{
    return static_cast<Control>(static_cast<int>(c) + index);
}
} // namespace

std::span<const Profile> builtinProfiles()
{
    return profiles();
}

const Profile* findProfile(std::string_view id)
{
    for (const auto& p : profiles())
        if (p.id == id)
            return &p;
    return nullptr;
}

std::array<std::uint8_t, 128> velocityTable(const PadResponse& r) noexcept
{
    std::array<std::uint8_t, 128> t {};
    const int threshold = std::clamp(r.threshold, 1, base::kPads);
    const int sensitivity = std::clamp(r.sensitivity, 1, base::kPads);
    const int shape = std::clamp(r.curve, 0, 7) - 3; // −3 HARD 3 … +3 SOFT 3, 4 = FIXED
    const double exponent =
        shape < 0 ? 1.0 + (-shape) / 2.0 : (shape > 0 && shape <= 3 ? 1.0 / (1.0 + shape / 2.0) : 1.0);
    for (int v = 1; v < 128; ++v)
    {
        if (v < (threshold - 1) * 4)
            continue; // below PAD THRESHOLD: no hit
        if (shape > 3)
        {
            t[static_cast<std::size_t>(v)] = static_cast<std::uint8_t>(std::clamp(r.fixedVelocity, 1, 127));
            continue;
        }
        const double x = std::min(1.0, v / 127.0 * sensitivity / 8.0);
        t[static_cast<std::size_t>(v)] =
            static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(std::pow(x, exponent) * 127.0)), 1, 127));
    }
    return t;
}

bool learnable(const midi::TapMessage& m, Learned& out) noexcept
{
    if (m.size == 0)
        return false;
    const int status = m.bytes[0], hi = status & 0xF0, ch = (status & 0x0F) + 1; // lint-ok: MIDI channel nibble
    if (status == 0xFA || status == 0xFB || status == 0xFC)
    {
        out = {Source::Realtime, status, 0};
        return true;
    }
    if (hi == 0x90 && m.size == 3 && m.bytes[2] > 0)
        out = {Source::Note, m.bytes[1], ch};
    else if (hi == 0xB0 && m.size == 3)
        out = {Source::Cc, m.bytes[1], ch};
    else if (hi == 0xE0)
        out = {Source::PitchBend, 0, ch};
    else if (hi == 0xD0)
        out = {Source::Pressure, 0, ch};
    else
        return false;
    return true;
}

std::string describe(const Learned& l)
{
    const std::string ch = "  CH " + std::to_string(l.channel);
    switch (l.source)
    {
    case Source::Note: return "NOTE " + std::to_string(l.number) + ch;
    case Source::Cc: return "CC " + std::to_string(l.number) + ch;
    case Source::PitchBend: return "PITCH BEND" + ch;
    case Source::Pressure: return "PRESSURE" + ch;
    case Source::Realtime: return l.number == 0xFA ? "START" : (l.number == 0xFB ? "CONTINUE" : "STOP");
    }
    return {};
}

Binding bindingOf(const Learned& l, hal::Control c)
{
    Binding b;
    b.source = l.source;
    b.number = l.number;
    b.channel = l.source == Source::Realtime ? 0 : l.channel;
    b.control = c;
    return b; // absolute: a learnt CC on an encoder turns by difference (safe for any controller)
}

void Mapper::setTrim(int pad0, int trim) noexcept
{
    if (pad0 >= 0 && pad0 < base::kPads)
        trim_[static_cast<std::size_t>(pad0)] = static_cast<std::int8_t>(std::clamp(trim, -20, 20));
}

const Binding* Mapper::find(Source s, int number, int channel, int& index) const
{
    const auto match = [&](const Binding& b, int profileChannel) {
        const int want = b.channel != 0 ? b.channel : profileChannel;
        if (b.source != s || (want != 0 && want != channel))
            return false;
        if (s == Source::PitchBend || s == Source::Pressure)
        {
            index = 0;
            return true;
        }
        if (number < b.number || number >= b.number + b.count)
            return false;
        index = number - b.number;
        return true;
    };
    for (const auto& b : learned_)
        if (match(b, 0))
            return &b;
    if (profile_ != nullptr)
        for (const auto& b : profile_->in)
            if (match(b, profile_->channel))
                return &b;
    return nullptr;
}

void Mapper::map(const midi::TapMessage& m, std::uint8_t source, std::vector<hal::ControlEvent>& out)
{
    if (m.size == 0)
        return;
    const int status = m.bytes[0], hi = status & 0xF0, ch = (status & 0x0F) + 1; // lint-ok: MIDI channel nibble
    const int d1 = m.size > 1 ? m.bytes[1] : 0, d2 = m.size > 2 ? m.bytes[2] : 0;
    int index = 0;
    const Binding* b = nullptr;
    if (status >= 0xF8)
    {
        if ((b = find(Source::Realtime, status, 0, index)) != nullptr)
        {
            emit(*b, 0, 127, 7, true, m.timeNs, source, out);
            emit(*b, 0, 0, 7, false, m.timeNs, source, out);
        }
        return;
    }
    switch (hi)
    {
    case 0x90:
    case 0x80:
        if ((b = find(Source::Note, d1, ch, index)) != nullptr)
            emit(*b, index, d2, 7, hi == 0x90 && d2 > 0, m.timeNs, source, out);
        break;
    case 0xB0:
        if ((b = find(Source::Cc, d1, ch, index)) != nullptr)
            emit(*b, index, d2, 7, d2 >= 64, m.timeNs, source, out);
        break;
    case 0xE0:
        if ((b = find(Source::PitchBend, 0, ch, index)) != nullptr)
            emit(*b, 0, d1 | d2 << 7, 14, true, m.timeNs, source, out);
        break;
    case 0xD0:
        if ((b = find(Source::Pressure, 0, ch, index)) != nullptr)
            emit(*b, 0, d1, 7, true, m.timeNs, source, out);
        break;
    default: break;
    }
}

void Mapper::emit(const Binding& b, int index, int value, int bits, bool on, std::int64_t t, std::uint8_t source,
                  std::vector<hal::ControlEvent>& out)
{
    using Kind = hal::ControlEvent::Kind;
    const Control c = offset(b.control, index);
    if (c >= Control::Count)
        return;
    const auto ci = static_cast<std::size_t>(c);
    const auto event = [&](Kind k, int v) { out.push_back({k, c, static_cast<std::int16_t>(v), source, t, 0, 0}); };
    const auto& info = hal::info(c);
    switch (info.kind)
    {
    case hal::ControlKind::Pad:
    {
        const int pad0 = hal::indexOf(c) - 1;
        auto& down = padDown_[static_cast<std::size_t>(pad0)];
        if (! on)
        {
            if (down)
                event(Kind::Release, 0);
            down = false;
            return;
        }
        if (down)
            return; // a second note on without a note off
        int v = velocity_[static_cast<std::size_t>(value & 127)];
        if (v == 0)
            return; // below the threshold
        v = std::clamp(v + trim_[static_cast<std::size_t>(pad0)], 1, 127);
        down = true;
        lastVelocity_ = v;
        event(Kind::Press, v);
        return;
    }
    case hal::ControlKind::Button:
    {
        const bool was = level_[ci] != 0;
        if (on != was)
            event(on ? Kind::Press : Kind::Release, 0);
        level_[ci] = on ? 1 : 0;
        return;
    }
    case hal::ControlKind::Encoder:
    {
        if (b.encoding == Encoding::TwosComplement)
        {
            const int d = value < 64 ? value : value - 128;
            if (d != 0)
                event(Kind::Turn, d * b.scale);
            return;
        }
        const int v = bits == 14 ? value >> 7 : value; // detents in 7-bit steps
        const int prev = last_[ci] - 1;
        last_[ci] = v + 1;
        if (prev >= 0 && v != prev)
            event(Kind::Turn, (v - prev) * b.scale);
        return;
    }
    case hal::ControlKind::Absolute:
    {
        const int max = info.maxValue;
        if (b.encoding == Encoding::TwosComplement)
        {
            const int d = value < 64 ? value : value - 128;
            level_[ci] = std::clamp(level_[ci] + d * b.scale, 0, max);
        }
        else
            level_[ci] = value * max / ((1 << bits) - 1);
        event(Kind::Value, level_[ci]);
        return;
    }
    case hal::ControlKind::Strip:
    {
        if (b.encoding == Encoding::Contact)
            stripContactCc_ = value >= 64;
        else
            stripPosition_ = bits == 14 ? value >> 7 : value;
        const bool touched = stripContactCc_ || stripPosition_ != 64;
        if (touched && ! stripTouched_)
            event(Kind::Touch, stripPosition_);
        else if (touched && b.encoding != Encoding::Contact)
            event(Kind::Value, stripPosition_);
        else if (! touched && stripTouched_)
            event(Kind::Release, stripPosition_);
        stripTouched_ = touched;
        return;
    }
    case hal::ControlKind::Screen:
    case hal::ControlKind::LampOnly: return;
    }
}
} // namespace app::controllers
