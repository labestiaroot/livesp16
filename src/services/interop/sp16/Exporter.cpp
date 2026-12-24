#include "services/interop/sp16/Exporter.h"

#include "model/SliceTable.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockIR.h"
#include "services/interop/sp16/StockNames.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <set>

namespace services::interop::sp16
{
namespace
{
using namespace names;
using model::LockSlot;
using model::TrackType;
constexpr auto Fw = Evidence::Firmware, Ob = Evidence::Observed, Doc = Evidence::Documented, As = Evidence::Assumed;
const std::string kArrow = " › ";

ir::I i64(std::int64_t v)
{
    return ir::I(v);
}

// `name` with `prefix` when the original's value had it, or (no original value) when real files use it.
std::string styled(std::string_view name, std::string_view prefix, const ir::S& original, bool observedPrefixed)
{
    const bool pre = original ? original->starts_with(prefix) : observedPrefixed;
    return pre ? std::string(prefix) + std::string(name) : std::string(name);
}

template <typename E, std::size_t N>
std::string_view spellingOr(E v, const Name<E> (&table)[N], std::string_view fallback = {}) noexcept
{
    if (const auto s = spelling(v, table))
        return *s;
    return fallback.empty() ? table[0].text : fallback;
}

struct Ctx
{
    MigrationReport& r;
    void lost(const std::string& path, std::string model, std::string written, std::string rule, Evidence e)
    {
        r.add(Severity::Lost, path, std::move(model), std::move(written), std::move(rule), e);
    }
    void approx(const std::string& path, std::string model, std::string written, std::string rule, Evidence e)
    {
        r.add(Severity::Approx, path, std::move(model), std::move(written), std::move(rule), e);
    }
    void info(const std::string& path, std::string model, std::string written, std::string rule, Evidence e)
    {
        r.add(Severity::Info, path, std::move(model), std::move(written), std::move(rule), e);
    }
};

bool isMidi(TrackType t)
{
    return t == TrackType::Midi || t == TrackType::As1;
}

// The original track's kind as the importer reads it (the lock slots' meanings follow it).
bool irMidi(const std::optional<ir::Track>& t)
{
    if (! t || ! t->props.trackMode)
        return false;
    std::string_view m = *t->props.trackMode;
    if (m.starts_with("TrackMode_"))
        m.remove_prefix(10);
    return m == "Midi" || m == "Instrument";
}

std::int64_t packed(int hi, int lo)
{
    return (static_cast<std::int64_t>(hi) << 16) | lo;
} // lint-ok: a 16-bit half

// ── effects ──────────────────────────────────────────────────────────────────────────────────────────────────────
std::optional<std::string_view> studioDspName(model::EffectType t) noexcept
{
    switch (t)
    {
    case model::EffectType::Utility:
        return "UTILITY";
    case model::EffectType::StudioEq:
        return "STUDIO EQ";
    case model::EffectType::StudioComp:
        return "STUDIO COMP";
    case model::EffectType::AutoFilter:
        return "AUTO FILTER";
    case model::EffectType::Saturator:
        return "SATURATOR";
    case model::EffectType::MasterLimiter:
        return "MASTER LIMITER";
    case model::EffectType::MultiDelay:
        return "MULTI DELAY";
    case model::EffectType::MultiReverb:
        return "MULTI REVERB";
    default:
        return std::nullopt;
    }
}

std::string effectLabel(model::EffectType t)
{
    if (t == model::EffectType::VintagePitch)
        return "VINTAGE PITCH";
    if (t == model::EffectType::Plugin)
        return "PLUGIN";
    if (const auto studioName = studioDspName(t))
        return std::string(*studioName);
    if (const auto s = spelling(t, kEffects))
        return std::string(*s);
    return "Effect";
}

void effectToIr(Ctx& c, const model::EffectSlot& in, ir::Effect& out, const std::string& path, bool insert)
{
    const ir::Effect orig = out;
    if (in.type == model::EffectType::VintagePitch)
    {
        c.lost(path + ".effectType", "VINTAGE PITCH", "Off", "freesp16's own effect (no stock counterpart)", As);
        out.type = "Off";
    }
    else if (in.type == model::EffectType::Plugin)
    {
        c.lost(path + ".effectType", "PLUGIN", "Off", "a hosted CLAP effect (no stock counterpart)", As);
        out.type = "Off";
    }
    else if (const auto studioName = studioDspName(in.type))
    {
        c.lost(path + ".effectType", std::string(*studioName), "Off", "SP16:LIVE Studio DSP (no stock counterpart)",
               As);
        out.type = "Off";
    }
    else if (in.type == model::EffectType::Off)
        out.type = orig.type && (*orig.type == "Off" || *orig.type == "None") ? *orig.type : std::string("Off");
    else
        out.type = styled(*spelling(in.type, kEffects), "FxType_", orig.type, true);
    // [name, value] × 6: the original's names, else "None".
    std::vector<Var> pairs;
    for (std::size_t k = 0; k < in.params.size(); ++k)
    {
        Var name = Var::ofString("None");
        if (orig.params && orig.params->a.size() == in.params.size() && orig.params->a[k].t == Var::T::Array &&
            orig.params->a[k].a.size() == 2)
            name = orig.params->a[k].a[0];
        pairs.push_back(Var::ofArray({name, Var::ofDouble(in.params[k])}));
    }
    out.params = Var::ofArray(std::move(pairs));
    out.sync = in.sync;
    out.lookAhead = orig.lookAhead || in.lookAhead ? ir::B(in.lookAhead) : ir::B{};
    if (insert || ! orig.bypass)
        out.bypass = insert ? in.bypass : false; // Send/Master: the stock never reads bBypass (FX-046)

    // Options: the observed strings, or the documented ints when the original used those.
    const bool asInts = (orig.type1 || orig.type2) && ! orig.option1 && ! orig.option2;
    if (asInts)
    {
        out.type1 = i64(in.type1);
        out.type2 = i64(in.type2);
        return;
    }
    auto option = [&](int which, int v) -> ir::S
    {
        std::optional<std::string_view> s;
        switch (in.type)
        {
        case model::EffectType::MultiModeFilter:
            s = which == 1 ? spelling(v, kMmf1) : spelling(v, kMmf2);
            break;
        case model::EffectType::LoFi:
            s = which == 1 ? spelling(v, kLoFi1) : spelling(v, kLoFi2);
            break;
        case model::EffectType::ParametricEq2:
            s = spelling(v, kEqBand);
            break;
        case model::EffectType::Ducker:
            if (which == 1)
                return "SourceTrack" + std::to_string(std::clamp(v, 0, base::kTracks - 1) + 1);
            break;
        default:
            break;
        }
        if (s)
            return std::string(*s);
        const auto& keep = which == 1 ? orig.option1 : orig.option2;
        return keep ? keep : ir::S("FilterTypeOff"); // the effect has no such option: the original's string stays
    };
    out.option1 = option(1, in.type1);
    out.option2 = option(2, in.type2);
}

// ── tracks ───────────────────────────────────────────────────────────────────────────────────────────────────────
struct Samples
{
    const model::Project& project;
    const ExportOptions& options;
    std::optional<std::string> url(const std::string& id) const
    {
        const auto* ref = project.sample(id);
        if (options.sampleUrl)
            return ref != nullptr ? options.sampleUrl(*ref) : std::nullopt;
        if (id.starts_with("sp16:"))
            return id.substr(5);
        return std::nullopt;
    }
};

std::optional<std::int64_t> lfoId(const std::string& key, const model::Track& t)
{
    for (const auto& d : kLfoDests)
        if (d.key == key)
            return d.id;
    // "fx<u>.p<k>": the row of the slot's current effect and knob.
    constexpr std::size_t kKeyLength = 6; // lint-ok: the length of "fx<u>.p<k>"
    if (key.size() != kKeyLength || ! key.starts_with("fx") || key[3] != '.' || key[4] != 'p')
        return std::nullopt;
    const int unit = key[2] - '0', knob = key[5] - '1';
    if (unit < 1 || unit > base::kInsertsPerTrack || knob < 0 || knob >= base::kKnobs)
        return std::nullopt;
    const auto effect = t.insertFx[static_cast<std::size_t>(unit - 1)].type;
    for (std::size_t row = 0; row < std::size(kModRows); ++row)
        if (kModRows[row].effect == effect && kModRows[row].knob == knob)
            return unit * 100 + static_cast<std::int64_t>(row);
    return std::nullopt;
}

Var scaleVar(int type, const ir::V& orig)
{
    if (orig && orig->t != Var::T::String)
        return Var::ofInt(type);
    const auto k = static_cast<std::size_t>(std::clamp(type, 0, static_cast<int>(std::size(kScales)) - 1));
    return Var::ofString(std::string(kScales[k]));
}

double envNorm(double fraction, double steps, Ctx& c, const std::string& path, const char* what)
{
    // Stock: k/127, 127 = 1 (on HOLD/RELEASE: INFINITY). The model: attack k/127, hold/release k/128 (128 = INFINITY).
    const auto k = std::lround(fraction * steps);
    if (steps == 128.0 && k >= 128)
        return 1.0;
    if (steps == 128.0 && k == 127)
    {
        c.approx(path, std::string(what) + " 127", "126", "the stock has 127 steps and INFINITY", Fw);
        return 126.0 / 127.0;
    }
    return static_cast<double>(std::clamp<long>(k, 0, 127)) / 127.0;
}

void trackToIr(Ctx& c, const model::Track& in, ir::Track& out, const Samples& samples, const std::string& path)
{
    const ir::Track orig = out;
    auto& tp = out.props;
    const char* mode = in.type == TrackType::Thru ? "Thru" : isMidi(in.type) ? "Midi" : "Sample";
    if (in.type == TrackType::Plugin)
        c.lost(path + ".trackMode", "PLUGIN", "Sample", "no stock counterpart (the plugin stays in freesp16)", As);
    tp.trackMode = styled(mode, "TrackMode_", orig.props.trackMode, false);
    if (in.triggerMode == model::TriggerMode::Toggle)
        c.lost(path + ".triggerMode", "TOGGLE", "OneShot", "freesp16's own trigger mode", As);
    tp.triggerMode =
        styled(spellingOr(in.triggerMode == model::TriggerMode::Toggle ? model::TriggerMode::OneShot : in.triggerMode,
                          kTriggerModes),
               "TriggerMode_", orig.props.triggerMode, false);
    if (in.chokeGroup == 0)
        tp.chokeGroup = orig.props.chokeGroup && (*orig.props.chokeGroup == 0 || *orig.props.chokeGroup == -1)
                            ? *orig.props.chokeGroup
                            : -1;
    else
        tp.chokeGroup = in.chokeGroup;
    tp.volume = in.volume;
    tp.pan = in.pan;
    tp.solo = in.solo;
    tp.mute = in.mute;
    tp.colour = in.colour;
    tp.instrument = in.category.empty() ? std::string("Off") : in.category;
    if (orig.props.assignableOutCh) // the routing table holds the output; TrackData only where the original had it
        tp.assignableOutCh = std::string(spellingOr(in.output, kOutputs));
    if (in.muteMode != model::MuteMode::Sound)
        c.lost(path + ".muteMode", "STEPS", "", "freesp16's own mute mode", As);
    if (! in.name.empty())
        c.lost(path + ".name", "\"" + in.name + "\"", "", "the stock has no track names", Doc);
    if (in.type == TrackType::Thru && (in.inputSource != 0 || in.thruBypass))
        c.lost(path + ".inputSource", std::to_string(in.inputSource), "", "THRU input settings not in the stock file",
               As);
    if (! in.motion.empty())
        c.lost(path + ".motion", std::to_string(in.motion.size()) + " lanes", "", "freesp16's motion lanes", As);

    auto& pb = out.playback ? *out.playback : out.playback.emplace();
    pb.start = in.playback.start;
    pb.loopStart = in.playback.loopStart;
    pb.length = in.playback.length;
    pb.loop = in.playback.loop;
    pb.reverse = in.playback.reverse;
    pb.pitchCent = in.playback.pitchCents;
    {
        const bool longForm =
            orig.playback && orig.playback->stretchMode &&
            (*orig.playback->stretchMode == "MasterTempo" || *orig.playback->stretchMode == "Resample");
        const auto s = in.playback.stretch;
        pb.stretchMode = s == model::StretchMode::Off           ? std::string("Off")
                         : s == model::StretchMode::MasterTempo ? std::string(longForm ? "MasterTempo" : "MT")
                                                                : std::string(longForm ? "Resample" : "RS");
    }
    pb.bypass = in.playback.bypass;
    if (in.playback.sample.empty())
        pb.url = std::string();
    else if (auto u = samples.url(in.playback.sample))
        pb.url = *u;
    else
    {
        const auto* ref = samples.project.sample(in.playback.sample);
        c.lost(path + kArrow + "PlaybackData.audioSourceUrl", ref != nullptr ? ref->name : in.playback.sample, "",
               "sample not on the stock disk", Doc);
        pb.url = std::string();
    }

    auto& e = out.ampEnv ? *out.ampEnv : out.ampEnv.emplace();
    const auto ep = path + kArrow + "AmpEnvelopeData.";
    e.attack = envNorm(in.ampEnv.attack, 127.0, c, ep + "attackNorm", "ATTACK");
    e.hold = envNorm(in.ampEnv.hold, 128.0, c, ep + "holdNorm", "HOLD");
    e.release = envNorm(in.ampEnv.release, 128.0, c, ep + "releaseNorm", "RELEASE");
    e.volume = in.ampEnv.volume;
    e.sync = in.ampEnv.sync;
    e.velocitySensitive = in.ampEnv.velocitySensitive;
    e.retrigger = in.ampEnv.retrigger;
    e.attackCurve = std::string(spellingOr(in.ampEnv.attackCurve, kCurves));
    e.releaseCurve = std::string(spellingOr(in.ampEnv.releaseCurve, kCurves));
    e.bypass = in.ampEnv.bypass;
    if (in.ampEnv.decay > 0.0 || in.ampEnv.sustain < 1.0)
        c.lost(ep + "adsr",
               "decay=" + std::to_string(std::lround(in.ampEnv.decay * 127.0)) +
                   ", sustain=" + std::to_string(std::lround(in.ampEnv.sustain * 127.0)),
               "AHR (decay=0, sustain=127)",
               "SP16:LIVE ADSR/AHDSR amp envelope decay/sustain (stock supports AHR only)", As);

    auto& sq = out.seq ? *out.seq : out.seq.emplace();
    sq.retriggerCount = in.seq.retriggerCount;
    {
        constexpr int kDenominators[] = {8, 6, 4, 3, 2, 1};
        const int idx = std::clamp(in.seq.retriggerSpeed, 0, 5);
        const auto o = orig.seq && orig.seq->retriggerSpeed ? asInt(*orig.seq->retriggerSpeed) : std::nullopt;
        sq.retriggerSpeed = o && *o >= 0 && *o <= 5
                                ? Var::ofInt(idx)
                                : Var::ofInt(static_cast<std::int32_t>(packed(1, kDenominators[idx])));
    }
    sq.offset = in.seq.offset * 2; // the stock's 1/48 steps
    {
        const bool asString = orig.seq && orig.seq->stepShiftArea && orig.seq->stepShiftArea->t == Var::T::String;
        sq.stepShiftArea = asString ? Var::ofString(std::string(spellingOr(in.seq.stepShiftArea, kShiftAreas)))
                                    : Var::ofInt(in.seq.stepShiftArea);
    }
    sq.transpose = in.seq.transpose;

    auto& sl = out.slice ? *out.slice : out.slice.emplace();
    if (in.slices.grids.empty())
    {
        if (! sl.grids)
            sl.grids = Var::ofArray({});
        sl.gridCount = in.slices.gridCount;
    }
    else
    {
        const int n = std::clamp(in.slices.gridCount, 1, model::slice::kTableSlices);
        const std::int64_t frames = in.playback.length;
        std::vector<std::int64_t> boundaries;
        boundaries.push_back(0);
        if (n > 1 && frames > 0)
        {
            boundaries.resize(static_cast<std::size_t>(n));
            for (int g = 1; g < n; ++g)
                boundaries[static_cast<std::size_t>(g)] = static_cast<std::int64_t>(g) * frames / n;
        }
        for (std::size_t i = 0; i + 1 < in.slices.grids.size(); i += 2)
        {
            const std::int64_t tag = in.slices.grids[i];
            const std::int64_t frame = in.slices.grids[i + 1];
            if (tag >= 0 && tag < static_cast<std::int64_t>(boundaries.size()) && n > 1 && frames > 0)
                boundaries[static_cast<std::size_t>(tag)] = frame;
            else if (frame > 0)
                boundaries.push_back(frame);
        }
        std::sort(boundaries.begin(), boundaries.end());
        boundaries.erase(std::remove_if(boundaries.begin(), boundaries.end(), [](std::int64_t f) { return f < 0; }),
                         boundaries.end());
        boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());
        if (boundaries.empty() || boundaries.front() != 0)
            boundaries.insert(boundaries.begin(), 0);
        if (boundaries.size() > static_cast<std::size_t>(model::slice::kTableSlices))
        {
            c.approx(path + kArrow + "SliceData.grids", std::to_string(boundaries.size()) + " slice points",
                     std::to_string(model::slice::kTableSlices) + " slice points",
                     "clamped to the stock limit of 64 slices", Fw);
            boundaries.resize(static_cast<std::size_t>(model::slice::kTableSlices));
        }
        const std::int64_t endFrame = std::max<std::int64_t>(frames, boundaries.back() + 1);
        boundaries.push_back(endFrame);

        std::vector<Var> arr;
        arr.reserve(boundaries.size());
        for (const std::int64_t f : boundaries)
            arr.push_back(f <= std::numeric_limits<std::int32_t>::max() ? Var::ofInt(static_cast<std::int32_t>(f))
                                                                        : Var::ofInt64(f));
        sl.grids = Var::ofArray(std::move(arr));
        sl.gridCount = in.slices.gridCount;
    }
    sl.windowOffset = in.slices.windowOffset;

