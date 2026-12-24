// The source of a SAMPLE track (plan §5.2; ported from v1 engine/trigger/TrackSource, its sample half): TrackVoice ×
// the track's lane of the engine's AmpEnvelopeBank. Real-time: everything but prepare()/attach() is noexcept,
// allocation-free and lock-free; one per track, a plain member array of the SourceBank.
//
// Per block (the NoteRouter pushes in frame order, then the bank renders):
//   On        envelope trigger (gate as the router resolved it) + voice start at the event frame with the step's
//             playback locks (SEQ-021) and the pad-scale / MIDI note offset in cents (PLY-022)
//   Half      envelope trigger only, and only while the voice sounds (SEQ-011: the sample is not restarted)
//   LockOnly  the locks only (envelope release lock, playback locks of the sounding note)
//   Off       gate off of note `noteId`: the envelope enters its release at the event frame if that note sounds
//   AllOff    gate off of whatever sounds
//   Choke     the voice fades out over 2 ms (PLY-042), the envelope is dropped once it is silent
// render(): when the block has a voice start, the envelope's gains are rendered first so the old note moves to the
// voice's release tail with the gain it had just before the start frame (sample-accurate PLY-042 handoff); else
// AmpEnvelopeBank::process multiplies in place. The voice's tails (post-envelope) are added last. The envelope
// finishing stops the voice; a voice that stopped (sample end, choke, type change, no sample) resets its envelope,
// so idle tracks cost one branch.
#pragma once

#include "engine/Block.h"
#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/notes/NoteEvent.h"
#include "engine/voice/PlaybackParams.h"
#include "engine/voice/SliceMap.h"
#include "engine/voice/TrackVoice.h"

#include <array>
#include <cstdint>

namespace engine::sources
{
class SampleInstrument final : public notes::NoteSink
{
public:
    static constexpr int kMaxStarts = 8; // voice starts per block (≥ TrackVoice::kMaxEventsPerBlock)

    SampleInstrument() noexcept;
    ~SampleInstrument() override;
    SampleInstrument(const SampleInstrument&) = delete;
    SampleInstrument& operator=(const SampleInstrument&) = delete;

    // ---- message thread ----
    void prepare(double sampleRate, int maxBlock);
    void attach(mod::AmpEnvelopeBank* bank, int lane) noexcept;

    // ---- audio thread ----
    void setSample(const voice::SampleBuffer* b) noexcept { voice_.setSample(b); }
    void setPlayback(const voice::PlaybackParams& p) noexcept; // the track's current playback parameters
    // The track's installed slice table (null = the default grid). An On with a slice lock (SLICE pad mode, a
    // sequencer step) plays [start, next start) of that slice with the track's envelope, pitch, loop and FX
    // (SLC-004; the loop runs inside the slice); a slice the grid lacks is silent.
    void setSliceMap(const voice::SliceMap* map) noexcept { sliceMap_ = map; }
    int playingSlice() const noexcept { return voice_.mainActive() ? noteSlice_ : -1; } // −1 = whole region / idle
    void push(const notes::NoteEvent&) noexcept override;
    void allNotesOff(int frame) noexcept override;
    void stopPlayback(bool loopsOnly) noexcept { voice_.stopPlayback(loopsOnly); }
    void choke(int frame) noexcept; // TRK-020: 2 ms fade of the sounding note, pending starts of this block dropped
    void stop() noexcept;           // TRK-002 (type change): the sounding note fades out over 2 ms
    void resetLocks() noexcept { locks_.reset(); }
    void clearLockGlides() noexcept { locks_.clearGlides(); }
    // Writes one block into l/r (overwritten). false = silent block (l/r untouched).
    bool render(float* l, float* r) noexcept;

    // ---- state ----
    bool hasSample() const noexcept { return voice_.sample() != nullptr; }
    bool sounding() const noexcept { return voice_.active(); }
    float playPosition() const noexcept { return voice_.playPosition(); } // PlayheadFeed (PLY-045)
    voice::TrackVoice& voice() noexcept { return voice_; }
    const voice::TrackVoice& voice() const noexcept { return voice_; }
    const voice::PlaybackParams& playback() const noexcept { return base_; }
    const voice::SliceMap* sliceMap() const noexcept { return sliceMap_; }
    static bool applySliceToParams(const voice::SliceMap* map, std::int64_t sampleFrames, voice::PlaybackParams& p,
                                   int slice) noexcept;
    // The pitch (cents) the track's notes play before modulation: the stored pitch or the last trigger's step lock
    // (the mod matrix's base for playback.pitch, FX-084: "the stored or locked value").
    float basePitchCents() const noexcept { return basePitch_; }
    // The MASTER TEMPO note starts this block's render will ask the stretcher bank to prime (the block's pending
    // starts and the voice's deferred one): the engine grants them in track order before the render.
    int masterTempoStarts() const noexcept;

private:
    struct Start
    {
        std::uint8_t frame;
        float cents;
        voice::PlaybackParams params;
        std::int8_t slice; // −1 = the track's region
    };

    int resolveSlice(const notes::NoteEvent& e, std::uint64_t mask, const float* values,
                     const std::uint8_t* change) noexcept;
    voice::PlaybackParams withNoteSlice(voice::PlaybackParams p) const noexcept; // the sounding slice's region
    bool applySlice(voice::PlaybackParams& p, int slice) const noexcept;

    mod::AmpEnvelopeBank* bank_ = nullptr;
    int lane_ = 0;
    voice::TrackVoice voice_;
    voice::PlaybackLocks locks_;
    voice::PlaybackParams base_{};
    float basePitch_ = 0.0f;
    std::array<Start, kMaxStarts> starts_; // written before read
    int numStarts_ = 0;
    const voice::SliceMap* sliceMap_ = nullptr;
    int heldSlice_ = -1, liveSlice_ = -1, noteSlice_ = -1; // Hold lock, last pad slice (REPEAT hits), sounding
    alignas(16) float gain_[kBlockFrames]{};
    alignas(16) float tailL_[kBlockFrames]{};
    alignas(16) float tailR_[kBlockFrames]{};
};
} // namespace engine::sources
