#include "engine/mod/Ribbon.h"

#include <cmath>

namespace engine::mod
{
namespace
{
constexpr double kEpsPpq = 1e-9; // the sequencer's window epsilon (engine/seq/Sequencer.cpp)
constexpr int kMaxLevel = 127;   // lint-ok: pressure / velocity 0–127
constexpr double kLateMs = 25.0; // a press heard this late after a grid line is that line's (≤ 1/4 interval)

// The sequencer's / scene switcher's frame of a PPQ t in the block (engine/seq/ScenePatternSwitcher.h frameAt).
int frameAt(double t, double p0, double ppqPerFrame) noexcept
{
    if (! (ppqPerFrame > 0.0))
        return 0;
    const double f = (t - p0) / ppqPerFrame + 1e-6;
    const int i = f < 0.0 ? 0 : static_cast<int>(f);
    return i > kBlockFrames - 1 ? kBlockFrames - 1 : i;
}

// The start of the pass of a pattern (start, length in quarters) that holds t; length 0 = one endless pass.
double passStart(double t, double start, double lengthQ) noexcept
{
    return lengthQ > 0.0 ? start + std::floor((t - start + kEpsPpq) / lengthQ) * lengthQ : start;
}
} // namespace

void Ribbon::setGrid(double patternStartPpq, double lengthQuarters, bool boundary, double boundaryPpq, bool preCount) noexcept
{
    before_ = grid_; // frames before a boundary still play the previous block's pattern
    grid_ = {patternStartPpq, lengthQuarters > 0.0 ? lengthQuarters : 0.0};
    gridBoundary_ = boundary;
    boundaryPpq_ = boundaryPpq;
    gridPreCount_ = preCount;
}

// Grid lines of one pattern: k · q from each pass start, the pass end (the next start) always one of them.
double Ribbon::gridAfter(double t, double q) const noexcept
{
    auto after = [q](double at, const Grid& g) {
        const double s = passStart(at, g.start, g.lengthQ);
        const double line = s + std::ceil((at - s - kEpsPpq) / q) * q;
        return g.lengthQ > 0.0 && line > s + g.lengthQ - kEpsPpq ? s + g.lengthQ : line;
    };
    if (gridPreCount_) // the count-in plays no pattern: the PPQ grid, which reaches step 1 at PPQ 0
        return after(t, Grid {});
    if (gridBoundary_ && t < boundaryPpq_ - kEpsPpq)
    {
        const double line = after(t, before_);
        if (line < boundaryPpq_ - kEpsPpq)
            return line;
        t = boundaryPpq_;
    }
    return after(t, grid_);
}

double Ribbon::gridBefore(double t, double q) const noexcept
{
    const Grid& g = gridPreCount_ ? Grid {} : (gridBoundary_ && t < boundaryPpq_ - kEpsPpq ? before_ : grid_);
    const double s = passStart(t, g.start, g.lengthQ);
    return s + std::floor((t - s + kEpsPpq) / q) * q;
}

bool Ribbon::quantizing(const BlockContext& ctx) const noexcept
{
    return mode_ == Mode::Repeat && effectivePosition() >= 0 && ctx.playing && ctx.ppqEnd > ctx.ppqStart
           && ! gridPreCount_;
}

// A pad press taken out of the router: held like observe() counts it, its first note one grid line away.
void Ribbon::deferPress(const BlockContext& ctx, const notes::NoteEvent& e) noexcept
{
    const auto t = static_cast<std::size_t>(e.track);
    const auto bit = static_cast<std::uint16_t>(1u << e.track);
    stoppedRepeats_ = static_cast<std::uint16_t>(stoppedRepeats_ & ~bit);
    if (heldCount_[t] < 255)
        ++heldCount_[t];
    held_ = static_cast<std::uint16_t>(held_ | bit);
    velocity_[t] = e.velocity;
    semitones_[t] = e.semitones;
    pressure_[t] = -1;
    float slice = 0.0f;
    if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(kSliceSlot, slice))
    {
        sliceValues_[t][static_cast<std::size_t>(kSliceSlot)] = slice;
        sliceLock_[t] = notes::LockSet {std::uint64_t {1} << kSliceSlot, sliceValues_[t].data(), nullptr};
        sliceMask_ = static_cast<std::uint16_t>(sliceMask_ | bit);
    }
    else
        sliceMask_ = static_cast<std::uint16_t>(sliceMask_ & ~bit);

