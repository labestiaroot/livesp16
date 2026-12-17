// Engine step 3 (plan §5.2; ported from v1 engine/transport/TransportStage.h): the transport clock and the metronome
// as one stage.
//
//   command(TransportCmd)       the bridge drain (Transport.h lists the meanings)
//   setTempo / setMetronome / setMetronomeVolume / setNudge / setNudgeAmount
//                               the bridge drain: project.tempo (BPM), and the machine settings METRONOME (on/off),
//                               the metronome volume (0–127, GainLaw), NUDGE (−1/0/+1 while held) and the nudge amount
//                               (0–50 %, default 3 %)
//   process(ctx, buffers)       step 3: ctx.ppqStart/ppqEnd/bpm/playing/started/stopped, timing.preCount
//   renderClick(ctx, buffers)   after every other writer of BlockBuffers::aux and before step 11 (the mixer adds aux
//                               after the master fader): the click of this block, added into aux. A writer that
//                               *clears* aux (the BROWSE preview) must run before it.
//
// The pre-count clicks even with the metronome off (SEQ-044); the pre-count bars themselves are the domain's (it
// posts Play with the bars).
#pragma once

#include "dsp/GainLaw.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/mix/Metronome.h"
#include "engine/transport/Transport.h"

namespace engine::transport
{
class TransportStage
{
public:
    static constexpr int kDefaultVolume = 100;
    static constexpr float kDefaultNudgePercent = 3.0f;
    static constexpr float kMaxNudgePercent = 50.0f;

    void prepare(double sampleRate) noexcept
    {
        transport_.prepare(sampleRate);
        metronome_.prepare(sampleRate);
        clickGain_ = dsp::GainLaw::gain(volume_) * mix::Metronome::kPeak;
    }
    void command(const TransportCmd& c) noexcept { transport_.command(c); }
    void setTempo(double bpm) noexcept { transport_.setTempo(bpm); }
    void setMetronome(bool on) noexcept { metronomeOn_ = on; }
    void setMetronomeVolume(int volume) noexcept
    {
        volume_ = volume < 0 ? 0 : (volume > dsp::GainLaw::kMaxIndex ? dsp::GainLaw::kMaxIndex : volume);
        clickGain_ = dsp::GainLaw::gain(volume_) * mix::Metronome::kPeak;
    }
    void setNudge(int direction) noexcept
    {
        nudge_ = direction > 0 ? 1 : (direction < 0 ? -1 : 0);
        transport_.setNudge(nudge_, nudgeAmount_);
    }
    void setNudgeAmount(float percent) noexcept
    {
        const float p = percent == percent ? percent : kDefaultNudgePercent; // NaN = the default
        nudgeAmount_ = (p < 0.0f ? 0.0f : (p > kMaxNudgePercent ? kMaxNudgePercent : p)) / 100.0f;
        transport_.setNudge(nudge_, nudgeAmount_);
    }

    void process(BlockContext& ctx, BlockBuffers& b) noexcept
    {
        transport_.advance(ctx);
        b.timing.preCount = transport_.preCountThisBlock();
        if (transport_.hardStopThisBlock())
            metronome_.reset();
    }

    void renderClick(const BlockContext& ctx, BlockBuffers& b) noexcept
    {
        renderClick(ctx, b, 0, false);
    }
    // monitorMode: 0=Master+Headphones (aux), 1=Master only (masterAux), 2=Headphones only (phonesAux when available).
    void renderClick(const BlockContext& ctx, BlockBuffers& b, int monitorMode, bool hasPhones) noexcept
    {
        metronome_.set(true, clickGain_, ! metronomeOn_);
        metronome_.setBarOrigin(b.timing.patternStartPpq);
        if (! metronome_.renderMono(ctx))
            return;
        if (monitorMode == 2 && hasPhones)
        {
            if (b.phonesAuxActive)
                metronome_.addTo(b.phonesAux.l, b.phonesAux.r);
            else
            {
                metronome_.copyTo(b.phonesAux.l, b.phonesAux.r);
                b.phonesAuxActive = true;
            }
            return;
        }
        if (monitorMode == 1)
        {
            if (b.masterAuxActive)
                metronome_.addTo(b.masterAux.l, b.masterAux.r);
            else
            {
                metronome_.copyTo(b.masterAux.l, b.masterAux.r);
                b.masterAuxActive = true;
            }
            return;
        }
        if (b.auxActive)
            metronome_.addTo(b.aux.l, b.aux.r);
        else
        {
            metronome_.copyTo(b.aux.l, b.aux.r); // aux was empty: no clear + add
            b.auxActive = true;
        }
    }

    bool playing() const noexcept { return transport_.state() == State::Playing; }
    bool preCount() const noexcept { return transport_.state() == State::PreCount; }
    double ppq() const noexcept { return transport_.ppq(); }
    double bpm() const noexcept { return transport_.bpm(); } // stored tempo (display); ctx.bpm is the effective one
    double effectiveBpm() const noexcept { return transport_.effectiveBpm(); } // the followed clock / nudge applied
    State state() const noexcept { return transport_.state(); }
    StopAction stopAction() const noexcept { return transport_.stopAction(); }
    // The second STOP (FX-036: it cuts every tail).
    bool hardStopThisBlock() const noexcept { return transport_.hardStopThisBlock(); }
    int startFrame() const noexcept { return transport_.startFrame(); }
    bool locatedThisBlock() const noexcept { return transport_.locatedThisBlock(); }
    bool metronomeOn() const noexcept { return metronomeOn_; }
    int metronomeVolume() const noexcept { return volume_; }

    Transport& transport() noexcept { return transport_; }
    const Transport& transport() const noexcept { return transport_; }
    mix::Metronome& metronome() noexcept { return metronome_; }

private:
    Transport transport_;
    mix::Metronome metronome_;
    bool metronomeOn_ = false;
    int volume_ = kDefaultVolume;
    float clickGain_ = mix::Metronome::kPeak; // GainLaw(volume_) × kPeak
    int nudge_ = 0;
    float nudgeAmount_ = kDefaultNudgePercent / 100.0f;
};
} // namespace engine::transport
