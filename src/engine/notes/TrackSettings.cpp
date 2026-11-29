#include "engine/notes/TrackSettings.h"

#include "model/InputCodes.h"

namespace engine::notes
{
namespace
{
namespace sc = model::scales;

int roundIndex(float v, int lo, int hi) noexcept
{
    const int i = static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
    return i < lo ? lo : (i > hi ? hi : i);
}

template <typename T, typename V> bool store(T& field, V value) noexcept
{
    const T v = static_cast<T>(value);
    if (field == v)
        return false;
    field = v;
    return true;
}
} // namespace

TrackField trackFieldOf(params::ParamId id) noexcept
{
    using params::ParamId;
    switch (id)
    {
        case ParamId::TrackType: return TrackField::Type;
        case ParamId::TrackTriggerMode: return TrackField::TriggerMode;
        case ParamId::TrackChoke: return TrackField::ChokeGroup;
        case ParamId::TrackInput: return TrackField::Input;
        case ParamId::ScaleType: return TrackField::ScaleType;
        case ParamId::ScaleKey: return TrackField::KeyShift;
        case ParamId::ScaleWindow: return TrackField::ScaleArea;
        case ParamId::MidiScaleType: return TrackField::MidiScaleType;
        case ParamId::MidiScaleRoot: return TrackField::MidiScaleRoot;
        case ParamId::MidiScaleArea: return TrackField::MidiScaleArea;
        case ParamId::MidiNote: return TrackField::MidiNote1;
        case ParamId::SeqTranspose: return TrackField::Transpose;
        default: return TrackField::Count;
    }
}

bool applyTrackParam(TrackSettings& s, TrackField field, float value) noexcept
{
    bool scale = false;
    switch (field)
    {
        case TrackField::Type: return store(s.type, roundIndex(value, 0, static_cast<int>(TrackType::Plugin)));
        case TrackField::TriggerMode:
            return store(s.triggerMode, roundIndex(value, 0, static_cast<int>(TriggerMode::Toggle)));
        case TrackField::ChokeGroup: return store(s.chokeGroup, roundIndex(value, 0, kChokeGroups));
        case TrackField::Input: return store(s.input, roundIndex(value, 0, model::input::kCodeMax));
        case TrackField::ScaleType: scale = store(s.scaleType, roundIndex(value, 0, sc::kScales - 1)); break;
        case TrackField::KeyShift: scale = store(s.keyShift, roundIndex(value, sc::kMinKeyShift, sc::kMaxKeyShift)); break;
        case TrackField::ScaleArea: scale = store(s.window, roundIndex(value, sc::kMinWindow, sc::kMaxWindow)); break;
        case TrackField::MidiScaleType:
            if (! store(s.midiScaleType, roundIndex(value, 0, sc::kScales - 1)))
                return false;
            s.midiPadSemitones = sc::padTable(sc::scaleMask(s.midiScaleType), 0, s.midiWindow);
            return true;
        case TrackField::MidiScaleRoot: return store(s.midiRoot, roundIndex(value, 0, 119)); // C0…B9
        case TrackField::MidiScaleArea:
            if (! store(s.midiWindow, roundIndex(value, sc::kMinWindow, sc::kMaxWindow)))
                return false;
            s.midiPadSemitones = sc::padTable(sc::scaleMask(s.midiScaleType), 0, s.midiWindow);
            return true;
        case TrackField::MidiNote1: return store(s.midiNote1, roundIndex(value, 0, 127));
        case TrackField::Transpose: return store(s.transpose, roundIndex(value, -24, 24));
        case TrackField::Count: return false;
    }
    if (scale)
        s.padSemitones = sc::padTable(sc::scaleMask(s.scaleType), s.keyShift, s.window);
    return scale;
}
} // namespace engine::notes
