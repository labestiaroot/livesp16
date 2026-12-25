#include "domain/Performer.h"

#include "domain/SliceEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/XyFx.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "model/RibbonLaw.h"
#include "model/Scales.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace domain
{
namespace
{
using engine::TransportCmd;
using engine::bridge::ControlId;
using params::ParamId;

static_assert(static_cast<int>(PadMode::Scale) == static_cast<int>(engine::notes::PadMode::Scale) &&
              static_cast<int>(PadMode::Track) == static_cast<int>(engine::notes::PadMode::Track) &&
              static_cast<int>(PadMode::Mute) == static_cast<int>(engine::notes::PadMode::Mute) &&
              static_cast<int>(PadMode::Slice) == static_cast<int>(engine::notes::PadMode::Slice));
static_assert(static_cast<int>(model::ribbon::Mode::Pitch) == 0);
static_assert(base::kPads == base::kTracks);

constexpr std::string_view kRecordLabel = "RECORD"; // edit::CommandGroup's recording-pass label
// Pattern lengths 1–64 (files hold 1–64; the panel enforces 4–64 per manual A p.83, SCN-011).
constexpr int kMinLength = 1, kMaxLength = base::kStepsPerPattern;

int wrap(int v, int n) noexcept
{
    return ((v % n) + n) % n;
}
bool isNoteTrig(int trig) noexcept
{
    return trig == static_cast<int>(model::Trig::Full) || trig == static_cast<int>(model::Trig::Half);
}
base::SceneIndex sceneOf(int s) noexcept
{
    return base::SceneIndex{wrap(s, base::kScenes)};
}
base::TrackIndex trackOf(int t) noexcept
{
    return base::TrackIndex{wrap(t, base::kTracks)};
}
base::PatternIndex patternOf(int p) noexcept
{
    return base::PatternIndex{wrap(p, base::kPatterns)};
}
base::Scope scopeOf(int s, int t) noexcept
{
    return base::Scope::ofTrack(sceneOf(s), trackOf(t));
}

const model::Track& trackAt(const model::Project& p, int s, int t) noexcept
{
    return p.scenes[static_cast<std::size_t>(wrap(s, base::kScenes))]
        .tracks[static_cast<std::size_t>(wrap(t, base::kTracks))];
}
const model::Pattern& patternAt(const model::Project& p, int s, int q) noexcept
{
    return p.scenes[static_cast<std::size_t>(wrap(s, base::kScenes))]
        .patterns[static_cast<std::size_t>(wrap(q, base::kPatterns))];
}

std::unique_ptr<edit::Command> setBool(ParamId id, int s, int t, bool on)
{
    return std::make_unique<edit::SetParam>(id, scopeOf(s, t), on ? 1.0 : 0.0, edit::Coalesce::No);
}

// Updates scoped pattern fields in the model without adding an undo step or triggering SceneImage rebuilds.
class SetScopedPatternQuiet final : public edit::Command
{
public:
    SetScopedPatternQuiet(model::PatternScope scope, int scene, int track, int pattern) noexcept
        : Command(edit::CommandKind::Other), scope_(scope), scene_(scene), track_(track), pattern_(pattern)
    {
    }
    std::string_view label() const override { return "PATTERN"; }
    void apply(model::Project& p) override
    {
        p.settings.patternScope = scope_;
        const auto pat = static_cast<std::uint8_t>(pattern_);
        switch (scope_)
        {
        case model::PatternScope::Global:
            p.settings.currentPattern = pattern_;
            for (auto& sc : p.scenes)
            {
                sc.scenePattern = pat;
                sc.trackPatterns.fill(pat);
            }
            break;
        case model::PatternScope::Scene:
            p.scenes[static_cast<std::size_t>(scene_)].scenePattern = pat;
            p.scenes[static_cast<std::size_t>(scene_)].trackPatterns.fill(pat);
            break;
        case model::PatternScope::Track:
            p.scenes[static_cast<std::size_t>(scene_)].trackPatterns[static_cast<std::size_t>(track_)] = pat;
            break;
        }
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet& c) const override
    {
        const auto pat = base::PatternIndex{pattern_ & (base::kPatterns - 1)};
        switch (scope_)
        {
        case model::PatternScope::Global:
            for (int s = 0; s < base::kScenes; ++s)
                c.add(edit::StructuralChange{edit::Structure::TrackPattern,
                                             base::Scope::ofTrack(base::SceneIndex{s}, base::TrackIndex{0}), pat});
            break;
        case model::PatternScope::Scene:
            c.add(edit::StructuralChange{
                edit::Structure::TrackPattern,
                base::Scope::ofTrack(base::SceneIndex{scene_ & (base::kScenes - 1)}, base::TrackIndex{0}), pat});
            break;
        case model::PatternScope::Track:
            c.add(edit::StructuralChange{edit::Structure::TrackPattern,
                                         base::Scope::ofTrack(base::SceneIndex{scene_ & (base::kScenes - 1)},
                                                              base::TrackIndex{track_ & (base::kTracks - 1)}),
                                         pat});
            break;
        }
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    model::PatternScope scope_;
    int scene_, track_, pattern_;
};
} // namespace

Performer::Performer(edit::CommandBus& bus, engine::bridge::EngineBridge* bridge)
    : bus_(bus), bridge_(bridge), tap_(std::make_unique<model::musictime::TapTempo>())
{
    for (auto& row : pendingScoped_)
        row.fill(-1);
}

Performer::~Performer() = default;

// ---- touch strip, MAIN VOLUME -------------------------------------------------------------------------------------

void Performer::nextStripMode() noexcept
{
    stripMode_ = static_cast<int>(model::ribbon::nextMode(static_cast<model::ribbon::Mode>(stripMode_))); // RIB-001
    stripHold_ = false; // RIB-005: a MODE change cancels HOLD (the engine's ribbon does the same)
    stripLatched_ = -1;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonMode, static_cast<float>(stripMode_));
}

void Performer::toggleScratchMode() noexcept
{
    constexpr int kScratch = static_cast<int>(model::ribbon::Mode::Scratch);
    if (stripMode_ != kScratch)
    {
        modeBeforeScratch_ = stripMode_;
        stripMode_ = kScratch;
    }
    else
    {
        stripMode_ = modeBeforeScratch_;
    }
    stripHold_ = false;
    stripLatched_ = -1;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonMode, static_cast<float>(stripMode_));
}

void Performer::toggleStripHold() noexcept
{
    if (stripMode_ == static_cast<int>(model::ribbon::Mode::Scratch))
        return;
    stripHold_ = ! stripHold_;
    if (! stripHold_)
        stripLatched_ = -1;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonHold, 0.0f, stripHold_);
}

void Performer::strip(int position, bool contact) noexcept
{
    const int p = model::ribbon::clampPosition(position);
    if (contact)
        stripPos_ = p;
    else if (stripContact_ && stripHold_)
        stripLatched_ = stripPos_; // HOLD keeps the last value and its LEDs (RIB-005)
    stripContact_ = contact;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonStrip, static_cast<float>(stripPos_), contact);
    if (xyFxStripActive_ && bridge_ != nullptr)
        bridge_->control(ControlId::Xy, static_cast<float>(stripPos_), contact,
                         static_cast<int>(engine::fxbank::XyField::StripTouch));
}

