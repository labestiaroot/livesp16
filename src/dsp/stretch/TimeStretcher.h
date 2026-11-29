// MASTER TEMPO time-stretching (PLY-030…034): the backend interface and the list of built-in backends, chosen by the
// global setting audio.stretchBackend. v2 has no static registrars: backends() is an explicit table (a new backend is
// one line there). process() is real-time (noexcept, no allocation); prepare() allocates on the message thread.
#pragma once

#include <memory>
#include <span>
#include <string_view>

namespace dsp::stretch
{
class TimeStretcher
{
public:
    virtual ~TimeStretcher() = default;
    virtual void prepare(double sampleRate, int maxBlock, int channels) = 0; // allocates
    virtual void reset() noexcept = 0;
    // timeRatio: output duration / input duration (2 = twice as long); pitchScale: frequency factor (1 = unchanged).
    virtual void setRatios(double timeRatio, double pitchScale) noexcept = 0;
    virtual int latencySamples() const noexcept = 0;
    // Consumes inFrames (== framesNeeded(outFrames)) planar input frames, writes outFrames; returns frames written.
    virtual int process(const float* const* in, int inFrames, float* const* out, int outFrames) noexcept = 0;
    virtual int framesNeeded(int outFrames) const noexcept = 0;

    // Optional hooks of the grain backends (no-ops elsewhere): the governor's quality tier (0 normal, 1 cheaper; from
    // the next reset()) and the grain stagger (output frames of compute-ahead, see GrainStretcher).
    virtual bool hasQualityTiers() const noexcept { return false; }
    virtual void setQuality(int /*tier*/) noexcept {}
    virtual void setComputeAhead(int /*frames*/) noexcept {}
};
using StretcherFactory = std::unique_ptr<TimeStretcher> (*)();

struct BackendEntry
{
    std::string_view name; // "wsola", "pvoc", "none"
    StretcherFactory create;
};

// The built-in backends, in display order.
std::span<const BackendEntry> backends() noexcept;
// The factory of `name`, null when unknown.
StretcherFactory findBackend(std::string_view name) noexcept;

std::unique_ptr<TimeStretcher> makeWsola();
std::unique_ptr<TimeStretcher> makePvoc();
std::unique_ptr<TimeStretcher> makeNone(); // resample only: MASTER TEMPO plays as RESAMPLE
} // namespace dsp::stretch