    auto& sc = out.scale ? *out.scale : out.scale.emplace();
    sc.type = scaleVar(in.padScale.type, orig.scale ? orig.scale->type : ir::V{});
    sc.keyShift = in.padScale.keyShift;
    sc.windowOffset = in.padScale.windowOffset;

    auto& ms = out.midiScale ? *out.midiScale : out.midiScale.emplace();
    ms.type = scaleVar(in.midiScale.type, orig.midiScale ? orig.midiScale->type : ir::V{});
    ms.position = 60 + in.midiScale.position; // scalePosition = 60 + the degree of pad 1
    ms.rootNote = in.midiScale.rootNote;

    for (std::size_t k = 0; k < in.insertFx.size(); ++k)
    {
        auto& slot = out.insertFx[k];
        auto& fx = slot ? *slot : slot.emplace();
        effectToIr(c, in.insertFx[k], fx, path + kArrow + "FX" + std::to_string(k + 1), true);
    }
    for (std::size_t k = 0; k < in.extraInsertFx.size(); ++k)
        if (in.extraInsertFx[k].type != model::EffectType::Off)
            c.lost(path + kArrow + "FX" + std::to_string(base::kInsertsPerTrack + k + 1),
                   effectLabel(in.extraInsertFx[k].type), "",
                   "SP16:LIVE v5 extra Track FX slot (stock supports 2 inserts)", As);
    auto& sd = out.send ? *out.send : out.send.emplace();
    sd.channel = in.send.channel;
    sd.amount = in.send.amount;
    if (in.send.amountB != 0)
        c.lost(path + kArrow + "SendData.sendAmountB", std::to_string(in.send.amountB), "",
               "SP16:LIVE v5 Track Send B amount (stock supports 1 Send bus)", As);

