#include "engine/looper/LiveLooperEngine.h"

#include <algorithm>
#include <cmath>

namespace engine::looper
{
void destroyLooperBuffer(const void* object) noexcept
{
    delete static_cast<const LooperBuffer*>(object); // rt-ok: message-thread RetireQueue destroyer
}

void LiveLooperEngine::prepare(double sampleRate, std::size_t maxBytes) noexcept
{
    fs_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    const std::size_t cappedBytes = std::min(maxBytes, kMaxBufferBytes);
    const std::int64_t frames = static_cast<std::int64_t>(cappedBytes / (2u * sizeof(float)));
    ownL_.assign(static_cast<std::size_t>(frames), 0.0f);
    ownR_.assign(static_cast<std::size_t>(frames), 0.0f);
    ext_ = nullptr;
    capacityFrames_ = frames;
    reset();
}

void LiveLooperEngine::installBuffer(const LooperBuffer* externalBuffer) noexcept
{
    ext_ = externalBuffer;
    if (ext_ != nullptr)
    {
        const std::int64_t maxCap = std::min<std::int64_t>(
            kMaxTotalFrames, static_cast<std::int64_t>(std::min(ext_->l.size(), ext_->r.size())));
        capacityFrames_ = std::min(ext_->capacityFrames, maxCap);
    }
    else
    {
        capacityFrames_ = static_cast<std::int64_t>(std::min(ownL_.size(), ownR_.size()));
    }
    reset();
}

void LiveLooperEngine::reset() noexcept
{
    state_ = LooperState::Stopped;
    armAtPpq_ = -1.0;
    loopFrames_ = 0;
    playPos_ = 0;
    writeCursor_ = 0;
    arenaUsed_ = 0;
    limitReached_ = false;
    layers_.fill({});
    activeLayer_ = 0;
    topLayer_ = 0;
    overdubWriteOffset_ = 0;
    overdubHasCopy_ = false;
    overdubCopied_ = 0;
}

const float* LiveLooperEngine::bufL() const noexcept
{
    return ext_ != nullptr ? ext_->l.data() : ownL_.data();
}

const float* LiveLooperEngine::bufR() const noexcept
{
    return ext_ != nullptr ? ext_->r.data() : ownR_.data();
}

float* LiveLooperEngine::mutL() noexcept
{
    return ownL_.data(); // external SwapSlot buffers are read-only if shared; own buffer is writable
}

float* LiveLooperEngine::mutR() noexcept
{
    return ownR_.data();
}

double LiveLooperEngine::qrecGridPpq(QrecQuantize q) noexcept
{
    switch (q)
    {
    case QrecQuantize::Free:
        return 0.0;
    case QrecQuantize::Beat:
        return 1.0;
    case QrecQuantize::Bar:
        return 4.0;
    case QrecQuantize::Bar2:
        return 8.0;
    case QrecQuantize::Bar4:
        return 16.0;
    case QrecQuantize::Bar8:
        return 32.0;
    case QrecQuantize::Bar16:
        return 64.0;
    }
    return 4.0;
}

void LiveLooperEngine::setTargetBars(int bars) noexcept
{
    targetBars_ = std::clamp(bars, 0, 16);
}

void LiveLooperEngine::beginRecording() noexcept
{
    if (capacityFrames_ <= 0 || mutL() == nullptr)
        return;
    reset();
    state_ = LooperState::Recording;
}

void LiveLooperEngine::beginOverdub() noexcept
{
    if (loopFrames_ <= 0 || mutL() == nullptr)
        return;
    // Allocate next undo layer inside <= 64 MiB arena if room remains.
    if (activeLayer_ < kMaxUndoLayers && arenaUsed_ + loopFrames_ <= capacityFrames_)
    {
        overdubWriteOffset_ = arenaUsed_;
        overdubHasCopy_ = true;
        overdubCopied_ = 0;
    }
    else
    {
        overdubWriteOffset_ = layers_[static_cast<std::size_t>(activeLayer_)].offset;
        overdubHasCopy_ = false;
    }
    state_ = LooperState::Overdubbing;
}

void LiveLooperEngine::finishPass() noexcept
{
    if (state_ == LooperState::Recording)
    {
        loopFrames_ = writeCursor_;
        if (loopFrames_ <= 0)
        {
            state_ = LooperState::Stopped;
            return;
        }
        layers_[0] = {0, loopFrames_};
        activeLayer_ = 0;
        topLayer_ = 0;
        arenaUsed_ = loopFrames_;
        playPos_ = 0;
        state_ = LooperState::Playing;
    }
    else if (state_ == LooperState::Overdubbing)
    {
        if (overdubHasCopy_)
        {
            // Ensure unreached samples in this pass are preserved before committing layer.
            float* l = mutL();
            float* r = mutR();
            const std::int64_t srcOff = layers_[static_cast<std::size_t>(activeLayer_)].offset;
            for (std::int64_t k = overdubCopied_; k < loopFrames_; ++k)
            {
                l[overdubWriteOffset_ + k] = l[srcOff + k];
                r[overdubWriteOffset_ + k] = r[srcOff + k];
            }
            ++activeLayer_;
            topLayer_ = activeLayer_;
            layers_[static_cast<std::size_t>(activeLayer_)] = {overdubWriteOffset_, loopFrames_};
            arenaUsed_ = std::max(arenaUsed_, overdubWriteOffset_ + loopFrames_);
            overdubHasCopy_ = false;
        }
        state_ = LooperState::Playing;
    }
}

void LiveLooperEngine::triggerRec(double currentPpq) noexcept
{
    if (state_ == LooperState::Stopped)
    {
        const double grid = qrecGridPpq(qrec_);
        if (grid <= 0.0)
        {
            beginRecording();
        }
        else
        {
            state_ = LooperState::ArmedQrec;
            armAtPpq_ = std::ceil((currentPpq + 1e-9) / grid) * grid;
        }
        return;
    }
    if (state_ == LooperState::ArmedQrec)
    {
        state_ = LooperState::Stopped;
        armAtPpq_ = -1.0;
        return;
    }
    if (state_ == LooperState::Recording)
    {
        finishPass();
        return;
    }
    if (state_ == LooperState::Playing)
    {
        beginOverdub();
        return;
    }
    if (state_ == LooperState::Overdubbing)
    {
        finishPass();
    }
}

void LiveLooperEngine::stopRecording() noexcept
{
    if (state_ == LooperState::ArmedQrec)
    {
        state_ = LooperState::Stopped;
        armAtPpq_ = -1.0;
    }
    else if (state_ == LooperState::Recording || state_ == LooperState::Overdubbing)
    {
        finishPass();
    }
}

void LiveLooperEngine::triggerPlayStop() noexcept
{
    if (state_ == LooperState::Playing || state_ == LooperState::Overdubbing)
    {
        if (state_ == LooperState::Overdubbing)
            finishPass();
        state_ = LooperState::Stopped;
    }
    else if (state_ == LooperState::Stopped && loopFrames_ > 0)
    {
        playPos_ = 0;
        state_ = LooperState::Playing;
    }
}

bool LiveLooperEngine::undo() noexcept
{
    if (state_ == LooperState::Overdubbing)
        finishPass();
    if (activeLayer_ <= 0)
        return false;
    --activeLayer_;
    return true;
}

bool LiveLooperEngine::redo() noexcept
{
    if (activeLayer_ >= topLayer_)
        return false;
    ++activeLayer_;
    return true;
}

void LiveLooperEngine::process(const float* inL, const float* inR, float* outL, float* outR, int frames,
                               double ppqStart, double ppqEnd, double bpm) noexcept
{
    if (frames <= 0 || outL == nullptr || outR == nullptr)
        return;

    if (state_ == LooperState::ArmedQrec && armAtPpq_ >= 0.0 && ppqEnd >= armAtPpq_)
    {
        armAtPpq_ = -1.0;
        beginRecording();
    }

    std::int64_t targetLimit = capacityFrames_;
    if (targetBars_ > 0 && std::isfinite(bpm) && bpm > 0.0)
    {
        const double barSec = (60.0 / std::clamp(bpm, 40.0, 220.0)) * 4.0;
        const std::int64_t barFrames = static_cast<std::int64_t>(std::llround(barSec * fs_ * targetBars_));
        if (barFrames > 0)
            targetLimit = std::min(capacityFrames_, barFrames);
    }

    float* wl = mutL();
    float* wr = mutR();
    const float* rl = bufL();
    const float* rr = bufR();

    for (int i = 0; i < frames; ++i)
    {
        const float il = inL != nullptr ? inL[i] : 0.0f;
        const float ir = inR != nullptr ? inR[i] : 0.0f;

        if (state_ == LooperState::Recording)
        {
            if (writeCursor_ < targetLimit && wl != nullptr && wr != nullptr)
            {
                wl[writeCursor_] = il;
                wr[writeCursor_] = ir;
                ++writeCursor_;
                outL[i] = il;
                outR[i] = ir;
            }
            if (writeCursor_ >= targetLimit)
            {
                if (writeCursor_ >= capacityFrames_)
                    limitReached_ = true;
                finishPass();
            }
        }
        else if ((state_ == LooperState::Playing || state_ == LooperState::Overdubbing) && loopFrames_ > 0 &&
                 rl != nullptr && rr != nullptr)
        {
            const std::int64_t srcOff = layers_[static_cast<std::size_t>(activeLayer_)].offset;
            const float loopL = rl[srcOff + playPos_];
            const float loopR = rr[srcOff + playPos_];
            if (state_ == LooperState::Overdubbing && wl != nullptr && wr != nullptr)
            {
                wl[overdubWriteOffset_ + playPos_] = loopL + il;
                wr[overdubWriteOffset_ + playPos_] = loopR + ir;
                if (overdubHasCopy_)
                    overdubCopied_ = std::max(overdubCopied_, playPos_ + 1);
            }
            outL[i] = loopL + (state_ == LooperState::Overdubbing ? il : 0.0f);
            outR[i] = loopR + (state_ == LooperState::Overdubbing ? ir : 0.0f);
            if (++playPos_ >= loopFrames_)
            {
                playPos_ = 0;
                if (state_ == LooperState::Overdubbing && overdubHasCopy_)
                    finishPass();
            }
        }
        else
        {
            outL[i] = 0.0f;
            outR[i] = 0.0f;
        }
    }
    (void)ppqStart;
}

int LiveLooperEngine::exportAutoSlices(std::int64_t* outFrames, int maxSlices, float thresholdLinear) const noexcept
{
    if (outFrames == nullptr || maxSlices <= 0 || loopFrames_ <= 0)
        return 0;
    const float* rl = bufL();
    const float* rr = bufR();
    if (rl == nullptr || rr == nullptr)
        return 0;

    const std::int64_t off = layers_[static_cast<std::size_t>(activeLayer_)].offset;
    const std::int64_t minGap = std::max<std::int64_t>(1, static_cast<std::int64_t>(0.05 * fs_)); // 50 ms min gap
    int count = 0;
    outFrames[count++] = 0;
    std::int64_t lastSlice = 0;
    float prevEnv = 0.0f;
    const float thr = std::max(0.01f, thresholdLinear);

    for (std::int64_t f = 1; f < loopFrames_ && count < maxSlices; ++f)
    {
        const float al = rl[off + f] < 0.0f ? -rl[off + f] : rl[off + f];
        const float ar = rr[off + f] < 0.0f ? -rr[off + f] : rr[off + f];
        const float env = 0.5f * (al + ar);
        if (env > thr && (env - prevEnv) > thr * 0.5f && (f - lastSlice) >= minGap)
        {
            outFrames[count++] = f;
            lastSlice = f;
        }
        prevEnv = prevEnv * 0.99f + env * 0.01f;
    }
    return count;
}
} // namespace engine::looper
