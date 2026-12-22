#include "services/interop/sp16/Importer.h"

#include "model/Scales.h"
#include "model/SliceTable.h"
#include "params/Params.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockNames.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <memory>

namespace services::interop::sp16
{
namespace
{
using namespace names;
namespace sc = model::scales;
using model::LockSlot;
constexpr auto Fw = Evidence::Firmware, Ob = Evidence::Observed, Doc = Evidence::Documented, As = Evidence::Assumed;
const std::string kArrow = " › ";

// clang-format off
constexpr LockRule kSample[] = {
    {0, LockSlot::Pitch, LockCodec::Cents, -1, Ob, "PITCH"},
    {1, LockSlot::Start, LockCodec::Frames, 16, Doc, "START"},
    {2, LockSlot::LoopStart, LockCodec::Frames, 17, Doc, "LOOP START"},
    {3, LockSlot::Length, LockCodec::Frames, 18, Doc, "LENGTH"},
    {4, LockSlot::Velocity, LockCodec::Raw, -1, As, "VELOCITY"},
    {5, LockSlot::Attack, LockCodec::Norm127, -1, Ob, "ATTACK"},
    {6, LockSlot::Hold, LockCodec::EnvHoldRelease, -1, Ob, "HOLD"},
    {7, LockSlot::Release, LockCodec::EnvHoldRelease, -1, Ob, "RELEASE"},
    {8, LockSlot::LfoSpeed, LockCodec::Norm127, -1, Fw, "LFO SPEED"}, // fn_00309cfc
    {9, LockSlot::LfoDepth, LockCodec::Raw, -1, Fw, "LFO DEPTH"},      // fn_0030a2b0
    {10, LockSlot::Offset, LockCodec::Offset, -1, Fw, "OFFSET"},
    {11, LockSlot::RetriggerCount, LockCodec::Raw, -1, Ob, "RETRIGGER COUNT"},
    {12, LockSlot::RetriggerSpeed, LockCodec::RetrigSpeed, -1, Fw, "RETRIGGER SPEED"},
    {13, LockSlot::SendAmount, LockCodec::Raw, -1, Ob, "SEND"},
    {14, LockSlot::Pan, LockCodec::Raw, -1, Ob, "PAN"},
    {15, LockSlot::Volume, LockCodec::Raw, -1, Ob, "VOLUME"},
    {21, LockSlot::Reverse, LockCodec::Raw, -1, As, "REVERSE"},
    {22, LockSlot::Slice, LockCodec::Raw, -1, As, "SLICE"},
};
// FW fn_00354924 / fn_003533bc (plan §11.2): the slot meanings on MIDI/AS-1 tracks; value codecs of PB and LENGTH open.
constexpr LockRule kMidi[] = {
    {0, LockSlot::MidiNote, LockCodec::Raw, -1, Fw, "NOTE"},
    {1, LockSlot::Note2, LockCodec::Raw, -1, Fw, "NOTE2"},
    {2, LockSlot::Note3, LockCodec::Raw, -1, Fw, "NOTE3"},
    {3, LockSlot::Note4, LockCodec::Raw, -1, Fw, "NOTE4"},
    {4, LockSlot::MidiVelocity, LockCodec::Raw, -1, Fw, "VELOCITY"}, // 0 = OFF (fn_0030ba98)
    {5, LockSlot::PitchBend, LockCodec::Raw, -1, As, "PITCH BEND"},
    {6, LockSlot::MidiLength, LockCodec::QuarterSteps, -1, As, "LENGTH"},
    {7, LockSlot::Aftertouch, LockCodec::Raw, -1, Fw, "AFTER TOUCH"},
    // 8–12: the LFO and SEQUENCE rows every track shares (fn_00354924 groups 4 / 5, fn_001901b8), as on sample tracks.
    {8, LockSlot::LfoSpeed, LockCodec::Norm127, -1, Fw, "LFO SPEED"},
    {9, LockSlot::LfoDepth, LockCodec::Raw, -1, Fw, "LFO DEPTH"},
    {10, LockSlot::Offset, LockCodec::Offset, -1, Fw, "OFFSET"},
    {11, LockSlot::RetriggerCount, LockCodec::Raw, -1, Fw, "RETRIGGER COUNT"},
    {12, LockSlot::RetriggerSpeed, LockCodec::RetrigSpeed, -1, Fw, "RETRIGGER SPEED"},
    {13, LockSlot::Cc1P3, LockCodec::Raw, -1, Fw, "CC1 P3"},
    {14, LockSlot::Cc1P4, LockCodec::Raw, -1, Fw, "CC1 P4"},
    {15, LockSlot::Cc1P5, LockCodec::Raw, -1, Fw, "CC1 P5"},
    {16, LockSlot::Cc1P6, LockCodec::Raw, -1, Fw, "CC1 P6"},
    {17, LockSlot::Cc2P1, LockCodec::Raw, -1, Fw, "CC2 P1"},
    {18, LockSlot::Cc2P2, LockCodec::Raw, -1, Fw, "CC2 P2"},
    {19, LockSlot::Cc2P3, LockCodec::Raw, -1, Fw, "CC2 P3"},
    {20, LockSlot::Cc2P4, LockCodec::Raw, -1, Fw, "CC2 P4"},
    {21, LockSlot::Cc2P5, LockCodec::Raw, -1, Fw, "CC2 P5"},
    {22, LockSlot::Cc2P6, LockCodec::Raw, -1, Fw, "CC2 P6"},
};
// clang-format on
bool isMidi(model::TrackType t)
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

std::string loose(std::string_view s)
{
    std::string out;
    for (const char c : s)
        if (c != ' ' && c != '_' && c != '-')
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

double finiteClamp(double v, double lo, double hi, double fallback) noexcept
{
    if (! std::isfinite(v))
        return std::clamp(fallback, lo, hi);
    return std::clamp(v, lo, hi);
}

std::string fmt(double v)
{
    char b[32];
    std::snprintf(b, sizeof b, "%.10g", v);
    return b;
}

// ── the rule context ─────────────────────────────────────────────────────────────────────────────────────────────
struct Ctx
{
    MigrationReport& r;

    void approx(const std::string& path, std::string stock, std::string mapped, std::string rule, Evidence e)
    {
        r.add(Severity::Approx, path, std::move(stock), std::move(mapped), std::move(rule), e);
    }
    void lost(const std::string& path, std::string stock, std::string rule, Evidence e)
    {
        r.add(Severity::Lost, path, std::move(stock), "default", std::move(rule), e);
    }
    void info(const std::string& path, std::string stock, std::string mapped, std::string rule, Evidence e)
    {
        r.add(Severity::Info, path, std::move(stock), std::move(mapped), std::move(rule), e);
    }

    template <typename T>
    void integer(const ir::I& p, T& out, std::int64_t lo, std::int64_t hi, const std::string& path, Evidence e)
    {
        if (! p)
            return;
        const std::int64_t raw = p.value_or(0);
        const auto v = std::clamp(raw, lo, hi);
        if (v != raw)
            approx(path, "int " + std::to_string(raw), std::to_string(v),
                   "clamped to " + std::to_string(lo) + "…" + std::to_string(hi), e);
        out = static_cast<T>(v);
    }
    void flag(const ir::B& p, bool& out)
    {
        if (p)
            out = *p;
    }
    void number(const ir::D& p, double& out, double lo, double hi, const std::string& path, Evidence e)
    {
        if (! p)
            return;
        const double raw = p.value_or(out);
        const auto v = finiteClamp(raw, lo, hi, out);
        if (! std::isfinite(raw))
            approx(path, "double " + fmt(raw), fmt(v), "non-finite value replaced with default", e);
        else if (v != raw)
            approx(path, "double " + fmt(raw), fmt(v), "clamped to " + fmt(lo) + "…" + fmt(hi), e);
        out = v;
    }
    template <typename E, std::size_t N>
    void named(const ir::S& p, E& out, const Name<E> (&table)[N], std::initializer_list<std::string_view> prefixes,
               const std::string& path, Evidence e)
    {
        if (! p)
            return;
        if (auto v = lookup(*p, table, prefixes))
            out = *v;
        else
            lost(path, "string \"" + *p + "\"", "unknown name", e);
    }
};

// A packed (hi << 16 | lo) int with both halves > 0.
std::optional<std::pair<int, int>> packedRatio(std::int64_t v)
{
    if (v <= 0xFFFF || v > 0x7FFFFFFF)
        return std::nullopt;
    const int hi = static_cast<int>(v >> 16),
              lo = static_cast<int>(v & 0xFFFF); // lint-ok: a 16-bit half of a packed int
    if (hi <= 0 || lo <= 0)
        return std::nullopt;
    return std::pair{hi, lo};
}

void quantize(Ctx& c, const ir::V& p, model::QuantizeUnit& out, const std::string& path)
{
    if (! p)
        return;
    if (p->t == Var::T::String)
    {
        if (auto v = lookup(p->s, kQuantize, {"QuantizeUnit_", "Quantize_"}))
            out = *v;
        else
            c.lost(path, describe(*p), "unknown name", Ob);
        return;
    }
    const auto i = asInt(*p);
    if (! i)
    {
        c.lost(path, describe(*p), "expected a packed ratio or a name", Ob);
        return;
    }
    if (*i == 0)
    {
        out = model::QuantizeUnit::Off;
        return;
    }
    if (auto r = packedRatio(*i))
    {
        // A note length hi/lo bars (the observed values 1/16, 1/4, 1/1, 4/1); the reading is an assumption.
        const auto [hi, lo] = *r;
        if (hi == 1 && lo == 16) // lint-ok: the note length 1/16
            out = model::QuantizeUnit::Step;
        else if (hi == 1 && lo == 4)
            out = model::QuantizeUnit::Beat;
        else if (hi == lo)
            out = model::QuantizeUnit::Bar;
        else if (hi > lo)
            out = model::QuantizeUnit::Pattern;
        else
            c.lost(path, describe(*p), "quantize " + std::to_string(hi) + "/" + std::to_string(lo) + " unknown", As);
        return;
    }
    c.lost(path, describe(*p), "unknown value", As);
}

double envIndex(double n, bool infinite)
{
    if (! std::isfinite(n) || ! (n > 0.0))
        return 0.0;
    if (n >= 1.0)
        return infinite ? 128.0 : 127.0;
    return std::min(127.0, std::floor(n * 127.0 + 0.5));
}

// ── pass 2: the nodes ────────────────────────────────────────────────────────────────────────────────────────────
void mapEffect(Ctx& c, const ir::Effect& in, model::EffectSlot& out, const std::string& path, bool insert)
{
    c.named(in.type, out.type, kEffects, {"FxType_", "EffectType_"}, path + ".effectType", Ob);
    if (in.type && out.type == EffectType::VintagePitch)
        c.approx(path + ".effectType", "string \"" + *in.type + "\"", "VINTAGE PITCH", "freesp16's own effect", As);
    if (in.params)
    {
        const auto& a = in.params->a;
        if (a.size() != out.params.size())
            c.lost(path + ".params", describe(*in.params), "expected 6 [name, value] pairs", Ob);
        else
            for (std::size_t k = 0; k < a.size(); ++k)
            {
                const auto& pair = a[k];
                const auto v = pair.t == Var::T::Array && pair.a.size() == 2 ? asNumber(pair.a[1]) : std::nullopt;
                const auto knob = path + ".params[" + std::to_string(k + 1) + "]";
                if (! v)
                {
                    c.lost(knob, describe(pair), "expected [name, value]", Ob);
                    continue;
                }
                const double raw = v.value_or(out.params[k]);
                const double clamped = finiteClamp(raw, 0.0, 1.0, out.params[k]);
                if (! std::isfinite(raw))
                    c.approx(knob, "double " + fmt(raw), fmt(clamped), "non-finite value replaced with default", Ob);
                else if (clamped != raw)
                    c.approx(knob, "double " + fmt(raw), fmt(clamped), "clamped to 0…1", Ob);
                out.params[k] = clamped;
                if (pair.a[0].t != Var::T::String || pair.a[0].s != "None")
                    c.info(knob, describe(pair.a[0]), "", "parameter name not used (kept in the source)", Ob);
            }
    }
    c.flag(in.sync, out.sync);
    c.flag(in.lookAhead, out.lookAhead);
    if (insert)
        c.flag(in.bypass, out.bypass);
    // Send/Master: the stock stores bBypass but never reads it (FX-046): the slot stays on.

    // Options: the observed strings, else the documented ints.
    auto option = [&](const ir::S& s, int which, int& dest)
    {
        if (! s)
            return false;
        std::optional<int> v;
        switch (out.type)
        {
        case EffectType::MultiModeFilter:
            v = which == 1 ? lookup(*s, kMmf1, {}) : lookup(*s, kMmf2, {});
            break;
        case EffectType::LoFi:
            v = which == 1 ? lookup(*s, kLoFi1, {}) : lookup(*s, kLoFi2, {});
            break;
        case EffectType::ParametricEq2:
            v = lookup(*s, kEqBand, {});
            break;
        case EffectType::Ducker:
            if (which == 1 && s->starts_with("SourceTrack"))
            {
                const int n = std::atoi(s->c_str() + 11);
                if (n >= 1 && n <= base::kTracks)
                    v = n - 1;
            }
            break;
        default:
            break;
        }
        if (v)
            dest = *v;
        else if (*s != "FilterTypeOff")
            c.info(path + ".bType" + std::to_string(which), "string \"" + *s + "\"", "",
                   "option of another effect type (kept in the source)", Ob);
        return true;
    };
    if (! option(in.option1, 1, out.type1))
        c.integer(in.type1, out.type1, 0, 255, path + ".type1", As);
    if (! option(in.option2, 2, out.type2))
        c.integer(in.type2, out.type2, 0, 255, path + ".type2", As);
}

model::TrackType trackType(Ctx& c, const ir::Track& t, const std::string& path)
{
    // A plain value, not a copied optional: GCC 13 at -O3 (armel) reports a copied std::optional as
    // maybe-uninitialized.
    std::int64_t modeValue = -1;
    const std::int64_t* mode = nullptr;
    if (t.midiMode && t.midiMode->mode)
    {
        modeValue = *t.midiMode->mode;
        mode = &modeValue;
    }
    const std::string m = t.props.trackMode ? *t.props.trackMode : "Sample";
    const std::string_view name = std::string_view(m).starts_with("TrackMode_") ? std::string_view(m).substr(10) : m;
    if (name == "Sample" || name == "Thru")
    {
        if (mode && *mode != -1)
            c.info(path + ".midimode", "int " + std::to_string(*mode), "",
                   "ignored on a " + std::string(name) + " track", Fw);
        return name == "Sample" ? model::TrackType::Sample : model::TrackType::Thru;
    }
    if (name == "Midi")
    {
        if (mode && *mode == 1)
            return model::TrackType::As1;
        if (mode && *mode != 0)
            c.approx(path + ".midimode", "int " + std::to_string(*mode), "MIDI", "not a MIDI mode (0 MIDI, 1 AS-1)",
                     Fw);
        return model::TrackType::Midi;
    }
    if (name == "Instrument") // v1's exporter wrote this for AS-1
    {
        c.approx(path + ".trackMode", "string \"Instrument\"", "TORAIZ AS-1", "written by freesp16 1.x", Doc);
        return model::TrackType::As1;
    }
    c.lost(path + ".trackMode", "string \"" + m + "\"", "unknown track mode", Fw);
    return model::TrackType::Sample;
}

void mapMidi(Ctx& c, const ir::Track& t, model::TrackType type, model::MidiTrack& m, const std::string& path)
{
    if (const auto& n = t.midiNote)
    {
        const auto p = path + kArrow + "MidiNoteData.";
        c.integer(n->note1, m.notes[0], 0, 119, p + "note1", Ob);
        c.integer(n->note2, m.notes[1], -127, 127, p + "note2", Ob);
        c.integer(n->note3, m.notes[2], -127, 127, p + "note3", Ob);
        c.integer(n->note4, m.notes[3], -127, 127, p + "note4", Ob);
        c.integer(n->velocity, m.velocity, 0, 127, p + "velocity", Ob);
        c.flag(n->bypass, m.noteBypass);
        if (n->length)
        {
            if (n->length->t == Var::T::Double)
            {
                const double v = n->length->d;
                const double clamped = finiteClamp(v, 0.25, 64.0, m.length);
                if (! std::isfinite(v))
                    c.approx(p + "length", "double " + fmt(v), fmt(clamped), "non-finite value replaced with default",
                             Ob);
                else if (clamped != v)
                    c.approx(p + "length", "double " + fmt(v), fmt(clamped), "clamped to 0.25…64", Ob);
                m.length = clamped;
            }
            else if (const auto q = asInt(*n->length))
                m.length = std::clamp(static_cast<double>(*q) / 4.0, 0.25, 64.0); // quarter steps (assumed)
            else
                c.lost(p + "length", describe(*n->length), "expected a number", Ob);
        }
    }
    if (const auto& cc = t.cc1)
    {
        const auto p = path + kArrow + "MidiCc1Data.";
        c.flag(cc->bypass, m.cc1Bypass);
        if (cc->pitchBend && *cc->pitchBend > 8191 && *cc->pitchBend <= 16383)
        {
            m.pitchBend = static_cast<int>(*cc->pitchBend - 8192); // a 0–16383 encoding (assumed)
            c.approx(p + "pitchBendValue", "int " + std::to_string(*cc->pitchBend), std::to_string(m.pitchBend),
                     "read as 0…16383 centred on 8192", As);
        }
        else
            c.integer(cc->pitchBend, m.pitchBend, -8192, 8191, p + "pitchBendValue", Ob);
        c.flag(cc->pitchBendActive, m.pitchBendActive);
        c.integer(cc->aftertouch, m.aftertouch, 0, 127, p + "afterTouchValue", Ob);
        c.flag(cc->aftertouchActive, m.aftertouchActive);
        for (std::size_t k = 0; k < m.cc1.size(); ++k)
        {
            const auto n = std::to_string(k + 3);
            c.integer(cc->number[k + 2], m.cc1[k].cc, 0, 127, p + "param" + n + "CcNo", Ob);
            c.integer(cc->value[k + 2], m.cc1[k].value, 0, 127, p + "param" + n + "Value", Ob);
            c.flag(cc->active[k + 2], m.cc1[k].active);
        }
    }
    if (const auto& cc = t.cc2)
    {
        const auto p = path + kArrow + "MidiCc2Data.";
        c.flag(cc->bypass, m.cc2Bypass);
        for (std::size_t k = 0; k < m.cc2.size(); ++k)
        {
            const auto n = std::to_string(k + 1);
            c.integer(cc->number[k], m.cc2[k].cc, 0, 127, p + "param" + n + "CcNo", Ob);
            c.integer(cc->value[k], m.cc2[k].value, 0, 127, p + "param" + n + "Value", Ob);
            c.flag(cc->active[k], m.cc2[k].active);
        }
    }
    if (const auto& o = t.midiOther)
    {
        // 0–127, always sent: stock 0 is a real bank/program (I5). −1 is the documented "none" of older writers: an
        // approximation on a MIDI / AS-1 track, where it is sent; on a Sample / Thru track nothing is sent either way.
        const auto p = path + kArrow + "MidiOtherData.";
        const bool sent = type == model::TrackType::Midi || type == model::TrackType::As1;
        auto byte = [&](const ir::I& v, int& out, const char* name)
        {
            if (v && *v == -1)
            {
                out = 0;
                if (sent)
                    c.approx(p + name, "int -1", "0", "no OFF: the firmware always sends bank and program", Fw);
                else
                    c.info(p + name, "int -1", "0", "no OFF (not sent on this track type)", Fw);
            }
            else
                c.integer(v, out, 0, 127, p + name, Ob);
        };
        byte(o->bankMsb, m.bankMsb, "bankselmsb");
        byte(o->bankLsb, m.bankLsb, "banksellsb");
        byte(o->program, m.program, "programchange");
    }
}

void mapTrack(Ctx& c, const ir::Track& t, model::Track& out, model::Project& project, const std::string& path,
              std::map<std::string, std::string>& sampleIds, const ImportOptions& options)
{
    const auto& tp = t.props;
    c.named(tp.triggerMode, out.triggerMode, kTriggerModes, {"TriggerMode_"}, path + ".triggerMode", Ob);
    if (tp.chokeGroup && *tp.chokeGroup == -1)
        out.chokeGroup = 0;
    else
        c.integer(tp.chokeGroup, out.chokeGroup, 0, 8, path + ".chokeGroup", Ob);
    c.integer(tp.volume, out.volume, 0, 127, path + ".volume", Doc);
    c.integer(tp.pan, out.pan, -64, 64, path + ".pan", Doc);
    c.flag(tp.solo, out.solo);
    c.flag(tp.mute, out.mute);
    if (tp.colour && *tp.colour != -1)
        c.integer(tp.colour, out.colour, 0, model::kPaletteColours - 1, path + ".colourIndex", Doc);
    if (tp.instrument)
        out.category = *tp.instrument == "Off" ? std::string() : *tp.instrument;
    if (tp.assignableOutCh)
        c.named(tp.assignableOutCh, out.output, kOutputs, {"OutputAssign_"}, path + ".assignableOutCh", As);

    if (const auto& pb = t.playback)
    {
        const auto p = path + kArrow + "PlaybackData.";
        constexpr std::int64_t kMaxFrames = 2'000'000'000;
        c.integer(pb->start, out.playback.start, 0, kMaxFrames, p + "startSample", Doc);
        c.integer(pb->loopStart, out.playback.loopStart, 0, kMaxFrames, p + "loopStartSample", Doc);
        c.integer(pb->length, out.playback.length, 0, kMaxFrames, p + "lengthSample", Doc);
        c.flag(pb->loop, out.playback.loop);
        c.flag(pb->reverse, out.playback.reverse);
        c.integer(pb->pitchCent, out.playback.pitchCents, -2400, 2400, p + "pitchCent", Doc);
        c.named(pb->stretchMode, out.playback.stretch, kStretch, {"StretchMode_", "TimeStretchMode_"},
                p + "stretchMode", Ob);
        c.flag(pb->bypass, out.playback.bypass);
        if (pb->url && ! pb->url->empty())
        {
            auto it = sampleIds.find(*pb->url);
            if (it == sampleIds.end())
            {
                std::optional<model::SampleRef> resolved =
                    options.samples ? options.samples(*pb->url, c.r) : std::nullopt;
                ++c.r.counts.samples;
                model::SampleRef ref;
                if (resolved)
                    ref = std::move(*resolved);
                else
                {
                    ++c.r.counts.samplesMissing;
                    const auto slash = pb->url->find_last_of('/');
                    ref = model::SampleRef{"sp16:" + *pb->url,
                                           *pb->url,
                                           slash == std::string::npos ? *pb->url : pb->url->substr(slash + 1),
                                           {}};
                    c.lost(p + "audioSourceUrl", "string \"" + *pb->url + "\"", "sample not found (kept as missing)",
                           Ob);
                }
                if (project.sample(ref.id) == nullptr)
                    project.samples.push_back(ref);
                it = sampleIds.emplace(*pb->url, ref.id).first;
            }
            out.playback.sample = it->second;
        }
    }
    if (const auto& e = t.ampEnv)
    {
        // Stock: k/127 for all three; the model: attack k/127, hold/release k/128 with 1 = INFINITY (128).
        const auto ep = path + kArrow + "AmpEnvelopeData.";
        if (e->attack)
        {
            const double raw = e->attack.value_or(out.ampEnv.attack);
            if (! std::isfinite(raw))
                c.approx(ep + "attackNorm", "double " + fmt(raw), fmt(out.ampEnv.attack),
                         "non-finite value replaced with default", Ob);
            else
                out.ampEnv.attack = envIndex(raw, false) / 127.0;
        }
        if (e->hold)
        {
            const double raw = e->hold.value_or(out.ampEnv.hold);
            if (! std::isfinite(raw))
                c.approx(ep + "holdNorm", "double " + fmt(raw), fmt(out.ampEnv.hold),
                         "non-finite value replaced with default", Ob);
            else
                out.ampEnv.hold = envIndex(raw, true) / 128.0;
        }
        if (e->release)
        {
            const double raw = e->release.value_or(out.ampEnv.release);
            if (! std::isfinite(raw))
                c.approx(ep + "releaseNorm", "double " + fmt(raw), fmt(out.ampEnv.release),
                         "non-finite value replaced with default", Ob);
            else
                out.ampEnv.release = envIndex(raw, true) / 128.0;
        }
        const auto p = ep;
        c.integer(e->volume, out.ampEnv.volume, 0, 127, p + "volumeIndex", Ob);
        c.flag(e->sync, out.ampEnv.sync);
        c.flag(e->velocitySensitive, out.ampEnv.velocitySensitive);
        c.flag(e->retrigger, out.ampEnv.retrigger);
        c.named(e->attackCurve, out.ampEnv.attackCurve, kCurves, {"EnvelopeCurve_", "Curve_"}, p + "attackCurveType",
                Ob);
        c.named(e->releaseCurve, out.ampEnv.releaseCurve, kCurves, {"EnvelopeCurve_", "Curve_"}, p + "releaseCurveType",
                Ob);
        c.flag(e->bypass, out.ampEnv.bypass);
    }
    if (const auto& s = t.seq)
    {
        const auto p = path + kArrow + "SequencerData.";
        c.integer(s->retriggerCount, out.seq.retriggerCount, 1, 16, p + "retriggerCount", As);
        if (const auto& v = s->retriggerSpeed)
        {
            const auto i = asInt(*v);
            if (const auto r = i ? packedRatio(*i) : std::nullopt)
            {
                // (1, n): 1/n of a step (observed 1/4 by default).
                constexpr int kDenominators[] = {8, 6, 4, 3, 2, 1};
                const auto it = std::find(std::begin(kDenominators), std::end(kDenominators), r->second);
                if (r->first == 1 && it != std::end(kDenominators))
                    out.seq.retriggerSpeed = static_cast<int>(it - std::begin(kDenominators));
                else
                    c.lost(p + "retriggerSpeed", describe(*v), "unknown step fraction", As);
            }
            else if (i && *i >= 0 && *i <= 5)
                out.seq.retriggerSpeed = static_cast<int>(*i);
            else if (! (i && *i == -1))
                c.lost(p + "retriggerSpeed", describe(*v), "unknown value", As);
        }
        if (s->offset) // the stock's 1/48 steps (FW fn_0019401c) → 1/24
            c.integer(ir::I{*s->offset / 2}, out.seq.offset, -24, 24, p + "offset", Fw);
        if (const auto& v = s->stepShiftArea)
        {
            if (v->t == Var::T::String)
                c.named(ir::S(v->s), out.seq.stepShiftArea, kShiftAreas, {"StepShiftArea_", "ShiftArea_"},
                        p + "stepShiftArea", As);
            else if (const auto i = asInt(*v); i && (*i == 0 || *i == 1))
                out.seq.stepShiftArea = static_cast<int>(*i);
            else if (! (i && *i == -1)) // −1: none, the default (ALL)
                c.lost(p + "stepShiftArea", describe(*v), "unknown value", Ob);
        }
        c.integer(s->transpose, out.seq.transpose, -24, 24, p + "transpose",
                  Fw); // every kind: added to the MIDI note (fn_0014d788)
    }
    if (const auto& s = t.slice)
    {
        const auto p = path + kArrow + "SliceData.";
        c.integer(s->gridCount, out.slices.gridCount, 0, 64, p + "nGrids", Doc);
        if (s->grids && ! s->grids->a.empty())
        {
            // Manual slices: their boundaries in frames, ascending from 0 to the sample end (FW fn_0032c00c). Kept
            // as grid point 0 and the others added points (domain/SliceEdits.h's encoding).
            std::vector<std::int64_t> pairs;
            std::int64_t last = -1;
            bool ok = s->grids->a.size() >= 2 && s->grids->a.size() <= model::slice::kTableSlices + 1;
            for (std::size_t k = 0; ok && k < s->grids->a.size(); ++k)
            {
                const auto f = asInt(s->grids->a[k]);
                ok = f && *f > last && (k > 0 || *f == 0);
                last = f ? *f : last;
                if (ok && k > 0 && k + 1 < s->grids->a.size())
                    pairs.insert(pairs.end(), {model::slice::kAddedTag, *f});
            }
            if (ok)
            {
                out.slices.gridCount = 1;
                out.slices.grids = std::move(pairs);
            }
            else
                c.lost(p + "grids", describe(*s->grids), "not ascending frames from 0 (kept in the source)", Fw);
        }
        c.integer(s->windowOffset, out.slices.windowOffset, -100000, 100000, p + "windowOffset", Doc);
    }
    auto scaleType = [&](const ir::V& v, int& dest, const std::string& p)
    {
        if (! v)
            return;
        if (v->t == Var::T::String)
        {
            const auto want = loose(v->s.starts_with("ScaleType_") ? std::string_view(v->s).substr(10)
                                    : v->s.starts_with("Scale_")   ? std::string_view(v->s).substr(6)
                                                                   : std::string_view(v->s));
            for (std::size_t k = 0; k < std::size(kScales); ++k)
                if (loose(kScales[k]) == want || (k == 0 && want == "chroma"))
                {
                    dest = static_cast<int>(k);
                    return;
                }
            c.lost(p, describe(*v), "unknown scale", Ob);
        }
        else if (const auto i = asInt(*v); i && *i >= 0 && *i < static_cast<int>(std::size(kScales)))
        {
            dest = static_cast<int>(*i);
            if (*i != 0)
                c.approx(p, describe(*v), std::string(kScales[*i]), "scale number read in the manual's order", As);
        }
        else
            c.lost(p, describe(*v), "unknown scale", As);
    };
    if (const auto& s = t.scale)
    {
        const auto p = path + kArrow + "ScaleSetting.";
        scaleType(s->type, out.padScale.type, p + "scaleType");
        c.integer(s->keyShift, out.padScale.keyShift, -12, 12, p + "keyShift", As);
        c.integer(s->windowOffset, out.padScale.windowOffset, sc::kMinWindow, sc::kMaxWindow, p + "windowOffset", Fw);
    }
    if (const auto& s = t.midiScale)
    {
        const auto p = path + kArrow + "ScaleSettingMidi.";
        scaleType(s->type, out.midiScale.type, p + "scaleTypeMidi");
        // scalePosition 36…72: 60 + the degree of pad 1 (FW fn_002c5514; out of range → 60, fn_002c4254).
        if (s->position)
            c.integer(ir::I{*s->position - 60}, out.midiScale.position, sc::kMinWindow, sc::kMaxWindow,
                      p + "scalePosition", Fw);
        c.integer(s->rootNote, out.midiScale.rootNote, 0, 119, p + "rootNote", Ob);
    }
    for (std::size_t k = 0; k < out.insertFx.size(); ++k)
        if (const auto& fx = t.insertFx[k])
            mapEffect(c, *fx, out.insertFx[k], path + kArrow + "FX" + std::to_string(k + 1), true);
    if (const auto& s = t.send)
    {
        const auto p = path + kArrow + "SendData.";
        c.integer(s->channel, out.send.channel, 0, 1, p + "sendChannel", Doc);
        c.integer(s->amount, out.send.amount, 0, 127, p + "sendAmount", Doc);
    }
    if (const auto& l = t.lfo)
    {
        const auto p = path + kArrow + "LfoData.";
        if (l->speed)
        {
            // Real files store the speed as k/127 (the observed default 21/127).
            const double v = *l->speed >= 0.0 && *l->speed <= 1.0 ? *l->speed * 127.0 : *l->speed;
            c.number(ir::D(v), out.lfo.speed, 0.0, 127.0, p + "speed", Ob);
        }
        c.integer(l->depth, out.lfo.depth, 0, 127, p + "depth", Doc);
        c.integer(l->phaseOffset, out.lfo.phaseOffset, 0, 127, p + "phaseOffset", Doc);
        if (l->destination && *l->destination != 0)
        {
            const auto target = lfoTarget(*l->destination);
            const auto* spec = target && target->effect == model::EffectType::Off ? params::find(target->key) : nullptr;
            const auto stock = "int " + std::to_string(*l->destination);
            if (! target)
                c.lost(p + "destination", stock, "unknown destination", Fw);
            else if (spec != nullptr && spec->key.starts_with("midi.") != isMidi(out.type))
                c.lost(p + "destination", stock, target->key + " does nothing on this kind of track", Fw);
            else if (spec != nullptr && ! spec->has(params::kLfoTarget))
                c.lost(p + "destination", stock, "freesp16's LFO does not move " + target->key, Fw);
            else
            {
                out.lfo.destination = target->key;
                const auto unit = static_cast<std::size_t>(target->key[2] - '1');
                if (spec == nullptr && unit < out.insertFx.size() && out.insertFx[unit].type != target->effect)
                    c.approx(p + "destination", stock, target->key, "the knob of another effect than the slot holds",
                             Doc);
            }
        }
        c.named(l->shape, out.lfo.shape, kShapes, {"LfoType_", "LfoShape_"}, p + "type", Ob);
        c.named(l->triggerMode, out.lfo.triggerMode, kLfoTriggerModes, {"LfoTriggerMode_"}, p + "triggerMode", Ob);
        if (l->triggerOn)
        {
            const std::string& s = *l->triggerOn;
            if (s == "Full")
                out.lfo.triggerOn = model::LfoTriggerOn::Step;
            else if (s == "FullAndHalf" || s == "FullHalf")
            {
                out.lfo.triggerOn = model::LfoTriggerOn::Both;
                c.approx(p + "triggerOn", "string \"" + s + "\"", "BOTH", "FULL & HALF read as both", As);
            }
            else
                c.named(l->triggerOn, out.lfo.triggerOn, kLfoTriggerOn, {"LfoTriggerOn_"}, p + "triggerOn", As);
        }
        c.flag(l->sync, out.lfo.sync);
        c.integer(l->randomStart, out.lfo.randomSeedCount, 0, 127, p + "randStartNum", Doc);
        c.flag(l->bypass, out.lfo.bypass);
    }
    mapMidi(c, t, out.type, out.midi, path);
}

// ── patterns ─────────────────────────────────────────────────────────────────────────────────────────────────────
// Locks read by an assumed rule or dropped: counted per rule, reported once.
struct LockTally
{
    std::map<std::pair<bool, int>, int> assumed, dropped; // (midi kind, slot)
    int clamped = 0;
};

const LockRule* ruleFor(std::span<const LockRule> rules, int slot)
{
    for (const auto& r : rules)
        if (r.slot == slot)
            return &r;
    return nullptr;
}

bool isHighSlot(std::span<const LockRule> rules, int slot)
{
    for (const auto& r : rules)
        if (r.highSlot == slot)
            return true;
    return false;
}

void mapPattern(Ctx& c, const ir::Pattern& in, model::Pattern& out, const model::Scene& scene, int versionNo,
                const std::string& path, LockTally& tally)
{
    if (in.length)
    {
        c.integer(in.length, out.length, 1, base::kStepsPerPattern, path + ".Length", Doc);
        if (out.length < base::kMinPatternSteps)
            c.info(path + ".Length", "int " + std::to_string(out.length), std::to_string(out.length),
                   "shorter than the minimum the unit edits (4)", Doc);
    }
    auto bools = [&](const ir::V& v, std::array<bool, base::kTracks>& dest, const char* name)
    {
        if (! v)
            return;
        bool ok = v->a.size() == dest.size();
        for (std::size_t k = 0; ok && k < dest.size(); ++k)
            ok = asBool(v->a[k]).has_value();
        if (! ok)
        {
            c.lost(path + "." + name, describe(*v), "expected 16 flags", Doc);
            return;
        }
        for (std::size_t k = 0; k < dest.size(); ++k)
            dest[k] = *asBool(v->a[k]);
    };
    bools(in.mutes, out.trackMutes, "TrackMutes");
    bools(in.solos, out.trackSolos, "TrackSolos");
    if (! in.steps)
        return;
    StepReadInfo info;
    auto records = readSteps(in.steps->bin, versionNo, &info);
    if (! records)
    {
        c.lost(path + ".Steps", describe(*in.steps), records.error().message, Fw);
        return;
    }
    if (info.missingRecords > 0)
        c.lost(path + ".Steps", describe(*in.steps), std::to_string(info.missingRecords) + " step records missing", Fw);
    if (info.stoppedAt >= 0)
        c.lost(path + ".Steps", describe(*in.steps),
               "a damaged record ended the pattern at track " + std::to_string(info.stoppedAt / kStepCount + 1) +
                   ", step " + std::to_string(info.stoppedAt % kStepCount + 1),
               Fw);
    if (info.clampedTracks + info.clampedSteps + info.clampedFlags > 0)
        c.approx(path + ".Steps", describe(*in.steps), "reset as the firmware does",
                 std::to_string(info.clampedTracks + info.clampedSteps + info.clampedFlags) +
                     " record fields out of range",
                 Fw);

    int unknownFlags = 0, misnamed = 0;
    for (int track = 0; track < base::kTracks; ++track)
    {
        const auto kind = scene.tracks[static_cast<std::size_t>(track)].type;
        const bool midi = isMidi(kind);
        const auto rules = midi ? midiLockRules() : sampleLockRules();
        for (int step = 0; step < base::kStepsPerPattern; ++step)
        {
            const auto& rec = records.value()[recordIndex(step, track)];
            auto& cell = out.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(step)];
            if (rec.programmed())
            {
                if (! rec.namesPosition(step, track))
                    ++misnamed;
                switch (rec.typeFlags)
                {
                case 15:
                    cell.trig = model::Trig::Full;
                    break;
                case 11:
                    cell.trig = model::Trig::Half;
                    break;
                case 8:
                    cell.trig = model::Trig::Param;
                    break;
                default:
                    cell.trig = model::Trig::Full;
                    ++unknownFlags;
                    break;
                }
                if (cell.trig != model::Trig::Param)
                    ++c.r.counts.steps;
                if (midi && cell.trig != model::Trig::Param)
                    ++c.r.counts.notes;
            }
            else if (rec.typeFlags == 8 && rec.hasLocks())
                cell.trig = model::Trig::Param;
            if (! rec.hasLocks())
                continue;
            for (int slot = 0; slot < kLockWords; ++slot)
            {
                const auto& w = rec.slots[static_cast<std::size_t>(slot)];
                if (w.empty)
                    continue;
                double value = 0;
                LockSlot target{};
                if (slot >= kFxFirstSlot)
                {
                    target = static_cast<LockSlot>(static_cast<int>(LockSlot::Fx1P1) + slot - kFxFirstSlot);
                    value = std::clamp(static_cast<double>(w.value22) / kValueFull, 0.0, 1.0);
                }
                else if (const auto* rule = ruleFor(rules, slot))
                {
                    target = rule->target;
                    const double v = w.value22;
                    switch (rule->codec)
                    {
                    case LockCodec::Raw:
                        value = v;
                        break;
                    case LockCodec::Cents:
                        value = v / 100.0;
                        break;
                    case LockCodec::Frames:
                    {
                        const auto& high = rec.slots[static_cast<std::size_t>(rule->highSlot)];
                        value = v + (high.empty ? 0.0 : static_cast<double>(high.value22) * kFrameBase);
                        break;
                    }
                    case LockCodec::Norm127:
                        value = envIndex(v / kValueFull, false);
                        break;
                    case LockCodec::EnvHoldRelease:
                        value = envIndex(v / kValueFull, true);
                        break;
                    case LockCodec::Fx:
                        value = std::clamp(v / kValueFull, 0.0, 1.0);
                        break;
                    case LockCodec::QuarterSteps:
                        value = v / 4.0;
                        break;
                    case LockCodec::Offset:
                        value = std::trunc(v / 2.0);
                        break; // half a 1/24 step: below the grid
                    case LockCodec::RetrigSpeed:
                        value = kRetrigFromStock[std::clamp(w.value22, 0,
                                                            static_cast<int>(std::size(kRetrigFromStock)) - 1)];
                        break;
                    }
                    if (rule->evidence == Evidence::Assumed)
                        ++tally.assumed[{midi, slot}];
                }
                else
                {
                    if (! isHighSlot(rules, slot))
                    {
                        ++tally.dropped[{midi, slot}];
                        ++c.r.counts.droppedLocks;
                    }
                    continue;
                }
                double kept = value;
                if (const auto* spec = params::forLock(target))
                    kept = spec->clamp(value);
                if (kept != value)
                    ++tally.clamped;
                out.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), target, kept,
                             model::LockChange::Revert});
                ++c.r.counts.locks;
            }
        }
    }
    if (unknownFlags > 0)
        c.approx(path + ".Steps", std::to_string(unknownFlags) + " steps with type 9, 10, 12 or 0", "FULL",
                 "step types without a known meaning", Fw);
    if (misnamed > 0)
        c.info(path + ".Steps", std::to_string(misnamed) + " records naming another step", "their stored position",
               "placed where they are stored", Ob);
}