    auto& l = out.lfo ? *out.lfo : out.lfo.emplace();
    const auto lp = path + kArrow + "LfoData.";
    l.speed = orig.lfo && orig.lfo->speed && *orig.lfo->speed > 1.0 ? in.lfo.speed : in.lfo.speed / 127.0;
    l.depth = in.lfo.depth;
    l.phaseOffset = in.lfo.phaseOffset;
    if (in.lfo.destination.empty())
        l.destination = 0;
    else if (const auto id = lfoId(in.lfo.destination, in))
        l.destination = id;
    else
    {
        c.lost(lp + "destination", in.lfo.destination, "0", "no stock destination id known for it", Doc);
        l.destination = 0;
    }
    l.shape = std::string(spellingOr(in.lfo.shape, kShapes));
    l.triggerMode = std::string(spellingOr(in.lfo.triggerMode, kLfoTriggerModes));
    {
        // Observed: "Pad", "Full" (STEP); FULL & HALF assumed "FullAndHalf"; the spec's "Step"/"Both" when the
        // original used those.
        const bool spec =
            orig.lfo && orig.lfo->triggerOn && (*orig.lfo->triggerOn == "Step" || *orig.lfo->triggerOn == "Both");
        const auto t = in.lfo.triggerOn;
        l.triggerOn = t == model::LfoTriggerOn::Pad    ? std::string("Pad")
                      : t == model::LfoTriggerOn::Step ? std::string(spec ? "Step" : "Full")
                                                       : std::string(spec ? "Both" : "FullAndHalf");
    }
    l.sync = in.lfo.sync;
    l.randomStart = in.lfo.randomSeedCount;
    l.bypass = in.lfo.bypass;