void Performer::resetStripState() noexcept
{
    stripPos_ = 0;
    stripLatched_ = -1;
    const bool wasContact = stripContact_;
    stripContact_ = false;
    if (wasContact && bridge_ != nullptr)
    {
        bridge_->control(ControlId::RibbonStrip, static_cast<float>(stripPos_), false);
        if (xyFxStripActive_ && bridge_ != nullptr)
            bridge_->control(ControlId::Xy, static_cast<float>(stripPos_), false,
                             static_cast<int>(engine::fxbank::XyField::StripTouch));
    }
}

void Performer::setStripApplyTo(int applyTo) noexcept
{
    const int v = std::clamp(applyTo, 0, static_cast<int>(model::ribbon::ApplyTo::AllTracks));
    if (v == stripApplyTo_)
        return;
    stripApplyTo_ = v;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonApplyTo, static_cast<float>(v));
}

void Performer::setStripRepeatZones(int zones) noexcept
{
    const int v = std::clamp(zones, 0, static_cast<int>(model::ribbon::RepeatZones::Eight));
    if (v == stripRepeatZones_)
        return;
    stripRepeatZones_ = v;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonRepeatZones, static_cast<float>(v));
}

void Performer::setStripRepeatPriority(int priority) noexcept
{
    const int v = std::clamp(priority, 0, static_cast<int>(model::ribbon::RepeatPriority::ModeOnly));
    if (v == stripRepeatPriority_)
        return;
    stripRepeatPriority_ = v;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonRepeatPriority, static_cast<float>(v));
}

void Performer::setStripScratchDirect(bool direct) noexcept
{
    const int v = direct ? 1 : 0;
    if (v == stripScratchDirect_)
        return;
    stripScratchDirect_ = v;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonScratchLaw, 0.0f, direct);
}

bool Performer::stripScratch() const noexcept
{
    return stripMode_ == static_cast<int>(model::ribbon::Mode::Scratch);
}

void Performer::setMainVolume(int value) noexcept
{
    const int v = std::clamp(value, 0, 1023);
    if (v == mainVolume_)
        return;
    mainVolume_ = v;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::MainKnob, static_cast<float>(v));
}

int Performer::stripPosition() const noexcept
{
    return stripContact_ ? stripPos_ : (stripHold_ ? stripLatched_ : -1);
}

std::uint8_t Performer::stripLeds() const noexcept
{
    const int p = stripPosition();
    if (p < 0)
        return 0;
    return model::ribbon::ledMask(static_cast<model::ribbon::Mode>(stripMode_), p, true,
                                  static_cast<model::ribbon::RepeatZones>(stripRepeatZones_));
}

// ---- pads ---------------------------------------------------------------------------------------------------------

int Performer::postPadNote(int rackOrNeg1, int pad, int rawVelocity) noexcept
{
    if (pad < 0 || pad >= base::kPads || bridge_ == nullptr)
        return 0;
    const int v = padVelocity(rawVelocity, feel_);
    if (v <= 0 || direct_)
        return v;
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(pad);
    n.rack = static_cast<std::int8_t>(rackOrNeg1);
    n.track = static_cast<std::uint8_t>(pad);
    n.velocity = static_cast<std::uint8_t>(v);
    return bridge_->postNote(n) ? v : 0;
}

int Performer::padPress(int pad, int rawVelocity) noexcept
{
    return postPadNote(-1, pad, rawVelocity);
}

int Performer::padPressForRack(int rack, int pad, float velocity) noexcept
{
    if (rack < 0 || rack >= base::kRacks || ! std::isfinite(velocity))
        return 0;
    const int raw = static_cast<int>(std::lround(std::clamp(velocity, 0.0f, 127.0f)));
    return postPadNote(rack, pad, raw);
}

void Performer::padRelease(int pad) noexcept
{
    if (pad < 0 || pad >= base::kPads || bridge_ == nullptr || direct_)
        return;
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(pad);
    n.track = static_cast<std::uint8_t>(pad);
    n.velocity = 0; // the engine releases the note the press started, whatever the mode is now
    bridge_->postNote(n);
}

void Performer::padPressure(int pad, int pressure) noexcept
{
    if (pad < 0 || pad >= base::kPads || silent_ || bridge_ == nullptr)
        return;
    const int p = std::clamp(pressure, 0, 127);
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(pad);
    n.track = static_cast<std::uint8_t>(pad);
    n.velocity = static_cast<std::uint8_t>(p);
    n.kind = engine::notes::NoteKind::Pressure;
    bridge_->postNote(n);
}

void Performer::setPadMode(PadMode m) noexcept
{
    mode_ = m;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::PadMode, static_cast<float>(silent_ ? PadMode::Mute : m)); // MUTE: no sound
}

void Performer::setPadsSilent(bool silent) noexcept
{
    if (silent == silent_)
        return;
    silent_ = silent;
    setPadMode(mode_);
}

void Performer::setSelected(int track) noexcept
{
    selected_ = wrap(track, base::kTracks);
    if (bridge_ != nullptr)
        bridge_->control(ControlId::SelectedTrack, 0.0f, false, selected_);
}

void Performer::setShift(bool held) noexcept
{
    if (held == shift_)
        return;
    shift_ = held;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::Shift, 0.0f, held);
}

// ---- transport ----------------------------------------------------------------------------------------------------

void Performer::transportCmd(int kind, double value) noexcept
{
    postedAt_ = feedBlocks_;
    postedTransportSeq_ = feedTransportSeq_;
    transportCmdPending_ = true;
    if (bridge_ != nullptr)
        bridge_->transport(static_cast<TransportCmd::Kind>(kind), value);
}

void Performer::play()
{
    switch (state_)
    {
    case TransportState::Stopped:
    {
        const int bars = recArmed_ ? preCount_ : 0; // SEQ-044: the pre-count runs when recording from stop
        transportCmd(TransportCmd::Play, static_cast<double>(bars));
        state_ = bars > 0 ? TransportState::PreCount : TransportState::Playing;
        break;
    }
    case TransportState::Playing:
        transportCmd(TransportCmd::Pause, 0.0); // PLAY while playing pauses (SEQ-006)
        state_ = TransportState::Paused;
        break;
    case TransportState::Paused:
        transportCmd(TransportCmd::Continue, 0.0);
        state_ = TransportState::Playing;
        break;
    case TransportState::PreCount: // PLAY during the count-in cancels it
        transportCmd(TransportCmd::Stop, 1.0);
        state_ = TransportState::Stopped;
        break;
    }
}

