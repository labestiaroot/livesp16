#include "engine/notes/NoteRouter.h"

#include "engine/mix/Mixer.h"
#include "engine/voice/SlicePadLocks.h"

#include <cmath>

namespace engine::notes
{
namespace
{
std::int8_t clampSemis(int s) noexcept { return static_cast<std::int8_t>(s < -127 ? -127 : (s > 127 ? 127 : s)); }

constexpr std::uint64_t kMixerLockSlots = 1u << mix::kLockVolume | 1u << mix::kLockPan | 1u << mix::kLockSend
                                          | 1u << mix::kLockMute;

bool isHit(NoteKind k) noexcept { return k == NoteKind::On || k == NoteKind::Half; }
bool isReleaseKind(NoteKind k) noexcept
{
    return k == NoteKind::Off || k == NoteKind::Choke || k == NoteKind::AllOff;
}
bool isLive(NoteSource s) noexcept { return s == NoteSource::Pad || s == NoteSource::Midi; }
} // namespace

NoteRouter::NoteRouter() noexcept
{
    audible_.fill(0xFFFFu);
}

void NoteRouter::prepare()
{
    heldPads_.fill(HeldPad {});
    heldMidi_.fill(HeldMidi {});
    stepNotes_.fill(StepNote {});
    nextStepNote_ = 0;
    for (auto& row : latch_)
        row.fill(kNoNote);
    for (auto& row : hits_)
        row.fill(0);
    for (auto& row : duckFrame_)
        row.fill(0);
    duckMask_.fill(0);
    anyDuckMask_ = false;
    mixerLocked_.fill(0);
    audible_.fill(0xFFFFu);
    stepMuted_.fill(0);
    midiOutMask_.fill(0);
    as1Mask_.fill(0);
    midiOutRacksMask_ = 0;
    for (int r = 0; r < kRacks; ++r)
        for (int t = 0; t < kTracks; ++t)
            updateTypeMasks(r, t, settings_[r][t].type);
    audibleRacks_ = 0xFFFFu;
    focusedRack_ = scene_;
    focusedRackDiverged_ = false;
    numEvents_ = numApplied_ = 0;
}

void NoteRouter::attach(TrackSinks* sinks, mix::Mixer* mixer) noexcept
{
    sinks_ = sinks;
    mixer_ = mixer;
    heldPads_.fill(HeldPad {});
}

std::int32_t NoteRouter::newNoteId() noexcept
{
    if (++nextId_ <= 0) // wraps after 2^31 notes, skipping kNoNote
        nextId_ = 1;
    return nextId_;
}

bool NoteRouter::push(const NoteEvent& e) noexcept
{
    if (e.rack >= kRacks || e.track >= kTracks)
        return true; // nothing to route: consumed
    if (numEvents_ == kMaxEvents)
    {
        if (isReleaseKind(e.kind))
        {
            // Anti-stuck-note priority: evict the newest non-release event so Off/Choke/AllOff is never lost
            // unless the entire queue is already 100% release events.
            int victim = -1;
            for (int i = numEvents_ - 1; i >= 0; --i)
                if (! isReleaseKind(events_[static_cast<std::size_t>(i)].kind))
                {
                    victim = i;
                    break;
                }
            if (victim >= 0)
            {
                for (int i = victim; i + 1 < numEvents_; ++i)
                    events_[static_cast<std::size_t>(i)] = events_[static_cast<std::size_t>(i + 1)];
                NoteEvent& slot = events_[static_cast<std::size_t>(numEvents_ - 1)];
                slot = e;
                if (slot.frame >= kBlockFrames)
                    slot.frame = kBlockFrames - 1;
                ++dropped_;
                ++evictedOnForOff_;
                return true;
            }
        }
        ++dropped_;
        return false;
    }
    NoteEvent& slot = events_[static_cast<std::size_t>(numEvents_++)];
    slot = e;
    if (slot.frame >= kBlockFrames)
        slot.frame = kBlockFrames - 1;
    if (isHit(slot.kind) && slot.noteId == kNoNote)
        slot.noteId = newNoteId();
    return true;
}

void NoteRouter::releaseLatch(int rack, int track, int frame) noexcept
{
    const int r = rack & kRackMask;
    const int t = track & kTrackMask;
    auto& l = latch_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)];
    if (l == kNoNote)
        return;
    NoteEvent off {};
    off.rack = static_cast<std::uint8_t>(r);
    off.track = static_cast<std::uint8_t>(t);
    off.kind = NoteKind::Off;
    off.source = NoteSource::Pad;
    off.frame = static_cast<std::uint8_t>(frame);
    off.noteId = l;
    l = kNoNote;
    push(off);
}