    // MIDI (every track holds it, as the stock).
    const auto& m = in.midi;
    auto& n = out.midiNote ? *out.midiNote : out.midiNote.emplace();
    n.note1 = m.notes[0];
    n.note2 = m.notes[1];
    n.note3 = m.notes[2];
    n.note4 = m.notes[3];
    n.velocity = m.velocity;
    n.length = orig.midiNote && orig.midiNote->length && orig.midiNote->length->t == Var::T::Double
                   ? Var::ofDouble(m.length)
                   : Var::ofInt(static_cast<std::int32_t>(std::lround(m.length * 4.0))); // quarter steps (assumed)
    if (orig.midiNote && orig.midiNote->bypass)
        n.bypass = m.noteBypass;
    else if (m.noteBypass)
        n.bypass = true;

    auto& c1 = out.cc1 ? *out.cc1 : out.cc1.emplace();
    c1.bypass = m.cc1Bypass;
    // A 0–16383 encoding where the original used one (assumed, plan §17), else −8192…8191.
    const bool offset = orig.cc1 && orig.cc1->pitchBend && *orig.cc1->pitchBend > 8191;
    c1.pitchBend = offset ? m.pitchBend + 8192 : m.pitchBend;
    c1.pitchBendActive = m.pitchBendActive;
    c1.aftertouch = m.aftertouch;
    c1.aftertouchActive = m.aftertouchActive;
    for (std::size_t k = 0; k < m.cc1.size(); ++k)
    {
        c1.number[k + 2] = m.cc1[k].cc;
        c1.value[k + 2] = m.cc1[k].value;
        c1.active[k + 2] = m.cc1[k].active;
    }
    auto& c2 = out.cc2 ? *out.cc2 : out.cc2.emplace();
    c2.bypass = m.cc2Bypass;
    for (std::size_t k = 0; k < m.cc2.size(); ++k)
    {
        c2.number[k] = m.cc2[k].cc;
        c2.value[k] = m.cc2[k].value;
        c2.active[k] = m.cc2[k].active;
    }
    auto& o = out.midiOther ? *out.midiOther : out.midiOther.emplace();
    o.bankMsb = m.bankMsb;
    o.bankLsb = m.bankLsb;
    o.program = m.program;
    auto& mm = out.midiMode ? *out.midiMode : out.midiMode.emplace();
    mm.mode = in.type == TrackType::As1 ? 1 : in.type == TrackType::Midi ? 0 : -1;
}

// ── patterns ─────────────────────────────────────────────────────────────────────────────────────────────────────
struct Tally
{
    std::map<std::pair<bool, int>, int> noSlot; // (midi kind, LockSlot) → locks the stock cannot hold
    int changes = 0, cellExtras = 0, clamped = 0, cellVelocity = 0, polymeterPatterns = 0, stepCondProbPatterns = 0;
};

model::Trig trigOf(const StepRecord& rec)
{
    if (rec.programmed())
        return rec.typeFlags == 11 ? model::Trig::Half : rec.typeFlags == 8 ? model::Trig::Param : model::Trig::Full;
    return rec.typeFlags == 8 && rec.hasLocks() ? model::Trig::Param : model::Trig::Off;
}

bool covered(std::span<const LockRule> rules, LockSlot s)
{
    if (s >= LockSlot::Fx1P1 && s <= LockSlot::Fx2P6)
        return true;
    return std::any_of(rules.begin(), rules.end(), [&](const LockRule& r) { return r.target == s; });
}

void setWord(LockWord& w, std::int64_t v, Tally& tally)
{
    constexpr std::int64_t lo = -(1 << 21) + 1, hi = (1 << 21) - 1; // −32768 is the "no lock" sentinel
    auto c = std::clamp(v, lo, hi);
    if (c == kNoLockValue)
        c = kNoLockValue + 1;
    if (c != v)
        ++tally.clamped;
    w.value22 = static_cast<std::int32_t>(c);
    w.empty = false;
}

void clearWord(LockWord& w)
{
    if (! w.empty)
        w = LockWord::none(w.idx);
}

Var patternSteps(const model::Pattern& in, const model::Scene& scene, const ir::Scene* origScene,
                 const ir::Pattern* origPat, int origVersion, Tally& tally)
{
    std::vector<StepRecord> recs;
    if (origPat && origPat->steps && origPat->steps->t == Var::T::Binary)
        if (auto r = readSteps(origPat->steps->bin, origVersion))
            recs = std::move(r.value());
    if (recs.size() != static_cast<std::size_t>(kStepCount * kTrackCount))
        recs.assign(static_cast<std::size_t>(kStepCount * kTrackCount), StepRecord::emptyRecord());

    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const bool midi = isMidi(track.type);
        const bool wasMidi = origScene ? irMidi(origScene->tracks[static_cast<std::size_t>(t)]) : midi;
        const auto rules = midi ? midiLockRules() : sampleLockRules();
        for (int step = 0; step < base::kStepsPerPattern; ++step)
        {
            auto& rec = recs[recordIndex(step, t)];
            const auto& cell = in.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)];
            if (midi != wasMidi) // another kind: the old slot meanings do not apply
                for (auto& w : rec.slots)
                    clearWord(w);
            if (trigOf(rec) != cell.trig)
            {
                if (cell.trig == model::Trig::Off)
                {
                    rec.trigger = kEmptyTrigger;
                    rec.value2 = kEmptyValue2;
                    rec.typeFlags = kEmptyTypeFlags;
                }
                else
                {
                    rec.trigger = t;
                    rec.value2 = step;
                    rec.typeFlags = cell.trig == model::Trig::Half ? 11 : cell.trig == model::Trig::Param ? 8 : 15;
                }
            }
            if (cell.velocity != 127)
                ++tally.cellVelocity;
            if (cell.offset != 0 || cell.retrig != 0)
                ++tally.cellExtras;