void Performer::stop()
{
    // STOP returns to step 1 and cuts loops; pressed again while stopped it cuts the remaining voices and FX tails.
    // Guard against fast double-tap while the engine feed still reports playing within the settle window.
    const bool seqTracking = (feedTransportSeq_ != 0 || postedTransportSeq_ != 0);
    bool stopPending = false;
    if (seqTracking)
        stopPending = transportCmdPending_ && feedPlaying_ && ! (feedTransportSeq_ > postedTransportSeq_);
    else
        stopPending = feedBlocks_ > 0 && feedBlocks_ < postedAt_ + kSettleBlocks && feedPlaying_;
    if (state_ == TransportState::Stopped && ! stopPending)
        transportCmd(TransportCmd::HardStop, 0.0);
    else
        transportCmd(TransportCmd::Stop, 1.0);
    state_ = TransportState::Stopped;
}

void Performer::toggleRecArm()
{
    recArmed_ = ! recArmed_;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RecordArm, 0.0f, recArmed_);
}

std::optional<double> Performer::tap(double nowMs)
{
    const auto bpm = tap_->tap(nowMs);
    if (! bpm)
        return std::nullopt;
    const double b = model::musictime::clampBpm(*bpm);
    bus_.execute(std::make_unique<edit::SetParam>(ParamId::ProjectTempo, base::Scope::project(), b));
    return b;
}

void Performer::nudge(int direction, bool held) noexcept
{
    const int dir = direction > 0 ? 1 : (direction < 0 ? -1 : 0);
    int next = nudge_;
    if (held)
        next = dir;
    else if (nudge_ == dir)
        next = 0; // releasing the other side's key keeps the held one
    if (next == nudge_)
        return;
    nudge_ = next;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::Nudge, static_cast<float>(nudge_));
}

void Performer::resetNudge() noexcept
{
    if (nudge_ != 0)
    {
        nudge_ = 0;
        if (bridge_ != nullptr)
            bridge_->control(ControlId::Nudge, 0.0f);
    }
    if (bridge_ != nullptr)
        bridge_->control(ControlId::MidiNudgeReset, 0.0f);
}

void Performer::erase(int track, bool held) noexcept
{
    if (bridge_ != nullptr)
        bridge_->control(ControlId::Erase, 0.0f, held, wrap(track, base::kTracks));
}

void Performer::observe(bool playing, int scene, int pattern, std::uint64_t blocks, std::uint64_t transportSeq) noexcept
{
    feedBlocks_ = blocks;
    feedTransportSeq_ = transportSeq;
    if (bridge_ != nullptr && bridge_->switchSeq() > postedScopeSeq_)
        for (auto& row : pendingScoped_)
            row.fill(-1);
    if (blocks == 0)
        return; // no engine block yet: the model's current scene / pattern count
    feedPlaying_ = playing;
    feedScene_ = wrap(scene, base::kScenes);
    feedPattern_ = wrap(pattern, base::kPatterns);
    if (pendingPattern_ >= 0 && feedScene_ == pendingScene_ && feedPattern_ == pendingPattern_)
        pendingScene_ = pendingPattern_ = -1; // the switch happened
    // Acknowledge a posted command once the feed has advanced past the posted seq.
    const bool seqTracking = (feedTransportSeq_ != 0 || postedTransportSeq_ != 0);
    bool canAdopt = true;
    if (transportCmdPending_)
    {
        if (seqTracking)
        {
            canAdopt = (feedTransportSeq_ > postedTransportSeq_);
            if (canAdopt)
                transportCmdPending_ = false;
        }
        else
        {
            canAdopt = (blocks >= postedAt_ + kSettleBlocks);
            if (canAdopt)
                transportCmdPending_ = false;
        }
    }
    if (! canAdopt)
        return; // the engine may not have seen our last command yet
    if (playing && (state_ == TransportState::Stopped || state_ == TransportState::Paused))
        state_ = TransportState::Playing; // started elsewhere (MIDI START, a project open)
    else if (playing && state_ == TransportState::PreCount)
        state_ = TransportState::Playing;
    else if (! playing && state_ == TransportState::Playing)
        state_ = TransportState::Stopped; // stopped elsewhere
}

void Performer::observeQueued(int scene, int pattern) noexcept
{
    if (feedBlocks_ == 0)
        return;
    const bool seqTracking = (feedTransportSeq_ != 0 || postedTransportSeq_ != 0);
    if (sceneCmdPending_)
    {
        bool canAdopt = true;
        if (seqTracking)
            canAdopt = (feedTransportSeq_ > postedTransportSeq_);
        else
            canAdopt = (feedBlocks_ >= postedAt_ + kSettleBlocks);
        if (! canAdopt)
            return; // our own request may not be in the feed yet
    }
    else if (! seqTracking && feedBlocks_ < postedAt_ + kSettleBlocks)
        return; // our own request may not be in the feed yet
    if (sceneCmdPending_ && (! seqTracking || feedTransportSeq_ > postedTransportSeq_))
        sceneCmdPending_ = false;
    if (pattern < 0)
    {
        pendingScene_ = pendingPattern_ = -1;
        return;
    }
    pendingScene_ = scene >= 0 ? wrap(scene, base::kScenes) : currentScene();
    pendingPattern_ = wrap(pattern, base::kPatterns);
}

// ---- scenes and patterns ------------------------------------------------------------------------------------------

int Performer::currentScene() const noexcept
{
    return feedScene_ >= 0 ? feedScene_ : wrap(bus_.project().settings.currentScene, base::kScenes);
}

int Performer::currentPattern() const noexcept
{
    return feedPattern_ >= 0 ? feedPattern_ : wrap(bus_.project().settings.currentPattern, base::kPatterns);
}

void Performer::requestPattern(int scene, int pattern)
{
    scene = wrap(scene, base::kScenes);
    pattern = wrap(pattern, base::kPatterns);
    const bool current = scene == currentScene() && pattern == currentPattern();
    if (bridge_ != nullptr)
        bridge_->post(engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(scene),
                                                static_cast<std::uint8_t>(pattern), false, 0.0f});
    postedAt_ = feedBlocks_;
    postedTransportSeq_ = feedTransportSeq_;
    sceneCmdPending_ = (bridge_ != nullptr);
    if (current)
        pendingScene_ = pendingPattern_ = -1; // the current pattern again cancels a pending switch (SCN-021)
    else
    {
        pendingScene_ = scene;
        pendingPattern_ = pattern;
    }
}