// A live press (velocity > 0) of a resolved (rack, track): a TOGGLE track latches its first press and releases on the
// next. Returns whether the note was consumed; heldPads_ / heldMidi_ remember what the release must send.
bool NoteRouter::pushLiveNote(NoteEvent e, int pad) noexcept
{
    const int r = e.rack & kRackMask;
    const int t = e.track & kTrackMask;
    auto& latch = latch_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)];
    if (settings_[r][t].triggerMode == TriggerMode::Toggle)
    {
        if (pad >= 0)
            heldPads_[static_cast<std::size_t>(pad)] = HeldPad {}; // a TOGGLE lift does nothing
        if (latch != kNoNote)
        {
            releaseLatch(r, t, 0);
            return true;
        }
        e.noteId = newNoteId();
        latch = e.noteId;
        return push(e);
    }
    e.noteId = newNoteId();
    if (pad >= 0)
        heldPads_[static_cast<std::size_t>(pad)] =
            HeldPad {static_cast<std::int8_t>(t), static_cast<std::int8_t>(r), e.semitones, e.noteId};
    else
        for (auto& h : heldMidi_)
            if (h.noteId == kNoNote)
            {
                h = HeldMidi {e.noteId, e.port, e.channel, e.key, e.track, e.rack, e.semitones};
                break;
            }
    return push(e);
}

bool NoteRouter::pushLive(const LiveNote& t) noexcept
{
    if (numEvents_ >= kMaxLiveEvents)
        return false; // not dropped: the engine keeps it queued for the next block
    const int targetRack = t.rack >= 0 ? (t.rack & kRackMask) : focusedRack_;
    NoteEvent e {};
    e.rack = static_cast<std::uint8_t>(targetRack);
    e.frame = 0; // live notes play at the next block's start (one block of latency)
    e.recordFrames = t.recordFrames; // …and are recorded where they were heard
    e.velocity = t.velocity;
    e.key = t.key;
    e.channel = t.channel;
    e.port = t.port;
    if (t.kind == NoteKind::Pressure)
    {
        e.kind = NoteKind::Pressure;
        e.value = static_cast<float>(t.velocity) / 127.0f;
        if (t.pad >= 0 && t.pad < base::kPads)
        {
            e.source = NoteSource::Pad;
            const auto& held = heldPads_[static_cast<std::size_t>(t.pad)];
            if (held.track >= 0)
            {
                e.rack = static_cast<std::uint8_t>(held.rack);
                e.track = static_cast<std::uint8_t>(held.track);
                e.semitones = held.semitones;
                e.noteId = held.noteId;
            }
            else
            {
                switch (pads_.mode)
                {
                    case PadMode::Play:
                    case PadMode::Track: e.track = static_cast<std::uint8_t>(t.pad); break;
                    case PadMode::Mute: return true;
                    case PadMode::Slice:
                        if (isNoteTrack(settings_[targetRack][pads_.selected].type))
                            return true;
                        e.track = pads_.selected;
                        break;
                    case PadMode::Scale:
                        e.track = pads_.selected;
                        break;
                }
            }
            return push(e);
        }
        e.source = NoteSource::Midi;
        e.track = static_cast<std::uint8_t>(t.track & kTrackMask);
        return push(e);
    }
    e.kind = t.velocity > 0 ? NoteKind::On : NoteKind::Off;
    if (t.pad >= 0 && t.pad < base::kPads)
    {
        e.source = NoteSource::Pad;
        const int pad = t.pad;
        auto& held = heldPads_[static_cast<std::size_t>(pad)];
        if (t.velocity == 0) // the press's note hears the release, whatever the pad mode is now
        {
            if (held.track < 0)
                return true;
            e.rack = static_cast<std::uint8_t>(held.rack);
            e.track = static_cast<std::uint8_t>(held.track);
            e.semitones = held.semitones;
            e.noteId = held.noteId;
            held = HeldPad {};
            return push(e);
        }
        if (pads_.shift && pads_.mode != PadMode::Mute) // SHIFT + pad: pause that track (A p.89)
        {
            const bool padTrack = pads_.mode == PadMode::Play || pads_.mode == PadMode::Track;
            const int track = padTrack ? pad : pads_.selected;
            latch_[static_cast<std::size_t>(targetRack)][static_cast<std::size_t>(track)] = kNoNote;
            e.track = static_cast<std::uint8_t>(track);
            e.kind = NoteKind::Choke;
            e.velocity = 0;
            return push(e);
        }
        int semis = static_cast<int>(t.key) - 60;
        switch (pads_.mode)
        {
            case PadMode::Play:
            case PadMode::Track: e.track = static_cast<std::uint8_t>(pad); break; // TRACK plays the track it selects
            case PadMode::Mute: return true; // SHIFT + pad in MUTE mode: mute others, no sound (PAD-006)
            case PadMode::Slice: // the pad's slice as a slice-number lock (SlicePadLocks)
                e.track = pads_.selected;
                if (isNoteTrack(settings_[targetRack][pads_.selected].type))
                    return true; // SLICE mode cannot be used on MIDI / AS-1 tracks (the manual): silent
                if (slicePads_ != nullptr)
                {
                    const int slice = slicePads_->slice(e.track, pad);
                    if (slice < 0)
                        return true; // the grid has no slice on this pad: silent
                    e.locks = slicePads_->lock(slice);
                }
                break;
            case PadMode::Scale:
                e.track = pads_.selected;
                semis += scalePadSemitones(settings_[targetRack][pads_.selected], pad);
                break;
        }
        e.semitones = clampSemis(semis);
        return pushLiveNote(e, pad);
    }
    // MIDI note (pad −1): the MIDI-in stage mapped it to a track; note 60 = no transpose.
    e.source = NoteSource::Midi;
    e.track = static_cast<std::uint8_t>(t.track & kTrackMask);
    e.semitones = clampSemis(static_cast<int>(t.key) - 60);
    if (t.velocity > 0)
        return pushLiveNote(e, -1);
    for (auto& h : heldMidi_) // note off: the note of the same port / channel / key (a TOGGLE note has none)
        if (h.noteId != kNoNote && h.port == t.port && h.channel == t.channel && h.key == t.key
            && (t.rack < 0 || h.rack == targetRack))
        {
            e.rack = h.rack;
            e.track = h.track;
            e.semitones = h.semitones;
            e.noteId = h.noteId;
            h = HeldMidi {};
            return push(e);
        }
    return true;
}

