// Parameters (plan §4.2): every value a knob, a step lock, an LFO, the touch strip, MIDI learn or the GUI can change
// is one ParamSpec, identified by a compile-time ParamId. Values are doubles in the parameter's own unit (what the
// screen shows: 0–127 volumes, semitones, steps, frames — exact up to 2^53); `modelScale` converts to the unit the
// model stores when they differ (envelope times: knob 0–127, stored 0–1 as the stock file does; pitch: semitones,
// stored as cents).
#pragma once

#include "model/Enums.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace model
{
struct Project;
struct Scene;
struct Track;
} // namespace model

namespace params
{
enum class ParamType : std::uint8_t
{
    Continuous,
    Integer,
    Enum,
    Bool,
    Note,   // 0–119 (C0–B9), shown as a note name
    Frames, // sample frames
};

enum class ParamScope : std::uint8_t
{
    Project, // settings.<field>
    Scene,   // scenes[s].<field>
    Track,   // scenes[s].tracks[t].<field>
};

// Behaviour flags.
enum : std::uint16_t
{
    kLockable = 1u << 0,  // a step can lock it (it has a LockSlot)
    kLfoTarget = 1u << 1, // the LFO can modulate it
    kStripTarget = 1u << 2,
    kBipolar = 1u << 3,  // the value track fills from the centre
    kLockOnly = 1u << 4, // exists only as a step lock (no model field: SLICE)
};

// Where the value lives in the model: one accessor pair for the scope's root (the others null). get returns the
// model's value (bool 0/1, an enum's number, an absent optional as 0); set takes the model's unit, rounds for integer
// fields and makes an optional absent for 0.
struct Binding
{
    double (*getProject)(const model::Project&) noexcept = nullptr;
    void (*setProject)(model::Project&, double) noexcept = nullptr;
    double (*getScene)(const model::Scene&) noexcept = nullptr;
    void (*setScene)(model::Scene&, double) noexcept = nullptr;
    double (*getTrack)(const model::Track&) noexcept = nullptr;
    void (*setTrack)(model::Track&, double) noexcept = nullptr;
    std::string_view fieldKey{}; // the bound member's param key in fields.def (checked)
    constexpr bool bound() const noexcept
    {
        return getProject != nullptr || getScene != nullptr || getTrack != nullptr;
    }
};

enum class ParamId : std::uint16_t;

struct ParamSpec
{
    ParamId id{};
    std::string_view key;        // stable: motion lanes, LFO destinations, MIDI learn and the ribbon store it
    std::string_view label;      // the knob caption, manual wording
    std::string_view shortLabel; // ≤ 8 characters
    std::string_view group;      // page / list grouping
    ParamType type = ParamType::Continuous;
    double minValue = 0.0, maxValue = 1.0, defaultValue = 0.0;
    double coarseStep = 1.0, fineStep = 1.0;        // per encoder detent, without / with SHIFT
    std::span<const std::string_view> enumLabels{}; // Enum/Bool: one per integer from minValue
    std::string_view unit{};
    std::optional<double> specialValue{}; // one value shown as a word (HOLD 128 = INF, VELOCITY 0 = OFF)
    std::string_view specialLabel{};
    std::uint16_t flags = 0;
    std::int16_t midiCc = -1; // the stock's fixed CC (manual MIDI implementation), −1 = none
    ParamScope scope = ParamScope::Track;
    std::optional<model::LockSlot> lockSlot{};
    double modelScale = 1.0; // model value = parameter value × modelScale
    Binding bind{};

    constexpr bool has(std::uint16_t flag) const noexcept { return (flags & flag) != 0; }
    constexpr bool integral() const noexcept { return type != ParamType::Continuous; }
    constexpr int enumCount() const noexcept { return static_cast<int>(maxValue - minValue) + 1; }
    double clamp(double v) const noexcept;                        // into the range; integral types rounded
    double step(double v, int detents, bool fine) const noexcept; // encoder detents, clamped
    double normalised(double v) const noexcept;                   // 0–1
    double fromNormalised(double n) const noexcept;
    // MIDI CC 0–127 ↔ the range. A bipolar range maps CC 64 to 0 (CC 0 = min, 127 = max).
    double fromMidi(int cc) const noexcept;
    int toMidi(double v) const noexcept;
    // Writes the value as the screen shows it ("C5", "ON", "+12", "0.25 STEP", "INF"), NUL-terminated and cut to
    // size; returns the length of the whole text (as snprintf).
    int format(double v, char* buffer, int size) const noexcept;
};
} // namespace params