void Performer::requestScopedPattern(model::PatternScope scope, int scene, int track, int pattern)
{
    scene = wrap(scene, base::kScenes);
    track = wrap(track, base::kTracks);
    pattern = wrap(pattern, base::kPatterns);
    const auto pat = static_cast<std::int8_t>(pattern);
    switch (scope)
    {
    case model::PatternScope::Global:
        for (auto& row : pendingScoped_)
            row.fill(pat);
        break;
    case model::PatternScope::Scene:
        pendingScoped_[static_cast<std::size_t>(scene)].fill(pat);
        break;
    case model::PatternScope::Track:
        pendingScoped_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)] = pat;
        break;
    }
    if (bridge_ != nullptr)
    {
        postedScopeSeq_ = bridge_->switchSeq();
        if (scope == model::PatternScope::Global && pattern != currentPattern())
        {
            const int cur = currentScene();
            bridge_->post(engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(cur),
                                                    static_cast<std::uint8_t>(pattern), false, 0.0f});
            postedAt_ = feedBlocks_;
            postedTransportSeq_ = feedTransportSeq_;
            sceneCmdPending_ = (bridge_ != nullptr);
            pendingScene_ = cur;
            pendingPattern_ = pattern;
        }
        bridge_->requestPatternForScope(scope, scene, track, pattern);
        if (! playing())
            bus_.execute(std::make_unique<SetScopedPatternQuiet>(scope, scene, track, pattern));
        return;
    }
    for (auto& row : pendingScoped_)
        row.fill(-1);
    bus_.execute(std::make_unique<SetScopedPatternQuiet>(scope, scene, track, pattern));
}

int Performer::activePatternFor(int scene, int track) const noexcept
{
    const int s = wrap(scene, base::kScenes);
    const int t = wrap(track, base::kTracks);
    if (bridge_ != nullptr)
        return bridge_->activePatternFor(s, t);
    return wrap(
        static_cast<int>(bus_.project().scenes[static_cast<std::size_t>(s)].trackPatterns[static_cast<std::size_t>(t)]),
        base::kPatterns);
}

int Performer::queuedPatternFor(int scene, int track) const noexcept
{
    const int s = wrap(scene, base::kScenes);
    const int t = wrap(track, base::kTracks);
    if (bridge_ == nullptr)
        return -1;
    if (bridge_->switchSeq() <= postedScopeSeq_)
        return pendingScoped_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
    return bridge_->queuedPatternFor(s, t);
}

// ---- rack buses ---------------------------------------------------------------------------------------------------

const model::RackBus& Performer::rackBus(int /*scene*/, int rack) const noexcept
{
    return bus_.project().scenes[static_cast<std::size_t>(wrap(rack, base::kRacks))].bus;
}

bool Performer::commitRackBus(int /*scene*/, int rack, const model::RackBus& next, bool coalesce)
{
    const int r = wrap(rack, base::kRacks);
    bus_.execute(std::make_unique<edit::SetRackBus>(r, next, coalesce ? edit::Coalesce::Yes : edit::Coalesce::No));
    return true;
}

bool Performer::toggleRackMute(int scene, int rack)
{
    model::RackBus next = rackBus(scene, rack);
    next.mute = ! next.mute;
    return commitRackBus(scene, rack, next, false);
}

bool Performer::toggleRackSolo(int scene, int rack)
{
    model::RackBus next = rackBus(scene, rack);
    next.solo = ! next.solo;
    return commitRackBus(scene, rack, next, false);
}

bool Performer::muteOtherRacks(int keepRack)
{
    const auto& p = bus_.project();
    const int me = wrap(keepRack, base::kRacks);
    bool othersMuted = true;
    for (int r = 0; r < base::kRacks; ++r)
        if (r != me && ! p.scenes[static_cast<std::size_t>(r)].bus.mute)
            othersMuted = false;
    const bool unmuteAll = othersMuted && ! p.scenes[static_cast<std::size_t>(me)].bus.mute;
    auto group = std::make_unique<edit::CommandGroup>("RACK MUTE");
    for (int r = 0; r < base::kRacks; ++r)
    {
        const bool want = unmuteAll ? false : (r != me);
        model::RackBus next = p.scenes[static_cast<std::size_t>(r)].bus;
        if (next.mute != want)
        {
            next.mute = want;
            group->add(std::make_unique<edit::SetRackBus>(r, next, edit::Coalesce::No));
        }
    }
    if (group->empty())
        return false;
    bus_.execute(std::move(group));
    return true;
}

bool Performer::setRackVolume(int scene, int rack, int volume)
{
    model::RackBus next = rackBus(scene, rack);
    next.volume = std::clamp(volume, 0, 127);
    return commitRackBus(scene, rack, next, true);
}

// ---- mute latch (2-layer 16x16) -----------------------------------------------------------------------------------

bool Performer::toggleArmRackMute(int rack)
{
    if (rack < 0 || rack >= base::kRacks)
        return false;
    const auto bit = static_cast<std::uint16_t>(1u << rack);
    armedRackMuteMask_ = static_cast<std::uint16_t>(armedRackMuteMask_ ^ bit);
    if (bridge_ != nullptr)
        bridge_->setArmedMutes(armedRackMuteMask_, armedTrackMuteMask_);
    return (armedRackMuteMask_ & bit) != 0u;
}

bool Performer::toggleArmTrackMute(int rack, int track)
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks)
        return false;
    const auto bit = static_cast<std::uint16_t>(1u << track);
    auto& mask = armedTrackMuteMask_[static_cast<std::size_t>(rack)];
    mask = static_cast<std::uint16_t>(mask ^ bit);
    if (bridge_ != nullptr)
        bridge_->setArmedMutes(armedRackMuteMask_, armedTrackMuteMask_);
    return (mask & bit) != 0u;
}

void Performer::clearArmedMutes()
{
    bool any = armedRackMuteMask_ != 0u;
    if (! any)
    {
        for (const auto m : armedTrackMuteMask_)
            if (m != 0u)
            {
                any = true;
                break;
            }
    }
    if (! any)
        return;
    armedRackMuteMask_ = 0;
    armedTrackMuteMask_.fill(0);
    if (bridge_ != nullptr)
        bridge_->setArmedMutes(armedRackMuteMask_, armedTrackMuteMask_);
}

std::uint16_t Performer::armedTrackMuteMask(int rack) const noexcept
{
    if (rack < 0 || rack >= base::kRacks)
        return 0;
    return armedTrackMuteMask_[static_cast<std::size_t>(rack)];
}

bool Performer::applyCommittedMuteLatch(std::uint16_t committedRackMask,
                                        const std::array<std::uint16_t, base::kRacks>& committedTrackMask)
{
    bool any = committedRackMask != 0u;
    if (! any)
    {
        for (const auto m : committedTrackMask)
            if (m != 0u)
            {
                any = true;
                break;
            }
    }
    if (! any)
        return false;
    const bool ownGroup = ! bus_.inGroup();
    if (ownGroup)
        bus_.beginGroup("MUTE LATCH");
    for (int r = 0; r < base::kRacks; ++r)
    {
        if ((committedRackMask & (1u << r)) != 0u)
            toggleRackMute(r, r);
        const std::uint16_t tm = committedTrackMask[static_cast<std::size_t>(r)];
        for (int t = 0; t < base::kTracks; ++t)
            if ((tm & (1u << t)) != 0u)
                toggleMute(r, t);
    }
    if (ownGroup)
        bus_.endGroup();
    armedRackMuteMask_ = static_cast<std::uint16_t>(armedRackMuteMask_ & ~committedRackMask);
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        armedTrackMuteMask_[ri] = static_cast<std::uint16_t>(armedTrackMuteMask_[ri] & ~committedTrackMask[ri]);
    }
    if (bridge_ != nullptr)
        bridge_->setArmedMutes(armedRackMuteMask_, armedTrackMuteMask_);
    return true;
}

