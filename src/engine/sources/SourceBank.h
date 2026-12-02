// The 16 tracks' audio sources and the note sinks the NoteRouter drives (plan §5.2–5.3): per track a SampleInstrument
// (on the shared AmpEnvelopeBank lane of the track) and a ThruSource, and the track type that picks which one takes
// the notes. A type change fades the old source out and the new one in over 2 ms (TRK-002); note tracks (MIDI, AS-1,
// plugin) send their notes to the sink set with setNoteSink (none: dropped) and render no audio here.
#pragma once

#include "engine/Block.h"
#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/notes/NoteRouter.h"
#include "engine/BlockContext.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SampleInstrument.h"
#include "engine/sources/ThruSource.h"

#include <array>

namespace engine::sources
{
class SourceBank final : public notes::TrackSinks
{
public:
    SourceBank() noexcept;
    ~SourceBank() override;
    SourceBank(const SourceBank&) = delete;
    SourceBank& operator= (const SourceBank&) = delete;

    // ---- message thread ----
    void prepare(double sampleRate, int maxBlock);
    void setContext(const BlockContext* ctx) noexcept { ctx_ = ctx; } // the engine's block context (render reads it)

    // ---- audio thread ----
    void push(const notes::NoteEvent&) noexcept override;
    void setType(int track, notes::TrackType) noexcept override;
    void setInput(int track, int inputCode) noexcept override;
    void setNoteSink(int track, notes::NoteSink* sink) noexcept { noteSinks_[idx(track)] = sink; }
    // The PLUGIN track's instrument (null = none). fade: the old one fades out (scene switch); else it is dropped
    // at once (it is being retired). The engine calls forget() for an object it no longer holds anywhere.
    void setInstrument(int track, InstrumentSource* inst, bool fade) noexcept;
    void forget(const InstrumentSource* inst) noexcept;
    InstrumentSource* instrument(int track) const noexcept { return instruments_[idx(track)]; }
    int fadingInstruments(int track) const noexcept;
    void stopPlayback(bool hardStop) noexcept;
    // One block of track t into l/r (overwritten); in[0 … numIn) the engine's input channels. false = silent.
    bool render(int track, const float* const* in, int numIn, float* l, float* r) noexcept;

    notes::TrackType type(int track) const noexcept { return types_[idx(track)]; }
    bool sounding(int track) const noexcept;
    SampleInstrument& sample(int track) noexcept { return sample_[idx(track)]; }
    const SampleInstrument& sample(int track) const noexcept { return sample_[idx(track)]; }
    ThruSource& thru(int track) noexcept { return thru_[idx(track)]; }
    mod::AmpEnvelopeBank& envelopes() noexcept { return envelopes_; }

    static constexpr int kFading = 2; // instruments fading out per track (an older one is dropped: drop())

private:
    static std::size_t idx(int track) noexcept { return static_cast<std::size_t>(track & (kTracks - 1)); }

    mod::AmpEnvelopeBank envelopes_;
    std::array<SampleInstrument, kTracks> sample_;
    std::array<ThruSource, kTracks> thru_ {};
    std::array<notes::TrackType, kTracks> types_ {};
    std::array<notes::NoteSink*, kTracks> noteSinks_ {};
    std::array<InstrumentSource*, kTracks> instruments_ {};
    std::array<std::array<InstrumentSource*, kFading>, kTracks> fading_ {};
    const BlockContext* ctx_ = nullptr;
};
} // namespace engine::sources