    const double p0 = ctx.ppqStart;
    const double ppf = (ctx.ppqEnd - p0) / (ctx.frames > 0 ? ctx.frames : kBlockFrames);
    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : 120.0;
    const double q = model::ribbon::repeatQuarters(model::ribbon::repeatZone(effectivePosition(), repeatZones_), repeatZones_);
    const double heard = p0 + (e.frame + e.recordFrames) * ppf; // where the press was heard (Engine::heardOffset)
    const double late = std::fmin(0.25 * q, kLateMs / 1000.0 * bpm / 60.0);
    const double last = gridBefore(heard, q);
    const double line = heard - last <= late ? last : gridAfter(heard, q);
    deferred_ = static_cast<std::uint16_t>(deferred_ | bit);
    if (line < p0 - kEpsPpq) // already rendered: the note plays now and is recorded on its line
    {
        catchUp_ = static_cast<std::uint16_t>(catchUp_ | bit);
        catchUpPpq_[t] = line;
    }
    else
        catchUp_ = static_cast<std::uint16_t>(catchUp_ & ~bit);
}

void Ribbon::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    repeatActive_ = false;
    phase_ = 0.0;
    // The router forgets its held pads in prepare (their releases never come): so does the ribbon.
    heldCount_.fill(0);
    sincePress_.fill(1e9);
    held_ = sticky_ = targets_ = stoppedRepeats_ = deferred_ = catchUp_ = sliceMask_ = 0;
    changed();
}

void Ribbon::onPadPressure(int pad, int pressure, const notes::PadState& pads) noexcept
{
    switch (pads.mode)
    {
        case notes::PadMode::Play:
        case notes::PadMode::Track: onPressure(pad & (kTracks - 1), pressure); break;
        case notes::PadMode::Slice:
        case notes::PadMode::Scale: onPressure(pads.selected & (kTracks - 1), pressure); break;
        default: break;
    }
}

void Ribbon::onStrip(int position, bool contact) noexcept
{
    const int p = model::ribbon::clampPosition(position);
    if (! contact)
    {
        if (contact_ && hold_) // HOLD: the last touched value stays (RIB-005)
        {
            latched_ = true;
            latchedPosition_ = position_;
        }
        contact_ = false;
        changed();
        return;
    }
    if (! contact_)
        stoppedRepeats_ = 0;
    if (! contact_ || p != position_)
        changed();
    contact_ = true;
    position_ = p;
}

void Ribbon::onPressure(int track, int pressure) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    pressure_[static_cast<std::size_t>(track)] =
        static_cast<std::int16_t>(pressure < 0 ? 0 : (pressure > kMaxLevel ? kMaxLevel : pressure));
}

void Ribbon::onPitchBend(int track, int value14) noexcept
{
    if (track < 0 || track >= kTracks || mode_ != Mode::Pitch) // RIB-007: PITCH mode only
        return;
    const auto bit = static_cast<std::uint16_t>(1u << track);
    const float cents = model::ribbon::bendCents(value14, bottomCents_, topCents_);
    bend_[static_cast<std::size_t>(track)] = pitchOffset01(cents);
    bendMask_ = static_cast<std::uint16_t>(cents != 0.0f ? (bendMask_ | bit) : (bendMask_ & ~bit));
    bendDirty_ = true;
}

void Ribbon::releaseAll() noexcept
{
    latched_ = false;
    sticky_ = 0;
    changed();
}