            for (const auto& rule : rules)
            {
                auto& w = rec.slots[static_cast<std::size_t>(rule.slot)];
                const auto* lk = in.lock(step, t, rule.target);
                if (lk == nullptr)
                {
                    // A high part goes with its low word only: alone (a word freesp16 does not read) it stays.
                    if (rule.highSlot >= 0 && ! w.empty)
                        clearWord(rec.slots[static_cast<std::size_t>(rule.highSlot)]);
                    clearWord(w);
                    continue;
                }
                if (lk->change != model::LockChange::Revert)
                    ++tally.changes;
                const double v = lk->value;
                switch (rule.codec)
                {
                case LockCodec::Raw:
                    setWord(w, std::llround(v), tally);
                    break;
                case LockCodec::Cents:
                    setWord(w, std::llround(v * 100.0), tally);
                    break;
                case LockCodec::Frames:
                {
                    const auto total = std::max<std::int64_t>(0, std::llround(v));
                    setWord(w, total % kFrameBase, tally);
                    auto& high = rec.slots[static_cast<std::size_t>(rule.highSlot)];
                    if (total / kFrameBase > 0)
                        setWord(high, total / kFrameBase, tally);
                    else
                        clearWord(high);
                    break;
                }
                case LockCodec::Norm127:
                    setWord(w, std::llround(std::clamp(v, 0.0, 127.0) / 127.0 * kValueFull), tally);
                    break;
                case LockCodec::EnvHoldRelease:
                {
                    const double k = std::clamp(std::round(v), 0.0, 128.0);
                    setWord(w,
                            k >= 127.0 ? (k >= 128.0 ? kValueFull : std::llround(126.0 / 127.0 * kValueFull))
                                       : std::llround(k / 127.0 * kValueFull),
                            tally);
                    if (k == 127.0)
                        ++tally.clamped;
                    break;
                }
                case LockCodec::Fx:
                    setWord(w, std::llround(std::clamp(v, 0.0, 1.0) * kValueFull), tally);
                    break;
                case LockCodec::QuarterSteps:
                    setWord(w, std::llround(v * 4.0), tally);
                    break;
                case LockCodec::Offset:
                    setWord(w, std::llround(v * 2.0), tally);
                    break;
                case LockCodec::RetrigSpeed:
                    setWord(w, kRetrigToStock[std::clamp(static_cast<int>(std::lround(v)), 0, 5)], tally);
                    break;
                }
            }
            for (int k = 0; k < kLockWords - kFxFirstSlot; ++k)
            {
                auto& w = rec.slots[static_cast<std::size_t>(kFxFirstSlot + k)];
                const auto target = static_cast<LockSlot>(static_cast<int>(LockSlot::Fx1P1) + k);
                if (const auto* lk = in.lock(step, t, target))
                {
                    if (lk->change != model::LockChange::Revert)
                        ++tally.changes;
                    setWord(w, std::llround(std::clamp(lk->value, 0.0, 1.0) * kValueFull), tally);
                }
                else
                    clearWord(w);
            }
        }
    }
    for (const auto& lk : in.locks)
    {
        const bool midi = isMidi(scene.tracks[lk.track].type);
        if (! covered(midi ? midiLockRules() : sampleLockRules(), lk.slot))
            ++tally.noSlot[{midi, static_cast<int>(lk.slot)}];
    }
    return Var::ofBinary(encodeSteps(recs));
}

Var flags(const std::array<bool, base::kTracks>& v, const ir::V& orig)
{
    const bool ints = orig && orig->t == Var::T::Array && ! orig->a.empty() && orig->a[0].t == Var::T::Int;
    std::vector<Var> a;
    for (const bool b : v)
        a.push_back(ints ? Var::ofInt(b ? 1 : 0) : Var::ofBool(b));
    return Var::ofArray(std::move(a));
}

// ── the project ──────────────────────────────────────────────────────────────────────────────────────────────────
Var quantizeVar(model::QuantizeUnit q, const ir::V& orig)
{
    if (orig && orig->t == Var::T::String)
    {
        const char* n = q == model::QuantizeUnit::Off    ? "Off"
                        : q == model::QuantizeUnit::Step ? "Step"
                        : q == model::QuantizeUnit::Beat ? "Beat"
                        : q == model::QuantizeUnit::Bar  ? "Bar"
                                                         : "Pattern";
        return Var::ofString(styled(n, "QuantizeUnit_", ir::S(orig->s), false));
    }
    // A note length hi/lo bars (observed 1/16, 1/4, 1/1, 4/1; the reading is an assumption).
    switch (q)
    {
    case model::QuantizeUnit::Off:
        return Var::ofInt(0);
    case model::QuantizeUnit::Step:
        return Var::ofInt(static_cast<std::int32_t>(packed(1, 16))); // lint-ok: 1/16
    case model::QuantizeUnit::Beat:
        return Var::ofInt(static_cast<std::int32_t>(packed(1, 4)));
    case model::QuantizeUnit::Bar:
        return Var::ofInt(static_cast<std::int32_t>(packed(1, 1)));
    case model::QuantizeUnit::Pattern:
        return Var::ofInt(static_cast<std::int32_t>(packed(4, 1)));
    }
    return Var::ofInt(0);
}

void afsToIr(const model::AfsSettings& a, ir::B& enabled, ir::S& route, ir::S& send, ir::I& track)
{
    const ir::S oRoute = route, oSend = send;
    enabled = a.enabled;
    route = styled(spellingOr(a.routeMode, kAfsRoutes), "DaveSmithRouteMode_", oRoute, true);
    send = styled(spellingOr(std::clamp(a.sendMode, 0, 1), kAfsSends), "DaveSmithSendMode_", oSend, true);
    track = a.sendTrack;
}