// ---- edits --------------------------------------------------------------------------------------------------------

bool Performer::toggleMute(int scene, int track)
{
    const bool on = trackAt(bus_.project(), scene, track).mute;
    bus_.execute(setBool(ParamId::TrackMute, scene, track, ! on));
    return true;
}

bool Performer::toggleSolo(int scene, int track)
{
    const bool on = trackAt(bus_.project(), scene, track).solo;
    bus_.execute(setBool(ParamId::TrackSolo, scene, track, ! on));
    return true;
}

bool Performer::muteOthers(int scene, int track)
{
    const auto& p = bus_.project();
    const int me = wrap(track, base::kTracks);
    bool othersMuted = true;
    for (int t = 0; t < base::kTracks; ++t)
        if (t != me && ! trackAt(p, scene, t).mute)
            othersMuted = false;
    // The others all muted (and this one playing): the same gesture again unmutes every track (A p.89).
    const bool unmuteAll = othersMuted && ! trackAt(p, scene, me).mute;
    auto group = std::make_unique<edit::CommandGroup>("MUTE");
    for (int t = 0; t < base::kTracks; ++t)
    {
        const bool want = unmuteAll ? false : t != me;
        if (trackAt(p, scene, t).mute != want)
            group->add(setBool(ParamId::TrackMute, scene, t, want));
    }
    if (group->empty())
        return false;
    bus_.execute(std::move(group));
    return true;
}

bool Performer::clearTriggers(int scene, int pattern, int track)
{
    const auto& src = patternAt(bus_.project(), scene, pattern);
    const int ti = wrap(track, base::kTracks);
    const auto t = static_cast<std::size_t>(ti);
    const bool anyCell =
        std::any_of(src.cells[t].begin(), src.cells[t].end(), [](const model::StepCell& c) { return ! c.empty(); });
    const bool anyLock =
        std::any_of(src.locks.begin(), src.locks.end(), [&](const model::StepLock& l) { return l.track == ti; });
    const bool anyOverride = std::any_of(src.stepExtras.overrides.begin(), src.stepExtras.overrides.end(),
                                         [&](const model::StepModifier& ov) { return ov.track == ti; });
    if (! anyCell && ! anyLock && ! anyOverride)
        return false;
    auto copy = std::make_unique<model::Pattern>(src);
    copy->cells[t] = {};
    std::erase_if(copy->locks, [&](const model::StepLock& l) { return l.track == ti; });
    std::erase_if(copy->stepExtras.overrides, [&](const model::StepModifier& ov) { return ov.track == ti; });
    bus_.execute(
        edit::makeExchange("CLEAR TRIGGERS", edit::patternSlot(sceneOf(scene), patternOf(pattern)), std::move(copy)));
    return true;
}

bool Performer::setPatternLength(int scene, int pattern, int steps)
{
    const int n = std::clamp(steps, kMinLength, kMaxLength);
    const auto& src = patternAt(bus_.project(), scene, pattern);
    if (src.length == n)
        return false;
    auto copy = std::make_unique<model::Pattern>(src);
    // Longer: the new bars repeat the pattern so far, as the panel's length mode does (SCN-011).
    if (n > src.length && src.length > 0)
    {
        for (auto& cells : copy->cells)
            for (int s = src.length; s < n; ++s)
                cells[static_cast<std::size_t>(s)] = cells[static_cast<std::size_t>(s % src.length)];
        std::erase_if(copy->locks, [&](const model::StepLock& l) { return l.step >= src.length && l.step < n; });
        for (const auto& l : src.locks)
        {
            if (l.step >= src.length)
                continue;
            for (int s = static_cast<int>(l.step) + src.length; s < n; s += src.length)
            {
                auto dup = l;
                dup.step = static_cast<std::uint8_t>(s);
                copy->locks.push_back(dup);
            }
        }
        std::sort(copy->locks.begin(), copy->locks.end(), model::StepLock::before);

        std::erase_if(copy->stepExtras.overrides,
                      [&](const model::StepModifier& ov) { return ov.step >= src.length && ov.step < n; });
        for (const auto& ov : src.stepExtras.overrides)
        {
            if (ov.step >= src.length)
                continue;
            for (int s = static_cast<int>(ov.step) + src.length; s < n; s += src.length)
            {
                auto dup = ov;
                dup.step = static_cast<std::uint8_t>(s);
                copy->stepExtras.overrides.push_back(dup);
            }
        }
        std::sort(copy->stepExtras.overrides.begin(), copy->stepExtras.overrides.end(), model::StepModifier::before);
    }
    copy->length = n;
    bus_.execute(
        edit::makeExchange("PATTERN LENGTH", edit::patternSlot(sceneOf(scene), patternOf(pattern)), std::move(copy)));
    return true;
}

bool Performer::setStepTrigger(int scene, int pattern, int track, int step, bool on, int entry)
{
    if (step < 0 || step >= base::kStepsPerPattern || entry < 1 || entry > 3)
        return false;
    const auto& src = patternAt(bus_.project(), scene, pattern);
    model::StepCell cell =
        src.cells[static_cast<std::size_t>(wrap(track, base::kTracks))][static_cast<std::size_t>(step)];
    const bool set = cell.trig == model::Trig::Full || cell.trig == model::Trig::Half;
    if (on == set || (on && cell.trig == static_cast<model::Trig>(entry)))
        return false;
    if (cell.empty())
        cell.velocity = 127; // lint-ok: the full MIDI velocity
    cell.trig = on ? static_cast<model::Trig>(entry) : model::Trig::Off;
    edit::StepAt at{sceneOf(scene), patternOf(pattern), trackOf(track), step};
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell, edit::Coalesce::No));
    return true;
}

bool Performer::toggleSliceStep(int scene, int pattern, int track, int step, int slice, int entry)
{
    if (step < 0 || step >= base::kStepsPerPattern || slice < 0 || slice >= domain::slice::kMaxSlices || entry < 1 ||
        entry > 3)
        return false;
    const auto& pat = patternAt(bus_.project(), scene, pattern);
    const int ti = wrap(track, base::kTracks);
    model::StepCell cell = pat.cells[static_cast<std::size_t>(ti)][static_cast<std::size_t>(step)];
    const model::StepLock* existing = pat.lock(step, ti, model::LockSlot::Slice);
    const edit::StepAt at{sceneOf(scene), patternOf(pattern), trackOf(track), step};
    auto group = std::make_unique<edit::CommandGroup>("SLICE STEP");
    if (cell.trig == model::Trig::Full || cell.trig == model::Trig::Half)
    {
        if (existing != nullptr && static_cast<int>(std::lround(existing->value)) == slice)
        {
            cell.trig = model::Trig::Off;
            group->add(std::make_unique<edit::SetStepCell>(at, cell, edit::Coalesce::No));
            group->add(
                std::make_unique<edit::SetStepLock>(at, model::LockSlot::Slice, std::nullopt, edit::Coalesce::No));
        }
        else
        {
            group->add(std::make_unique<edit::SetStepLock>(
                at, model::LockSlot::Slice, edit::SetStepLock::Lock{static_cast<double>(slice)}, edit::Coalesce::No));
        }
    }
    else
    {
        const bool wasOff = cell.trig == model::Trig::Off;
        cell.trig = static_cast<model::Trig>(entry);
        if (wasOff)
            cell.velocity = 127; // lint-ok: the full MIDI velocity
        group->add(std::make_unique<edit::SetStepCell>(at, cell, edit::Coalesce::No));
        group->add(std::make_unique<edit::SetStepLock>(
            at, model::LockSlot::Slice, edit::SetStepLock::Lock{static_cast<double>(slice)}, edit::Coalesce::No));
    }
    bus_.execute(std::move(group));
    return true;
}