void Ribbon::setMode(Mode m) noexcept
{
    if (m == mode_)
        return;
    mode_ = m;
    hold_ = false; // RIB-005: changing MODE cancels HOLD
    releaseAll();
    repeatActive_ = false;
    deferred_ = catchUp_ = 0;
    if (m != Mode::Pitch && bendMask_ != 0) // incoming pitch bend acts in PITCH mode only
    {
        bendMask_ = 0;
        bendDirty_ = true;
    }
}

void Ribbon::setHold(bool on) noexcept
{
    if (on == hold_)
        return;
    hold_ = on;
    if (! on)
        releaseAll(); // `releaseParameters`: values return to base
}

void Ribbon::setApplyTo(ApplyTo a) noexcept
{
    if (a == applyTo_)
        return;
    applyTo_ = a;
    changed();
}

void Ribbon::setRepeatZones(RepeatZones z) noexcept
{
    if (z == repeatZones_)
        return;
    repeatZones_ = z;
    changed();
}

void Ribbon::setRepeatPriority(RepeatPriority p) noexcept
{
    if (p == repeatPriority_)
        return;
    repeatPriority_ = p;
    changed();
}

void Ribbon::setPitchRange(int bottomCents, int topCents) noexcept
{
    bottomCents_ = bottomCents < -2400 ? -2400 : (bottomCents > 0 ? 0 : bottomCents);
    topCents_ = topCents < 0 ? 0 : (topCents > 2400 ? 2400 : topCents);
    changed();
}

void Ribbon::setItem(int set, int item, const UserItem& it) noexcept
{
    auto clamp01 = [](float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); };
    UserItem& dst = items_[static_cast<std::size_t>(set & 1)][static_cast<std::size_t>(item & (model::ribbon::kUserItems - 1))];
    dst.target = it.target;
    dst.bottom01 = clamp01(it.bottom01);
    dst.top01 = clamp01(it.top01);
    changed();
}

int Ribbon::effectivePosition() const noexcept
{
    return contact_ ? position_ : (hold_ && latched_ ? latchedPosition_ : -1);
}

std::uint8_t Ribbon::ledMask() const noexcept
{
    const int p = effectivePosition();
    return model::ribbon::ledMask(mode_, p < 0 ? 0 : p, p >= 0, repeatZones_);
}

double Ribbon::repeatIntervalFrames(double bpm) const noexcept
{
    const int p = effectivePosition();
    if (mode_ != Mode::Repeat || p < 0)
        return 0.0;
    const double b = bpm > 0.0 ? bpm : 120.0;
    return model::ribbon::repeatQuarters(model::ribbon::repeatZone(p, repeatZones_), repeatZones_) * 60.0 / b * sampleRate_;
}

float Ribbon::pitchCents() const noexcept
{
    const int p = effectivePosition();
    return p < 0 ? 0.0f : model::ribbon::pitchCents(p, bottomCents_, topCents_);
}

std::uint16_t Ribbon::repeatTargets() const noexcept
{
    if (repeatPriority_ == RepeatPriority::HeldFirst && held_ != 0)
        return held_;
    switch (applyTo_)
    {
        case ApplyTo::HeldPads: return held_;
        case ApplyTo::SelectedTrack: return static_cast<std::uint16_t>(1u << selected_);
        case ApplyTo::AllTracks: return 0xFFFFu;
    }
    return 0;
}

void Ribbon::stopRepeats() noexcept
{
    if (mode_ == Mode::Repeat && effectivePosition() >= 0)
    {
        stoppedRepeats_ = repeatTargets();
        repeatActive_ = false;
    }
    deferred_ = catchUp_ = 0;
}

