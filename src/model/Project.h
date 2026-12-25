// The document root (plan §4.1): the shape of the stock tree (ProjectData, SceneData×16, ArrangementData, RibbonData,
// MidiSettingData) plus what freesp16 adds (MIDI learn, the import origin, the sample pool). Plain values owned by the
// message thread, changed only through edit/ commands; the engine reads SceneImages built from it, never the model.
// A Project is ≈ 1.2 MB: allocate it on the heap (newProject()).
#pragma once

#include "base/Limits.h"
#include "model/Scene.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace model
{
struct ProjectSettings // ProjectData
{
    int masterVolume = 100, headphoneVolume = 100, sendTrackVolume = 100,
        monitorVolume = 100;                         // MONITOR LEVEL 100 (M p.33)
    int sendBReturnVolume = 100;                     // Send B return volume: 0–127 (default 100 = 0 dB)
    OutputAssign sendAOutput = OutputAssign::Master; // Send A bus output: Master / Out34 / Out56 / Out78
    OutputAssign sendBOutput = OutputAssign::Master; // Send B bus output: Master / Out34 / Out56 / Out78
    AfsSettings afs{};
    bool softLimiter = false;
    bool playArrangement = false;
    int swing = 0;        // the odd steps' delay in % of a step, 0–75 (as the stock screen shows it)
    double tempo = 120.0; // BPM
    QuantizeUnit patternQuantize = QuantizeUnit::Pattern;
    QuantizeUnit padQuantize = QuantizeUnit::Step; // record QUANTIZE 1/16*
    QuantizeUnit recQuantize = QuantizeUnit::Off;  // freesp16 REC QUANTIZE
    bool padStartsSequence = false;
    int currentScene = 0, currentPattern = 0;
    PatternScope patternScope = PatternScope::Global;
    Unknown unknown{};
    friend bool operator==(const ProjectSettings&, const ProjectSettings&) = default;
};

struct Section // one arranger row
{
    int scene = 0, pattern = 0;
    int repeats = 1;
    std::optional<double> bpm{};
    std::uint16_t rackMask = 0; // 0 = single-rack fallback (1u << scene); non-zero = bitmask of concurrent Racks
    Unknown unknown{};
    friend bool operator==(const Section&, const Section&) = default;
};

struct Arrangement
{
    std::vector<Section> sections{}; // ≤ base::kArrangerRows
    Unknown unknown{};
    friend bool operator==(const Arrangement&, const Arrangement&) = default;
};

struct RibbonItem
{
    std::string target{}; // parameter key ("" = none, or canonical CLAP/CC key)
    double top = 1.0, bottom = 0.0;
    std::uint8_t kind = 0;    // 0 = Catalogue, 1 = ClapTrack, 2 = ClapFx, 3 = MidiCc
    std::uint32_t clapId = 0; // CLAP parameter id
    std::uint16_t scope = 0;  // FX logical slot 0..173 (kind == 2)
    std::uint8_t ccNo = 0;    // MIDI CC 0..119 (kind == 3)
    std::uint8_t channel = 0; // 0 = track default, 1..16 explicit (kind == 3)
    std::uint8_t flags = 0;   // bit 0: modulatable, bit 1: stepped
    Unknown unknown{};
    friend bool operator==(const RibbonItem&, const RibbonItem&) = default;
};

inline constexpr int kRibbonUserSets = 2, kRibbonItems = 8; // USER1/USER2 × 8 targets

struct RibbonSettings // RibbonData
{
    std::array<std::array<RibbonItem, kRibbonItems>, kRibbonUserSets> user{};
    int pitchTopCents = 200, pitchBottomCents = -200; // TOUCH STRIP PITCH RANGE ±200 ct (M p.15; also PB receive)
    Unknown unknown{};
    friend bool operator==(const RibbonSettings&, const RibbonSettings&) = default;
};

inline constexpr std::array<int, base::kTracks> kDefaultChannels{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
inline constexpr std::array<std::uint8_t, base::kRacks> kDefaultRackChannels{1, 2,  3,  4,  5,  6,  7,  8,
                                                                             9, 10, 11, 12, 13, 14, 15, 16};

inline constexpr std::array<std::array<std::uint8_t, base::kTracks>, base::kRacks>
makeDefaultRackTrackChannels() noexcept
{
    std::array<std::array<std::uint8_t, base::kTracks>, base::kRacks> table{};
    for (std::size_t r = 0; r < base::kRacks; ++r)
        for (std::size_t t = 0; t < base::kTracks; ++t)
            table[r][t] = static_cast<std::uint8_t>(t + 1);
    return table;
}
inline constexpr auto kDefaultRackTrackChannels = makeDefaultRackTrackChannels();

struct MidiPortSettings // MidiSettingData Input / Output
{
    bool clock = true, startStop = true, noteCc = true, songPosition = true;
    // Legacy Rack 0 compatibility mirror (kept in sync from `rackTrackChannels[0]`; 0 = OFF, 1..16 = CH 1..16).
    std::array<int, base::kTracks> channels = kDefaultChannels;
    std::uint8_t mapMode = 0;                                                   // 0 = ByTrack (default), 1 = ByRack
    std::array<std::uint8_t, base::kRacks> rackChannels = kDefaultRackChannels; // 0 = OFF, 1..16 = CH 1..16
    // Sole runtime SSOT for per-rack per-track MIDI channels: 0 = OFF, 1..16 = CH 1..16.
    std::array<std::array<std::uint8_t, base::kTracks>, base::kRacks> rackTrackChannels = kDefaultRackTrackChannels;
    Unknown unknown{};
    friend bool operator==(const MidiPortSettings&, const MidiPortSettings&) = default;
};

// Single SSOT normalization helper for MidiPortSettings:
// `rackTrackChannels` is the sole runtime SSOT ([0, base::kMidiChannels]);
// `channels` is strictly a legacy Rack 0 compatibility mirror kept in sync from `rackTrackChannels[0]`.
inline void normalizeMidiPortSettings(MidiPortSettings& m) noexcept
{
    constexpr auto kMaxCh = static_cast<std::uint8_t>(base::kMidiChannels);
    for (std::size_t r = 0; r < base::kRacks; ++r)
        for (std::size_t t = 0; t < base::kTracks; ++t)
            m.rackTrackChannels[r][t] = std::clamp<std::uint8_t>(m.rackTrackChannels[r][t], 0u, kMaxCh);
    for (std::size_t t = 0; t < base::kTracks; ++t)
        m.channels[t] = static_cast<int>(m.rackTrackChannels[0][t]);
}

struct MidiSettings
{
    MidiPortSettings input{}, output{};
    Unknown unknown{};
    friend bool operator==(const MidiSettings&, const MidiSettings&) = default;
};

struct MidiLearn // one learnt control: a CC (or note) of a channel drives a parameter of a track
{
    int channel = 1;     // 1–16
    int controller = 0;  // CC number 0–127
    std::string param{}; // parameter key
    int track = -1;      // −1 = the selected track
    Unknown unknown{};
    friend bool operator==(const MidiLearn&, const MidiLearn&) = default;
};

struct SampleRef // a sample of the pool: tracks refer to it by id
{
    std::string id{};   // content hash
    std::string path{}; // "$Lib/…", "$Bundle/…", "$Ext:<name>/…" or absolute
    std::string name{};
    Unknown unknown{};
    friend bool operator==(const SampleRef&, const SampleRef&) = default;
};

// Where an imported project came from (a later importer can re-import an unedited one).
struct ProjectOrigin
{
    std::string format{};    // "" = made here; "sp16-prj" = a stock project / resume file
    std::string file{};      // the source's file name
    std::string contentId{}; // "sha256:<hex>" of the source's bytes
    int sourceVersion = 0, sourceMinorVersion = 0;
    int importer = 0; // the importer's version
    Unknown unknown{};
    friend bool operator==(const ProjectOrigin&, const ProjectOrigin&) = default;
    bool imported() const noexcept { return ! format.empty(); }
};

struct XyFxState
{
    int effect = 0;
    float x = 0.5f;
    float y = 0.5f;
    float mix = 1.0f;
    bool hold = false;
    bool latch = false;
    int output = 0;
    bool stripEnabled = false;
    bool active = false;
    bool bypassed = false;
    int xParam = -1, yParam = -1;    // the knobs the X / Y axes drive (-1 = the effect's own)
    float release = 0.0f;            // wet release, ms (0–4000)
    int option = 0, optionIndex = 0; // the option value and which option of the effect it is
    bool reverse = false;
    bool limiter = true;
    int tracks = -1;             // input mask (0 = bypass; -1 output, -2 group A, -3 group B)
    std::int8_t targetRack = -1; // -1 = MASTER, 0..15 = RACK 01..16
    Unknown unknown{};
    friend bool operator==(const XyFxState&, const XyFxState&) = default;
};

struct Project
{
    ProjectSettings settings{};
    ProjectOrigin origin{};
    std::array<Scene, base::kScenes> scenes;
    Arrangement arrangement{};
    RibbonSettings ribbon{};
    MidiSettings midi{};
    std::vector<MidiLearn> midiLearn{};
    std::vector<SampleRef> samples{};
    EffectSlot sendFx{};
    EffectSlot masterFx{};
    std::array<EffectSlot, base::kExtraSendSlots> extraSendFx{};
    std::array<EffectSlot, base::kExtraMasterSlots> extraMasterFx{};
    ProjectRouting routing{};
    EffectSlot sendBFx{};
    std::array<EffectSlot, base::kExtraSendSlots> extraSendBFx{};
    XyFxState xyFx{};
    Unknown unknown{};
    friend bool operator==(const Project&, const Project&) = default;

    const SampleRef* sample(std::string_view id) const noexcept;
    int effectivePattern(int scene, int track) const noexcept;

    static constexpr int sendChainCount() noexcept { return base::kSendChainMax; }
    EffectSlot& sendChainSlot(int i) noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kSendChainMax ? base::kSendChainMax - 1 : i);
        return idx == 0 ? sendFx : extraSendFx[static_cast<std::size_t>(idx - 1)];
    }
    const EffectSlot& sendChainSlot(int i) const noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kSendChainMax ? base::kSendChainMax - 1 : i);
        return idx == 0 ? sendFx : extraSendFx[static_cast<std::size_t>(idx - 1)];
    }

    static constexpr int sendBChainCount() noexcept { return base::kSendChainMax; }
    EffectSlot& sendBChainSlot(int i) noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kSendChainMax ? base::kSendChainMax - 1 : i);
        return idx == 0 ? sendBFx : extraSendBFx[static_cast<std::size_t>(idx - 1)];
    }
    const EffectSlot& sendBChainSlot(int i) const noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kSendChainMax ? base::kSendChainMax - 1 : i);
        return idx == 0 ? sendBFx : extraSendBFx[static_cast<std::size_t>(idx - 1)];
    }

    static constexpr int masterChainCount() noexcept { return base::kMasterChainMax; }
    EffectSlot& masterChainSlot(int i) noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kMasterChainMax ? base::kMasterChainMax - 1 : i);
        return idx == 0 ? masterFx : extraMasterFx[static_cast<std::size_t>(idx - 1)];
    }
    const EffectSlot& masterChainSlot(int i) const noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kMasterChainMax ? base::kMasterChainMax - 1 : i);
        return idx == 0 ? masterFx : extraMasterFx[static_cast<std::size_t>(idx - 1)];
    }

    Rack& rack(int r) noexcept
    {
        const int idx = r < 0 ? 0 : (r >= base::kRacks ? base::kRacks - 1 : r);
        return scenes[static_cast<std::size_t>(idx)];
    }
    const Rack& rack(int r) const noexcept
    {
        const int idx = r < 0 ? 0 : (r >= base::kRacks ? base::kRacks - 1 : r);
        return scenes[static_cast<std::size_t>(idx)];
    }

    RackBus& rackBus(int r) noexcept { return rack(r).bus; }
    const RackBus& rackBus(int r) const noexcept { return rack(r).bus; }
};

// A new project as the manual describes it: the header defaults plus the per-index ones (track n and scene n take
// palette colour n).
std::unique_ptr<Project> newProject();
} // namespace model
