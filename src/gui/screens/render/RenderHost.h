// What RENDER AUDIO needs of the offline render (v1 ui/screens/render/RenderHost.h; REN-001…005): run a batch (one
// file per target) the domain builds from a RenderRequest and the render.* preferences, report the batch's progress
// and result, cancel it. The app hands it over in the "render" view (RenderView); without one RENDER reports that
// rendering is not available. Message thread only; status() is read every frame and never allocates.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace gui::screens
{
// One batch (REN-001): MIX first, then the tracks in number order; one job each.
struct RenderRequest
{
    bool mix = false;            // OUT1-2 MASTER: the pattern (or the song) with the send / master FX
    std::uint8_t mixOutputs = 0; // bit 0 = OUT1-2 MASTER, bit 1 = OUT3-4, bit 2 = OUT5-6, bit 3 = OUT7-8
    bool arrangement = false;    // RENDER MODE: the song instead of the current pattern (MIX only)
    std::uint32_t tracks = 0;    // bit t-1: track t through its insert FX on a direct output
    int repeats = 1;             // 1, 2, 4, 8 (PATTERN)
    int destination = 0;         // 0 LIBRARY, 1 EXTERNAL, 2 TO TRACK (one empty track per file, undoable)
    int scene = 0, pattern = 0;  // 0-based, the current ones
};

struct RenderStatus
{
    bool busy = false;
    int index = 0, count = 0;   // the running job (0-based) of the batch
    float fraction = 0;         // of the whole batch, 0–1
    int written = 0;            // files finished in the last batch
    bool cancelled = false;     // the last batch was cancelled
    bool failed = false;        // the last batch stopped on an error (error says why)
    std::uint32_t finished = 0; // +1 when a batch ends (any way)
    std::string error, lastFile;
    double peakDb = -120;       // REN-020 analysis of the last file: its peak (after NORMALIZE)
    double bars = 0, bpm = 0;   // REN-021: the last file's length in bars and its tempo
};

class RenderHost
{
public:
    virtual ~RenderHost() = default;
    // false = refused at once (busy, no project, EXTERNAL without a location); status().error says why.
    virtual bool start(const RenderRequest&) = 0;
    virtual void cancel() = 0;
    virtual const RenderStatus& status() const = 0;
    // Where the files go, for the summary ("Library / RenderedAudio", a volume name).
    virtual std::string_view destinationName(bool external) const = 0;
    // Bitmask of stereo mix outputs available to render (bits 0..3 = OUT1-2..OUT7-8).
    virtual std::uint8_t availableMixOutputs() const noexcept { return 0x0Fu; }
};

// The "render" view (null host = rendering not available).
struct RenderView
{
    RenderHost* host = nullptr;
};
} // namespace gui::screens
