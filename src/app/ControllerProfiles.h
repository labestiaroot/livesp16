// MIDI controllers → the logical controls (03-ui/control-surface.md §2.4 UI-130…136; v1 io/controllers/profiles,
// reduced): a profile binds MIDI messages of a controller port to hal controls; a mapper turns the port's messages
// into hal::ControlEvents with the port's pad response (PAD CURVE / THRESHOLD / SENSITIVITY / FIXED VELOCITY, PAD
// TRIM). Built-in profiles only, as tables (v1 read JSON files):
//
//   Generic 16 + 8               channel 10: notes 36–51 = pad.1–16, CC 70–75 = enc.1–6 and CC 76 = sel (relative,
//                                two's complement), CC 77 = main.volume (relative, × 8), notes 52 / 53 / 54 =
//                                sel.push / back / home, CC 115 / 116 / 117 / 118 = play / stop / rec / shift (≥ 64
//                                held), pitch bend = the strip (off centre = touched), CC 119 = the strip's contact
//   Reference sampler MIDI OUT   any channel: notes 60–75 = pad.1–16, pitch bend / channel pressure / CC 7 / 1 / 2 /
//                                10 and CC 71–76 = enc.1–6 (absolute: detents by difference), Start / Continue = play,
//                                Stop = stop
//
// MIDI LEARN binds one message (note / CC / pitch bend / pressure / realtime, on its channel) to a control in the
// port's own bindings, which win over the profile's. Not ported: lamps (feedback to the controller), the pad bank
// key, MMC transport, user profile files. Message thread.
#pragma once

#include "base/Limits.h"
#include "hal/Controls.h"
#include "midi/PortManager.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace app::controllers
{
enum class Source : std::uint8_t { Note, Cc, PitchBend, Pressure, Realtime };
enum class Encoding : std::uint8_t
{
    Absolute,    // 7 bits (14 for pitch bend): a value, or detents by difference on an encoder
    TwosComplement, // relative: 1…63 up, 127…64 down
    Contact,     // the strip's contact switch (≥ 64 = touched)
};

struct Binding
{
    Source source = Source::Note;
    int number = 0;  // note / CC number; Realtime: the status byte (0xFA start, 0xFB continue, 0xFC stop)
    int count = 1;   // consecutive numbers bound to consecutive controls (pads, encoders)
    int channel = 0; // 1–16, 0 = the profile's (and its 0 = any)
    hal::Control control = hal::Control::Count;
    Encoding encoding = Encoding::Absolute;
    int scale = 1; // detents per relative step
};

struct Profile
{
    std::string_view id, name;
    int channel = 0; // 0 = any
    std::vector<Binding> in;
};

std::span<const Profile> builtinProfiles();
const Profile* findProfile(std::string_view id);

struct PadResponse
{
    int curve = 3;           // PAD CURVE 0–6 = HARD 3 … LINEAR (3) … SOFT 3, 7 = FIXED
    int threshold = 1;       // PAD THRESHOLD 1–16
    int sensitivity = 8;     // PAD SENSITIVITY 1–16 (8 = neutral)
    int fixedVelocity = 100; // FIXED VELOCITY 1–127
};
// Incoming velocity 0–127 → the pad's velocity (0 = below the threshold: no hit).
std::array<std::uint8_t, 128> velocityTable(const PadResponse& r) noexcept;

// A learnt message: what MIDI LEARN captured ("CC 74  CH 1", "NOTE 36  CH 10", "START").
struct Learned
{
    Source source = Source::Note;
    int number = 0, channel = 1;
};
bool learnable(const midi::TapMessage& m, Learned& out) noexcept; // note on, CC, pitch bend, pressure, start / stop
std::string describe(const Learned& l);
Binding bindingOf(const Learned& l, hal::Control c);

class Mapper
{
public:
    void setProfile(const Profile* p) { profile_ = p; }
    void setLearned(std::vector<Binding> b) { learned_ = std::move(b); }
    void setResponse(const PadResponse& r) { velocity_ = velocityTable(r); }
    void setTrim(int pad0, int trim) noexcept;
    // One message of the port → events (appended); `source` = hal::kSourceMidi + slot.
    void map(const midi::TapMessage& m, std::uint8_t source, std::vector<hal::ControlEvent>& out);
    int lastVelocity() const noexcept { return lastVelocity_; }

private:
    const Binding* find(Source s, int number, int channel, int& index) const;
    void emit(const Binding& b, int index, int value, int bits, bool on, std::int64_t t, std::uint8_t source,
              std::vector<hal::ControlEvent>& out);

    const Profile* profile_ = nullptr;
    std::vector<Binding> learned_;
    std::array<std::uint8_t, 128> velocity_ = velocityTable({});
    std::array<std::int8_t, base::kPads> trim_ {};
    std::array<bool, base::kPads> padDown_ {};
    std::array<int, hal::kControlCount> last_ {}; // absolute sources: the last value (+1, 0 = none yet)
    std::array<int, hal::kControlCount> level_ {}; // relative sources on Absolute controls: the accumulated value
    int stripPosition_ = 64;
    bool stripContactCc_ = false, stripTouched_ = false;
    int lastVelocity_ = 0;
};
} // namespace app::controllers