std::unique_ptr<ir::Project> toIr(Ctx& c, const model::Project& p, const ir::Project& orig, int origVersion,
                                  const ExportOptions& o, Tally& tally)
{
    auto outPtr = std::make_unique<ir::Project>(orig);
    auto& out = *outPtr;
    const Samples samples{p, o};
    const auto& s = p.settings;
    auto& pp = out.props;
    pp.masterVolume = s.masterVolume;
    pp.headphoneVolume = s.headphoneVolume;
    pp.sendTrackVolume = s.sendTrackVolume;
    pp.monitorVolume = s.monitorVolume;
    afsToIr(s.afs, pp.afsEnabled, pp.afsRouteMode, pp.afsSendMode, pp.afsSendTrack);
    pp.softLimiter = s.softLimiter;
    pp.playArrangement = s.playArrangement;
    pp.swingRate = std::clamp(
        s.swing, 0,
        75); // confirmed 0–75 (%) scale (observed.json / full.json & EP085_Main_R swingRate / f_1_p0369_swingpercent)
    pp.bpm = s.tempo;
    pp.patternQuantize = quantizeVar(s.patternQuantize, orig.props.patternQuantize);
    pp.padQuantize = quantizeVar(s.padQuantize, orig.props.padQuantize);
    pp.padSequenceStart = s.padStartsSequence;
    pp.sceneIndex = s.currentScene;
    pp.patternIndex = s.currentPattern;
    if (! orig.props.projectFilePath)
        pp.projectFilePath = std::string(); // real files have it; empty reads as absent
    pp.versionNo = 3;
    pp.minorVersionNo = orig.props.minorVersionNo ? *orig.props.minorVersionNo : 1;
    if (s.recQuantize != model::QuantizeUnit::Off)
        c.lost("Project.recQuantize", "on", "", "freesp16's own REC QUANTIZE", As);
    if (s.afs.targetKind == model::AfsTargetKind::Rack)
        c.approx("Project.afs", "Rack " + std::to_string(s.afs.targetRack + 1), "Master",
                 "SP16:LIVE v5 Rack-targeted Prophet-6 AFS (stock targets Master or Track)", As);
    else if (s.afs.targetKind == model::AfsTargetKind::Track && s.afs.targetRack != s.currentScene)
        c.approx("Project.afs",
                 "Rack " + std::to_string(s.afs.targetRack + 1) + " Track " + std::to_string(s.afs.sendTrack + 1),
                 "Track " + std::to_string(s.afs.sendTrack + 1),
                 "SP16:LIVE v5 cross-rack Prophet-6 AFS (stock scopes Track AFS to active scene)", As);
    for (std::size_t k = 0; k < p.extraSendFx.size(); ++k)
        if (p.extraSendFx[k].type != model::EffectType::Off)
            c.lost("Project" + kArrow + "SendFx" + std::to_string(k + 2), effectLabel(p.extraSendFx[k].type), "",
                   "SP16:LIVE v5 extra Send FX slot (stock supports 1 Send FX)", As);
    if (p.sendBFx.type != model::EffectType::Off)
        c.lost("Project" + kArrow + "SendBFx1", effectLabel(p.sendBFx.type), "",
               "SP16:LIVE v5 Send B FX bus (stock supports 1 Send FX bus)", As);
    for (std::size_t k = 0; k < p.extraSendBFx.size(); ++k)
        if (p.extraSendBFx[k].type != model::EffectType::Off)
            c.lost("Project" + kArrow + "SendBFx" + std::to_string(k + 2), effectLabel(p.extraSendBFx[k].type), "",
                   "SP16:LIVE v5 Send B extra FX slot (stock supports 1 Send FX bus)", As);
    if (s.sendBReturnVolume != 100)
        c.lost("Project.sendBReturnVolume", std::to_string(s.sendBReturnVolume), "",
               "SP16:LIVE v5 Send B return volume (stock supports 1 Send FX bus)", As);
    for (std::size_t k = 0; k < p.extraMasterFx.size(); ++k)
        if (p.extraMasterFx[k].type != model::EffectType::Off)
            c.lost("Project" + kArrow + "MasterFx" + std::to_string(k + 2), effectLabel(p.extraMasterFx[k].type), "",
                   "SP16:LIVE v5 extra Master FX slot (stock supports 1 Master FX)", As);

    int unmutedRacks = 0;
    for (int si = 0; si < base::kScenes; ++si)
    {
        const auto& sc = p.scenes[static_cast<std::size_t>(si)];
        auto& isc = out.scenes[static_cast<std::size_t>(si)];
        const ir::Scene* origScene =
            orig.scenes[static_cast<std::size_t>(si)] ? &*orig.scenes[static_cast<std::size_t>(si)] : nullptr;
        if (! isc)
            isc.emplace();
        const auto where = scenePath(si);
        if (! sc.bus.mute)
            ++unmutedRacks;
        if (sc.bus.launchMode == model::LaunchMode::Layered)
            c.lost(where + ".launchMode", "Layered", "Exclusive",
                   "SP16:LIVE v5 multi-rack LaunchMode::Layered (stock scenes are exclusive)", As);
        for (std::size_t k = 0; k < sc.bus.deviceChain.size(); ++k)
            if (sc.bus.deviceChain[k].type != model::EffectType::Off)
                c.lost(where + kArrow + "RackFx" + std::to_string(k + 1), effectLabel(sc.bus.deviceChain[k].type), "",
                       "SP16:LIVE v5 RackBus deviceChain effect (no stock counterpart)", As);
        if (sc.bus.sendB != 0)
            c.lost(where + ".sendB", std::to_string(sc.bus.sendB), "",
                   "SP16:LIVE v5 RackBus Send B level (no stock counterpart)", As);
        isc->props.colour = sc.colour;
        isc->props.name = sc.name;
        isc->props.bpm = sc.bpm ? *sc.bpm : 0.0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& it = isc->tracks[static_cast<std::size_t>(t)];
            if (! it)
                it.emplace();
            trackToIr(c, sc.tracks[static_cast<std::size_t>(t)], *it, samples, trackPath(si, t));
        }
        for (int q = 0; q < base::kPatterns; ++q)
        {
            const auto& pat = sc.patterns[static_cast<std::size_t>(q)];
            auto& ip = isc->patterns[static_cast<std::size_t>(q)];
            const ir::Pattern* origPat = origScene && origScene->patterns[static_cast<std::size_t>(q)]
                                             ? &*origScene->patterns[static_cast<std::size_t>(q)]
                                             : nullptr;
            if (! ip)
                ip.emplace();
            ip->length = pat.length;
            ip->mutes = flags(pat.trackMutes, origPat ? origPat->mutes : ir::V{});
            ip->solos = flags(pat.trackSolos, origPat ? origPat->solos : ir::V{});
            ip->steps = patternSteps(pat, sc, origScene, origPat, origVersion, tally);
            bool hasPolymeter = pat.trackLoops.reset != model::PhaseReset::Free;
            if (! hasPolymeter)
                for (int t = 0; t < base::kTracks; ++t)
                    if (model::trackloop::makeGrid(pat.trackLoops, t, pat.length).isOwn)
                    {
                        hasPolymeter = true;
                        break;
                    }
            if (hasPolymeter)
                ++tally.polymeterPatterns;
            bool hasStepCondProb = false;
            for (int t = 0; t < base::kTracks; ++t)
            {
                const auto ti = static_cast<std::size_t>(t);
                if (pat.stepExtras.trackProb[ti] < 100u || pat.stepExtras.trackCond[ti] != model::StepCondition::Always)
                {
                    hasStepCondProb = true;
                    break;
                }
            }
            if (! hasStepCondProb)
                for (const auto& ov : pat.stepExtras.overrides)
                    if (ov.prob < 100u || ov.cond != model::StepCondition::Always)
                    {
                        hasStepCondProb = true;
                        break;
                    }
            if (hasStepCondProb)
                ++tally.stepCondProbPatterns;
        }
        auto& send = isc->sendFx ? *isc->sendFx : isc->sendFx.emplace();
        effectToIr(c, p.sendFx, send, where + kArrow + "SendFx", false);
        auto& master = isc->masterFx ? *isc->masterFx : isc->masterFx.emplace();
        effectToIr(c, p.masterFx, master, where + kArrow + "MasterFx", false);

        auto& rt = isc->routing ? *isc->routing : isc->routing.emplace();
        const ir::Routing ort = rt;
        rt.assignMode = std::string(*spelling(p.routing.assignMode, kAssignModes));
        if (ort.headphone && ort.headphone->t != Var::T::String)
            rt.headphone = Var::ofInt(p.routing.headphoneSource);
        else
            rt.headphone =
                Var::ofString(std::string(*spelling(std::clamp(p.routing.headphoneSource, 0, 12), kHeadphone)));
        {
            auto name = std::string(*spelling(p.routing.fxMode, kFxModes)); // "EffectModeBoth"
            if (ort.fxMode && ! ort.fxMode->starts_with("EffectMode"))
                name = name.substr(10);
            rt.fxMode = name;
        }
        // Real files hold the AFS settings in every scene.
        afsToIr(s.afs, rt.afsEnabled, rt.afsRouteMode, rt.afsSendMode, rt.afsSendTrack);
        for (std::size_t t = 0; t < rt.output.size(); ++t)
            rt.output[t] = std::string(*spelling(sc.tracks[t].output, kOutputs));
    }
    if (unmutedRacks > 1)
        c.lost("Project.racks", std::to_string(unmutedRacks) + " unmuted racks", "1 active scene",
               "SP16:LIVE v5 concurrent unmuted racks (stock plays one scene at a time)", As);

    if (p.arrangement.sections.size() > static_cast<std::size_t>(kSectionCount))
        c.approx("Arrangement", std::to_string(p.arrangement.sections.size()) + " rows",
                 std::to_string(kSectionCount) + " rows", "clamped to the stock limit of 999 rows", Fw);
    {
        std::vector<SectionRecord> rec(static_cast<std::size_t>(kSectionCount));
        const int count = static_cast<int>(
            std::min<std::size_t>(p.arrangement.sections.size(), static_cast<std::size_t>(kSectionCount)));
        for (int i = 0; i < count; ++i)
        {
            const auto& sec = p.arrangement.sections[static_cast<std::size_t>(i)];
            rec[static_cast<std::size_t>(i)] =
                SectionRecord::pack(sec.scene, sec.pattern, sec.repeats, sec.bpm ? static_cast<float>(*sec.bpm) : 0.0f);
        }
        auto& a = out.arrangement ? *out.arrangement : out.arrangement.emplace();
        a.length = p.arrangement.sections.empty() ? 1 : count;
        a.sections = Var::ofBinary(encodeSections(rec));
    }

    auto& rb = out.ribbon ? *out.ribbon : out.ribbon.emplace();
    for (std::size_t u = 0; u < rb.user.size(); ++u)
        for (std::size_t k = 0; k < rb.user[u].size(); ++k)
        {
            const auto& in = p.ribbon.user[u][k];
            auto& item = rb.user[u][k] ? *rb.user[u][k] : rb.user[u][k].emplace();
            const bool asString = item.target && item.target->t == Var::T::String;
            if (in.target.empty())
                item.target = asString ? Var::ofString("") : Var::ofInt(255);
            else if (asString)
                item.target = Var::ofString(in.target);
            else if (const auto id = lfoId(in.target, model::Track{}))
                item.target = Var::ofInt(static_cast<std::int32_t>(*id));
            else
            {
                c.lost("Ribbon › User " + std::to_string(u + 1) + " › Item " + std::to_string(k + 1) + ".target",
                       in.target, "255", "no stock target id known for it", Ob);
                item.target = Var::ofInt(255);
            }
            item.top = in.top;
            item.bottom = in.bottom;
        }
    rb.pitchTop = p.ribbon.pitchTopCents;
    rb.pitchBottom = p.ribbon.pitchBottomCents;

    auto port = [&](const model::MidiPortSettings& in, std::optional<ir::MidiPort>& dst, const std::string& path)
    {
        auto& m = dst ? *dst : dst.emplace();
        const auto old = m.channels;
        m.clock = in.clock;
        m.startStop = in.startStop;
        m.noteCc = in.noteCc;
        m.songPosition = in.songPosition;
        std::vector<Var> ch;
        for (std::size_t k = 0; k < in.channels.size(); ++k)
        {
            const int v = in.channels[k];
            if (v >= 1 && v <= base::kMidiChannels)
                ch.push_back(Var::ofInt(v - 1));
            else
            {
                c.lost(path + ".channelNo[" + std::to_string(k + 1) + "]", v == 0 ? "OFF" : std::to_string(v), "",
                       "no stock encoding known for it", Doc);
                ch.push_back(old && k < old->a.size() ? old->a[k] : Var::ofInt(static_cast<std::int32_t>(k)));
            }
        }
        m.channels = Var::ofArray(std::move(ch));
    };
    port(p.midi.input, out.midiIn, "MIDI › Input");
    port(p.midi.output, out.midiOut, "MIDI › Output");
    if (! p.midiLearn.empty())
        c.lost("MIDI learn", std::to_string(p.midiLearn.size()) + " controls", "", "freesp16's MIDI learn", As);
    return outPtr;
}

