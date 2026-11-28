// Immutable Track Machine #0 model: 64-cell (16 pads x 4 banks) nested drum/kit rack with pure DSP-budget validation.
// Heavy machines (#3 WarpedStem, #4 LiveLooper, #5-poly InProcessSynth) are deterministically rejected inside sub-cells
// with CellValidationError::ExceedsDspBudget. Pure C++20, no JUCE.
#pragma once

#include "core/model/Extras.h"
#include "core/model/enums/Enums.h"
#include "core/util/Result.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace core::model
{
inline constexpr int kRackBanks = 4;
inline constexpr int kRackPadsPerBank = 16;
inline constexpr int kRackCells = kRackBanks * kRackPadsPerBank; // 64
inline constexpr int kMinCellStepCount = 1;
inline constexpr int kMaxCellStepCount = 128;

enum class CellMachineKind : std::uint8_t
{
    CellSampler = 0,
    CellDrumSynth = 1,
    CellMidiLane = 2
};

enum class OutputPair : std::uint8_t
{
    RackSubMix = 0,
    Main12 = 1,
    Out34 = 2,
    Out56 = 3,
    Out78 = 4,
    ProphetDsf = 5,
    PflCue = 6
};

enum class CellValidationError : std::uint8_t
{
    None = 0,
    ExceedsDspBudget = 1,
    InvalidCellIndex = 2,
    InvalidStepCount = 3,
    InvalidMidiChannel = 4,
    InvalidMidiNote = 5,
    InvalidOutputPair = 6,
    InvalidGain = 7,
    InvalidPan = 8
};

constexpr bool isAllowedCellMachineKind(CellMachineKind kind) noexcept
{
    return kind == CellMachineKind::CellSampler || kind == CellMachineKind::CellDrumSynth ||
           kind == CellMachineKind::CellMidiLane;
}

constexpr bool isValidOutputPair(OutputPair pair) noexcept
{
    return static_cast<std::uint8_t>(pair) <= static_cast<std::uint8_t>(OutputPair::PflCue);
}

// Pure validation rejecting heavy top-level machines (#0 nested recursion, #3 WarpedStem, #4 LiveLooper, #5-poly)
// from being hosted inside a NestedRack sub-cell.
constexpr CellValidationError validateCellTrackMachine(TrackMode mode, bool polyphonic = false) noexcept
{
    switch (mode)
    {
    case TrackMode::Sample:
    case TrackMode::Midi:
    case TrackMode::Instrument:
        return CellValidationError::None;
    case TrackMode::InProcessSynth:
    case TrackMode::Plugin:
        return polyphonic ? CellValidationError::ExceedsDspBudget : CellValidationError::None;
    case TrackMode::NestedRack:
    case TrackMode::Thru:
    case TrackMode::WarpedStem:
    case TrackMode::LiveLooper:
        return CellValidationError::ExceedsDspBudget;
    }
    return CellValidationError::ExceedsDspBudget;
}

constexpr CellValidationError validateRawCellMachine(int rawKind, bool polyphonic = false) noexcept
{
    if (polyphonic)
        return CellValidationError::ExceedsDspBudget;
    return rawKind >= 0 && rawKind <= static_cast<int>(CellMachineKind::CellMidiLane)
               ? CellValidationError::None
               : CellValidationError::ExceedsDspBudget;
}

struct RackCell
{
    CellMachineKind machineKind = CellMachineKind::CellSampler;
    int perCellStepCount = 16; // 1..128
    OutputPair outputOverride = OutputPair::RackSubMix;
    std::uint8_t cellMidiChannel = 1; // 1..16 (0 = inherit/off)
    std::uint8_t cellMidiNote = 60;   // 0..127
    std::string sampleId{};           // SamplePool id for CellSampler
    std::string name{};
    int volume = 100; // 0..127
    int pan = 0;      // -64..+64
    bool mute = false;
    bool solo = false;
    Extras extras{};
    friend bool operator==(const RackCell&, const RackCell&) = default;
};

constexpr CellValidationError validateRackCell(const RackCell& c) noexcept
{
    if (! isAllowedCellMachineKind(c.machineKind))
        return CellValidationError::ExceedsDspBudget;
    if (c.perCellStepCount < kMinCellStepCount || c.perCellStepCount > kMaxCellStepCount)
        return CellValidationError::InvalidStepCount;
    if (! isValidOutputPair(c.outputOverride))
        return CellValidationError::InvalidOutputPair;
    if (c.cellMidiChannel > 16)
        return CellValidationError::InvalidMidiChannel;
    if (c.cellMidiNote > 127)
        return CellValidationError::InvalidMidiNote;
    if (c.volume < 0 || c.volume > 127)
        return CellValidationError::InvalidGain;
    if (c.pan < -64 || c.pan > 64)
        return CellValidationError::InvalidPan;
    return CellValidationError::None;
}

constexpr std::string_view cellValidationMessage(CellValidationError err) noexcept
{
    switch (err)
    {
    case CellValidationError::None:
        return "OK";
    case CellValidationError::ExceedsDspBudget:
        return "ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET: heavy machine disallowed inside NestedRack cell";
    case CellValidationError::InvalidCellIndex:
        return "cell index out of 0..63";
    case CellValidationError::InvalidStepCount:
        return "perCellStepCount must be in 1..128";
    case CellValidationError::InvalidMidiChannel:
        return "cellMidiChannel must be in 0..16";
    case CellValidationError::InvalidMidiNote:
        return "cellMidiNote must be in 0..127";
    case CellValidationError::InvalidOutputPair:
        return "invalid OutputPair";
    case CellValidationError::InvalidGain:
        return "cell volume must be in 0..127";
    case CellValidationError::InvalidPan:
        return "cell pan must be in -64..64";
    }
    return "unknown cell error";
}

constexpr std::string_view cellMachineKindName(CellMachineKind k) noexcept
{
    switch (k)
    {
    case CellMachineKind::CellSampler:
        return "CellSampler";
    case CellMachineKind::CellDrumSynth:
        return "CellDrumSynth";
    case CellMachineKind::CellMidiLane:
        return "CellMidiLane";
    }
    return "CellSampler";
}

constexpr std::optional<CellMachineKind> cellMachineKindFromName(std::string_view s) noexcept
{
    if (s == "CellSampler")
        return CellMachineKind::CellSampler;
    if (s == "CellDrumSynth")
        return CellMachineKind::CellDrumSynth;
    if (s == "CellMidiLane")
        return CellMachineKind::CellMidiLane;
    return std::nullopt;
}

constexpr std::string_view outputPairName(OutputPair p) noexcept
{
    switch (p)
    {
    case OutputPair::RackSubMix:
        return "RackSubMix";
    case OutputPair::Main12:
        return "Main12";
    case OutputPair::Out34:
        return "Out34";
    case OutputPair::Out56:
        return "Out56";
    case OutputPair::Out78:
        return "Out78";
    case OutputPair::ProphetDsf:
        return "ProphetDsf";
    case OutputPair::PflCue:
        return "PflCue";
    }
    return "RackSubMix";
}

constexpr std::optional<OutputPair> outputPairFromName(std::string_view s) noexcept
{
    if (s == "RackSubMix")
        return OutputPair::RackSubMix;
    if (s == "Main12")
        return OutputPair::Main12;
    if (s == "Out34")
        return OutputPair::Out34;
    if (s == "Out56")
        return OutputPair::Out56;
    if (s == "Out78")
        return OutputPair::Out78;
    if (s == "ProphetDsf")
        return OutputPair::ProphetDsf;
    if (s == "PflCue")
        return OutputPair::PflCue;
    return std::nullopt;
}

class NestedRack
{
public:
    NestedRack() = default;
    explicit NestedRack(std::array<RackCell, kRackCells> cells) : cells_(std::move(cells)) {}

    const std::array<RackCell, kRackCells>& cells() const noexcept { return cells_; }

    const RackCell& cell(int index) const noexcept
    {
        return cells_[static_cast<std::size_t>(index & (kRackCells - 1))];
    }

    const RackCell& cell(int bank, int pad) const noexcept
    {
        return cells_[static_cast<std::size_t>((bank & (kRackBanks - 1)) * kRackPadsPerBank +
                                               (pad & (kRackPadsPerBank - 1)))];
    }

    Result<NestedRack> withCell(int index, RackCell next) const
    {
        if (index < 0 || index >= kRackCells)
            return Result<NestedRack>::failure(
                std::string(cellValidationMessage(CellValidationError::InvalidCellIndex)));
        if (const auto err = validateRackCell(next); err != CellValidationError::None)
            return Result<NestedRack>::failure(std::string(cellValidationMessage(err)));
        NestedRack copy(*this);
        copy.cells_[static_cast<std::size_t>(index)] = std::move(next);
        return copy;
    }

    Result<NestedRack> withCell(int bank, int pad, RackCell next) const
    {
        if (bank < 0 || bank >= kRackBanks || pad < 0 || pad >= kRackPadsPerBank)
            return Result<NestedRack>::failure(
                std::string(cellValidationMessage(CellValidationError::InvalidCellIndex)));
        return withCell(bank * kRackPadsPerBank + pad, std::move(next));
    }

    CellValidationError validate() const noexcept
    {
        for (const auto& c : cells_)
            if (const auto err = validateRackCell(c); err != CellValidationError::None)
                return err;
        return CellValidationError::None;
    }

    bool isDefault() const noexcept
    {
        static const RackCell kDefaultCell{};
        if (! extras.empty())
            return false;
        for (const auto& c : cells_)
            if (! (c == kDefaultCell))
                return false;
        return true;
    }

    Extras extras{};
    friend bool operator==(const NestedRack&, const NestedRack&) = default;

private:
    std::array<RackCell, kRackCells> cells_{};
};

// Value-semantic immutable handle so Track keeps a compact footprint (< 4 MiB Project budget).
class NestedRackPtr
{
public:
    NestedRackPtr() = default;
    explicit NestedRackPtr(std::shared_ptr<const NestedRack> ptr) noexcept : ptr_(std::move(ptr)) {}
    explicit NestedRackPtr(NestedRack rack) : ptr_(std::make_shared<const NestedRack>(std::move(rack))) {}

    bool empty() const noexcept { return ! ptr_ || ptr_->isDefault(); }
    bool hasValue() const noexcept { return static_cast<bool>(ptr_); }
    const NestedRack* get() const noexcept { return ptr_.get(); }
    const std::shared_ptr<const NestedRack>& shared() const noexcept { return ptr_; }
    void reset() noexcept { ptr_.reset(); }

    friend bool operator==(const NestedRackPtr& a, const NestedRackPtr& b) noexcept
    {
        if (a.ptr_ == b.ptr_)
            return true;
        if (a.empty() && b.empty())
            return true;
        if (! a.ptr_ || ! b.ptr_)
            return false;
        return *a.ptr_ == *b.ptr_;
    }

private:
    std::shared_ptr<const NestedRack> ptr_{};
};
} // namespace core::model
