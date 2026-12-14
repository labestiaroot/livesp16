// Offline render (REN-001…021; v1 services/render ported onto the v2 engine): a private Engine, its bridge and its own
// EngineSync are fed a copy of the project and the document's decoded samples, then run block by block as fast as the
// caller lets them — the live engine's code, never a device, nothing shared with the live audio thread.
//
//   Pattern      scene / pattern for repeats × its length (tempo: the scene's BPM, else the project's)
//   Track        the same with only that track audible, through its insert FX, without the send / master FX
//                (the other tracks muted, its send at 0, the bus slots off: what a direct output carries)
//   Arrangement  the song in song mode from row 1 until the arranger stops the transport (ARR-005)
//
// Remainder (REN-002): CUT = the nominal length; LEAVE = the transport pauses at the block holding the end and the
// output runs on until its last 50 ms peak below −90 dBFS (at most 10 s), trimmed after the last sample above it;
// WRAP = that tail added onto the start, length nominal (a loop that continues seamlessly).
//
// CLAP plug-ins (Plugins): the job's own instances of every PLUGIN track's instrument and PLUGIN FX slot's effect of
// the scenes it plays (a stem: its track's), from the states the job's copy names (app/PluginHost::forRender: the live
// ones as the user hears them), hosted on the private engine by plugin::host::OfflinePlugins, their main-thread work
// done between blocks, all released once the job ends or is cancelled. One that cannot be loaded renders as missing,
// as live (Rendered::missing, and the log, say which).
//
// Message thread: step() runs a bounded number of blocks so a UI frame stays responsive (the RENDER screen's
// progress); deterministic for a given project, samples and job. The thread that constructs the render and steps it
// is its plug-ins' main thread and, inside the engine's blocks (marked real-time), their audio thread.
#pragma once

#include "base/Result.h"
#include "edit/Command.h"
#include "model/Project.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dsp
{
struct SampleBuffer;
}
namespace plugin::clap
{
class DsoRegistry;
}
namespace plugin::host
{
struct PluginRef;
}

namespace domain::render
{
enum class Source : std::uint8_t
{
    Pattern,
    Track,
    Arrangement
};
enum class Remainder : std::uint8_t
{
    Cut,
    Wrap,
    Leave
};
enum class OutputBus : std::uint8_t
{
    Main = 0,
    Out34 = 1,
    Out56 = 2,
    Out78 = 3
};

struct Job
{
    Source source = Source::Pattern;
    OutputBus outputBus = OutputBus::Main; // stereo output bus tapped for Pattern / Arrangement
    int scene = 0, pattern = 0, track = 0; // 0-based
    int repeats = 1;                       // Pattern / Track: passes of the pattern
    Remainder remainder = Remainder::Cut;
    int bitDepth = 24;                     // 16 / 24 / 32 (= 32-bit float)
    bool normalize = false;                // REN-010: peak to −1 dBFS
};

struct Rendered
{
    std::vector<float> left, right;
    double sampleRate = 44100.0;
    std::int64_t nominalFrames = 0;
    double sixteenths = 0; // the musical length (bars = sixteenths / 16)
    double bpm = 0;        // REN-021: from the bars and the nominal length
    bool cancelled = false;
    std::vector<std::string> missing; // plug-ins rendered as missing: "<where> <plug-in id>: <why>"
};

// The decoded buffer the document plays on (scene, track), null = none (TrackSamples::current).
using SampleLookup = std::function<const dsp::SampleBuffer*(int scene, int track)>;

// What the render needs to host the job's CLAP plug-ins (app/PluginHost::forRender). Without a registry every PLUGIN
// slot renders as missing: a PLUGIN track silent, an insert or MASTER slot passing its input, a SEND slot silent. The
// lookups are called while the render is constructed, never later.
struct Plugins
{
    plugin::clap::DsoRegistry* registry = nullptr; // the live host's (one init per library); outlives the render
    std::function<base::Result<std::string>(const plugin::host::PluginRef&)> binary;       // the file to load
    std::function<base::Result<std::vector<std::byte>>(const std::string& stateId)> state; // a state's bytes
};

// Prepares the job's isolated project copy (current scene/pattern, unused scenes cleared, stem isolation).
std::unique_ptr<model::Project> prepareProject(const model::Project& source, const Job& job);

class OfflineRender
{
public:
    static constexpr double kMaxSeconds = 30.0 * 60.0; // an arrangement that never stops (looping rows) ends here
    static constexpr double kMaxTailSeconds = 10.0;

    OfflineRender(const model::Project&, const Job&, const SampleLookup& samples, const Plugins& plugins = {});
    ~OfflineRender();
    OfflineRender(const OfflineRender&) = delete;
    OfflineRender& operator= (const OfflineRender&) = delete;

    // Runs up to `blocks` engine blocks; false once the render is complete (or cancelled): the engine and its plug-ins
    // are released then.
    bool step(int blocks);
    void cancel() noexcept { cancelled_ = true; }
    bool done() const noexcept { return done_; }
    float fraction() const noexcept;
    // The result (once done()).
    Rendered take();
    std::size_t setupDrainCount() const noexcept { return setupDrains_; }
    std::size_t peakSetupQueued() const noexcept { return peakSetupQueued_; }

private:
    struct Rig;
    void hostPlugins(const Plugins& plugins);
    void finish();

    std::unique_ptr<Rig> rig_;
    Job job_;
    Rendered out_;
    std::int64_t nominal_ = 0; // 0 = until the transport stops (Arrangement)
    std::int64_t frames_ = 0, tailFrames_ = 0;
    bool started_ = false, tail_ = false, done_ = false, cancelled_ = false;
    int settle_ = 0;
    std::size_t setupDrains_ = 0;
    std::size_t peakSetupQueued_ = 0;
};

// Encodes the render as RIFF WAVE (16 / 24-bit PCM or 32-bit float; stereo) after normalising it when asked; `peakDb`
// is the written file's peak. Pure. Only 16 / 24 / 32 are accepted; any other bitDepth returns an empty vector.
std::vector<std::byte> encodeWav(const Rendered&, int bitDepth, bool normalize, double& peakDb);
// Writes the file through the store's atomic single-file writer. Only 16 / 24 / 32 are accepted; any other bitDepth
// fails without touching the disk.
base::Result<void> writeWav(const std::filesystem::path& file, const Rendered&, int bitDepth, bool normalize, double& peakDb);
// REN-003 names in `dir`: "<project>_<scene>_<pattern>[_OUT34|_OUT56|_OUT78]_<n>.wav" (1-based, stems add
// "_T<track>"), the song "<project>_ARR[_OUT34|_OUT56|_OUT78]_<n>.wav"; n = the first free number from 1.
std::filesystem::path fileFor(const std::filesystem::path& dir, std::string_view project, const Job&);

// REN-004 TO TRACK: the tracks of `scene` a rendered file may go to — SAMPLE tracks without a sample — in order.
std::vector<int> freeTracks(const model::Project&, int scene);
// The pool gains `refs` (an id it already lists is reused) and the first free tracks of `scene` play them in order,
// one undo step ("RENDER TO TRACK"); null when `refs` is empty or there are fewer free tracks than refs.
std::unique_ptr<edit::Command> placeOnTracks(const model::Project&, int scene, const std::vector<model::SampleRef>& refs);
} // namespace domain::render
