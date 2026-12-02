// The stock project importer (plan §11.4): container → tree → StockIR (pass 1) → model through semantic rules
// (pass 2: track types first, then patterns with the lock rules of each track's kind) → samples (pass 3, through the
// caller's resolver). Every value that does not map one to one is in the MigrationReport; nothing is clamped,
// approximated or dropped silently. Pure (no file access). Worker threads only.
//
// Fixes v1's I1 (MIDI/AS-1 locks decoded with the sample table), I3 (velocity forced to 127), I4 (AS-1 imported as
// MIDI + DRUM MAP), I5 (bank/program 0 = off), I6 (ranges; one bad channel resetting all 16), I7 (older StepData).
#pragma once

#include "model/Project.h"
#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/StockIR.h"

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace services::interop::sp16
{
// The importer's version, kept in ProjectOrigin.importer: a project imported by an older version and not edited since
// is re-imported from source/original.prj (v1's importers were 1 and 2).
inline constexpr int kImporterVersion = 3;

// One stock sample URL ("$Int0/%Smp/Kicks/k1.wav") → the pool entry, or nullopt when the file cannot be found (the
// track keeps a reference marked missing: id "sp16:<url>"). Called once per distinct URL; what it guessed (a path
// alias, a file found by name) goes in the report. StockDisk::resolver() is the one for a stock disk.
using SampleResolver = std::function<std::optional<model::SampleRef>(const std::string& url, MigrationReport& report)>;

struct ImportOptions
{
    SampleResolver samples; // null: every sample missing
};

struct Imported
{
    std::unique_ptr<model::Project> project;
    MigrationReport report;
};

// The tree of a stock project (ProjectData root).
Result<Imported> importTree(const Node& root, const ImportOptions& options = {});
// A .prj / data.rsm file's bytes ("vltrgzip" container).
Result<Imported> importPrj(std::span<const std::byte> bytes, const ImportOptions& options = {});

// How one stock lock word slot is read on one kind of track (exposed for the coverage and contract tests).
enum class LockCodec : std::uint8_t
{
    Raw,            // value22 as is
    Cents,          // value22 cents → semitones
    Frames,         // value22 + highSlot's value22 × 1,411,200
    Norm127,        // value22 / 2^21−1 = k/127 → index 0–127 (ATTACK, LFO SPEED; FW fn_00351964)
    EnvHoldRelease, // as Norm127, ≥ 1 → 128 (INF)
    Fx,             // value22 / 2^21−1, 0–1
    QuarterSteps,   // value22 / 4 steps (MIDI LENGTH, as MidiNoteData.length)
    Offset,         // value22 1/48 steps (FW fn_0019401c) → 1/24 steps, toward 0
    RetrigSpeed,    // the stock's index 0–8 of 1/16 … 1 step (FW fn_0034fcc0) → seq.retriggerSpeed's 1/8 … 1 step
};

// RETRIGGER SPEED: the stock's step fractions 1/16, 1/12, 1/8, 1/6, 1/4, 1/3, 1/2, 2/3, 1 → seq.retriggerSpeed (1/8, 1/6,
// 1/4, 1/3, 1/2, 1; the nearest for the three it lacks) and back.
inline constexpr int kRetrigFromStock[] = {0, 0, 0, 1, 2, 3, 4, 4, 5};
inline constexpr int kRetrigToStock[] = {2, 3, 4, 5, 6, 8};

struct LockRule
{
    int slot;              // the word's position 0–34 in the record
    model::LockSlot target;
    LockCodec codec;
    int highSlot;          // Frames: the slot of the high part, else −1
    Evidence evidence;     // how the slot's meaning is known
    std::string_view what; // for the report
};

std::span<const LockRule> sampleLockRules() noexcept; // SAMPLE and THRU tracks
std::span<const LockRule> midiLockRules() noexcept;   // MIDI and AS-1 tracks

// The stock LFO destination id → the parameter key: a track parameter (names::kLfoDests), or 100–155 FX1 / 200–255
// FX2 → "fx<slot>.p<k>" and the effect the knob belongs to (Off for a track parameter).
struct LfoTarget
{
    std::string key;
    model::EffectType effect = model::EffectType::Off;
};
std::optional<LfoTarget> lfoTarget(std::int64_t id);
} // namespace services::interop::sp16
