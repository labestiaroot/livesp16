// De-interleaved float buffers for one period: storage plus the pointer arrays AudioIO points at. Allocated on the
// message thread (prepare/start), used on the period thread.
#pragma once

#include "hal/Audio.h"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace platform::shared
{
class PlanarBuffers
{
public:
    void allocate(int inputs, int outputs, int frames)
    {
        frames_ = frames;
        storage_.assign(static_cast<std::size_t>((inputs + outputs) * frames), 0.0f);
        in_.resize(static_cast<std::size_t>(inputs));
        out_.resize(static_cast<std::size_t>(outputs));
        float* p = storage_.data();
        for (auto& c : in_)
        {
            c = p;
            p += frames;
        }
        for (auto& c : out_)
        {
            c = p;
            p += frames;
        }
    }

    float* input(int c) noexcept { return const_cast<float*>(in_[static_cast<std::size_t>(c)]); }
    const float* output(int c) const noexcept { return out_[static_cast<std::size_t>(c)]; }
    int inputCount() const noexcept { return static_cast<int>(in_.size()); }
    int outputCount() const noexcept { return static_cast<int>(out_.size()); }
    int frames() const noexcept { return frames_; }

    hal::AudioIO io(std::uint64_t periodIndex, std::int64_t wakeNs) const noexcept
    {
        hal::AudioIO io;
        io.inputs = {in_.data(), in_.size()};
        io.outputs = {out_.data(), out_.size()};
        io.frames = frames_;
        io.periodIndex = periodIndex;
        io.wakeNs = wakeNs;
        return io;
    }

    void clearInputs() noexcept
    {
        for (auto* c : in_)
            std::fill_n(const_cast<float*>(c), frames_, 0.0f);
    }

private:
    std::vector<float> storage_;
    std::vector<const float*> in_;
    std::vector<float*> out_;
    int frames_ = 0;
};

// Channel names "<prefix> 1" … "<prefix> n".
inline std::vector<hal::ChannelInfo> numberedChannels(const char* prefix, int count)
{
    std::vector<hal::ChannelInfo> out;
    for (int i = 0; i < count; ++i)
        out.push_back({std::string(prefix) + " " + std::to_string(i + 1)});
    return out;
}
} // namespace platform::shared