bool NoteRouter::pushMidi(int track, int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                          std::uint8_t velocity, int semitones) noexcept
{
    return pushMidi(focusedRack_, track, frame, key, channel, port, velocity, semitones);
}

bool NoteRouter::pushMidi(int rack, int track, int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                          std::uint8_t velocity, int semitones) noexcept
{
    if (numEvents_ >= kMaxLiveEvents || velocity == 0)
        return false;
    NoteEvent e {};
    e.rack = static_cast<std::uint8_t>(rack & kRackMask);
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : (frame >= kBlockFrames ? kBlockFrames - 1 : frame));
    e.velocity = velocity;
    e.kind = NoteKind::On;
    e.source = NoteSource::Midi;
    e.key = key;
    e.channel = channel;
    e.port = port;
    e.semitones = clampSemis(semitones);
    return pushLiveNote(e, -1);
}

void NoteRouter::midiOff(int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port) noexcept
{
    for (auto& h : heldMidi_)
        if (h.noteId != kNoNote && h.port == port && h.channel == channel && h.key == key)
        {
            NoteEvent e {};
            e.rack = h.rack;
            e.track = h.track;
            e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : (frame >= kBlockFrames ? kBlockFrames - 1 : frame));
            e.kind = NoteKind::Off;
            e.source = NoteSource::Midi;
            e.key = key;
            e.channel = channel;
            e.port = port;
            e.semitones = h.semitones;
            e.noteId = h.noteId;
            h = HeldMidi {};
            push(e);
        }
}

