// StockIR (plan §11.4 pass 1): a typed mirror of the stock project tree (Appendix B), every property a Prop<> that is
// absent unless the file had it with a usable var type. Filled from the decoded ValueTree by the PropDesc tables below
// (StockIR.cpp) — the tables are the one place that knows the stock spellings — and turned into the model by the
// semantic rules of the importer (pass 2), which own every conversion, range and enum decision.
//
// Spellings: the first name of a row is the one real 1.6x files use ("observed"), the alias the research page's or an
// older one ("documented"). Evidence per row: Observed (seen in real files), Documented (the research page names it),
// Assumed (named by the spec's data model or guessed; to confirm with a controlled export, plan §17).
//
// Node placement: a numbered node (SceneData3, TrackData15, PatternData2, InsertFx1, TrackRoutingData7, Item5) goes by
// its suffix, else by its position among its siblings (reported). Duplicates, out-of-range indices and node types no
// table knows are reported; their content stays in source/original.prj.
#pragma once

#include "base/Limits.h"
#include "services/interop/sp16/PropDesc.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <array>
#include <optional>
#include <vector>

namespace services::interop::sp16::ir
{
using I = Prop<std::int64_t>;
using B = Prop<bool>;
using D = Prop<double>;
using S = Prop<std::string>;
using V = Prop<Var>;

struct ProjectProps
{
    I masterVolume, headphoneVolume, sendTrackVolume, monitorVolume;
    B afsEnabled;
    S afsRouteMode, afsSendMode;
    I afsSendTrack;
    B softLimiter, playArrangement;
    D swingRate, bpm;
    V patternQuantize, padQuantize; // packed int (observed) or string (documented)
    B padSequenceStart;
    I sceneIndex, patternIndex;
    S projectFilePath;
    I versionNo, minorVersionNo;
    friend bool operator== (const ProjectProps&, const ProjectProps&) = default;
};

struct SceneProps
{
    I colour;
    S name;
    D bpm;
    friend bool operator== (const SceneProps&, const SceneProps&) = default;
};

struct TrackProps
{
    S trackMode, triggerMode;
    I chokeGroup, volume, pan;
    B solo, mute;
    I colour;
    S instrument;
    S assignableOutCh; // 1.60 may keep the output here too (Appendix B)
    friend bool operator== (const TrackProps&, const TrackProps&) = default;
};

struct Playback
{
    I start, loopStart, length;
    B loop, reverse;
    I pitchCent;
    S stretchMode, url;
    B bypass;
    friend bool operator== (const Playback&, const Playback&) = default;
};

struct AmpEnv
{
    D attack, hold, release; // k/127
    I volume;
    B sync, velocitySensitive, retrigger;
    S attackCurve, releaseCurve;
    B bypass;
    friend bool operator== (const AmpEnv&, const AmpEnv&) = default;
};

struct Sequencer
{
    I retriggerCount;
    V retriggerSpeed; // packed (hi, lo) step fraction (observed) or an index (documented)
    I offset;
    V stepShiftArea; // int (−1 = none) or a name
    I transpose;
    friend bool operator== (const Sequencer&, const Sequencer&) = default;
};

struct Slice
{
    V grids;
    I gridCount, windowOffset;
    friend bool operator== (const Slice&, const Slice&) = default;
};

struct Scale
{
    V type; // a name (observed) or an index
    I keyShift, windowOffset;
    friend bool operator== (const Scale&, const Scale&) = default;
};

struct MidiScale
{
    V type;
    I position, rootNote;
    friend bool operator== (const MidiScale&, const MidiScale&) = default;
};

struct Effect
{
    S type;
    V params; // 6 × [name, value 0–1]
    B sync, lookAhead, bypass;
    S option1, option2; // bType1 / bType2 (observed strings)
    I type1, type2;     // documented ints
    friend bool operator== (const Effect&, const Effect&) = default;
};

struct Send
{
    I channel, amount;
    friend bool operator== (const Send&, const Send&) = default;
};

struct Lfo
{
    D speed;
    I depth, phaseOffset, destination;
    S shape, triggerMode, triggerOn;
    B sync;
    I randomStart;
    B bypass;
    friend bool operator== (const Lfo&, const Lfo&) = default;
};

struct MidiNote
{
    I note1, note2, note3, note4, velocity;
    V length; // int quarter steps (observed) or double steps (documented)
    B bypass;
    friend bool operator== (const MidiNote&, const MidiNote&) = default;
};

// MidiCc1Data (PB, AT, P3–6) and MidiCc2Data (P1–6) share this shape; each has its own table.
struct MidiCc
{
    B bypass;
    I pitchBend;
    B pitchBendActive;
    I aftertouch;
    B aftertouchActive;
    std::array<I, base::kKnobs> number, value; // P1–P6 (CC1 uses P3–P6)
    std::array<B, base::kKnobs> active;
    friend bool operator== (const MidiCc&, const MidiCc&) = default;
};

struct MidiOther
{
    I bankMsb, bankLsb, program;
    friend bool operator== (const MidiOther&, const MidiOther&) = default;
};

struct MidiMode
{
    I mode; // −1 none, 0 MIDI, 1 AS-1
    friend bool operator== (const MidiMode&, const MidiMode&) = default;
};

struct Track
{
    TrackProps props;
    std::optional<Playback> playback;
    std::optional<AmpEnv> ampEnv;
    std::optional<Sequencer> seq;
    std::optional<Slice> slice;
    std::optional<Scale> scale;
    std::optional<MidiScale> midiScale;
    std::array<std::optional<Effect>, base::kInsertsPerTrack> insertFx;
    std::optional<Send> send;
    std::optional<Lfo> lfo;
    std::optional<MidiNote> midiNote;
    std::optional<MidiCc> cc1, cc2;
    std::optional<MidiOther> midiOther;
    std::optional<MidiMode> midiMode;
    friend bool operator== (const Track&, const Track&) = default;
};

struct Pattern
{
    I length;
    V mutes, solos; // 16 × bool
    V steps;        // zlib blob
    friend bool operator== (const Pattern&, const Pattern&) = default;
};

struct Routing
{
    S assignMode;
    V headphone; // a name (observed) or an int
    S fxMode;
    B afsEnabled;
    S afsRouteMode, afsSendMode;
    I afsSendTrack;
    std::array<S, base::kTracks> output; // TrackRoutingData<t>.assignableOutCh (or the documented outputAssign)
    friend bool operator== (const Routing&, const Routing&) = default;
};

struct Scene
{
    SceneProps props;
    std::array<std::optional<Track>, base::kTracks> tracks;
    std::array<std::optional<Pattern>, base::kPatterns> patterns;
    std::optional<Effect> sendFx, masterFx;
    std::optional<Routing> routing;
    friend bool operator== (const Scene&, const Scene&) = default;
};

struct Arrangement
{
    I length;
    V sections;
    friend bool operator== (const Arrangement&, const Arrangement&) = default;
};

struct RibbonItem
{
    V target; // int (255 = none, observed) or a name
    D top, bottom;
    friend bool operator== (const RibbonItem&, const RibbonItem&) = default;
};

constexpr int kRibbonSets = 2, kRibbonItems = 8;
struct Ribbon
{
    std::array<std::array<std::optional<RibbonItem>, kRibbonItems>, kRibbonSets> user;
    I pitchTop, pitchBottom; // cents
    friend bool operator== (const Ribbon&, const Ribbon&) = default;
};

struct MidiPort
{
    B clock, startStop, noteCc, songPosition;
    V channels; // 16 × int, 0-based
    friend bool operator== (const MidiPort&, const MidiPort&) = default;
};

struct Project
{
    ProjectProps props;
    std::array<std::optional<Scene>, base::kScenes> scenes;
    std::optional<Arrangement> arrangement;
    std::optional<Ribbon> ribbon;
    std::optional<MidiPort> midiIn, midiOut;
    friend bool operator== (const Project&, const Project&) = default;
};

// Per-table hit counts of one read (the descriptor coverage test).
struct TableCoverage
{
    std::string_view table;
    std::vector<int> hits;
    std::vector<std::string_view> rows;
};

// The number of property tables (StockIR.cpp): the coverage test checks the fixtures reach every one.
inline constexpr std::size_t kTableCount = 24;

// The exporter's two steps (tables in reverse).
//
// restoreUnchanged: `out` (the model being exported, in IR) and `reference` (the original's own import, in IR) agree
// on a property or a whole node → `out` takes the original's value there (absent included): what was not edited
// leaves the file as it came, even where the import clamped, guessed or could not use it.
void restoreUnchanged(Project& out, const Project& reference, const Project& original);
// write: every property the IR has goes into `root` — over the property of that name (or alias) where the node has
// one, in the var type it has there; else appended under the observed name. Missing nodes are created (in the stock
// order); nothing is removed, so properties and nodes no table knows stay as they were.
void write(const Project& ir, Node& root);

// Pass 1: the tree → IR. Fails only when the root is not ProjectData. `coverage` (optional) receives one entry per
// table, accumulated over every node read.
Result<void> readInto(const Node& root, Project& out, MigrationReport& report,
                      std::vector<TableCoverage>* coverage = nullptr);
Result<Project> read(const Node& root, MigrationReport& report, std::vector<TableCoverage>* coverage = nullptr);
} // namespace services::interop::sp16::ir
