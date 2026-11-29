// AUDIO INPUT BPM (manual A p.16; plan §14.1 P2): the tempo of the monitored input (the sampler's SOURCE, LINE IN by
// default) while BPM/QUANTIZE shows it. The engine's input tap (engine::Engine::inputTap: the audio thread writes it
// only while it is enabled) is read on the message thread and fed to services::analysis::BpmDetector; the reading is
// refreshed four times per second and SET takes it over as the project tempo.
//
// poll() enables the tap and catches up with what came in; idle() (every UI frame) disables it again and forgets the
// reading once nothing polled for kIdleMs (the screen closed). A reader that fell more than the tap's length behind
// (a stalled UI) starts over at the oldest frame still there.
//
// Threads: message thread only (the tap's ring is the engine's: written by the audio thread, read here).
#pragma once

#include "services/analysis/BpmDetector.h"

#include <cstdint>
#include <vector>

namespace engine
{
class Engine;
}

namespace domain
{
class InputBpm
{
public:
    struct Reading
    {
        bool valid = false;
        double bpm = 0; // one decimal, 70–180
    };

    static constexpr double kIdleMs = 1000.0;    // no poll for this long: the tap goes off
    static constexpr double kEstimateMs = 250.0; // the reading's refresh

    explicit InputBpm(engine::Engine* engine); // null: never a reading
    ~InputBpm();
    InputBpm(const InputBpm&) = delete;
    InputBpm& operator= (const InputBpm&) = delete;

    void poll(double nowMs);
    void idle(double nowMs);
    Reading reading() const noexcept { return reading_; }
    bool active() const noexcept { return on_; }

private:
    void stop();

    engine::Engine* engine_;
    services::analysis::BpmDetector detector_;
    std::vector<float> l_, r_;
    std::int64_t next_ = -1; // the next tap frame to read (-1: start at the head)
    double lastPoll_ = 0, lastEstimate_ = 0;
    bool on_ = false;
    Reading reading_ {};
};
} // namespace domain