void NoteRouter::setChoke(int scene, int track, int group) noexcept
{
    const int s = scene & kRackMask, t = track & kTrackMask;
    const auto bit = static_cast<std::uint16_t>(1u << t);
    for (auto& g : groups_[static_cast<std::size_t>(s)])
        g = static_cast<std::uint16_t>(g & ~bit);
    const int gr = group < 0 ? 0 : (group > kChokeGroups ? kChokeGroups : group);
    settings_[s][t].chokeGroup = static_cast<std::uint8_t>(gr);
    if (gr > 0)
        groups_[static_cast<std::size_t>(s)][static_cast<std::size_t>(gr - 1)] |= bit;
}

void NoteRouter::updateTypeMasks(int rack, int track, TrackType type) noexcept
{
    const int r = rack & kRackMask;
    const auto ri = static_cast<std::size_t>(r);
    const auto bit = static_cast<std::uint16_t>(1u << (track & kTrackMask));
    if (type == TrackType::Midi || type == TrackType::As1)
        midiOutMask_[ri] = static_cast<std::uint16_t>(midiOutMask_[ri] | bit);
    else
        midiOutMask_[ri] = static_cast<std::uint16_t>(midiOutMask_[ri] & ~bit);
    if (type == TrackType::As1)
        as1Mask_[ri] = static_cast<std::uint16_t>(as1Mask_[ri] | bit);
    else
        as1Mask_[ri] = static_cast<std::uint16_t>(as1Mask_[ri] & ~bit);
    if (midiOutMask_[ri] != 0)
        midiOutRacksMask_ = static_cast<std::uint16_t>(midiOutRacksMask_ | (1u << r));
    else
        midiOutRacksMask_ = static_cast<std::uint16_t>(midiOutRacksMask_ & ~(1u << r));
}

void NoteRouter::setTrackParam(int scene, int track, TrackField field, float value) noexcept
{
    const int s = scene & kRackMask, t = track & kTrackMask;
    TrackSettings& ts = settings_[s][t];
    if (field == TrackField::ChokeGroup)
    {
        setChoke(s, t, static_cast<int>(value + 0.5f));
        return;
    }
    if (! applyTrackParam(ts, field, value))
        return;
    if (field == TrackField::TriggerMode && ts.triggerMode != TriggerMode::Toggle)
        releaseLatch(s, t, 0);
    if (field == TrackField::Type)
    {
        latch_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = kNoNote;
        updateTypeMasks(s, t, ts.type);
    }
    if (s != scene_ || sinks_ == nullptr)
        return;
    if (field == TrackField::Type)
        sinks_->setType(s, t, ts.type);
    else if (field == TrackField::Input)
        sinks_->setInput(s, t, ts.input);
}

void NoteRouter::setPadMode(PadMode m) noexcept { pads_.mode = m; }

void NoteRouter::setScene(int scene) noexcept
{
    for (int t = 0; t < kTracks; ++t)
        releaseLatch(scene_, t, 0); // a latch belongs to the scene it was played in
    scene_ = scene & kRackMask;
    // Scene switch follows live-note routing unless focusedRack was explicitly diverged.
    if (! focusedRackDiverged_)
        focusedRack_ = scene_;
    if (sinks_ == nullptr)
        return;
    for (int t = 0; t < kTracks; ++t)
    {
        sinks_->setType(scene_, t, settings_[scene_][t].type);
        sinks_->setInput(scene_, t, settings_[scene_][t].input);
    }
}

void NoteRouter::setFocusedRack(int rack) noexcept
{
    // Independent from scene_; marks explicit divergence so setScene preserves it.
    focusedRack_ = rack & kRackMask;
    focusedRackDiverged_ = (focusedRack_ != scene_);
}

void NoteRouter::trackSilent(int rack, int track) noexcept
{
    latch_[static_cast<std::size_t>(rack & kRackMask)][static_cast<std::size_t>(track & kTrackMask)] = kNoNote;
}

void NoteRouter::clearStepNotes(int rack, int track) noexcept
{
    const auto r = static_cast<std::uint8_t>(rack & kRackMask);
    const auto t = static_cast<std::uint8_t>(track & kTrackMask);
    for (auto& n : stepNotes_)
        if (n.noteId != kNoNote && n.rack == r && n.track == t)
            n = StepNote {};
}