int Performer::randomizeSlices(int scene, int pattern, int track)
{
    if (! canRandomizeSlices(scene, pattern, track))
        return 0;
    const int count = sliceCount(scene, track);
    const int patLen = std::clamp(patternLength(scene, pattern), 0, base::kStepsPerPattern);
    auto nextSplitMix32 = [](std::uint32_t& state) noexcept -> std::uint32_t
    {
        state += 0x9E3779B9u;
        std::uint32_t z = state;
        z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
        z = (z ^ (z >> 13)) * 0xC2B2AE35u;
        return z ^ (z >> 16);
    };
    const std::uint32_t seq = ++sliceRngCounter_;
    std::uint32_t rng = (seq * 0x9E3779B9u) ^ (static_cast<std::uint32_t>(scene) << 24) ^
                        (static_cast<std::uint32_t>(pattern) << 16) ^ (static_cast<std::uint32_t>(track) << 8) ^
                        0x6D2B79F5u;
    const bool ownGroup = ! bus_.inGroup();
    if (ownGroup)
        bus_.beginGroup("RANDOMIZE SLICES");
    int randomized = 0;
    for (int s = 0; s < patLen; ++s)
    {
        if (! isNoteTrig(stepTrig(scene, pattern, track, s)))
            continue;
        const int sliceIdx = static_cast<int>(nextSplitMix32(rng) % static_cast<std::uint32_t>(count));
        const edit::StepAt at{sceneOf(scene), patternOf(pattern), trackOf(track), s};
        bus_.execute(std::make_unique<edit::SetStepLock>(
            at, model::LockSlot::Slice, edit::SetStepLock::Lock{static_cast<double>(sliceIdx)}, edit::Coalesce::No));
        ++randomized;
    }
    if (ownGroup)
        bus_.endGroup();
    return randomized;
}

bool Performer::setTrackLoop(int scene, int pattern, int track, int start, int length)
{
    const int si = wrap(scene, base::kScenes), pi = wrap(pattern, base::kPatterns), ti = wrap(track, base::kTracks);
    const auto& src = patternAt(bus_.project(), si, pi);
    model::TrackLoops next = src.trackLoops;
    next.start[static_cast<std::size_t>(ti)] =
        static_cast<std::uint8_t>(std::clamp(start, 0, base::kStepsPerPattern - 1));
    next.length[static_cast<std::size_t>(ti)] =
        static_cast<std::uint8_t>(std::clamp(length, 0, base::kStepsPerPattern));
    if (next == src.trackLoops)
        return false;
    bus_.execute(std::make_unique<edit::SetTrackLoops>(si, pi, next, edit::Coalesce::Yes));
    return true;
}

bool Performer::setTrackRate(int scene, int pattern, int track, model::TrackRate rate)
{
    if (static_cast<std::uint8_t>(rate) > static_cast<std::uint8_t>(model::TrackRate::Div4))
        return false;
    const int si = wrap(scene, base::kScenes), pi = wrap(pattern, base::kPatterns), ti = wrap(track, base::kTracks);
    const auto& src = patternAt(bus_.project(), si, pi);
    model::TrackLoops next = src.trackLoops;
    next.rate[static_cast<std::size_t>(ti)] = rate;
    if (next == src.trackLoops)
        return false;
    bus_.execute(std::make_unique<edit::SetTrackLoops>(si, pi, next, edit::Coalesce::Yes));
    return true;
}

bool Performer::setPhaseReset(int scene, int pattern, model::PhaseReset reset)
{
    if (static_cast<std::uint8_t>(reset) > static_cast<std::uint8_t>(model::PhaseReset::Bars16))
        return false;
    const int si = wrap(scene, base::kScenes), pi = wrap(pattern, base::kPatterns);
    const auto& src = patternAt(bus_.project(), si, pi);
    model::TrackLoops next = src.trackLoops;
    next.reset = reset;
    if (next == src.trackLoops)
        return false;
    bus_.execute(std::make_unique<edit::SetTrackLoops>(si, pi, next, edit::Coalesce::Yes));
    return true;
}

bool Performer::setStepCondition(int scene, int pattern, int track, int step, model::StepCondition cond)
{
    if (step < 0 || step >= base::kStepsPerPattern || static_cast<int>(cond) >= model::kStepConditionCount)
        return false;
    const int si = wrap(scene, base::kScenes), pi = wrap(pattern, base::kPatterns), ti = wrap(track, base::kTracks);
    const auto& src = patternAt(bus_.project(), si, pi);
    model::PatternStepExtras next = src.stepExtras;
    next.setOverride(step, ti, next.effectiveProb(step, ti), cond);
    if (next == src.stepExtras)
        return false;
    bus_.execute(std::make_unique<edit::SetStepExtras>(si, pi, std::move(next), edit::Coalesce::Yes));
    return true;
}

bool Performer::setTrackCondition(int scene, int pattern, int track, model::StepCondition cond)
{
    if (static_cast<int>(cond) >= model::kStepConditionCount)
        return false;
    const int si = wrap(scene, base::kScenes), pi = wrap(pattern, base::kPatterns), ti = wrap(track, base::kTracks);
    const auto& src = patternAt(bus_.project(), si, pi);
    model::PatternStepExtras next = src.stepExtras;
    next.trackCond[static_cast<std::size_t>(ti)] = cond;
    next.pruneDefaultOverrides();
    if (next == src.stepExtras)
        return false;
    bus_.execute(std::make_unique<edit::SetStepExtras>(si, pi, std::move(next), edit::Coalesce::Yes));
    return true;
}

bool Performer::setStepProbability(int scene, int pattern, int track, int step, std::uint8_t prob)
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return false;
    const int si = wrap(scene, base::kScenes), pi = wrap(pattern, base::kPatterns), ti = wrap(track, base::kTracks);
    const auto pVal = std::min<std::uint8_t>(prob, 100);
    const auto& src = patternAt(bus_.project(), si, pi);
    model::PatternStepExtras next = src.stepExtras;
    next.setOverride(step, ti, pVal, next.effectiveCond(step, ti));
    if (next == src.stepExtras)
        return false;
    bus_.execute(std::make_unique<edit::SetStepExtras>(si, pi, std::move(next), edit::Coalesce::Yes));
    return true;
}

