// MidiStage, step 3: the receive side (Appendix A.3; ported from v1 PR #13 engine/midi/MidiEngine::processIn).
#include "engine/Engine.h"
#include "engine/bridge/ParamApply.h"
#include "engine/midi_rt/MidiStage.h"

#include <cmath>

namespace engine::midi_rt
{
namespace
{
constexpr int kTrackNotes = base::kTracks; // notes 0–15 trigger tracks 1–16 (any channel)
constexpr int kPitchedLow = 24, kPitchedHigh = 72, kPitchedRoot = 48;
constexpr int kMasterTempoRange = 12; // M.TMP clamps ±12
constexpr int kCcScene = 0, kCcPattern = 32, kCcAllNotesOff = 123, kCcAllSoundOff = 120;
constexpr int kCcFx1 = 46, kCcFx2 = 63; // FX1 / FX2 knobs 1–6
inline int clampi(int v, int lo, int hi) noexcept
{
    return v < lo ? lo : (v > hi ? hi : v);
}
} // namespace

void MidiStage::event(int kind, int track, int scene, int value, float amount) noexcept
{
    if (engine_ == nullptr)
        return;
    EngineEvent e;
    e.kind = static_cast<EngineEvent::Kind>(kind);
    e.track = static_cast<std::uint8_t>(track);
    e.step = static_cast<std::uint8_t>(scene);
    e.value = static_cast<std::int16_t>(value);
    e.amount = amount;
    engine_->events().pushEvent(e);
}

bool MidiStage::trackIs(int scene, int track, bool sampleOnly) const noexcept
{
    if (engine_ == nullptr)
        return true;
    const auto type = engine_->router().settings(scene, track).type;
    return type == model::TrackType::Sample || (! sampleOnly && type == model::TrackType::Thru);
}

bool MidiStage::trackIs(int track, bool sampleOnly) const noexcept
{
    if (engine_ == nullptr)
        return true;
    return trackIs(engine_->router().focusedRack(), track, sampleOnly);
}

void MidiStage::processIn(const BlockContext& ctx) noexcept
{
    blockStart_ = static_cast<std::int64_t>(ctx.blockIndex) * kBlockFrames;
    updateFollowing();
    // An armed Start / Continue whose first tick never came: the master died (or was unplugged) between FA / FB and
    // F8. Abandon it after the clock-loss bound so the start state cannot wedge forever, and a tick arriving much
    // later cannot start the transport unexpectedly (the next FA / FB arms it again).
    if (pendingStart_ != Pending::None &&
        blockStart_ - pendingStartAt_ > static_cast<std::int64_t>(kPendingStartTimeoutS * sampleRate_))
    {
        pendingStart_ = Pending::None;
        pendingStartAt_ = 0;
        resumePpq_ = -1.0;
    }
    auto* tr = engine_ != nullptr ? &engine_->transport() : nullptr;
    // IN START/STOP disabled: the unit starts itself; stopped, its next start places the clock afresh (adopted onto
    // the tick grid where it starts).
    if (following_ && ! in_[static_cast<std::size_t>(Enable::StartStop)] && pendingStart_ == Pending::None &&
        tr != nullptr && ! tr->playing() && ! tr->preCount())
        follower_.clearPosition(false);
    if (const auto seq = hub_.gridSeq(); seq != gridSeq_)
    {
        gridSeq_ = seq; // a new PRO DJ LINK beat / tempo (sync/ProDjLink)
        grid_ = hub_.grid();
    }
    if (const auto seq = hub_.audioGridSeq(); seq != audioGridSeq_)
    {
        audioGridSeq_ = seq; // a new beat / tempo of the audio input (app/AudioBeatSync)
        audioGrid_ = hub_.audioGrid();
    }
    queue_.collect(hub_, clock_, blockStart_, inputLatency());
    for (const DueEvent* d = queue_.begin(); d != queue_.end(); ++d)
        handle(*d);
    if (following_)
    {
        follower_.updateDisplay(blockStart_);
        const auto shown = static_cast<float>(follower_.displayTempo());
        if (shown != shownTempo_)
        {
            shownTempo_ = shown;
            event(static_cast<int>(EngineEvent::Kind::SyncTempo), 0, 0, 0, shown);
        }
        if (follower_.ticks() > 0 && follower_.lost(blockStart_) && ! lostHandled_)
        {
            lostHandled_ = true; // SYN-013: keep the last tempo (default) or stop
            if (clockLoss_ == ClockLoss::Stop && tr != nullptr && tr->playing())
                tr->command(TransportCmd{TransportCmd::Stop, 1.0});
        }
    }
    else if (followingGrid())
    {
        // The grid's tempo to 0.1, with a little hysteresis (the audio input's measured tempo wobbles in the
        // hundredths); a lost grid keeps showing the tempo the transport keeps.
        const BeatGrid& g = sync_ == SyncSource::AudioIn ? audioGrid_ : grid_;
        if (g.valid && g.bpm > 0.0 && std::fabs(g.bpm - static_cast<double>(shownTempo_)) > 0.07)
        {
            shownTempo_ = static_cast<float>(std::round(g.bpm * 10.0) / 10.0);
            event(static_cast<int>(EngineEvent::Kind::SyncTempo), 0, 0, 0, shownTempo_);
        }
    }
}

void MidiStage::handle(const DueEvent& d) noexcept
{
    const MidiInEvent& e = d.event;
    const auto port = static_cast<std::size_t>(e.port & (kMaxPorts - 1));
    if (blockStart_ - activityAt_[port] >= static_cast<std::int64_t>(kActivityS * sampleRate_))
    {
        activityAt_[port] = blockStart_;
        event(static_cast<int>(EngineEvent::Kind::MidiActivity), e.port, 0, 0, 0.0f);
    }
    if (e.bytes[0] < 0xF0)
        channelMessage(e, d.frame);
    else
        realtime(d);
}

void MidiStage::realtime(const DueEvent& d) noexcept
{
    const MidiInEvent& e = d.event;
    if (engine_ == nullptr)
        return;
    auto& tr = engine_->transport();
    const bool fromSync = ! following_ || e.port == syncPort();
    const bool startStop = in_[static_cast<std::size_t>(Enable::StartStop)];
    switch (e.bytes[0])
    {
    case 0xF8: // timing clock: only from the SYNC SOURCE port, with IN CLOCK
        if (! following_ || e.port != syncPort())
            return;
        follower_.onTick(d.exactFrame);
        ++ticksIn_;
        lostHandled_ = false;
        if (pendingStart_ != Pending::None)
        {
            // Start / Continue: the transport is at the start position on this tick — on the fitted line's time of
            // it once locked (where correct() measures the phase from: no steering transient), else its own frame.
            double at = d.exactFrame - static_cast<double>(blockStart_), q = startPpq_;
            if (follower_.locked())
            {
                at = follower_.lastTickTime() - static_cast<double>(blockStart_);
                if (at < 0.0) // the line puts it in the previous block: where the clock is at this block's start
                {
                    q = follower_.ppqAt(static_cast<double>(blockStart_));
                    at = 0.0;
                }
            }
            tr.transport().startAt(q + nudgeOffset_, at, follower_.tempo());
            pendingStart_ = Pending::None;
            pendingStartAt_ = 0;
            resumePpq_ = -1.0;
        }
        return;
    case 0xFA: // Start
        if (! startStop || ! fromSync)
            return;
        if (tr.playing() || tr.preCount())
            tr.command(TransportCmd{TransportCmd::Stop, 1.0});
        resumePpq_ = -1.0;
        if (following_)
        {
            follower_.setNextTickPosition(0.0); // the next tick is beat 0
            startPpq_ = 0.0;
            pendingStart_ = Pending::Start;
            pendingStartAt_ = blockStart_;
        }
        else
            tr.command(TransportCmd{TransportCmd::Play, 0.0});
        return;
    case 0xFB: // Continue
        if (! startStop || ! fromSync)
            return;
        if (following_)
        {
            // The next tick is where the clock stopped (or the SPP received since), else where the running clock is,
            // else where the transport is.
            startPpq_ = resumePpq_ >= 0.0           ? resumePpq_
                        : follower_.positionKnown() ? follower_.lastTickPpq() + 1.0 / base::kPpqn
                                                    : tr.ppq();
            resumePpq_ = -1.0;
            follower_.setNextTickPosition(startPpq_);
            pendingStart_ = Pending::Continue;
            pendingStartAt_ = blockStart_;
        }
        else
            tr.command(TransportCmd{TransportCmd::Continue, 0.0});
        return;
    case 0xFC: // Stop: pause (a Continue resumes here, a Start restarts from 0)
        if (! startStop || ! fromSync)
            return;
        if (following_ && pendingStart_ != Pending::None)
            resumePpq_ = startPpq_;
        else if (following_ && follower_.positionKnown())
            resumePpq_ = follower_.lastTickPpq() + 1.0 / base::kPpqn;
        pendingStart_ = Pending::None;
        pendingStartAt_ = 0;
        follower_.clearPosition();
        tr.command(TransportCmd{TransportCmd::Stop, 0.0});
        return;
    case 0xF2: // Song Position Pointer (14-bit MIDI beats = sixteenths, 6 MIDI clocks per beat)
    {
        if (! in_[static_cast<std::size_t>(Enable::SongPosition)] || ! fromSync)
            return;
        const int sppBeats = decodeSongPositionBeats(e.bytes[1], e.bytes[2]);
        const double q = songPositionBeatsToPpq(sppBeats);
        if (engine_->arranger().engaged())
            engine_->arranger().locate16th(sppBeats);
        if (following_ && pendingStart_ != Pending::None)
            startPpq_ = q;
        if (tr.playing() || tr.preCount())
        {
            // Honoured while playing (plan §9.3; v1 ignored it): when clock-following, the next tick carries the new
            // position so correction() jumps; when internal/grid-synced and playing, locate immediately.
            if (following_)
                follower_.setNextTickPosition(q);
            else if (! tr.preCount())
                tr.command(TransportCmd{TransportCmd::Locate, q});
            return;
        }
        tr.command(TransportCmd{TransportCmd::Locate, q});
        resumePpq_ = q;
        follower_.setNextTickPosition(q);
        return;
    }
    default:
        return; // FE active sensing, FF reset, F1 / F3 / F6: not received
    }
}

void MidiStage::channelMessage(const MidiInEvent& e, int frame) noexcept
{
    if (! in_[static_cast<std::size_t>(Enable::NoteCc)]) // IN NOTE/CC (A.1)
        return;
    const int type = e.bytes[0] & 0xF0, ch = channelOf(e.bytes[0]);
    const int d1 = e.bytes[1] & 127, d2 = e.bytes[2] & 127;
    if (remoteScene_ >= 0 &&
        blockStart_ + frame - remoteSceneAt_ > static_cast<std::int64_t>(kRemoteSelectWaitS * sampleRate_))
        remoteScene_ = -1; // the CC32 never came
    if (remoteScene_ >= 0)
    {
        // A p.88: other MIDI is ignored while a CC0 waits for its CC32, except what only ends sound (nothing hangs).
        const bool select = type == 0xB0 && (d1 == kCcScene || d1 == kCcPattern);
        const bool ends = type == 0x80 || (type == 0x90 && d2 == 0) ||
                          (type == 0xB0 && (d1 == kCcAllNotesOff || d1 == kCcAllSoundOff));
        if (! select && ! ends)
        {
            ++ignored_;
            return;
        }
    }
    switch (type)
    {
    case 0x80:
    case 0x90:
        note(e, frame);
        return;
    case 0xB0:
        controlChange(ch, d1, d2, frame);
        return;
    case 0xE0: // pitch bend: the strip's PITCH mode, SAMPLE tracks of the channel (A.3)
    {
        if (engine_ == nullptr)
            return;
        const int v14 = d1 | (d2 << 7);
        const int rack = engine_->router().focusedRack();
        if (inMapMode_ == 1u)
        {
            if (inRackChannel_[static_cast<std::size_t>(rack & (base::kRacks - 1))] ==
                static_cast<std::uint8_t>(ch + 1))
            {
                const int sel = engine_->router().selectedTrack() & kTracksMask;
                if (trackIs(rack, sel, true))
                    engine_->ribbon().onPitchBend(sel, v14);
            }
        }
        else
        {
            const auto& row = inRackTrackChannel_[static_cast<std::size_t>(rack & (base::kRacks - 1))];
            for (int t = 0; t < base::kTracks; ++t)
                if (row[static_cast<std::size_t>(t)] == static_cast<std::uint8_t>(ch + 1) && trackIs(rack, t, true))
                    engine_->ribbon().onPitchBend(t, v14);
        }
        return;
    }
    default:
        ++ignored_;
        return; // program change, aftertouch: not received
    }
}

void MidiStage::note(const MidiInEvent& e, int frame) noexcept
{
    if (engine_ == nullptr)
        return;
    auto& router = engine_->router();
    const int ch = channelOf(e.bytes[0]), key = e.bytes[1] & 127, vel = e.bytes[2] & 127;
    if ((e.bytes[0] & 0xF0) == 0x80 || vel == 0)
    {
        router.midiOff(frame, static_cast<std::uint8_t>(key), static_cast<std::uint8_t>(ch), e.port);
        return;
    }
    const auto playAt = [&](int targetRack, int t, int semis) noexcept
    {
        if (router.pushMidi(targetRack, t, frame, static_cast<std::uint8_t>(key), static_cast<std::uint8_t>(ch), e.port,
                            static_cast<std::uint8_t>(vel), semis))
            ++notesIn_;
    };
    if (inMapMode_ == 1u)
    {
        const auto ch1 = static_cast<std::uint8_t>(ch + 1);
        if (key < kTrackNotes) // BY RACK: notes 0..15 on rackChannels[r] trigger track `key` in rack r
        {
            for (int r = 0; r < base::kRacks; ++r)
                if (inRackChannel_[static_cast<std::size_t>(r)] == ch1 && trackIs(r, key, true))
                    playAt(r, key, 0);
            return;
        }
        if (key < kPitchedLow || key > kPitchedHigh)
        {
            ++ignored_;
            return;
        }
        const int sel = router.selectedTrack() & kTracksMask;
        for (int r = 0; r < base::kRacks; ++r)
        {
            if (inRackChannel_[static_cast<std::size_t>(r)] != ch1 || ! trackIs(r, sel, true))
                continue;
            int semis = key - kPitchedRoot;
            if (engine_->playback(r, sel).stretch == model::StretchMode::MasterTempo)
                semis = clampi(semis, -kMasterTempoRange, kMasterTempoRange);
            playAt(r, sel, semis);
        }
        return;
    }
    const int rack = router.focusedRack();
    if (key < kTrackNotes) // notes 0–15, any channel → track n + 1 (SAMPLE only)
    {
        if (trackIs(rack, key, true))
            playAt(rack, key, 0);
        return;
    }
    if (key < kPitchedLow || key > kPitchedHigh)
    {
        ++ignored_;
        return;
    }
    const auto& row = inRackTrackChannel_[static_cast<std::size_t>(rack & (base::kRacks - 1))];
    for (int t = 0; t < base::kTracks; ++t) // notes 24–72 on the channel → each SAMPLE track of it, note − 48
    {
        if (row[static_cast<std::size_t>(t)] != static_cast<std::uint8_t>(ch + 1) || ! trackIs(rack, t, true))
            continue;
        int semis = key - kPitchedRoot;
        if (engine_->playback(rack, t).stretch == model::StretchMode::MasterTempo)
            semis = clampi(semis, -kMasterTempoRange, kMasterTempoRange);
        playAt(rack, t, semis);
    }
}

void MidiStage::select(int scene, int pattern) noexcept
{
    if (engine_ == nullptr || engine_->sampling().screenOpen() || ! engine_->switcher().switchable())
        return; // disabled while SAMPLING / EDIT is open
    const auto& st = engine_->switcher().state();
    engine_->switcher().request(scene < 0 ? st.scene : scene, pattern < 0 ? st.pattern : pattern);
}

void MidiStage::controlChange(int ch, int cc, int value, int frame) noexcept
{
    ++ccsIn_;
    if (engine_ == nullptr)
        return;
    if (cc == kCcScene || cc == kCcPattern)
    {
        // A p.88: the switch is fixed by the CC32 (PATTERN QUANTIZE applies from there); CC0 only holds the scene.
        // Any channel (v2); 1–16 select, ≥ 16 → 16, 0 is ignored.
        if (value == 0 || engine_->sampling().screenOpen())
            return;
        const int sel = (value > base::kScenes ? base::kScenes : value) - 1;
        if (cc == kCcScene)
        {
            remoteScene_ = sel;
            remoteSceneAt_ = blockStart_ + frame;
            return;
        }
        const int scene = remoteScene_;
        remoteScene_ = -1;
        select(scene, sel);
        return;
    }
    if (inMapMode_ == 1u)
    {
        const auto ch1 = static_cast<std::uint8_t>(ch + 1);
        const int sel = engine_->router().selectedTrack() & kTracksMask;
        for (int r = 0; r < base::kRacks; ++r)
        {
            if (inRackChannel_[static_cast<std::size_t>(r)] != ch1)
                continue;
            if (cc == kCcAllNotesOff || cc == kCcAllSoundOff)
            {
                for (int t = 0; t < base::kTracks; ++t)
                {
                    if (! trackIs(r, t, false))
                        continue;
                    notes::NoteEvent off{};
                    off.track = static_cast<std::uint8_t>(t);
                    off.rack = static_cast<std::uint8_t>(r);
                    off.kind = notes::NoteKind::AllOff;
                    off.source = notes::NoteSource::Midi;
                    off.frame = static_cast<std::uint8_t>(frame);
                    engine_->router().push(off);
                }
                continue;
            }
            if (trackIs(r, sel, false))
                applyCc(r, sel, cc, value);
        }
        return;
    }
    const int scene = engine_->router().focusedRack();
    const auto& row = inRackTrackChannel_[static_cast<std::size_t>(scene & (base::kRacks - 1))];
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (row[static_cast<std::size_t>(t)] != static_cast<std::uint8_t>(ch + 1) || ! trackIs(scene, t, false))
            continue; // SAMPLE and THRU tracks of the channel (A.3)
        if (cc == kCcAllNotesOff || cc == kCcAllSoundOff)
        {
            notes::NoteEvent off{};
            off.track = static_cast<std::uint8_t>(t);
            off.rack = static_cast<std::uint8_t>(scene);
            off.kind = notes::NoteKind::AllOff;
            off.source = notes::NoteSource::Midi;
            off.frame = static_cast<std::uint8_t>(frame);
            engine_->router().push(off);
            continue;
        }
        applyCc(scene, t, cc, value);
    }
}