void mapGlobalRouting(Ctx& c, const ir::Routing& rt, model::ProjectRouting& routing, model::AfsSettings& afs,
                      int targetRack, const std::string& path)
{
    c.named(rt.assignMode, routing.assignMode, kAssignModes, {"AssignMode_"}, path + ".assignMode", Ob);
    if (const auto& h = rt.headphone)
    {
        if (h->t == Var::T::String)
            c.named(ir::S(h->s), routing.headphoneSource, kHeadphone, {"HeadphoneOutCh_"}, path + ".headphoneOutCh",
                    Ob);
        else if (const auto i = asInt(*h); i && *i != -1)
            c.integer(i, routing.headphoneSource, 0, 12, path + ".headphoneOutCh", As);
    }
    c.named(rt.fxMode, routing.fxMode, kFxModes, {"EffectMode"}, path + ".effectMode", Ob);
    if (rt.afsEnabled || rt.afsRouteMode || rt.afsSendMode || rt.afsSendTrack)
    {
        c.flag(rt.afsEnabled, afs.enabled);
        c.named(rt.afsRouteMode, afs.routeMode, kAfsRoutes, {"DaveSmithRouteMode_"}, path + ".daveSmithRouteMode", Ob);
        c.named(rt.afsSendMode, afs.sendMode, kAfsSends, {"DaveSmithSendMode_"}, path + ".daveSmithSendMode", Ob);
        c.integer(rt.afsSendTrack, afs.sendTrack, -1, base::kTracks - 1, path + ".daveSmithSendTrack", Ob);
    }
    afs.targetKind = afs.sendTrack >= 0 ? model::AfsTargetKind::Track : model::AfsTargetKind::Master;
    afs.targetRack = afs.targetKind == model::AfsTargetKind::Master ? 0 : targetRack;
    if (afs.targetKind == model::AfsTargetKind::Track)
    {
        if (afs.routeMode == model::AfsRouteMode::Pre)
            afs.sendMode = 0;
        else if (afs.routeMode == model::AfsRouteMode::Post)
            afs.sendMode = 1;
    }
}

