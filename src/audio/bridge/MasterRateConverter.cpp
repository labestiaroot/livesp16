#include "audio/bridge/MasterRateConverter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audio
{
MasterRateConverter::MasterRateConverter(hal::AudioCallback& inner, Options options)
    : inner_(inner), options_(options)
{
    options_.maxChunkFrames = std::clamp(options_.maxChunkFrames, 16, 8192);
}

void MasterRateConverter::prepare(const hal::AudioFormat& device)
{
    device_ = device;
    if (! std::isfinite(device_.rate) || device_.rate <= 0.0)
        device_.rate = base::kEngineRate;
    if (! std::isfinite(options_.engineRate) || options_.engineRate <= 0.0)
        options_.engineRate = base::kEngineRate;
    outCh_ = std::clamp(device_.outputChannels, 0, kMaxChannels);
    inCh_ = std::clamp(device_.inputChannels, 0, kMaxChannels);
    stepOut_ = options_.engineRate / device_.rate;
    stepIn_ = device_.rate / options_.engineRate;
    tableOut_.build(options_.quality, dsp::AsrcTable::cutoffFor(stepOut_));
    tableIn_.build(options_.quality, dsp::AsrcTable::cutoffFor(stepIn_));
    asrcOut_.prepare(tableOut_, stepOut_);
    asrcIn_.prepare(tableIn_, stepIn_);
    histOut_ = tableOut_.history();
    histIn_ = tableIn_.history();

    const int chunk = options_.maxChunkFrames;
    // The output converter reads at most chunk·step + lookahead + 1 frames from its base; that many engine frames is
    // also the most one chunk can ask the engine for.
    maxEngine_ = static_cast<int>(std::ceil(chunk * stepOut_)) + tableOut_.lookahead() + 2;
    capOut_ = histOut_ + maxEngine_ + 4;
    // The input FIFO: device frames ahead of the converter's read position. Over any run the engine is at most
    // lookahead + 1 engine frames ahead of the outputs, which the inputs must cover: prime that many device frames.
    primeIn_ = static_cast<int>(std::ceil((tableOut_.lookahead() + 2) * stepIn_)) + tableIn_.lookahead() + 2;
    capIn_ = histIn_ + primeIn_ + 2 * chunk + static_cast<int>(std::ceil(maxEngine_ * stepIn_)) + 16;

    fifoOut_.assign(static_cast<std::size_t>(capOut_) * static_cast<std::size_t>(std::max(outCh_, 1)), 0.0f); // rt-ok: prepare
    fifoIn_.assign(static_cast<std::size_t>(capIn_) * static_cast<std::size_t>(std::max(inCh_, 1)), 0.0f);    // rt-ok: prepare
    engineIn_.assign(static_cast<std::size_t>(maxEngine_) * static_cast<std::size_t>(std::max(inCh_, 1)), 0.0f); // rt-ok: prepare
    fillOut_ = histOut_;
    fillIn_ = histIn_ + primeIn_;
    for (int c = 0; c < inCh_; ++c)
    {
        inEnginePtr_[static_cast<std::size_t>(c)] = engineIn_.data() + static_cast<std::size_t>(c) * maxEngine_;
        inEngineConst_[static_cast<std::size_t>(c)] = inEnginePtr_[static_cast<std::size_t>(c)];
    }
    latencyOut_ = static_cast<int>(std::ceil(tableOut_.lookahead() * stepIn_));
    latencyIn_ = primeIn_;
    innerPeriods_ = 0;
    underruns_.store(0, std::memory_order_relaxed);
    overruns_.store(0, std::memory_order_relaxed);
    engineFrames_.store(0, std::memory_order_relaxed);

    engine_ = device;
    engine_.rate = options_.engineRate;
    engine_.periodFrames = maxEngine_;
    engine_.inputChannels = inCh_;
    engine_.outputChannels = outCh_;
    inner_.prepare(engine_);
}

void MasterRateConverter::process(const hal::AudioIO& io) noexcept
{
    if (io.frames <= 0)
        return;
    for (int offset = 0; offset < io.frames;)
    {
        const int n = std::min(io.frames - offset, options_.maxChunkFrames);
        chunk(io, offset, n);
        offset += n;
    }
}

void MasterRateConverter::chunk(const hal::AudioIO& io, int offset, int n) noexcept
{
    const auto capIn = static_cast<std::size_t>(capIn_);
    const auto capOut = static_cast<std::size_t>(capOut_);
    const int devIn = std::min(inCh_, static_cast<int>(io.inputs.size()));
    const int devOut = std::min(outCh_, static_cast<int>(io.outputs.size()));

    // 1. The device's inputs join the input FIFO (a full FIFO drops its oldest frames: only on a broken stream).
    if (inCh_ > 0 && n > 0 && capIn_ > 0)
    {
        if (fillIn_ + n > capIn_)
        {
            const int drop = std::min(fillIn_ + n - capIn_, fillIn_);
            const int keep = fillIn_ - drop;
            if (keep > 0)
            {
                for (int c = 0; c < inCh_; ++c)
                {
                    float* f = fifoIn_.data() + static_cast<std::size_t>(c) * capIn;
                    std::memmove(f, f + drop, static_cast<std::size_t>(keep) * sizeof(float));
                }
            }
            fillIn_ = keep;
            overruns_.fetch_add(1, std::memory_order_relaxed);
        }
        const int copyN = std::min(n, capIn_ - fillIn_);
        const int srcOff = offset + (n - copyN);
        for (int c = 0; c < inCh_; ++c)
        {
            float* f = fifoIn_.data() + static_cast<std::size_t>(c) * capIn + fillIn_;
            if (c < devIn && io.inputs[static_cast<std::size_t>(c)] != nullptr)
                std::memcpy(f, io.inputs[static_cast<std::size_t>(c)] + srcOff, static_cast<std::size_t>(copyN) * sizeof(float));
            else
                std::fill(f, f + copyN, 0.0f);
        }
        fillIn_ += copyN;
    }

    // 2. How many engine frames the outputs need for these n device frames.
    const int needOut = asrcOut_.framesNeeded(n, stepOut_);
    const int k = std::clamp(needOut - (fillOut_ - histOut_), 0, maxEngine_);

    if (k > 0)
    {
        // 3. k engine frames of input out of the input FIFO.
        if (inCh_ > 0)
        {
            const int needIn = asrcIn_.framesNeeded(k, stepIn_);
            const int haveIn = fillIn_ - histIn_;
            if (haveIn < needIn)
            {
                const int pad = std::min(needIn - haveIn, capIn_ - fillIn_);
                if (pad > 0)
                {
                    for (int c = 0; c < inCh_; ++c)
                    {
                        float* f = fifoIn_.data() + static_cast<std::size_t>(c) * capIn + fillIn_;
                        std::fill(f, f + pad, 0.0f);
                    }
                    fillIn_ += pad;
                }
                underruns_.fetch_add(1, std::memory_order_relaxed);
            }
            for (int c = 0; c < inCh_; ++c)
                inReadPtr_[static_cast<std::size_t>(c)] = fifoIn_.data() + static_cast<std::size_t>(c) * capIn + histIn_;
            const int adv = std::clamp(asrcIn_.process(inReadPtr_.data(), inEnginePtr_.data(), inCh_, k, stepIn_), 0,
                                       std::max(0, fillIn_ - histIn_));
            if (adv > 0 && fillIn_ > adv)
            {
                for (int c = 0; c < inCh_; ++c)
                {
                    float* f = fifoIn_.data() + static_cast<std::size_t>(c) * capIn;
                    std::memmove(f, f + adv, static_cast<std::size_t>(fillIn_ - adv) * sizeof(float));
                }
            }
            fillIn_ -= adv;
        }

        // 4. The engine writes its k frames at the end of the output FIFO.
        for (int c = 0; c < outCh_; ++c)
            outWritePtr_[static_cast<std::size_t>(c)] = fifoOut_.data() + static_cast<std::size_t>(c) * capOut + fillOut_;
        hal::AudioIO e;
        e.inputs = std::span<const float* const>(inEngineConst_.data(), static_cast<std::size_t>(inCh_));
        e.outputs = std::span<float* const>(outWritePtr_.data(), static_cast<std::size_t>(outCh_));
        e.frames = k;
        e.periodIndex = innerPeriods_++;
        e.wakeNs = io.wakeNs;
        inner_.process(e);
        fillOut_ += k;
        engineFrames_.fetch_add(static_cast<std::uint64_t>(k), std::memory_order_relaxed);
    }

    // 5. n device frames out of the output FIFO; the device's extra channels (none normally) are silent.
    for (int c = 0; c < outCh_; ++c)
    {
        outReadPtr_[static_cast<std::size_t>(c)] = fifoOut_.data() + static_cast<std::size_t>(c) * capOut + histOut_;
        devOutPtr_[static_cast<std::size_t>(c)] =
            c < devOut ? io.outputs[static_cast<std::size_t>(c)] + offset : nullptr;
    }
    const int adv = std::min(asrcOut_.process(outReadPtr_.data(), devOutPtr_.data(), outCh_, n, stepOut_),
                             fillOut_ - histOut_);
    for (int c = 0; c < outCh_; ++c)
    {
        float* f = fifoOut_.data() + static_cast<std::size_t>(c) * capOut;
        std::memmove(f, f + adv, static_cast<std::size_t>(fillOut_ - adv) * sizeof(float));
    }
    fillOut_ -= adv;
    for (int c = outCh_; c < static_cast<int>(io.outputs.size()); ++c)
        if (io.outputs[static_cast<std::size_t>(c)] != nullptr)
            std::fill(io.outputs[static_cast<std::size_t>(c)] + offset,
                      io.outputs[static_cast<std::size_t>(c)] + offset + n, 0.0f);
}
} // namespace audio