int Ribbon::collectHits(const BlockContext& ctx, std::span<notes::NoteEvent, kMaxHits> out) noexcept
{
    const int p = effectivePosition();
    const bool engaged = mode_ == Mode::Repeat && p >= 0;
    for (auto& s : sincePress_)
        s += kBlockFrames;
    if (! ctx.playing) // a quantised press waits for the running transport's grid only
        deferred_ = catchUp_ = 0;
    const auto repeatTracks = static_cast<std::uint16_t>(engaged ? repeatTargets() & ~stoppedRepeats_ : 0);
    const auto fire = static_cast<std::uint16_t>(repeatTracks | deferred_);
    if (fire == 0)
    {
        repeatActive_ = false;
        return 0;
    }
    if (! repeatActive_)
    {
        repeatActive_ = true;
        phase_ = 0.0; // free run: the first repeat one interval after REPEAT became active
    }
    if (engaged)
        lastQuarters_ = model::ribbon::repeatQuarters(model::ribbon::repeatZone(p, repeatZones_), repeatZones_);
    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : 120.0;
    const double quarters = lastQuarters_;
    const double interval = quarters * 60.0 / bpm * sampleRate_;

    int hitFrame = -1;
    double hitAt = 0.0; // the exact hit time in frames from the block start (the phase keeps the fraction)
    double ppf = 0.0;
    if (ctx.playing && ctx.ppqEnd > ctx.ppqStart) // on the pattern's grid, like the sequencer's steps
    {
        const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
        ppf = (p1 - p0) / (ctx.frames > 0 ? ctx.frames : kBlockFrames);
        const double at = gridAfter(p0, quarters);
        if (at < p1 - kEpsPpq)
        {
            hitFrame = frameAt(at, p0, ppf);
            hitAt = (at - p0) / ppf;
        }
    }
    else // stopped: free-running from the activation, rate changes from the last hit
    {
        const double t = interval - phase_;
        hitAt = t < 0.0 ? 0.0 : t;
        if (hitAt < static_cast<double>(kBlockFrames))
            hitFrame = static_cast<int>(hitAt);
    }
    phase_ = hitFrame >= 0 ? static_cast<double>(kBlockFrames) - hitAt : phase_ + kBlockFrames;
    // A grid line in this block plays the late presses too (a catch-up a few frames before it would flam).
    const auto now = static_cast<std::uint16_t>(hitFrame >= 0 ? fire : catchUp_);
    if (now == 0)
        return 0;

    int n = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        if (! (now >> t & 1u))
            continue;
        const auto ti = static_cast<std::size_t>(t);
        const auto bit = static_cast<std::uint16_t>(1u << t);
        const bool first = (deferred_ & bit) != 0, late = hitFrame < 0;
        const bool isHeld = (held_ & bit) != 0;
        // the pad's own hit is that note (no flam); a quantised press has none, and unheld targets have no pad hit
        if (! first && isHeld && sincePress_[ti] - kBlockFrames + hitFrame < 0.5 * interval)
            continue;
        notes::NoteEvent& e = out[static_cast<std::size_t>(n++)];
        e = notes::NoteEvent {};
        e.track = static_cast<std::uint8_t>(t);
        const int pr = pressure_[ti];
        if (isHeld || first)
        {
            e.velocity = static_cast<std::uint8_t>(pr >= 0 ? (pr > 0 ? pr : 1) : (velocity_[ti] > 0 ? velocity_[ti] : 1));
            e.semitones = semitones_[ti]; // the held pad's scale note (0 in PLAY / SLICE)
            e.locks = (sliceMask_ & bit) != 0 ? &sliceLock_[ti] : nullptr;
        }
        else
        {
            e.velocity = static_cast<std::uint8_t>(velocity_[ti] > 0 ? velocity_[ti] : 100);
            e.semitones = 0;
            e.locks = nullptr;
        }
        e.kind = notes::NoteKind::On;
        e.source = notes::NoteSource::Repeat;
        e.frame = static_cast<std::uint8_t>(late ? 0 : hitFrame);
        e.ducks = false; // the router sets it
        if (first)
        {
            const double line = late ? catchUpPpq_[ti] : ctx.ppqStart + hitAt * ppf;
            if (late) // recorded on its line (the sequencer places a hit at frame + recordFrames)
                e.recordFrames = static_cast<std::int32_t>(std::lround((line - ctx.ppqStart) / ppf));
            // the next repeat is one interval after the line, never skipped as a flam
            sincePress_[ti] = static_cast<double>(kBlockFrames) - (late ? (line - ctx.ppqStart) / ppf : hitAt);
            deferred_ = static_cast<std::uint16_t>(deferred_ & ~bit);
            catchUp_ = static_cast<std::uint16_t>(catchUp_ & ~bit);
        }
    }
    return n;
}