void reportTally(Ctx& c, const Tally& t)
{
    for (const auto& [key, n] : t.noSlot)
        c.lost("Step locks", std::to_string(n) + " locks", "",
               std::string("no stock slot for this parameter on a ") + (key.first ? "MIDI" : "sample") + " track", Fw);
    if (t.changes > 0)
        c.approx("Step locks", std::to_string(t.changes) + " HOLD / GLIDE", "REVERT",
                 "the stock's value-change field is not understood", As);
    if (t.cellVelocity > 0)
        c.lost("Steps", std::to_string(t.cellVelocity) + " step velocities", "",
               "the stock keeps no per-step velocity outside the VELOCITY lock", Fw);
    if (t.cellExtras > 0)
        c.lost("Steps", std::to_string(t.cellExtras) + " micro-timing / per-step retrigger values", "",
               "freesp16's own step settings", As);
    if (t.clamped > 0)
        c.approx("Step locks", std::to_string(t.clamped) + " values", "nearest stock value",
                 "outside the stock encoding", Fw);
    if (t.polymeterPatterns > 0)
        c.lost("Patterns.trackLoops", std::to_string(t.polymeterPatterns) + " patterns", "1/16 global pattern length",
               "SP16:LIVE polymeter/polyrhythm track loops (stock uses uniform 1/16 length)", As);
    if (t.stepCondProbPatterns > 0)
        c.lost("Patterns.stepExtras", std::to_string(t.stepCondProbPatterns) + " patterns", "100% ALWAYS",
               "SP16:LIVE step conditions and probability (no stock counterpart)", As);
}
// What the file holds, in the importer's terms: every scene, track and pattern is written; steps are the trigs
// that sound (not PARAM), notes those on MIDI tracks; locks without a stock slot are counted as dropped.
void countWritten(MigrationReport& r, const model::Project& p, const Samples& samples, const Tally& t)
{
    auto& n = r.counts;
    r.exported = true;
    std::set<std::string> ids;
    for (const auto& sc : p.scenes)
    {
        ++n.scenes;
        for (const auto& tr : sc.tracks)
        {
            ++n.tracks;
            switch (tr.type)
            {
            case model::TrackType::Sample:
                ++n.sampleTracks;
                break;
            case model::TrackType::Thru:
                ++n.thruTracks;
                break;
            case model::TrackType::Midi:
                ++n.midiTracks;
                break;
            case model::TrackType::As1:
                ++n.as1Tracks;
                break;
            default:
                break;
            }
            if (! tr.playback.sample.empty())
                ids.insert(tr.playback.sample);
        }
        for (const auto& pat : sc.patterns)
        {
            ++n.patterns;
            for (std::size_t k = 0; k < pat.cells.size(); ++k)
            {
                const bool midi = sc.tracks[k].type == model::TrackType::Midi;
                for (const auto& cell : pat.cells[k])
                    if (! cell.empty() && cell.trig != model::Trig::Param)
                    {
                        ++n.steps;
                        n.notes += midi ? 1 : 0;
                    }
            }
            n.locks += static_cast<int>(pat.locks.size());
        }
    }
    for (const auto& [key, k] : t.noSlot)
        n.droppedLocks += k;
    n.locks -= n.droppedLocks;
    for (const auto& id : ids)
    {
        ++n.samples;
        n.samplesMissing += samples.url(id) ? 0 : 1;
    }
}
} // namespace