void mapTrackOutputs(Ctx& c, const ir::Scene& isc, const ir::Routing& rt, model::Scene& sc, const std::string& path)
{
    // The output may be in both TrackRoutingData (observed) and TrackData (Appendix B): the routing table wins, and a
    // TrackData value that disagrees is reported.
    for (std::size_t t = 0; t < sc.tracks.size(); ++t)
    {
        const auto before = sc.tracks[t].output;
        const auto where = path + kArrow + "TrackRoutingData" + std::to_string(t) + ".assignableOutCh";
        c.named(rt.output[t], sc.tracks[t].output, kOutputs, {"OutputAssign_"}, where, Ob);
        const auto& it = isc.tracks[t];
        if (it && it->props.assignableOutCh && rt.output[t] && before != sc.tracks[t].output)
            c.info(where, "string \"" + *rt.output[t] + "\" (TrackData: \"" + *it->props.assignableOutCh + "\")",
                   *rt.output[t], "the routing table's output wins over TrackData's", As);
    }
}

void mapProjectProps(Ctx& c, const ir::ProjectProps& in, model::Project& p)
{
    auto& s = p.settings;
    const std::string w = "Project.";
    c.integer(in.masterVolume, s.masterVolume, 0, 127, w + "masterVolume", Doc);
    c.integer(in.headphoneVolume, s.headphoneVolume, 0, 127, w + "headphoneVolume", Doc);
    c.integer(in.sendTrackVolume, s.sendTrackVolume, 0, 127, w + "sendTrackVolume", Doc);
    c.integer(in.monitorVolume, s.monitorVolume, 0, 127, w + "monitorVolume", Doc);
    c.flag(in.afsEnabled, s.afs.enabled);
    c.named(in.afsRouteMode, s.afs.routeMode, kAfsRoutes, {"DaveSmithRouteMode_"}, w + "daveSmithRouteMode", Ob);
    c.named(in.afsSendMode, s.afs.sendMode, kAfsSends, {"DaveSmithSendMode_"}, w + "daveSmithSendMode", Ob);
    c.integer(in.afsSendTrack, s.afs.sendTrack, -1, base::kTracks - 1, w + "daveSmithSendTrack", As);
    c.flag(in.softLimiter, s.softLimiter);
    c.flag(in.playArrangement, s.playArrangement);
    if (in.swingRate)
    {
        // Read as the shown 0–75 (%), confirmed against observed fixtures (observed.json / full.json) and EP085_Main_R
        // (swingRate / f_1_p0369_swingpercent). The approx entry below reflects the internal getSwingPpq curve, not the
        // 0–75 scale.
        const double x = *in.swingRate;
        if (std::isfinite(x) && x >= 0.0 && x <= 75.0)
        {
            s.swing = static_cast<int>(std::lround(x));
            if (x != 0.0)
                c.approx(w + "swingRate", fmt(x), std::to_string(s.swing) + " %", "read as the shown 0–75", As);
        }
        else
            c.lost(w + "swingRate", fmt(x), std::isfinite(x) ? "outside 0–75" : "non-finite value", As);
    }
    const auto& tempo = params::spec(params::ParamId::ProjectTempo);
    c.number(in.bpm, s.tempo, tempo.minValue, tempo.maxValue, w + "projectBpm", Doc);
    quantize(c, in.patternQuantize, s.patternQuantize, w + "patternQuantizeUnit");
    quantize(c, in.padQuantize, s.padQuantize, w + "padQuantizeUnit");
    c.flag(in.padSequenceStart, s.padStartsSequence);
    c.integer(in.sceneIndex, s.currentScene, 0, base::kScenes - 1, w + "sceneIndex", Doc);
    c.integer(in.patternIndex, s.currentPattern, 0, base::kPatterns - 1, w + "patternIndex", Doc);
    s.afs.targetKind = s.afs.sendTrack >= 0 ? model::AfsTargetKind::Track : model::AfsTargetKind::Master;
    s.afs.targetRack = s.afs.targetKind == model::AfsTargetKind::Master ? 0 : s.currentScene;
    if (s.afs.targetKind == model::AfsTargetKind::Track)
    {
        if (s.afs.routeMode == model::AfsRouteMode::Pre)
            s.afs.sendMode = 0;
        else if (s.afs.routeMode == model::AfsRouteMode::Post)
            s.afs.sendMode = 1;
    }
    p.origin.sourceVersion = in.versionNo ? static_cast<int>(*in.versionNo) : 0;
    p.origin.sourceMinorVersion = in.minorVersionNo ? static_cast<int>(*in.minorVersionNo) : 0;
}

