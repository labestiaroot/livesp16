#include "engine/sources/SourceBank.h"

namespace engine::sources
{
SourceBank::SourceBank() noexcept = default;
SourceBank::~SourceBank() = default;

void SourceBank::prepare(double sampleRate, int maxBlock)
{
    envelopes_.prepare(sampleRate);
    for (int t = 0; t < kTracks; ++t)
    {
        auto& s = sample_[idx(t)];
        s.attach(&envelopes_, t);
        s.prepare(sampleRate, maxBlock);
        thru_[idx(t)].setActive(types_[idx(t)] == notes::TrackType::Thru);
        thru_[idx(t)].prepare(sampleRate);
    }
}

void SourceBank::push(const notes::NoteEvent& e) noexcept
{
    const int t = e.track;
    switch (types_[idx(t)])
    {
        case notes::TrackType::Sample: sample_[idx(t)].push(e); return;
        case notes::TrackType::Thru: return; // no notes: the input plays
        case notes::TrackType::Midi:
        case notes::TrackType::As1:
        case notes::TrackType::Plugin:
            if (auto* inst = instruments_[idx(t)]; inst != nullptr)
            {
                inst->push(e);
                return;
            }
            if (auto* sink = noteSinks_[idx(t)]; sink != nullptr)
                sink->push(e);
            return;
    }
}

void SourceBank::setType(int track, notes::TrackType type) noexcept
{
    auto& current = types_[idx(track)];
    if (type == current)
        return;
    if (current == notes::TrackType::Sample)
        sample_[idx(track)].stop();
    else if (current == notes::TrackType::Plugin && instruments_[idx(track)] != nullptr)
        instruments_[idx(track)]->allNotesOff(0); // its release tail still renders (render: sounding)
    else if (notes::isNoteTrack(current))
        if (auto* sink = noteSinks_[idx(track)]; sink != nullptr)
            sink->allNotesOff(0);
    current = type;
    thru_[idx(track)].setActive(type == notes::TrackType::Thru);
}

void SourceBank::setInput(int track, int inputCode) noexcept { thru_[idx(track)].setInput(inputCode); }

void SourceBank::setInstrument(int track, InstrumentSource* inst, bool fade) noexcept
{
    auto& cur = instruments_[idx(track)];
    if (cur == inst)
        return;
    forget(inst); // an instrument coming back while it fades takes over from where it is
    if (cur != nullptr && fade)
    {
        cur->allNotesOff(0);
        auto& f = fading_[idx(track)];
        if (auto* oldest = f[kFading - 1]; oldest != nullptr && ctx_ != nullptr)
            oldest->drop(*ctx_);              // it is never rendered again: it lets go now, not when it is torn down
        for (int i = kFading - 1; i > 0; --i) // the oldest fade is dropped
            f[static_cast<std::size_t>(i)] = f[static_cast<std::size_t>(i - 1)];
        f[0] = cur;
    }
    cur = inst;
}

void SourceBank::forget(const InstrumentSource* inst) noexcept
{
    if (inst == nullptr)
        return;
    for (auto& f : fading_)
        for (auto& p : f)
            if (p == inst)
                p = nullptr;
}

int SourceBank::fadingInstruments(int track) const noexcept
{
    int n = 0;
    for (const auto* p : fading_[idx(track)])
        n += p != nullptr ? 1 : 0;
    return n;
}

void SourceBank::stopPlayback(bool hardStop) noexcept
{
    for (int t = 0; t < kTracks; ++t)
    {
        const auto i = idx(t);
        sample_[i].stopPlayback(false);
        sample_[i].allNotesOff(0);
        if (auto* inst = instruments_[i]; inst != nullptr)
            inst->allNotesOff(0);
        if (hardStop)
            fading_[i].fill(nullptr);
        if (auto* sink = noteSinks_[i]; sink != nullptr)
            sink->allNotesOff(0);
    }
}

bool SourceBank::sounding(int track) const noexcept
{
    const auto t = idx(track);
    if (sample_[t].sounding() || thru_[t].sounding())
        return true;
    if (instruments_[t] != nullptr && instruments_[t]->sounding())
        return true;
    return fadingInstruments(track) > 0;
}

namespace
{
// Renders `inst` and writes (wrote = false) or adds its block into l/r. True = something was written.
bool renderInstrument(InstrumentSource& inst, const BlockContext& ctx, float* l, float* r, bool wrote) noexcept
{
    if (! wrote)
        return inst.render(ctx, l, r);
    alignas(16) float il[kBlockFrames];
    alignas(16) float ir[kBlockFrames];
    if (! inst.render(ctx, il, ir))
        return false;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        l[i] += il[i];
        r[i] += ir[i];
    }
    return true;
}
} // namespace

bool SourceBank::render(int track, const float* const* in, int numIn, float* l, float* r) noexcept
{
    const auto t = idx(track);
    bool wrote = sample_[t].render(l, r); // a SAMPLE note keeps fading after a type change
    if (thru_[t].render(in, numIn, l, r, wrote))
        wrote = true;
    static const BlockContext kIdle {};
    const BlockContext& ctx = ctx_ != nullptr ? *ctx_ : kIdle;
    if (auto* inst = instruments_[t];
        inst != nullptr && (types_[t] == notes::TrackType::Plugin || inst->sounding()))
        wrote = renderInstrument(*inst, ctx, l, r, wrote) || wrote;
    for (auto& f : fading_[t])
    {
        if (f == nullptr)
            continue;
        wrote = renderInstrument(*f, ctx, l, r, wrote) || wrote;
        if (! f->sounding())
            f = nullptr;
    }
    return wrote;
}
} // namespace engine::sources