void MidiStage::applyCc(int scene, int t, int cc, int value) noexcept
{
    const auto scope = base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{t});
    if ((cc >= kCcFx1 && cc < kCcFx1 + base::kKnobs) || (cc >= kCcFx2 && cc < kCcFx2 + base::kKnobs))
    {
        // FX1 / FX2 knob k of the track's current effect (an Off slot ignores it).
        const int unit = cc >= kCcFx2 ? 1 : 0, k = cc - (unit == 0 ? kCcFx1 : kCcFx2);
        const int slot = fxbank::insertSlot(t, unit);
        const int type = engine_->fxScene(scene).slot[static_cast<std::size_t>(slot)].type;
        if (type < 0)
            return;
        const float v01 = static_cast<float>(value) / 127.0f;
        engine_->setFxKnob(scene, slot, type, k, v01);
        const auto id = static_cast<int>(params::ParamId::Fx1P1) + unit * base::kKnobs + k;
        event(static_cast<int>(EngineEvent::Kind::MidiParam), t, scene, id, v01);
        return;
    }
    const params::ParamSpec* spec = params::forMidiCc(cc);
    if (spec == nullptr || spec->scope != params::ParamScope::Track)
    {
        ++ignored_;
        return;
    }
    double v = spec->fromMidi(value);
    if (spec->type == params::ParamType::Frames)
    {
        // START / LOOP START / LENGTH (CC 21–23): over the track's sample, not the parameter's 0…2^31 frames.
        const auto* buffer = engine_->sample(scene, t);
        if (buffer == nullptr || buffer->frames <= 0)
            return;
        v = std::round(static_cast<double>(buffer->frames) * value / 127.0);
    }
    if (bridge::applyParam(*engine_, spec->id, scope, static_cast<float>(v)))
        event(static_cast<int>(EngineEvent::Kind::MidiParam), t, scene, static_cast<int>(spec->id),
              static_cast<float>(v));
}
} // namespace engine::midi_rt