void mapSettingsTail(Ctx& c, const ir::Project& in, model::Project& p)
{
    if (const auto& rb = in.ribbon)
    {
        for (std::size_t u = 0; u < rb->user.size(); ++u)
            for (std::size_t k = 0; k < rb->user[u].size(); ++k)
                if (const auto& item = rb->user[u][k])
                {
                    auto& out = p.ribbon.user[u][k];
                    const auto path = "Ribbon › User " + std::to_string(u + 1) + " › Item " + std::to_string(k + 1);
                    if (const auto& t = item->target)
                    {
                        if (t->t == Var::T::String)
                        {
                            if (params::find(t->s) != nullptr)
                                out.target = t->s;
                            else
                                c.lost(path + ".target", describe(*t), "unknown parameter", As);
                        }
                        else if (const auto i = asInt(*t))
                        {
                            if (*i != 255)
                            {
                                if (const auto target = lfoTarget(*i);
                                    target && ! target->key.empty() && params::find(target->key) != nullptr)
                                    out.target = target->key;
                                else
                                    c.lost(path + ".target", describe(*t),
                                           "target id format unknown (kept in the source)", Ob);
                            }
                        }
                        else
                            c.lost(path + ".target", describe(*t), "target id format unknown (kept in the source)", Ob);
                    }
                    c.number(item->top, out.top, 0.0, 1.0, path + ".topValue", Doc);
                    c.number(item->bottom, out.bottom, 0.0, 1.0, path + ".bottomValue", Doc);
                }
        c.integer(rb->pitchTop, p.ribbon.pitchTopCents, -2400, 2400, "Ribbon › PitchSetting.topCent", Ob);
        c.integer(rb->pitchBottom, p.ribbon.pitchBottomCents, -2400, 2400, "Ribbon › PitchSetting.bottomCent", Ob);
    }
    auto port = [&](const std::optional<ir::MidiPort>& src, model::MidiPortSettings& out, const std::string& path)
    {
        if (! src)
            return;
        c.flag(src->clock, out.clock);
        c.flag(src->startStop, out.startStop);
        c.flag(src->noteCc, out.noteCc);
        c.flag(src->songPosition, out.songPosition);
        if (! src->channels)
            return;
        const auto& a = src->channels->a;
        if (a.size() != out.channels.size())
            c.lost(path + ".channelNo", describe(*src->channels), "expected 16 channels", Doc);
        for (std::size_t k = 0; k < std::min(a.size(), out.channels.size()); ++k)
        {
            const auto v = asInt(a[k]);
            if (v && *v >= 0 && *v < base::kMidiChannels)
            {
                out.channels[k] = static_cast<int>(*v) + 1;
                out.rackTrackChannels[0][k] = static_cast<std::uint8_t>(*v + 1);
            }
            else // only this entry (I6)
                c.lost(path + ".channelNo[" + std::to_string(k + 1) + "]", describe(a[k]), "not a channel 0–15", Doc);
        }
    };
    port(in.midiIn, p.midi.input, "MIDI › Input");
    port(in.midiOut, p.midi.output, "MIDI › Output");
    if (const auto& a = in.arrangement)
    {
        if (a->sections)
        {
            const auto decoded = decodeSections(a->sections->bin);
            if (! decoded)
                c.lost("Arrangement.Sections", describe(*a->sections), "invalid sections blob (kept in the source)",
                       Fw);
            else
            {
                const auto& rec = decoded.value();
                const int len =
                    a->length
                        ? std::clamp<int>(static_cast<int>(*a->length), 0,
                                          static_cast<int>(std::min<std::size_t>(rec.size(), base::kArrangerRows)))
                        : 0;
                const bool allDefault =
                    std::all_of(rec.begin(), rec.end(), [](const SectionRecord& s) { return s.isDefault(); });
                if (! (allDefault && len <= 1 && ! p.settings.playArrangement))
                {
                    const auto& tempo = params::spec(params::ParamId::ProjectTempo);
                    p.arrangement.sections.reserve(static_cast<std::size_t>(len));
                    for (int i = 0; i < len; ++i)
                    {
                        const auto& r = rec[static_cast<std::size_t>(i)];
                        model::Section sec;
                        sec.scene = std::clamp(r.scene(), 0, base::kScenes - 1);
                        sec.pattern = std::clamp(r.pattern(), 0, base::kPatterns - 1);
                        sec.repeats = std::clamp(r.repeats(), 1, 99);
                        if (const float bpm = r.fixedBpm(); ! std::isfinite(bpm))
                            c.approx("Arrangement.Sections[" + std::to_string(i + 1) + "].bpm",
                                     fmt(static_cast<double>(bpm)), "default", "non-finite BPM ignored", Fw);
                        else if (bpm > 0.0f)
                            sec.bpm =
                                finiteClamp(static_cast<double>(bpm), tempo.minValue, tempo.maxValue, p.settings.tempo);
                        p.arrangement.sections.push_back(std::move(sec));
                    }
                }
            }
        }
    }
}
} // namespace

