#include "services/interop/sp16/StockIR.h"

#include "base/Compiler.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>

namespace services::interop::sp16::ir
{
namespace
{
constexpr auto Ob = Evidence::Observed, Doc = Evidence::Documented, As = Evidence::Assumed;

// clang-format off
constexpr PropDesc<ProjectProps> kProject[] = {
    row("masterVolume", "", Doc, &ProjectProps::masterVolume),
    row("headphoneVolume", "", Doc, &ProjectProps::headphoneVolume),
    row("sendTrackVolume", "", Doc, &ProjectProps::sendTrackVolume),
    row("monitorVolume", "", Doc, &ProjectProps::monitorVolume),
    row("bDaveSmithFilter", "", Doc, &ProjectProps::afsEnabled),
    row("daveSmithRouteMode", "", Ob, &ProjectProps::afsRouteMode),
    row("daveSmithSendMode", "", Ob, &ProjectProps::afsSendMode),
    row("daveSmithSendTrack", "", As, &ProjectProps::afsSendTrack),
    row("bSoftLimitter", "", As, &ProjectProps::softLimiter), // sic
    row("bPlayArrangement", "", As, &ProjectProps::playArrangement),
    row("swingRate", "", Doc, &ProjectProps::swingRate),
    row("projectBpm", "", Doc, &ProjectProps::bpm),
    any("patternQuantizeUnit", "", Ob, &ProjectProps::patternQuantize),
    any("padQuantizeUnit", "", Ob, &ProjectProps::padQuantize),
    row("padSequenceStart", "", As, &ProjectProps::padSequenceStart),
    row("sceneIndex", "", Doc, &ProjectProps::sceneIndex),
    row("patternIndex", "", Doc, &ProjectProps::patternIndex),
    row("projectFilePath", "", Doc, &ProjectProps::projectFilePath),
    row("versionNo", "", Ob, &ProjectProps::versionNo),
    row("minorVersionNo", "", Ob, &ProjectProps::minorVersionNo),
};
constexpr PropDesc<SceneProps> kScene[] = {
    row("colourIndex", "", Ob, &SceneProps::colour),
    row("name", "", Doc, &SceneProps::name),
    row("bpm", "", Doc, &SceneProps::bpm),
};
constexpr PropDesc<TrackProps> kTrack[] = {
    row("trackMode", "", Ob, &TrackProps::trackMode),
    row("triggerMode", "", Ob, &TrackProps::triggerMode),
    row("chokeGroup", "", Ob, &TrackProps::chokeGroup),
    row("volume", "", Doc, &TrackProps::volume),
    row("pan", "", Doc, &TrackProps::pan),
    row("soloSetting", "", Doc, &TrackProps::solo),
    row("muteSetting", "", Doc, &TrackProps::mute),
    row("colourIndex", "", Doc, &TrackProps::colour),
    row("instrument", "", Doc, &TrackProps::instrument),
    row("assignableOutCh", "", As, &TrackProps::assignableOutCh),
};
constexpr PropDesc<Playback> kPlayback[] = {
    row("startSample", "", Doc, &Playback::start),
    row("loopStartSample", "", Doc, &Playback::loopStart),
    row("lengthSample", "", Doc, &Playback::length),
    row("bLoop", "", Doc, &Playback::loop),
    row("bReverse", "", Doc, &Playback::reverse),
    row("pitchCent", "", Doc, &Playback::pitchCent),
    row("stretchMode", "", Ob, &Playback::stretchMode),
    row("audioSourceUrl", "", Ob, &Playback::url),
    row("bBypass", "", Doc, &Playback::bypass),
};
constexpr PropDesc<AmpEnv> kAmpEnv[] = {
    row("attackNorm", "attack", Ob, &AmpEnv::attack),
    row("holdNorm", "hold", Ob, &AmpEnv::hold),
    row("releaseNorm", "release", Ob, &AmpEnv::release),
    row("volumeIndex", "", Ob, &AmpEnv::volume),
    row("bSync", "sync", Ob, &AmpEnv::sync),
    row("bVelocityEffective", "velocitySensitive", Ob, &AmpEnv::velocitySensitive),
    row("bRetriggerMode", "retrigger", Ob, &AmpEnv::retrigger),
    row("attackCurveType", "attackCurve", Ob, &AmpEnv::attackCurve),
    row("releaseCurveType", "releaseCurve", Ob, &AmpEnv::releaseCurve),
    row("bBypass", "bypass", Ob, &AmpEnv::bypass),
};
constexpr PropDesc<Sequencer> kSequencer[] = {
    row("retriggerCount", "", As, &Sequencer::retriggerCount),
    any("retriggerSpeed", "", Ob, &Sequencer::retriggerSpeed),
    row("offset", "", As, &Sequencer::offset),
    any("stepShiftArea", "", Ob, &Sequencer::stepShiftArea),
    row("transpose", "", As, &Sequencer::transpose),
};
constexpr PropDesc<Slice> kSlice[] = {
    array("grids", "", Doc, &Slice::grids),
    row("nGrids", "", Doc, &Slice::gridCount),
    row("windowOffset", "", Doc, &Slice::windowOffset),
};
constexpr PropDesc<Scale> kScale[] = {
    any("scaleType", "", Ob, &Scale::type),
    row("keyShift", "", As, &Scale::keyShift),
    row("windowOffset", "", As, &Scale::windowOffset),
};
constexpr PropDesc<MidiScale> kMidiScale[] = {
    any("scaleTypeMidi", "", Ob, &MidiScale::type),
    row("scalePosition", "", Ob, &MidiScale::position),
    row("rootNote", "", Ob, &MidiScale::rootNote),
};
constexpr PropDesc<Effect> kEffect[] = {
    row("effectType", "", Ob, &Effect::type),
    array("params", "", Ob, &Effect::params),
    row("bSync", "sync", Ob, &Effect::sync),
    row("bLookAhead", "lookAhead", As, &Effect::lookAhead),
    row("bBypass", "bypass", Ob, &Effect::bypass),
    row("bType1", "", Ob, &Effect::option1),
    row("bType2", "", Ob, &Effect::option2),
    row("type1", "", As, &Effect::type1),
    row("type2", "", As, &Effect::type2),
};
constexpr PropDesc<Send> kSend[] = {
    row("sendChannel", "", Doc, &Send::channel),
    row("sendAmount", "", Doc, &Send::amount),
};
constexpr PropDesc<Lfo> kLfo[] = {
    row("speed", "", Ob, &Lfo::speed),
    row("depth", "", Doc, &Lfo::depth),
    row("phaseOffset", "", Doc, &Lfo::phaseOffset),
    row("destination", "", Doc, &Lfo::destination),
    row("type", "", Ob, &Lfo::shape),
    row("triggerMode", "", Ob, &Lfo::triggerMode),
    row("triggerOn", "", Ob, &Lfo::triggerOn),
    row("sync", "", Doc, &Lfo::sync),
    row("randStartNum", "", Doc, &Lfo::randomStart),
    row("bypass", "", Doc, &Lfo::bypass),
};
constexpr PropDesc<MidiNote> kMidiNote[] = {
    row("note1", "", Ob, &MidiNote::note1),
    row("note2", "", Ob, &MidiNote::note2),
    row("note3", "", Ob, &MidiNote::note3),
    row("note4", "", Ob, &MidiNote::note4),
    row("velocity", "", Ob, &MidiNote::velocity),
    any("length", "", Ob, &MidiNote::length),
    row("MidiBypassFlg", "", As, &MidiNote::bypass),
};
// clang-format on
} // namespace
} // namespace services::interop::sp16::ir

