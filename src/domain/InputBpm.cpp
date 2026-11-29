#include "domain/InputBpm.h"

#include "base/rt/CaptureHub.h"
#include "engine/Engine.h"

#include <algorithm>
#include <cmath>

namespace domain
{
namespace
{
constexpr int kChunk = base::capture::CaptureRing::kMaxWrite; // frames per read
}

InputBpm::InputBpm(engine::Engine* engine) : engine_(engine)
{
    l_.resize(static_cast<std::size_t>(kChunk));
    r_.resize(static_cast<std::size_t>(kChunk));
}

InputBpm::~InputBpm() { stop(); }

void InputBpm::stop()
{
    if (engine_ != nullptr && on_)
        engine_->releaseInputTap();
    on_ = false;
    next_ = -1;
    detector_.reset();
    reading_ = {};
}

void InputBpm::poll(double nowMs)
{
    lastPoll_ = nowMs;
    if (engine_ == nullptr)
        return;
    const auto& tap = engine_->inputTap();
    if (! on_)
    {
        engine_->acquireInputTap();
        on_ = true;
        next_ = tap.head();
        lastEstimate_ = nowMs;
    }
    for (;;)
    {
        const std::int64_t head = tap.head();
        if (next_ < tap.oldest())
            next_ = tap.oldest(); // fell behind: what is still there
        const int n = static_cast<int>(std::min<std::int64_t>(head - next_, kChunk));
        if (n <= 0)
            break;
        if (! tap.read(next_, n, l_.data(), r_.data()))
        {
            next_ = tap.oldest(); // overwritten while copying: catch up again
            continue;
        }
        detector_.pushStereo(l_.data(), r_.data(), static_cast<std::size_t>(n));
        next_ += n;
    }
    if (nowMs - lastEstimate_ >= kEstimateMs)
    {
        lastEstimate_ = nowMs;
        const auto e = detector_.estimate();
        reading_.valid = e.valid;
        reading_.bpm = e.valid ? std::round(e.bpm * 10.0) / 10.0 : 0.0;
    }
}

void InputBpm::idle(double nowMs)
{
    if (on_ && nowMs - lastPoll_ >= kIdleMs)
        stop();
}
} // namespace domain