Result<Exported> exportTree(const model::Project& project, const Node* original, const ExportOptions& options)
{
    Exported out;
    Ctx c{out.report};
    auto origPtr = std::make_unique<ir::Project>();
    auto refPtr = std::make_unique<ir::Project>();
    int origVersion = 3;
    if (original != nullptr)
    {
        MigrationReport scratch;
        if (auto r = ir::readInto(*original, *origPtr, scratch); ! r)
            return r.error();
        if (const auto versionNo = origPtr->props.versionNo;
            versionNo && stepLayout(static_cast<int>(*versionNo)) != nullptr)
            origVersion = static_cast<int>(*versionNo);
        // The reference: the original as the project's import saw it, in IR the same way.
        auto again = importTree(*original, options.reimport);
        if (! again)
            return again.error();
        MigrationReport refReport;
        Ctx rc{refReport};
        Tally refTally;
        refPtr = toIr(rc, *again.value().project, *origPtr, origVersion, options, refTally);
        out.tree = *original;
    }
    else
        out.tree.type = "ProjectData";

    Tally tally;
    auto irPtr = toIr(c, project, *origPtr, origVersion, options, tally);
    if (original != nullptr)
    {
        ir::restoreUnchanged(*irPtr, *refPtr, *origPtr);
        if (origVersion != 3)
        {
            // Older StepData: every blob is written as version 3 (the layout the firmware writes).
            for (std::size_t s = 0; s < irPtr->scenes.size(); ++s)
            {
                auto& scene = irPtr->scenes[s];
                if (! scene)
                    continue;
                const auto& origScene = origPtr->scenes[s];
                if (! origScene)
                    continue;
                for (std::size_t q = 0; q < scene->patterns.size(); ++q)
                {
                    auto& pat = scene->patterns[q];
                    const auto& op = origScene->patterns[q];
                    if (pat && op && pat->steps && op->steps && *pat->steps == *op->steps)
                        if (auto r = readSteps(op->steps->bin, origVersion))
                            pat->steps = Var::ofBinary(encodeSteps(r.value()));
                }
            }
            c.approx("Project.versionNo", "version " + std::to_string(origVersion), "3",
                     "the step data is written in the current layout", Fw);
            irPtr->props.versionNo = 3;
        }
    }
    reportTally(c, tally);
    countWritten(out.report, project, Samples{project, options}, tally);
    ir::write(*irPtr, out.tree);
    return out;
}

Result<std::vector<std::byte>> exportPrj(const model::Project& project, std::span<const std::byte> original,
                                         const ExportOptions& options, MigrationReport* report)
{
    std::optional<Node> tree;
    if (! original.empty())
    {
        auto t = readContainer(original);
        if (! t)
            return t.error();
        tree = std::move(t.value());
    }
    auto e = exportTree(project, tree ? &*tree : nullptr, options);
    if (! e)
        return e.error();
    if (report != nullptr)
        *report = std::move(e.value().report);
    return writeContainer(e.value().tree);
}
} // namespace services::interop::sp16