bool Performer::setTrackProbability(int scene, int pattern, int track, std::uint8_t prob)
{
    const int si = wrap(scene, base::kScenes), pi = wrap(pattern, base::kPatterns), ti = wrap(track, base::kTracks);
    const auto pVal = std::min<std::uint8_t>(prob, 100);
    const auto& src = patternAt(bus_.project(), si, pi);
    model::PatternStepExtras next = src.stepExtras;
    next.trackProb[static_cast<std::size_t>(ti)] = pVal;
    next.pruneDefaultOverrides();
    if (next == src.stepExtras)
        return false;
    bus_.execute(std::make_unique<edit::SetStepExtras>(si, pi, std::move(next), edit::Coalesce::Yes));
    return true;
}

bool Performer::cycleLockMode(int scene, int pattern, int track, std::uint64_t stepMask, model::LockSlot slot,
                              bool allowRing, model::LockChange* outMode)
{
    if (stepMask == 0u || slot >= model::LockSlot::Count_)
        return false;
    const int si = wrap(scene, base::kScenes), pi = wrap(pattern, base::kPatterns), ti = wrap(track, base::kTracks);
    const auto& pat = patternAt(bus_.project(), si, pi);
    std::array<std::pair<int, double>, base::kStepsPerPattern> locked{};
    int count = 0;
    model::LockChange firstMode = model::LockChange::Revert;
    for (int step0 = 0; step0 < base::kStepsPerPattern; ++step0)
    {
        if (((stepMask >> step0) & std::uint64_t{1}) == 0u)
            continue;
        const auto* l = pat.lock(step0, ti, slot);
        if (l == nullptr)
            continue;
        if (count == 0)
            firstMode = l->change;
        locked[static_cast<std::size_t>(count++)] = {step0, l->value};
    }
    if (count == 0)
        return false;
    const model::LockChange nextMode = nextLockChange(firstMode, allowRing);
    const bool ownGroup = ! bus_.inGroup();
    if (ownGroup)
        bus_.beginGroup("LOCK MODE");
    bool wrote = false;
    const auto sceneIdx = base::SceneIndex{si};
    const auto patIdx = base::PatternIndex{pi};
    const auto trackIdx = base::TrackIndex{ti};
    for (int i = 0; i < count; ++i)
    {
        const auto& [step0, val] = locked[static_cast<std::size_t>(i)];
        const edit::StepAt at{sceneIdx, patIdx, trackIdx, step0};
        const edit::SetStepLock::Lock lock{val, nextMode};
        if (bus_.execute(std::make_unique<edit::SetStepLock>(at, slot, lock, edit::Coalesce::No)))
            wrote = true;
    }
    if (ownGroup)
        bus_.endGroup();
    if (wrote && outMode != nullptr)
        *outMode = nextMode;
    return wrote;
}

bool Performer::undo()
{
    return ! bus_.inGroup() && bus_.undo(); // a recording pass is one undo step: not while it is open
}

bool Performer::redo()
{
    return ! bus_.inGroup() && bus_.redo();
}

bool Performer::undoRecordingPass()
{
    if (bus_.inGroup())
        bus_.endGroup(); // SHIFT + REC while recording ends the pass first
    if (bus_.undoLabel() != kRecordLabel)
        return false;
    return bus_.undo();
}

std::string_view Performer::undoLabel() const noexcept
{
    return bus_.undoLabel();
}

std::string_view Performer::redoLabel() const noexcept
{
    return bus_.redoLabel();
}

// ---- queries ------------------------------------------------------------------------------------------------------

TrackLook Performer::track(int scene, int track) const noexcept
{
    const auto& t = trackAt(bus_.project(), scene, track);
    const auto& tracks = bus_.project().scenes[static_cast<std::size_t>(wrap(scene, base::kScenes))].tracks;
    const bool anySolo = std::any_of(tracks.begin(), tracks.end(), [](const model::Track& x) { return x.solo; });
    TrackLook l;
    l.colour = wrap(t.colour, base::kTracks);
    l.muted = t.mute;
    l.soloed = t.solo;
    l.effectiveMuted = effectiveTrackMuted(t.mute, t.solo, anySolo);
    l.hasContent = t.type != model::TrackType::Sample || ! t.playback.sample.empty();
    l.noteTrack =
        t.type == model::TrackType::Midi || t.type == model::TrackType::As1 || t.type == model::TrackType::Plugin;
    return l;
}

bool Performer::anySolo(int scene) const noexcept
{
    const auto& tracks = bus_.project().scenes[static_cast<std::size_t>(wrap(scene, base::kScenes))].tracks;
    return std::any_of(tracks.begin(), tracks.end(), [](const model::Track& t) { return t.solo; });
}

std::uint16_t Performer::patternContent(int scene) const noexcept
{
    const auto& sc = bus_.project().scenes[static_cast<std::size_t>(wrap(scene, base::kScenes))];
    std::uint16_t mask = 0;
    for (int q = 0; q < base::kPatterns; ++q)
    {
        const auto& pat = sc.patterns[static_cast<std::size_t>(q)];
        bool any = false;
        for (const auto& cells : pat.cells)
            for (int s = 0; s < pat.length && s < base::kStepsPerPattern && ! any; ++s)
                any = cells[static_cast<std::size_t>(s)].trig == model::Trig::Full ||
                      cells[static_cast<std::size_t>(s)].trig == model::Trig::Half;
        if (any)
            mask = static_cast<std::uint16_t>(mask | 1u << q);
    }
    return mask;
}

bool Performer::sceneHasContent(int scene) const noexcept
{
    const auto& sc = bus_.project().scenes[static_cast<std::size_t>(wrap(scene, base::kScenes))];
    if (! sc.name.empty() || sc.bpm.has_value() || patternContent(scene) != 0)
        return true;
    return std::any_of(sc.tracks.begin(), sc.tracks.end(),
                       [](const model::Track& t) { return ! t.playback.sample.empty(); });
}

int Performer::patternLength(int scene, int pattern) const noexcept
{
    return patternAt(bus_.project(), scene, pattern).length;
}

int Performer::stepTrig(int scene, int pattern, int track, int step) const noexcept
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return 0;
    return static_cast<int>(
        patternAt(bus_.project(), scene, pattern)
            .cells[static_cast<std::size_t>(wrap(track, base::kTracks))][static_cast<std::size_t>(step)]
            .trig);
}

std::uint64_t Performer::lockedSteps(int scene, int pattern, int track) const noexcept
{
    std::uint64_t mask = 0;
    for (const auto& l : patternAt(bus_.project(), scene, pattern).locks)
        if (l.track == wrap(track, base::kTracks) && l.step < base::kStepsPerPattern)
            mask |= std::uint64_t{1} << l.step;
    return mask;
}