void Ribbon::observe(std::span<const notes::NoteEvent> events, const notes::PadState& pads) noexcept
{
    for (const auto& e : events)
    {
        if (e.source != notes::NoteSource::Pad || e.track >= kTracks)
            continue;
        const auto t = static_cast<std::size_t>(e.track);
        if (e.kind == notes::NoteKind::On)
        {
            stoppedRepeats_ = static_cast<std::uint16_t>(stoppedRepeats_ & ~(1u << t));
            sliceMask_ = static_cast<std::uint16_t>(sliceMask_ & ~(1u << t)); // the instrument keeps this hit's slice
            if (heldCount_[t] < 255)
                ++heldCount_[t];
            velocity_[t] = e.velocity;
            semitones_[t] = e.semitones;
            pressure_[t] = -1;
            sincePress_[t] = static_cast<double>(kBlockFrames - e.frame); // at the end of this block
        }
        else if (e.kind == notes::NoteKind::Off && heldCount_[t] > 0)
            --heldCount_[t];
        else if (e.kind == notes::NoteKind::Pressure)
        {
            const int p = e.velocity > 0 ? static_cast<int>(e.velocity)
                                         : static_cast<int>(std::lround(e.value * kMaxLevel));
            onPressure(e.track, p);
        }
    }
    std::uint16_t held = 0;
    for (int t = 0; t < kTracks; ++t)
        if (heldCount_[static_cast<std::size_t>(t)] > 0)
            held = static_cast<std::uint16_t>(held | (1u << t));
    held_ = held;
    selected_ = static_cast<std::uint8_t>(pads.selected & (kTracks - 1));

    std::uint16_t targets = 0;
    if (effectivePosition() >= 0 && mode_ != Mode::Repeat)
    {
        switch (applyTo_)
        {
            case ApplyTo::HeldPads:
                if (hold_)
                    sticky_ = static_cast<std::uint16_t>(sticky_ | held_); // they keep the value under HOLD
                targets = static_cast<std::uint16_t>(held_ | (hold_ ? sticky_ : 0));
                break;
            case ApplyTo::SelectedTrack: targets = static_cast<std::uint16_t>(1u << selected_); break;
            case ApplyTo::AllTracks: targets = 0xFFFF; break;
        }
    }
    if (targets != targets_)
        changed();
    targets_ = targets;
}

int Ribbon::wanted(std::array<Out, kMaxOut>& out) const noexcept
{
    const int p = effectivePosition();
    if (p < 0)
        return 0;
    if (mode_ == Mode::Pitch)
    {
        out[0] = {pitchId_, pitchOffset01(model::ribbon::pitchCents(p, bottomCents_, topCents_)), false};
        return 1;
    }
    if (mode_ != Mode::User1 && mode_ != Mode::User2)
        return 0;
    const auto& set = items_[mode_ == Mode::User1 ? 0 : 1];
    int n = 0;
    for (const auto& it : set)
    {
        if (it.target >= kNoDest)
            continue;
        bool dup = false; // two items on one target: the first wins
        for (int j = 0; j < n && ! dup; ++j)
            dup = out[static_cast<std::size_t>(j)].dest == it.target;
        if (! dup)
            out[static_cast<std::size_t>(n++)] = {it.target, model::ribbon::userValue(p, it.bottom01, it.top01), true};
    }
    return n;
}
} // namespace engine::mod