std::span<const LockRule> sampleLockRules() noexcept
{
    return kSample;
}
std::span<const LockRule> midiLockRules() noexcept
{
    return kMidi;
}

std::optional<LfoTarget> lfoTarget(std::int64_t id)
{
    for (const auto& d : kLfoDests)
        if (d.id == id)
            return LfoTarget{std::string(d.key)};
    const auto unit = id / 100, row = id % 100;
    if ((unit != 1 && unit != 2) || row < 0 || row >= static_cast<std::int64_t>(std::size(kModRows)))
        return std::nullopt;
    const auto& r = kModRows[row];
    if (r.knob < 0)
        return std::nullopt;
    return LfoTarget{"fx" + std::to_string(unit) + ".p" + std::to_string(r.knob + 1), r.effect};
}

Result<Imported> importTree(const Node& root, const ImportOptions& options)
{
    Imported out;
    auto irPtr = std::make_unique<ir::Project>();
    if (auto r = ir::readInto(root, *irPtr, out.report); ! r)
        return r.error();
    auto& in = *irPtr;
    out.project = model::newProject();
    auto& p = *out.project;
    Ctx c{out.report};
    p.origin.format = "sp16-prj";
    p.origin.importer = kImporterVersion;
    mapProjectProps(c, in.props, p);
    const auto importedPattern =
        static_cast<std::uint8_t>(std::clamp(p.settings.currentPattern, 0, base::kPatterns - 1));
    p.settings.patternScope = model::PatternScope::Global;
    for (int r = 0; r < base::kRacks; ++r)
    {
        auto& scene = p.scenes[static_cast<std::size_t>(r)];
        scene.scenePattern = importedPattern;
        scene.trackPatterns.fill(importedPattern);
        scene.bus.launchMode = model::LaunchMode::Exclusive;
        scene.bus.volume = 100;
        scene.bus.pan = 0;
        scene.bus.mute = (r != p.settings.currentScene);
    }
    int versionNo = 3;
    if (! in.props.versionNo)
        c.approx("Project.versionNo", "absent", "3", "read as the current format (the firmware refuses it)", Fw);
    else if (stepLayout(static_cast<int>(*in.props.versionNo)) == nullptr)
        c.approx("Project.versionNo", "int " + std::to_string(*in.props.versionNo), "3",
                 "not a version the firmware reads: read as the current one", Fw);
    else
        versionNo = static_cast<int>(*in.props.versionNo);

    std::map<std::string, std::string> sampleIds;
    LockTally tally;
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto& isc = in.scenes[static_cast<std::size_t>(s)];
        if (! isc)
        {
            c.info(scenePath(s), "absent", "default", "scene not in the file", Doc);
            continue;
        }
        ++out.report.counts.scenes;
        auto& sc = p.scenes[static_cast<std::size_t>(s)];
        const auto where = scenePath(s);
        if (isc->props.colour)
            c.integer(isc->props.colour, sc.colour, -1, model::kPaletteColours - 1, where + ".colourIndex", Ob);
        if (isc->props.name)
            sc.name = *isc->props.name;
        if (isc->props.bpm)
        {
            const double rawBpm = isc->props.bpm.value_or(0.0);
            if (! std::isfinite(rawBpm))
                c.approx(where + ".bpm", "double " + fmt(rawBpm), "default", "non-finite BPM ignored", Doc);
            else if (rawBpm > 0.0)
            {
                const auto& tempo = params::spec(params::ParamId::ProjectTempo);
                double bpm = 120.0;
                c.number(isc->props.bpm, bpm, tempo.minValue, tempo.maxValue, where + ".bpm", Doc);
                sc.bpm = bpm;
            }
        }
        // Pass 2a: every track's type first — the lock rules of the patterns depend on it.
        for (int t = 0; t < base::kTracks; ++t)
            if (const auto& it = isc->tracks[static_cast<std::size_t>(t)])
            {
                auto& tr = sc.tracks[static_cast<std::size_t>(t)];
                tr.type = trackType(c, *it, trackPath(s, t));
                ++out.report.counts.tracks;
                switch (tr.type)
                {
                case model::TrackType::Sample:
                    ++out.report.counts.sampleTracks;
                    break;
                case model::TrackType::Thru:
                    ++out.report.counts.thruTracks;
                    break;
                case model::TrackType::Midi:
                    ++out.report.counts.midiTracks;
                    break;
                case model::TrackType::As1:
                    ++out.report.counts.as1Tracks;
                    break;
                case model::TrackType::Plugin:
                    break;
                }
            }
        for (int t = 0; t < base::kTracks; ++t)
            if (const auto& it = isc->tracks[static_cast<std::size_t>(t)])
                mapTrack(c, *it, sc.tracks[static_cast<std::size_t>(t)], p, trackPath(s, t), sampleIds, options);
        if (s == p.settings.currentScene)
        {
            if (isc->sendFx)
                mapEffect(c, *isc->sendFx, p.sendFx, where + kArrow + "SendFx", false);
            if (isc->masterFx)
                mapEffect(c, *isc->masterFx, p.masterFx, where + kArrow + "MasterFx", false);
            if (isc->routing)
                mapGlobalRouting(c, *isc->routing, p.routing, p.settings.afs, s, where + kArrow + "RoutingData");
        }
        if (isc->routing)
            mapTrackOutputs(c, *isc, *isc->routing, sc, where + kArrow + "RoutingData");
        // Pass 2b: the patterns.
        for (int q = 0; q < base::kPatterns; ++q)
            if (const auto& ip = isc->patterns[static_cast<std::size_t>(q)])
            {
                ++out.report.counts.patterns;
                mapPattern(c, *ip, sc.patterns[static_cast<std::size_t>(q)], sc, versionNo,
                           where + kArrow + "Pattern " + std::to_string(q + 1), tally);
            }
    }
    const int currentScene = p.settings.currentScene;
    for (int s = 0; s < base::kScenes; ++s)
    {
        if (s == currentScene)
            continue;
        const auto& isc = in.scenes[static_cast<std::size_t>(s)];
        if (! isc)
            continue;
        const auto where = scenePath(s);
        MigrationReport scratchReport;
        Ctx scratch{scratchReport};
        if (isc->sendFx)
        {
            model::EffectSlot tmpSend{};
            mapEffect(scratch, *isc->sendFx, tmpSend, where + kArrow + "SendFx", false);
            if (! (tmpSend == p.sendFx))
                c.approx(where + kArrow + "SendFx", "scene-specific SendFx",
                         "Scene " + std::to_string(currentScene + 1) + "'s SendFx",
                         "Send FX is project-global in v5; secondary scene override ignored", Ob);
        }
        if (isc->masterFx)
        {
            model::EffectSlot tmpMaster{};
            mapEffect(scratch, *isc->masterFx, tmpMaster, where + kArrow + "MasterFx", false);
            if (! (tmpMaster == p.masterFx))
                c.approx(where + kArrow + "MasterFx", "scene-specific MasterFx",
                         "Scene " + std::to_string(currentScene + 1) + "'s MasterFx",
                         "Master FX is project-global in v5; secondary scene override ignored", Ob);
        }
        if (isc->routing)
        {
            model::ProjectRouting tmpRouting = p.routing;
            model::AfsSettings tmpAfs = p.settings.afs;
            mapGlobalRouting(scratch, *isc->routing, tmpRouting, tmpAfs, currentScene, where + kArrow + "RoutingData");
            if (! (tmpRouting == p.routing))
                c.approx(where + kArrow + "RoutingData", "scene-specific RoutingData",
                         "Scene " + std::to_string(currentScene + 1) + "'s RoutingData",
                         "routing is project-global in v5; secondary scene override ignored", Ob);
            if (tmpAfs.enabled != p.settings.afs.enabled || tmpAfs.routeMode != p.settings.afs.routeMode ||
                tmpAfs.sendMode != p.settings.afs.sendMode || tmpAfs.sendTrack != p.settings.afs.sendTrack)
                c.approx(where + kArrow + "RoutingData.afs", "scene-specific AFS",
                         "Scene " + std::to_string(currentScene + 1) + "'s AFS",
                         "Prophet-6 AFS is project-global in v5; secondary scene override ignored", Ob);
        }
    }
    mapSettingsTail(c, in, p);

    const auto midiRule = [](bool midi, int slot) -> std::string
    {
        const auto* r = ruleFor(midi ? midiLockRules() : sampleLockRules(), slot);
        return std::string(midi ? "MIDI" : "sample") + " track slot " + std::to_string(slot) +
               (r != nullptr ? " → " + std::string(r->what) : std::string());
    };
    for (const auto& [key, n] : tally.assumed)
        c.approx("Step locks", std::to_string(n) + " locks", midiRule(key.first, key.second),
                 "the slot's meaning is assumed", Evidence::Assumed);
    for (const auto& [key, n] : tally.dropped)
        c.lost("Step locks", std::to_string(n) + " locks in " + midiRule(key.first, key.second),
               "no parameter known for the slot (kept in the source)", Evidence::Firmware);
    if (tally.clamped > 0)
        c.approx("Step locks", std::to_string(tally.clamped) + " locks", "clamped", "outside the parameter's range",
                 Evidence::Documented);
    return out;
}

Result<Imported> importPrj(std::span<const std::byte> bytes, const ImportOptions& options)
{
    if (! hasContainerMagic(bytes))
        return Result<Imported>::failure("This is not a stock project (no vltrgzip header)");
    auto tree = readContainer(bytes);
    if (! tree)
        return tree.error();
    return importTree(tree.value(), options);
}
} // namespace services::interop::sp16