bool NoteRouter::muted(int rack, int track) const noexcept
{
    const int r = rack & kRackMask;
    const int t = track & kTrackMask;
    if (((audibleRacks_ >> r) & 1u) == 0)
        return true;
    const auto ri = static_cast<std::size_t>(r);
    if (((audible_[ri] >> t) & 1u) == 0 || ((stepMuted_[ri] >> t) & 1u) != 0)
        return true;
    if (mixer_ != nullptr)
        return ((mixer_->audibleMask(r) >> t) & 1u) == 0 || mixer_->stepsMuted(r, t);
    return false;
}

void NoteRouter::process() noexcept
{
    if (numEvents_ == 0)
    {
        if (anyDuckMask_)
        {
            duckMask_.fill(0);
            anyDuckMask_ = false;
        }
        numApplied_ = 0;
        if (slicePads_ != nullptr)
            slicePads_->endBlock();
        return;
    }

    // Stable counting sort by frame into applied_ (≤ 256 events × 64 frames: O(n + 64), no compares).
    if (numEvents_ > 1)
    {
        std::array<std::uint16_t, kBlockFrames + 1> start {};
        for (int i = 0; i < numEvents_; ++i)
            ++start[static_cast<std::size_t>(events_[static_cast<std::size_t>(i)].frame) + 1];
        for (int f = 1; f <= kBlockFrames; ++f)
            start[static_cast<std::size_t>(f)] =
                static_cast<std::uint16_t>(start[static_cast<std::size_t>(f)] + start[static_cast<std::size_t>(f - 1)]);
        for (int i = 0; i < numEvents_; ++i)
        {
            const NoteEvent& e = events_[static_cast<std::size_t>(i)];
            applied_[start[e.frame]++] = e;
        }
    }
    else
        applied_[0] = events_[0];

    std::uint16_t touchedRacks = 0;
    for (int i = 0; i < numEvents_; ++i)
        touchedRacks =
            static_cast<std::uint16_t>(touchedRacks | (1u << (applied_[static_cast<std::size_t>(i)].rack & kRackMask)));
    for (std::uint32_t rm = touchedRacks; rm != 0; rm &= rm - 1)
    {
        const auto ri = static_cast<std::size_t>(__builtin_ctz(rm));
        chokedAt_[ri].fill(-1);
        startedAt_[ri].fill(-1);
    }
    if (anyDuckMask_)
    {
        duckMask_.fill(0);
        anyDuckMask_ = false;
    }
    for (int i = 0; i < numEvents_; ++i)
    {
        NoteEvent& e = applied_[static_cast<std::size_t>(i)];
        const int r = e.rack & kRackMask; // push() refused larger racks
        const int t = e.track & kTrackMask;
        const auto ri = static_cast<std::size_t>(r);
        const auto ti = static_cast<std::size_t>(t);
        const TrackSettings& ts = settings_[r][t];
        const auto& groups = groups_[ri];
        const bool step = e.source == NoteSource::Sequencer || e.source == NoteSource::Retrigger;
        // MUTE MODE = STOP STEPS: a muted track's sequencer step does nothing — a lock-only event without locks,
        // so no stage (voice, choke, LFO, MIDI out, ducker) sees a hit; live notes still play.
        const bool isStepsMuted = ((stepMuted_[ri] >> t) & 1u) != 0 || (mixer_ != nullptr && mixer_->stepsMuted(r, t));
        if (e.source == NoteSource::Sequencer && isHit(e.kind) && isStepsMuted)
        {
            e.kind = NoteKind::LockOnly;
            e.locks = nullptr;
        }
        const bool hit = isHit(e.kind);
        if (hit)
        {
            ++hits_[ri][ti]; // the pad-flash feed (wraps)
            // A plug-in track's step plays its PITCH lock as semitones on the note (a sample voice reads the lock
            // itself; a plug-in only gets a key). Fractions round to the nearest semitone.
            float lockedPitch = 0.0f;
            if (step && ts.type == TrackType::Plugin && e.locks != nullptr && e.locks->values != nullptr &&
                e.locks->get(kLockSlotPitch, lockedPitch))
                e.semitones = clampSemis(e.semitones + static_cast<int>(std::lround(lockedPitch)));
            if (step && ts.transpose != 0)
                e.semitones = clampSemis(e.semitones + ts.transpose);
            if (step && e.noteId != kNoNote && e.semitones != 0) // remembered for its Off
            {
                stepNotes_[static_cast<std::size_t>(nextStepNote_)] =
                    StepNote {e.noteId, e.semitones, static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(t)};
                nextStepNote_ = (nextStepNote_ + 1) % kStepNotes;
            }
            if (isLive(e.source))
            {
                bool gate = ts.triggerMode != TriggerMode::OneShot;
                float lockedMode = 0.0f;
                if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(kLockSlotTriggerMode, lockedMode))
                    gate = lockedMode >= 0.5f;
                e.gate = e.gate || gate;
            }
        }
        else if (e.kind == NoteKind::Off && step && e.noteId != kNoNote) // the step's On semitones, for its key
            for (auto& n : stepNotes_)
                if (n.noteId == e.noteId)
                {
                    e.semitones = n.semitones;
                    n = StepNote {};
                    break;
                }
        // TRK-020; a muted track never chokes (A p.23). Strictly scoped to Rack `r` (0 cross-choke across Racks).
        if (e.kind == NoteKind::On && ts.chokeGroup > 0 && sinks_ != nullptr && ! muted(r, t))
            for (std::uint32_t m = groups[static_cast<std::size_t>(ts.chokeGroup - 1)] & ~(1u << t), u = 0; m != 0;
                 ++u, m >>= 1)
            {
                if (! (m & 1u) || (chokedAt_[ri][u] >= 0 && startedAt_[ri][u] < chokedAt_[ri][u]))
                    continue;
                NoteEvent c {};
                c.rack = static_cast<std::uint8_t>(r);
                c.track = static_cast<std::uint8_t>(u);
                c.kind = NoteKind::Choke;
                c.source = e.source;
                c.frame = e.frame;
                sinks_->push(c);
                latch_[ri][u] = kNoNote;
                clearStepNotes(r, static_cast<int>(u));
                chokedAt_[ri][u] = static_cast<std::int8_t>(e.frame);
            }
        if (e.kind == NoteKind::On)
            startedAt_[ri][ti] = static_cast<std::int8_t>(e.frame);
        if (e.kind == NoteKind::Choke)
        {
            latch_[ri][ti] = kNoNote;
            clearStepNotes(r, t);
        }
        else if (e.kind == NoteKind::AllOff)
        {
            clearStepNotes(r, t);
        }
        if (mixer_ != nullptr && (hit || e.kind == NoteKind::LockOnly))
        {
            // Mixer::applyLocks retargets the strip and re-evaluates the mute/solo gates: only when this note locks a
            // mixer slot or a previous note of the track did (whose Revert this one is), else a no-op.
            const auto bit = 1u << t;
            const bool locks = e.locks != nullptr && e.locks->values != nullptr && (e.locks->mask & kMixerLockSlots) != 0;
            if (locks || (mixerLocked_[ri] & bit) != 0)
            {
                mixer_->applyLocks(r, t, e.locks, e.frame);
                mixerLocked_[ri] = locks ? (mixerLocked_[ri] | bit) : (mixerLocked_[ri] & ~bit);
            }
        }
        const bool rackAudible = ((audibleRacks_ >> r) & 1u) != 0;
        const bool trackAudible = ((audible_[ri] >> t) & 1u) != 0;
        const bool trackUnmutedByMixer = mixer_ == nullptr || ((mixer_->audibleMask(r) >> t) & 1u) != 0;
        e.ducks = hit && rackAudible && trackAudible && trackUnmutedByMixer;
        if (e.ducks) // the Ducker feed (FX-1240…1242): unmuted On / Half only, the later one in frame order wins
        {
            duckMask_[ri] = static_cast<std::uint16_t>(duckMask_[ri] | 1u << t);
            duckFrame_[ri][ti] = static_cast<std::int8_t>(e.frame);
            anyDuckMask_ = true;
        }
        if (sinks_ != nullptr)
            sinks_->push(e);
        if (liveHits_ != nullptr && e.kind == NoteKind::On
            && (e.source == NoteSource::Pad || e.source == NoteSource::Midi || e.source == NoteSource::Repeat))
            liveHits_->onLiveHit(e, e.source == NoteSource::Midi
                                        || ((e.source == NoteSource::Pad || e.source == NoteSource::Repeat)
                                            && pads_.mode == PadMode::Scale));
    }
    numApplied_ = numEvents_;
    numEvents_ = 0;
    if (slicePads_ != nullptr)
        slicePads_->endBlock(); // the next block's pad hits use the other lock bank
}
} // namespace engine::notes