namespace services::interop::sp16::ir
{
namespace
{
// Array elements cannot be pointed to by a member pointer: the CC rows read into flat members, copied into MidiCc's
// arrays after.
struct CcFlat
{
    B bypass;
    I pitchBend;
    B pitchBendActive;
    I aftertouch;
    B aftertouchActive;
    I n1, v1, n2, v2, n3, v3, n4, v4, n5, v5, n6, v6;
    B a1, a2, a3, a4, a5, a6;
};
// clang-format off
#define APP_CC(k) row("param" #k "CcNo", "", Ob, &CcFlat::n##k), row("param" #k "Value", "", Ob, &CcFlat::v##k), \
                  row("param" #k "Active", "", Ob, &CcFlat::a##k)
constexpr PropDesc<CcFlat> kCc1[] = {
    row("MidiBypassFlg", "", Ob, &CcFlat::bypass),
    row("pitchBendValue", "", Ob, &CcFlat::pitchBend),
    row("pitchBendActive", "", Ob, &CcFlat::pitchBendActive),
    row("afterTouchValue", "", Ob, &CcFlat::aftertouch),
    row("afterTouchActive", "", Ob, &CcFlat::aftertouchActive),
    APP_CC(3), APP_CC(4), APP_CC(5), APP_CC(6),
};
constexpr PropDesc<CcFlat> kCc2[] = {
    row("MidiBypassFlg", "", Ob, &CcFlat::bypass),
    APP_CC(1), APP_CC(2), APP_CC(3), APP_CC(4), APP_CC(5), APP_CC(6),
};
#undef APP_CC
constexpr PropDesc<MidiOther> kMidiOther[] = {
    row("bankselmsb", "bankMsb", Ob, &MidiOther::bankMsb),
    row("banksellsb", "bankLsb", Ob, &MidiOther::bankLsb),
    row("programchange", "program", Ob, &MidiOther::program),
};
constexpr PropDesc<MidiMode> kMidiMode[] = {
    row("midimode", "", Ob, &MidiMode::mode),
};
constexpr PropDesc<Pattern> kPattern[] = {
    row("Length", "", Doc, &Pattern::length),
    array("TrackMutes", "", Doc, &Pattern::mutes),
    array("TrackSolos", "", Doc, &Pattern::solos),
    blob("Steps", "", Doc, &Pattern::steps),
};
constexpr PropDesc<Routing> kRouting[] = {
    row("assignMode", "", Ob, &Routing::assignMode),
    any("headphoneOutCh", "", Ob, &Routing::headphone),
    row("effectMode", "", Ob, &Routing::fxMode),
    row("bDaveSmithFilter", "", Ob, &Routing::afsEnabled),
    row("daveSmithRouteMode", "", Ob, &Routing::afsRouteMode),
    row("daveSmithSendMode", "", Ob, &Routing::afsSendMode),
    row("daveSmithSendTrack", "", Ob, &Routing::afsSendTrack),
};
struct TrackRouting
{
    S output;
};
constexpr PropDesc<TrackRouting> kTrackRouting[] = {
    row("assignableOutCh", "outputAssign", Ob, &TrackRouting::output),
};
constexpr PropDesc<Arrangement> kArrangement[] = {
    row("length", "", Doc, &Arrangement::length),
    blob("Sections", "", Doc, &Arrangement::sections),
};
constexpr PropDesc<RibbonItem> kRibbonItem[] = {
    any("target", "", Ob, &RibbonItem::target),
    row("topValue", "", Doc, &RibbonItem::top),
    row("bottomValue", "", Doc, &RibbonItem::bottom),
};
struct PitchSetting
{
    I top, bottom;
};
constexpr PropDesc<PitchSetting> kPitchSetting[] = {
    row("topCent", "topValue", Ob, &PitchSetting::top),
    row("bottomCent", "bottomValue", Ob, &PitchSetting::bottom),
};
constexpr PropDesc<MidiPort> kMidiPort[] = {
    row("bUseClock", "", Doc, &MidiPort::clock),
    row("bUseStartStop", "", Doc, &MidiPort::startStop),
    row("bUseNoteCC", "", Doc, &MidiPort::noteCc),
    row("bUseSongPosition", "", Doc, &MidiPort::songPosition),
    array("channelNo", "", Doc, &MidiPort::channels),
};
struct Empty
{
};
constexpr PropDesc<Empty> kNone[] = {{"", "", Kind::Int, Doc}}; // nodes without properties of their own
// clang-format on

static_assert(uniqueNames(kProject) && uniqueNames(kScene) && uniqueNames(kTrack) && uniqueNames(kPlayback) &&
              uniqueNames(kAmpEnv) && uniqueNames(kSequencer) && uniqueNames(kSlice) && uniqueNames(kScale) &&
              uniqueNames(kMidiScale) && uniqueNames(kEffect) && uniqueNames(kSend) && uniqueNames(kLfo) &&
              uniqueNames(kMidiNote) && uniqueNames(kCc1) && uniqueNames(kCc2) && uniqueNames(kMidiOther) &&
              uniqueNames(kPattern) && uniqueNames(kRouting) && uniqueNames(kArrangement) &&
              uniqueNames(kRibbonItem) && uniqueNames(kPitchSetting) && uniqueNames(kMidiPort));

// One read: the report, the coverage tables by name.
struct Reader
{
    MigrationReport& report;
    std::vector<TableCoverage>* coverage;

    template <typename Ir, std::size_t N>
    void props(const Node& n, Ir& ir, const PropDesc<Ir> (&table)[N], std::string_view tableName,
               const std::string& where)
    {
        Coverage* c = nullptr;
        Coverage local;
        if (coverage != nullptr)
        {
            TableCoverage* tc = nullptr;
            for (auto& t : *coverage)
                if (t.table == tableName)
                    tc = &t;
            if (tc == nullptr)
            {
                coverage->push_back({tableName, std::vector<int>(N, 0), {}});
                tc = &coverage->back();
                for (const auto& r : table)
                    tc->rows.push_back(r.name);
            }
            local.hits = tc->hits;
            c = &local;
        }
        readProps(n, ir, table, report, where, c);
    }

    void unknownNode(const Node& n, const std::string& where)
    {
        report.add(Severity::Info, where + " › " + n.type, std::to_string(n.props.size()) + " properties", "",
                   "node not used by freesp16 (kept in the source)", Evidence::Documented);
    }

    void misplaced(const Node& n, const std::string& where, const std::string& why)
    {
        report.add(Severity::Lost, where + " › " + n.type, "", "", why + " (kept in the source)",
                   Evidence::Documented);
    }

    void noProps(const Node& n, const std::string& where)
    {
        Empty e;
        readProps(n, e, std::span<const PropDesc<Empty>>(kNone, 0), report, where);
    }
};

// The index of a numbered child: its suffix, else its position among the siblings of the same base type.
struct Placement
{
    std::map<std::string, int, std::less<>> running;

    std::optional<int> index(const Node& n, std::string_view base, bool& bySuffix)
    {
        const auto [b, suffix] = splitSuffix(n.type);
        if (b != base)
            return std::nullopt;
        const int pos = running[std::string(base)]++;
        bySuffix = suffix.has_value();
        return suffix ? *suffix : pos;
    }
};

std::string named(const std::string& where, std::string_view node) { return where + " › " + std::string(node); }

template <typename T, std::size_t N>
T* place(std::array<std::optional<T>, N>& slots, int k, const Node& n, Reader& r, const std::string& where)
{
    if (k < 0 || k >= static_cast<int>(N))
    {
        r.misplaced(n, where, "index out of range");
        return nullptr;
    }
    if (slots[static_cast<std::size_t>(k)].has_value())
    {
        r.misplaced(n, where, "duplicate node");
        return nullptr;
    }
    return &slots[static_cast<std::size_t>(k)].emplace();
}

void readEffect(const Node& n, Effect& fx, Reader& r, const std::string& where)
{
    r.props(n, fx, kEffect, "Effect", where);
    for (const auto& c : n.children)
        r.unknownNode(c, where);
}

void readMidiTrack(const Node& n, Track& t, Reader& r, const std::string& where)
{
    r.noProps(n, where);
    for (const auto& c : n.children)
    {
        const auto w = named(where, c.type);
        if (c.type == "MidiNoteData" && ! t.midiNote)
            r.props(c, t.midiNote.emplace(), kMidiNote, "MidiNoteData", w);
        else if (c.type == "MidiCc1Data" && ! t.cc1)
        {
            CcFlat f;
            r.props(c, f, kCc1, "MidiCc1Data", w);
            auto& cc = t.cc1.emplace();
            cc.bypass = f.bypass;
            cc.pitchBend = f.pitchBend;
            cc.pitchBendActive = f.pitchBendActive;
            cc.aftertouch = f.aftertouch;
            cc.aftertouchActive = f.aftertouchActive;
            cc.number = {I {}, I {}, f.n3, f.n4, f.n5, f.n6};
            cc.value = {I {}, I {}, f.v3, f.v4, f.v5, f.v6};
            cc.active = {B {}, B {}, f.a3, f.a4, f.a5, f.a6};
        }
        else if (c.type == "MidiCc2Data" && ! t.cc2)
        {
            CcFlat f;
            r.props(c, f, kCc2, "MidiCc2Data", w);
            auto& cc = t.cc2.emplace();
            cc.bypass = f.bypass;
            cc.number = {f.n1, f.n2, f.n3, f.n4, f.n5, f.n6};
            cc.value = {f.v1, f.v2, f.v3, f.v4, f.v5, f.v6};
            cc.active = {f.a1, f.a2, f.a3, f.a4, f.a5, f.a6};
        }
        else if (c.type == "MidiOtherData" && ! t.midiOther)
            r.props(c, t.midiOther.emplace(), kMidiOther, "MidiOtherData", w);
        else if (c.type == "MidiModeData" && ! t.midiMode)
            r.props(c, t.midiMode.emplace(), kMidiMode, "MidiModeData", w);
        else
            r.unknownNode(c, where);
    }
}

void readTrack(const Node& n, Track& t, Reader& r, const std::string& where)
{
    r.props(n, t.props, kTrack, "TrackData", where);
    Placement fxPlace;
    for (const auto& c : n.children)
    {
        const auto w = named(where, c.type);
        bool bySuffix = false;
        if (c.type == "PlaybackData" && ! t.playback)
            r.props(c, t.playback.emplace(), kPlayback, "PlaybackData", w);
        else if (c.type == "AmpEnvelopeData" && ! t.ampEnv)
            r.props(c, t.ampEnv.emplace(), kAmpEnv, "AmpEnvelopeData", w);
        else if (c.type == "SequencerData" && ! t.seq)
            r.props(c, t.seq.emplace(), kSequencer, "SequencerData", w);
        else if (c.type == "SliceData" && ! t.slice)
            r.props(c, t.slice.emplace(), kSlice, "SliceData", w);
        else if (c.type == "ScaleSetting" && ! t.scale)
            r.props(c, t.scale.emplace(), kScale, "ScaleSetting", w);
        else if (c.type == "ScaleSettingMidi" && ! t.midiScale)
            r.props(c, t.midiScale.emplace(), kMidiScale, "ScaleSettingMidi", w);
        else if (auto k = fxPlace.index(c, "InsertFx", bySuffix))
        {
            if (auto* fx = place(t.insertFx, *k, c, r, where))
                readEffect(c, *fx, r, w);
        }
        else if (c.type == "SendData" && ! t.send)
            r.props(c, t.send.emplace(), kSend, "SendData", w);
        else if (c.type == "LfoData" && ! t.lfo)
            r.props(c, t.lfo.emplace(), kLfo, "LfoData", w);
        else if (c.type == "MidiTrackData")
            readMidiTrack(c, t, r, w);
        else
            r.unknownNode(c, where);
    }
}

void readRouting(const Node& n, Routing& rt, Reader& r, const std::string& where)
{
    r.props(n, rt, kRouting, "RoutingData", where);
    Placement place;
    std::array<bool, base::kTracks> seen {};
    for (const auto& c : n.children)
    {
        bool bySuffix = false;
        const auto k = place.index(c, "TrackRoutingData", bySuffix);
        if (! k)
        {
            r.unknownNode(c, where);
            continue;
        }
        if (*k < 0 || *k >= base::kTracks || seen[static_cast<std::size_t>(*k)])
        {
            r.misplaced(c, where, *k < 0 || *k >= base::kTracks ? "index out of range" : "duplicate node");
            continue;
        }
        seen[static_cast<std::size_t>(*k)] = true;
        TrackRouting tr;
        r.props(c, tr, kTrackRouting, "TrackRoutingData", named(where, c.type));
        rt.output[static_cast<std::size_t>(*k)] = tr.output;
        for (const auto& g : c.children)
            r.unknownNode(g, named(where, c.type));
    }
}

void readScene(const Node& n, int s, Scene& sc, Reader& r)
{
    const auto where = scenePath(s);
    r.props(n, sc.props, kScene, "SceneData", where);
    Placement place;
    for (const auto& c : n.children)
    {
        bool bySuffix = false;
        if (auto k = place.index(c, "TrackData", bySuffix))
        {
            if (! bySuffix)
                r.report.add(Severity::Info, named(where, c.type), "", "track " + std::to_string(*k + 1),
                             "placed by position (no number)", Evidence::Assumed);
            if (auto* tr = ::services::interop::sp16::ir::place(sc.tracks, *k, c, r, where))
                readTrack(c, *tr, r, trackPath(s, *k));
        }
        else if (auto q = place.index(c, "PatternData", bySuffix))
        {
            int pq = *q;
            if (! bySuffix)
                r.report.add(Severity::Info, named(where, c.type), "", "pattern " + std::to_string(pq + 1),
                             "placed by position (no number)", Evidence::Assumed);
            else if (pq >= base::kPatterns && pq / base::kPatterns == s && pq < base::kPatterns * base::kScenes)
            {
                // Numbered across the project (scene × 16 + pattern), as some writers did.
                pq %= base::kPatterns;
                r.report.add(Severity::Info, named(where, c.type), "", "pattern " + std::to_string(pq + 1),
                             "numbered across the project", Evidence::Assumed);
            }
            if (auto* pat = ::services::interop::sp16::ir::place(sc.patterns, pq, c, r, where))
            {
                const auto w = where + " › Pattern " + std::to_string(pq + 1);
                r.props(c, *pat, kPattern, "PatternData", w);
                for (const auto& g : c.children)
                    r.unknownNode(g, w);
            }
        }
        else if (c.type == "SendFx" && ! sc.sendFx)
            readEffect(c, sc.sendFx.emplace(), r, named(where, "SendFx"));
        else if (c.type == "MasterFx" && ! sc.masterFx)
            readEffect(c, sc.masterFx.emplace(), r, named(where, "MasterFx"));
        else if (c.type == "RoutingData" && ! sc.routing)
            readRouting(c, sc.routing.emplace(), r, named(where, "RoutingData"));
        else
            r.unknownNode(c, where);
    }
}

void readRibbon(const Node& n, Ribbon& rb, Reader& r)
{
    const std::string where = "Ribbon";
    r.noProps(n, where);
    Placement sets;
    for (const auto& c : n.children)
    {
        bool bySuffix = false;
        if (auto u = sets.index(c, "UserSetting", bySuffix))
        {
            const int userIdx = *u;
            if (userIdx < 0 || userIdx >= kRibbonSets)
            {
                r.misplaced(c, where, "index out of range");
                continue;
            }
            const auto w = where + " › User " + std::to_string(userIdx + 1);
            r.noProps(c, w);
            Placement items;
            for (const auto& item : c.children)
            {
                bool itemSuffix = false;
                const auto k = items.index(item, "Item", itemSuffix);
                if (! k)
                {
                    r.unknownNode(item, w);
                    continue;
                }
                auto& slots = rb.user[static_cast<std::size_t>(userIdx)];
                if (auto* slot = ::services::interop::sp16::ir::place(slots, *k, item, r, w))
                    r.props(item, *slot, kRibbonItem, "RibbonItem", w + " › Item " + std::to_string(*k + 1));
            }
        }
        else if (c.type == "PitchSetting")
        {
            PitchSetting p;
            r.props(c, p, kPitchSetting, "PitchSetting", named(where, "PitchSetting"));
            rb.pitchTop = p.top;
            rb.pitchBottom = p.bottom;
        }
        else
            r.unknownNode(c, where);
    }
}
} // namespace

Result<void> readInto(const Node& root, Project& p, MigrationReport& report, std::vector<TableCoverage>* coverage)
{
    if (root.type != "ProjectData")
        return Result<void>::failure("This is not a project (the tree is a " + root.type + ")");
    p.props = {};
    for (auto& sc : p.scenes)
        sc.reset();
    p.arrangement.reset();
    p.ribbon.reset();
    p.midiIn.reset();
    p.midiOut.reset();
    Reader r {report, coverage};
    r.props(root, p.props, kProject, "ProjectData", "Project");
    Placement place;
    for (const auto& c : root.children)
    {
        bool bySuffix = false;
        if (auto s = place.index(c, "SceneData", bySuffix))
        {
            if (auto* sc = ::services::interop::sp16::ir::place(p.scenes, *s, c, r, "Project"))
                readScene(c, *s, *sc, r);
        }
        else if (auto a = place.index(c, "ArrangementData", bySuffix))
        {
            if (p.arrangement)
                r.misplaced(c, "Project", "a second arrangement");
            else
                r.props(c, p.arrangement.emplace(), kArrangement, "ArrangementData", "Arrangement");
        }
        else if (c.type == "RibbonData" && ! p.ribbon)
            readRibbon(c, p.ribbon.emplace(), r);
        else if (c.type == "MidiSettingData" && ! p.midiIn && ! p.midiOut)
        {
            r.noProps(c, "MIDI");
            for (const auto& port : c.children)
            {
                if (port.type == "Input" && ! p.midiIn)
                    r.props(port, p.midiIn.emplace(), kMidiPort, "MidiPort", "MIDI › Input");
                else if (port.type == "Output" && ! p.midiOut)
                    r.props(port, p.midiOut.emplace(), kMidiPort, "MidiPort", "MIDI › Output");
                else
                    r.unknownNode(port, "MIDI");
            }
        }
        else
            r.unknownNode(c, "Project");
    }
    return {};
}

Result<Project> read(const Node& root, MigrationReport& report, std::vector<TableCoverage>* coverage)
{
    auto p = std::make_unique<Project>();
    if (auto r = readInto(root, *p, report, coverage); ! r)
        return r.error();
    return std::move(*p);
}
} // namespace services::interop::sp16::ir

// ── the reverse: restore what was not edited, write the IR into a tree ─────────────────────────────────────────────
namespace services::interop::sp16::ir
{
namespace
{
CcFlat toFlat(const MidiCc& c)
{
    CcFlat f;
    f.bypass = c.bypass;
    f.pitchBend = c.pitchBend;
    f.pitchBendActive = c.pitchBendActive;
    f.aftertouch = c.aftertouch;
    f.aftertouchActive = c.aftertouchActive;
    I* n[] = {&f.n1, &f.n2, &f.n3, &f.n4, &f.n5, &f.n6};
    I* v[] = {&f.v1, &f.v2, &f.v3, &f.v4, &f.v5, &f.v6};
    B* a[] = {&f.a1, &f.a2, &f.a3, &f.a4, &f.a5, &f.a6};
    for (std::size_t k = 0; k < c.number.size(); ++k)
    {
        *n[k] = c.number[k];
        *v[k] = c.value[k];
        *a[k] = c.active[k];
    }
    return f;
}

MidiCc fromFlat(const CcFlat& f)
{
    MidiCc c;
    c.bypass = f.bypass;
    c.pitchBend = f.pitchBend;
    c.pitchBendActive = f.pitchBendActive;
    c.aftertouch = f.aftertouch;
    c.aftertouchActive = f.aftertouchActive;
    c.number = {f.n1, f.n2, f.n3, f.n4, f.n5, f.n6};
    c.value = {f.v1, f.v2, f.v3, f.v4, f.v5, f.v6};
    c.active = {f.a1, f.a2, f.a3, f.a4, f.a5, f.a6};
    return c;
}

// ── restoreUnchanged ──
// Not inlined (here and writeProps): inlined into callers that pass aggregate temporaries, GCC 13 -O3 (armel)
// reports their optionals as uninitialised or out of bounds.
template <typename Ir, std::size_t N>
APP_NOINLINE void restoreProps(Ir& out, const Ir& ref, const Ir& orig, const PropDesc<Ir> (&table)[N])
{
    auto one = [&](auto member)
    {
        if (out.*member == ref.*member)
            out.*member = orig.*member;
    };
    for (const auto& d : table)
        switch (d.kind)
        {
            case Kind::Int: one(d.asInt); break;
            case Kind::Bool: one(d.asBool); break;
            case Kind::Number: one(d.asNumber); break;
            case Kind::String: one(d.asString); break;
            case Kind::Binary:
            case Kind::Array:
            case Kind::Any: one(d.asVar); break;
        }
}

// A whole node equal → the original's (absent included); else, when all three have it, property by property.
template <typename T, typename F>
void restoreNode(std::optional<T>& out, const std::optional<T>& ref, const std::optional<T>& orig, F&& fields)
{
    if (out == ref)
        out = orig;
    else if (out && ref && orig)
        fields(*out, *ref, *orig);
}

template <typename T, std::size_t N>
void restoreSimple(std::optional<T>& out, const std::optional<T>& ref, const std::optional<T>& orig,
                   const PropDesc<T> (&table)[N])
{
    restoreNode(out, ref, orig, [&](T& o, const T& r, const T& g) { restoreProps(o, r, g, table); });
}

template <std::size_t N>
void restoreCc(std::optional<MidiCc>& out, const std::optional<MidiCc>& ref, const std::optional<MidiCc>& orig,
               const PropDesc<CcFlat> (&table)[N])
{
    restoreNode(out, ref, orig,
                [&](MidiCc& o, const MidiCc& r, const MidiCc& g)
                {
                    auto f = toFlat(o);
                    restoreProps(f, toFlat(r), toFlat(g), table);
                    o = fromFlat(f);
                });
}

void restoreTrack(Track& o, const Track& r, const Track& g)
{
    restoreProps(o.props, r.props, g.props, kTrack);
    restoreSimple(o.playback, r.playback, g.playback, kPlayback);
    restoreSimple(o.ampEnv, r.ampEnv, g.ampEnv, kAmpEnv);
    restoreSimple(o.seq, r.seq, g.seq, kSequencer);
    restoreSimple(o.slice, r.slice, g.slice, kSlice);
    restoreSimple(o.scale, r.scale, g.scale, kScale);
    restoreSimple(o.midiScale, r.midiScale, g.midiScale, kMidiScale);
    for (std::size_t k = 0; k < o.insertFx.size(); ++k)
        restoreSimple(o.insertFx[k], r.insertFx[k], g.insertFx[k], kEffect);
    restoreSimple(o.send, r.send, g.send, kSend);
    restoreSimple(o.lfo, r.lfo, g.lfo, kLfo);
    restoreSimple(o.midiNote, r.midiNote, g.midiNote, kMidiNote);
    restoreCc(o.cc1, r.cc1, g.cc1, kCc1);
    restoreCc(o.cc2, r.cc2, g.cc2, kCc2);
    restoreSimple(o.midiOther, r.midiOther, g.midiOther, kMidiOther);
    restoreSimple(o.midiMode, r.midiMode, g.midiMode, kMidiMode);
}

void restoreRouting(Routing& o, const Routing& r, const Routing& g)
{
    restoreProps(o, r, g, kRouting);
    for (std::size_t t = 0; t < o.output.size(); ++t)
        if (o.output[t] == r.output[t])
            o.output[t] = g.output[t];
}

void restoreScene(Scene& o, const Scene& r, const Scene& g)
{
    restoreProps(o.props, r.props, g.props, kScene);
    for (std::size_t t = 0; t < o.tracks.size(); ++t)
        restoreNode(o.tracks[t], r.tracks[t], g.tracks[t], restoreTrack);
    for (std::size_t q = 0; q < o.patterns.size(); ++q)
        restoreSimple(o.patterns[q], r.patterns[q], g.patterns[q], kPattern);
    restoreSimple(o.sendFx, r.sendFx, g.sendFx, kEffect);
    restoreSimple(o.masterFx, r.masterFx, g.masterFx, kEffect);
    restoreNode(o.routing, r.routing, g.routing, restoreRouting);
}

void restoreRibbon(Ribbon& o, const Ribbon& r, const Ribbon& g)
{
    for (std::size_t u = 0; u < o.user.size(); ++u)
        for (std::size_t k = 0; k < o.user[u].size(); ++k)
            restoreSimple(o.user[u][k], r.user[u][k], g.user[u][k], kRibbonItem);
    // kPitchSetting's two rows, field by field.
    if (o.pitchTop == r.pitchTop)
        o.pitchTop = g.pitchTop;
    if (o.pitchBottom == r.pitchBottom)
        o.pitchBottom = g.pitchBottom;
}

// ── write ──
Var* findProp(Node& n, std::string_view name, std::string_view alias)
{
    for (auto& [k, v] : n.props)
        if (k == name || (! alias.empty() && k == alias))
            return &v;
    return nullptr;
}

bool fits32(std::int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; }

// The value in the var type the file already uses for the property (int flags, an int that holds a number, …).
Var encodeInt(std::int64_t v, const Var* e)
{
    if (e != nullptr)
        switch (e->t)
        {
            case Var::T::Int:
                if (fits32(v))
                    return Var::ofInt(static_cast<std::int32_t>(v));
                break;
            case Var::T::Int64: return Var::ofInt64(v);
            case Var::T::Double: return Var::ofDouble(static_cast<double>(v));
            case Var::T::True:
            case Var::T::False: return Var::ofBool(v != 0);
            default: break;
        }
    return fits32(v) ? Var::ofInt(static_cast<std::int32_t>(v)) : Var::ofInt64(v);
}

Var encodeBool(bool b, const Var* e)
{
    if (e != nullptr && e->t == Var::T::Int)
        return Var::ofInt(b ? 1 : 0);
    if (e != nullptr && e->t == Var::T::Int64)
        return Var::ofInt64(b ? 1 : 0);
    return Var::ofBool(b);
}

Var encodeNumber(double d, const Var* e)
{
    const bool integral = std::isfinite(d) && std::floor(d) == d && std::fabs(d) < 9.0e15;
    if (e != nullptr && integral && e->t == Var::T::Int && fits32(static_cast<std::int64_t>(d)))
        return Var::ofInt(static_cast<std::int32_t>(d));
    if (e != nullptr && integral && e->t == Var::T::Int64)
        return Var::ofInt64(static_cast<std::int64_t>(d));
    return Var::ofDouble(d);
}

bool same(const Var& a, const Var& b)
{
    return a.t == Var::T::String && b.t == Var::T::String ? a.s == b.s : a == b;
}

void put(Node& n, std::string_view name, std::string_view alias, Var v)
{
    if (auto* e = findProp(n, name, alias))
    {
        if (! same(*e, v))
            *e = std::move(v);
        return;
    }
    n.props.emplace_back(std::string(name), std::move(v));
}

template <typename Ir, std::size_t N>
APP_NOINLINE void writeProps(Node& n, const Ir& ir, const PropDesc<Ir> (&table)[N])
{
    for (const auto& d : table)
    {
        const Var* e = findProp(n, d.name, d.alias);
        switch (d.kind)
        {
            case Kind::Int:
                if (const auto& v = ir.*(d.asInt))
                    put(n, d.name, d.alias, encodeInt(*v, e));
                break;
            case Kind::Bool:
                if (const auto& v = ir.*(d.asBool))
                    put(n, d.name, d.alias, encodeBool(*v, e));
                break;
            case Kind::Number:
                if (const auto& v = ir.*(d.asNumber))
                    put(n, d.name, d.alias, encodeNumber(*v, e));
                break;
            case Kind::String:
                if (const auto& v = ir.*(d.asString))
                    put(n, d.name, d.alias, Var::ofString(*v));
                break;
            case Kind::Binary:
            case Kind::Array:
            case Kind::Any:
                if (const auto& v = ir.*(d.asVar))
                    put(n, d.name, d.alias, *v);
                break;
        }
    }
}

// The child of `parent` the reader places at `k` (its suffix, else its position among siblings of the base type);
// created as "<base><k>" (or `created`) at the end when there is none.
Node& numbered(Node& parent, std::string_view base, int k, const std::string& created)
{
    int pos = 0;
    for (auto& c : parent.children)
    {
        const auto [b, suffix] = splitSuffix(c.type);
        if (b != base)
            continue;
        const int at = suffix ? *suffix : pos;
        ++pos;
        if (at == k)
            return c;
    }
    parent.children.push_back(Node {created, {}, {}});
    return parent.children.back();
}

Node& numbered(Node& parent, std::string_view base, int k)
{
    return numbered(parent, base, k, std::string(base) + std::to_string(k));
}

Node& single(Node& parent, std::string_view type)
{
    for (auto& c : parent.children)
        if (c.type == type)
            return c;
    parent.children.push_back(Node {std::string(type), {}, {}});
    return parent.children.back();
}

void writeTrack(Node& n, const Track& t)
{
    writeProps(n, t.props, kTrack);
    if (t.playback)
        writeProps(single(n, "PlaybackData"), *t.playback, kPlayback);
    if (t.ampEnv)
        writeProps(single(n, "AmpEnvelopeData"), *t.ampEnv, kAmpEnv);
    if (t.seq)
        writeProps(single(n, "SequencerData"), *t.seq, kSequencer);
    if (t.slice)
        writeProps(single(n, "SliceData"), *t.slice, kSlice);
    if (t.scale)
        writeProps(single(n, "ScaleSetting"), *t.scale, kScale);
    if (t.midiScale)
        writeProps(single(n, "ScaleSettingMidi"), *t.midiScale, kMidiScale);
    for (std::size_t k = 0; k < t.insertFx.size(); ++k)
        if (const auto& fx = t.insertFx[k])
            writeProps(numbered(n, "InsertFx", static_cast<int>(k)), *fx, kEffect);
    if (t.send)
        writeProps(single(n, "SendData"), *t.send, kSend);
    if (t.lfo)
        writeProps(single(n, "LfoData"), *t.lfo, kLfo);
    if (t.midiNote || t.cc1 || t.cc2 || t.midiOther || t.midiMode)
    {
        auto& m = single(n, "MidiTrackData");
        if (t.midiNote)
            writeProps(single(m, "MidiNoteData"), *t.midiNote, kMidiNote);
        if (t.cc1)
            writeProps(single(m, "MidiCc1Data"), toFlat(*t.cc1), kCc1);
        if (t.cc2)
            writeProps(single(m, "MidiCc2Data"), toFlat(*t.cc2), kCc2);
        if (t.midiOther)
            writeProps(single(m, "MidiOtherData"), *t.midiOther, kMidiOther);
        if (t.midiMode)
            writeProps(single(m, "MidiModeData"), *t.midiMode, kMidiMode);
    }
}

void writeScene(Node& n, int s, const Scene& sc)
{
    writeProps(n, sc.props, kScene);
    for (std::size_t t = 0; t < sc.tracks.size(); ++t)
        if (const auto& tr = sc.tracks[t])
            writeTrack(numbered(n, "TrackData", static_cast<int>(t)), *tr);
    // Patterns numbered across the project in this file (scene × 16 + k) are created that way too.
    bool global = false;
    for (const auto& c : n.children)
        if (const auto [b, suffix] = splitSuffix(c.type); b == "PatternData" && suffix && *suffix >= base::kPatterns)
            global = true;
    for (std::size_t q = 0; q < sc.patterns.size(); ++q)
        if (const auto& pat = sc.patterns[q])
        {
            const int k = static_cast<int>(q);
            const int name = global ? s * base::kPatterns + k : k;
            const int at = global ? name : k;
            writeProps(numbered(n, "PatternData", at, "PatternData" + std::to_string(name)), *pat, kPattern);
        }
    if (sc.sendFx)
        writeProps(single(n, "SendFx"), *sc.sendFx, kEffect);
    if (sc.masterFx)
        writeProps(single(n, "MasterFx"), *sc.masterFx, kEffect);
    if (sc.routing)
    {
        auto& r = single(n, "RoutingData");
        writeProps(r, *sc.routing, kRouting);
        for (std::size_t t = 0; t < sc.routing->output.size(); ++t)
            if (sc.routing->output[t])
                writeProps(numbered(r, "TrackRoutingData", static_cast<int>(t)), TrackRouting {sc.routing->output[t]},
                           kTrackRouting);
    }
}
} // namespace

void restoreUnchanged(Project& out, const Project& ref, const Project& orig)
{
    restoreProps(out.props, ref.props, orig.props, kProject);
    for (std::size_t s = 0; s < out.scenes.size(); ++s)
        restoreNode(out.scenes[s], ref.scenes[s], orig.scenes[s], restoreScene);
    restoreSimple(out.arrangement, ref.arrangement, orig.arrangement, kArrangement);
    restoreNode(out.ribbon, ref.ribbon, orig.ribbon, restoreRibbon);
    restoreSimple(out.midiIn, ref.midiIn, orig.midiIn, kMidiPort);
    restoreSimple(out.midiOut, ref.midiOut, orig.midiOut, kMidiPort);
}

void write(const Project& ir, Node& root)
{
    root.type = "ProjectData";
    writeProps(root, ir.props, kProject);
    for (std::size_t s = 0; s < ir.scenes.size(); ++s)
        if (const auto& sc = ir.scenes[s])
            writeScene(numbered(root, "SceneData", static_cast<int>(s)), static_cast<int>(s), *sc);
    if (ir.arrangement)
        writeProps(numbered(root, "ArrangementData", 0), *ir.arrangement, kArrangement);
    if (ir.ribbon)
    {
        auto& rb = single(root, "RibbonData");
        for (std::size_t u = 0; u < ir.ribbon->user.size(); ++u)
        {
            const auto& items = ir.ribbon->user[u];
            if (std::none_of(items.begin(), items.end(), [](const auto& i) { return i.has_value(); }))
                continue;
            auto& set = numbered(rb, "UserSetting", static_cast<int>(u));
            for (std::size_t k = 0; k < items.size(); ++k)
                if (const auto& item = items[k])
                    writeProps(numbered(set, "Item", static_cast<int>(k)), *item, kRibbonItem);
        }
        if (ir.ribbon->pitchTop || ir.ribbon->pitchBottom)
            writeProps(single(rb, "PitchSetting"), PitchSetting {ir.ribbon->pitchTop, ir.ribbon->pitchBottom},
                       kPitchSetting);
    }
    if (ir.midiIn || ir.midiOut)
    {
        auto& m = single(root, "MidiSettingData");
        if (ir.midiIn)
            writeProps(single(m, "Input"), *ir.midiIn, kMidiPort);
        if (ir.midiOut)
            writeProps(single(m, "Output"), *ir.midiOut, kMidiPort);
    }
}
} // namespace services::interop::sp16::ir