model::LockChange Performer::lockMode(int scene, int pattern, int track, int step, model::LockSlot slot) const noexcept
{
    if (step < 0 || step >= base::kStepsPerPattern || slot >= model::LockSlot::Count_)
        return model::LockChange::Revert;
    const auto* l = patternAt(bus_.project(), scene, pattern).lock(step, wrap(track, base::kTracks), slot);
    return l != nullptr ? l->change : model::LockChange::Revert;
}

int Performer::sceneColour(int scene) const noexcept
{
    const int c = bus_.project().scenes[static_cast<std::size_t>(wrap(scene, base::kScenes))].colour;
    return c >= 0 ? wrap(c, base::kTracks) : wrap(scene, base::kTracks); // none: scene n in track colour n (UID-057)
}
int Performer::stepPad(int scene, int pattern, int track, int step, PadMode mode) const noexcept
{
    namespace sc = model::scales;
    const auto& pat = patternAt(bus_.project(), scene, pattern);
    const int t = wrap(track, base::kTracks);
    const auto trig = stepTrig(scene, pattern, t, step);
    if (trig != 1 && trig != 2) // FULL / HALF
        return -1;
    const auto lockOr = [&](model::LockSlot slot, double fallback)
    {
        const auto* l = pat.lock(step, t, slot);
        return l != nullptr ? l->value : fallback;
    };
    const auto& tr = trackAt(bus_.project(), scene, t);
    int pad = t;
    if (mode == PadMode::Slice)
        pad = static_cast<int>(std::lround(lockOr(model::LockSlot::Slice, -1e9))) - sc::kPads * tr.slices.windowOffset;
    else if (mode == PadMode::Scale)
    {
        const bool midi = tr.type == model::TrackType::Midi || tr.type == model::TrackType::As1;
        const int semis =
            midi ? static_cast<int>(std::lround(lockOr(model::LockSlot::MidiNote, tr.midi.notes[0]))) -
                       tr.midiScale.rootNote
                 : static_cast<int>(std::lround(lockOr(model::LockSlot::Pitch, tr.playback.pitchCents / 100.0) -
                                                tr.playback.pitchCents / 100.0)) -
                       tr.padScale.keyShift;
        const auto& scale = midi ? tr.midiScale.type : tr.padScale.type;
        pad = sc::degreeOf(semis, sc::scaleMask(scale)) - (midi ? tr.midiScale.position : tr.padScale.windowOffset);
    }
    return pad >= 0 && pad < base::kPads ? pad : -1;
}

bool Performer::scaleRoot(int scene, int track, int pad) const noexcept
{
    const auto& t = trackAt(bus_.project(), scene, track);
    return model::scales::isRootPad(wrap(pad, base::kPads), model::scales::scaleMask(t.padScale.type),
                                    t.padScale.windowOffset);
}

int Performer::sliceCount(int scene, int track) const noexcept
{
    return domain::slice::sliceCount(trackAt(bus_.project(), scene, track).slices);
}

bool Performer::canRandomizeSlices(int scene, int pattern, int track) const noexcept
{
    if (scene < 0 || scene >= base::kScenes || pattern < 0 || pattern >= base::kPatterns || track < 0 ||
        track >= base::kTracks)
        return false;
    if (trackAt(bus_.project(), scene, track).type != model::TrackType::Sample)
        return false;
    if (sliceCount(scene, track) < 2)
        return false;
    const int patLen = std::clamp(patternLength(scene, pattern), 0, base::kStepsPerPattern);
    for (int s = 0; s < patLen; ++s)
        if (isNoteTrig(stepTrig(scene, pattern, track, s)))
            return true;
    return false;
}

int Performer::sliceForPad(int scene, int track, int pad) const noexcept
{
    if (pad < 0 || pad >= base::kPads)
        return -1;
    const auto& s = trackAt(bus_.project(), scene, track).slices;
    const int count = domain::slice::sliceCount(s);
    const int idx = domain::slice::clampArea(s.windowOffset, count) * base::kPads + pad;
    return idx >= count ? -1 : idx;
}

int Performer::sliceColour(int scene, int track, int slice) const noexcept
{
    return domain::slice::sliceColour(trackAt(bus_.project(), scene, track).slices, slice);
}

int Performer::stepSlice(int scene, int pattern, int track, int step) const noexcept
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return -1;
    const auto* lock =
        patternAt(bus_.project(), scene, pattern).lock(step, wrap(track, base::kTracks), model::LockSlot::Slice);
    return lock != nullptr ? static_cast<int>(std::lround(lock->value)) : -1;
}

model::TrackLoops Performer::trackLoops(int scene, int pattern) const noexcept
{
    return patternAt(bus_.project(), scene, pattern).trackLoops;
}

model::trackloop::LoopSpan Performer::trackLoop(int scene, int pattern, int track) const noexcept
{
    const auto& pat = patternAt(bus_.project(), scene, pattern);
    const auto ti = static_cast<std::size_t>(wrap(track, base::kTracks));
    return model::trackloop::effectiveLoop(static_cast<int>(pat.trackLoops.start[ti]),
                                           static_cast<int>(pat.trackLoops.length[ti]), pat.length);
}

model::TrackRate Performer::trackRate(int scene, int pattern, int track) const noexcept
{
    const auto rate =
        patternAt(bus_.project(), scene, pattern).trackLoops.rate[static_cast<std::size_t>(wrap(track, base::kTracks))];
    return static_cast<std::uint8_t>(rate) <= static_cast<std::uint8_t>(model::TrackRate::Div4)
               ? rate
               : model::TrackRate::Div16;
}

model::PhaseReset Performer::phaseReset(int scene, int pattern) const noexcept
{
    const auto reset = patternAt(bus_.project(), scene, pattern).trackLoops.reset;
    return static_cast<std::uint8_t>(reset) <= static_cast<std::uint8_t>(model::PhaseReset::Bars16)
               ? reset
               : model::PhaseReset::Free;
}

model::StepCondition Performer::stepCondition(int scene, int pattern, int track, int step) const noexcept
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return model::StepCondition::Always;
    return patternAt(bus_.project(), scene, pattern).stepExtras.effectiveCond(step, wrap(track, base::kTracks));
}

std::uint8_t Performer::stepProbability(int scene, int pattern, int track, int step) const noexcept
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return 100;
    return patternAt(bus_.project(), scene, pattern).stepExtras.effectiveProb(step, wrap(track, base::kTracks));
}

model::StepCondition Performer::trackCondition(int scene, int pattern, int track) const noexcept
{
    const auto tc = patternAt(bus_.project(), scene, pattern)
                        .stepExtras.trackCond[static_cast<std::size_t>(wrap(track, base::kTracks))];
    return static_cast<int>(tc) < model::kStepConditionCount ? tc : model::StepCondition::Always;
}

std::uint8_t Performer::trackProbability(int scene, int pattern, int track) const noexcept
{
    const auto tp = patternAt(bus_.project(), scene, pattern)
                        .stepExtras.trackProb[static_cast<std::size_t>(wrap(track, base::kTracks))];
    return tp > 100 ? static_cast<std::uint8_t>(100) : tp;
}
} // namespace domain
