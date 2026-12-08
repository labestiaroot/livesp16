#include "domain/Recorder.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/EngineEvent.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>

namespace domain
{
namespace
{
constexpr int kMaxOffset = 23; // StepCell::offset: −23…+23 of 1/24 step
} // namespace

void Recorder::begin()
{
    if (open_ && bus_.inGroup())
        return;
    bus_.beginGroup("RECORD"); // Performer::undoRecordingPass looks for this label
    open_ = true;
}

bool Recorder::onEvent(const engine::EngineEvent& e, int scene, int pattern)
{
    using Kind = engine::EngineEvent::Kind;
    if (e.kind != Kind::RecordedHit && e.kind != Kind::ErasedStep)
        return false;
    if (e.scene >= 0 && e.pattern >= 0) // the pattern the engine recorded into (a hit heard before a switch)
    {
        scene = e.scene;
        pattern = e.pattern;
    }
    const base::SceneIndex s {((scene % base::kScenes) + base::kScenes) % base::kScenes};
    const base::PatternIndex p {((pattern % base::kPatterns) + base::kPatterns) % base::kPatterns};
    const base::TrackIndex t {e.track % base::kTracks};
    const int step = e.step % base::kStepsPerPattern;
    const edit::StepAt at {s, p, t, step};
    begin();
    if (e.kind == Kind::ErasedStep)
    {
        model::StepCell cell = bus_.project().scenes[static_cast<std::size_t>(s.value())]
                                   .patterns[static_cast<std::size_t>(p.value())]
                                   .cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
        if (cell.trig != model::Trig::Off)
        {
            cell.trig = model::Trig::Off;
            bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
        }
        ++erased_;
        return true;
    }
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)); // lint-ok: the MIDI velocity range
    cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset24, -kMaxOffset, kMaxOffset));
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    const auto& track = bus_.project().scenes[static_cast<std::size_t>(s.value())].tracks[static_cast<std::size_t>(t.value())];
    const bool midi = track.type == model::TrackType::Midi || track.type == model::TrackType::As1;
    const bool plugin = track.type == model::TrackType::Plugin;
    if (e.pitched && (midi || plugin || track.type == model::TrackType::Sample))
    {
        // The note the hit played: PITCH = the track's + the semitones; on MIDI / AS-1 NOTE = NOTE 1 + the semitones
        // (the stock's NOTE lock, so a SCALE pad's note is kept and shows on the pads); on a plug-in track PITCH =
        // the semitones (what NoteRouter plays back on the note).
        const auto slot = midi ? model::LockSlot::MidiNote : model::LockSlot::Pitch;
        const auto base = midi     ? static_cast<double>(track.midi.notes[0])
                          : plugin ? 0.0
                                   : params::get(bus_.project(), params::ParamId::PlaybackPitch, base::Scope::ofTrack(s, t)).value_or(0.0);
        const double v = params::forLock(slot)->clamp(base + e.semitones);
        bus_.execute(std::make_unique<edit::SetStepLock>(at, slot, edit::SetStepLock::Lock {v}));
    }
    if (e.slice >= 0 && e.slice < base::kStepsPerPattern && track.type == model::TrackType::Sample)
        bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Slice,
                                                         edit::SetStepLock::Lock {static_cast<double>(e.slice)}));
    ++recorded_;
    return true;
}

void Recorder::update(bool armed, bool running)
{
    if (! open_)
        return;
    if (! bus_.inGroup())
    {
        open_ = false; // closed elsewhere (SHIFT + REC's undo ends it first)
        return;
    }
    if (! armed || ! running)
    {
        bus_.endGroup();
        open_ = false;
    }
}
} // namespace domain
